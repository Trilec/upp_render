"""Rebuild Ui3DView physical and temporal shaders with Vulkan SDK tools."""
from pathlib import Path
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / "shaders"


def compile_variant(name, flags):
    target = flags[-1]
    source = {"Ui3DTemporal": "Ui3DTemporal.frag",
              "Ui3DPhysicalVertex": "Ui3DPhysical.vert"}.get(name, "Ui3DPhysical.frag")
    with tempfile.TemporaryDirectory() as directory:
        binary = Path(directory) / "physical.spv"
        subprocess.run(["glslangValidator", "-V", *flags, "-o", binary,
                        source], cwd=SHADERS, check=True)
        subprocess.run(["spirv-val", "--target-env", target, binary], check=True)
        words = [hex(word) for word, in struct.iter_unpack("<I", binary.read_bytes())]
    lines = [f"// Generated from {source} using glslangValidator -V {' '.join(flags)}.",
             f"static const uint32_t k{name}[]={{"]
    lines.extend(",".join(words[i:i+9]) + "," for i in range(0, len(words), 9))
    return "\n".join([*lines, "};", ""])


if __name__ == "__main__":
    outputs = {
        "Ui3DPhysicalVertex": ["--target-env", "vulkan1.1"],
        "Ui3DTemporal": ["--target-env", "vulkan1.1"],
        "Ui3DPhysicalFragment": ["--target-env", "vulkan1.1"],
        "Ui3DPhysicalRay": ["--glsl-version", "460", "-DHARDWARE_RAYS", "--target-env", "vulkan1.2"],
    }
    headers = {name: compile_variant(name, flags) for name, flags in outputs.items()}
    for name, source in headers.items():
        (SHADERS / (name + "Spirv.h")).write_bytes(source.encode("ascii"))
