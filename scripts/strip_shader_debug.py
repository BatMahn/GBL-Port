"""Strip debug instructions from embedded SPIR-V arrays before packaging."""
import argparse
from pathlib import Path
import re
import struct
import subprocess
import tempfile


ARRAY = re.compile(
    r"(?P<type>unsigned char|uint32_t)(?P<name> +\w+\[)(?P<size>\d*)(?P<body>\] = \{\s*)"
    r"(?P<values>(?:0x[\da-fA-F]+\s*,?\s*)+)\};"
)
MAGIC = b"\x03\x02\x23\x07"


def strip_arrays(path):
    source = path.read_text()

    def replace(match):
        encoding = "I" if match["type"] == "uint32_t" else "B"
        values = [int(token, 16) for token in re.findall(r"0x[\da-fA-F]+", match["values"])]
        data = struct.pack(f"<{len(values)}{encoding}", *values)
        if not data.startswith(MAGIC):
            return match[0]
        with tempfile.TemporaryDirectory() as directory:
            original = Path(directory) / "original.spv"
            release = Path(directory) / "release.spv"
            original.write_bytes(data)
            subprocess.run(["spirv-opt", "--strip-debug", "--strip-nonsemantic", original, "-o", release], check=True)
            subprocess.run(["spirv-val", release], check=True)
            values = [value for value, in struct.iter_unpack("<" + encoding, release.read_bytes())]
        width, rows = (8, 8) if encoding == "I" else (2, 24)
        lines = ["    " + ", ".join(f"0x{v:0{width}x}" for v in values[i:i + rows]) + ","
                 for i in range(0, len(values), rows)]
        size = str(len(values)) if match["size"] else ""
        return match["type"] + match["name"] + size + "] = {\n" + "\n".join(lines) + "\n};"

    stripped = ARRAY.sub(replace, source)
    if stripped != source:
        path.write_text(stripped)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", type=Path, nargs="+")
    for file in parser.parse_args().files:
        strip_arrays(file)
