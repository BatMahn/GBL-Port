"""Reject debug files and embedded debug metadata in Windows release packages."""
import re
import struct
import sys
from pathlib import Path, PurePosixPath
from zipfile import BadZipFile, ZipFile


def check_shaders(data):
    for match in re.finditer(b"\x03\x02\x23\x07", data):
        start = match.start()
        if start % 4 or start + 24 > len(data):
            continue
        version, _, bound, schema, first = struct.unpack_from("<5I", data, start + 4)
        if not (0x10000 <= version <= 0x10600 and bound and schema == 0 and first == 0x20011):
            continue
        offset = start + 20
        while offset + 4 <= len(data):
            count, op = divmod(struct.unpack_from("<I", data, offset)[0], 65536)
            end = offset + 4 * count
            if not count or end > len(data):
                break
            if op in (2, 3, 4, 5, 6, 7, 8, 317, 330):
                raise ValueError(f"contains a SPIR-V debug instruction ({op})")
            if op == 11 and b"DebugInfo" in data[offset + 8:end]:
                raise ValueError("contains SPIR-V debug information")
            offset = end
            if op == 56 and (offset + 4 > len(data) or struct.unpack_from("<H", data, offset)[0] != 54):
                break
    for match in re.finditer(b"DXBC", data):
        start = match.start()
        if start + 32 > len(data):
            continue
        size, count = struct.unpack_from("<II", data, start + 24)
        header = 32 + 4 * count
        if not count or not header <= size <= len(data) - start:
            continue
        offsets = struct.unpack_from(f"<{count}I", data, start + 32)
        if not all(header <= offset <= size - 8 for offset in offsets):
            continue
        for offset in offsets:
            tag = data[start + offset:start + offset + 4]
            if tag in (b"ILDB", b"ILDN", b"SLDB", b"SDBG", b"SPDB", b"PDBI"):
                raise ValueError(f"contains an embedded Direct3D shader debug chunk ({tag!r})")


def check_pe(data):
    (pe,) = struct.unpack_from("<I", data, 0x3C)
    if data[:2] != b"MZ" or data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("expected a Windows PE binary")
    _, section_count, _, symbol_table, symbol_count, optional_size, _ = struct.unpack_from(
        "<HHIIIHH", data, pe + 4
    )
    if symbol_table or symbol_count:
        raise ValueError("contains a COFF symbol table")
    optional = pe + 24
    (magic,) = struct.unpack_from("<H", data, optional)
    directories = {0x10B: 96, 0x20B: 112}.get(magic)
    if directories is None or optional_size < directories:
        raise ValueError("invalid PE optional header")
    (directory_count,) = struct.unpack_from("<I", data, optional + directories - 4)
    if directory_count > 6:
        if optional_size < directories + 7 * 8:
            raise ValueError("truncated PE data directories")
        debug = struct.unpack_from("<II", data, optional + directories + 6 * 8)
        if any(debug):
            raise ValueError("contains a PE debug directory")
    section_table = optional + optional_size
    for i in range(section_count):
        (name,) = struct.unpack_from("<8s", data, section_table + 40 * i)
        if name.startswith((b".debug", b".zdebug", b".stab", b"/")):
            raise ValueError(f"contains debug or long section name {name.rstrip(bytes(1))!r}")
    check_shaders(data)


def check(path):
    if path.suffix.lower() != ".zip":
        check_pe(path.read_bytes())
        return
    expected = {"GBL-Port/gbl.exe", "GBL-Port/SDL3.dll"}
    with ZipFile(path) as package:
        for entry in package.infolist():
            if entry.is_dir():
                continue
            name = entry.filename
            suffix = PurePosixPath(name).suffix.lower()
            if suffix in (".pdb", ".dbg", ".debug", ".dmp", ".map", ".ilk", ".obj", ".lib", ".a"):
                raise ValueError(f"contains unexpected build artifact {name}")
            if suffix not in (".exe", ".dll"):
                continue
            if name not in expected:
                raise ValueError(f"contains unexpected executable {name}")
            try:
                check_pe(package.read(entry))
            except (ValueError, struct.error) as error:
                raise ValueError(f"{name}: {error}") from error
            expected.remove(name)
        if expected:
            raise ValueError(f"missing binaries: {', '.join(sorted(expected))}")


if __name__ == "__main__":
    failed = False
    for binary in sys.argv[1:]:
        try:
            check(Path(binary))
        except (OSError, ValueError, struct.error, BadZipFile) as error:
            print(f"{binary}: {error}", file=sys.stderr)
            failed = True
    sys.exit(int(failed))
