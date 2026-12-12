#!/usr/bin/env python3
"""Compare Combat Simulator enemy BWDs against GBL MW2SHELL.EXE under Unicorn.

The native Linux shell runs in a temporary game directory with a fixed wall
clock and skips launching the simulation. Each of the nine scenarios and
three difficulty settings must produce byte-identical enemy star files.
Also check short difficulty files that still contain the difficulty byte.
"""
import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from unicorn.x86_const import UC_X86_REG_FPCW

from lab_diff import ShellEmu, prj_records


SEEDS = (2, 10, 18, 26, 1, 5, 13, 21, 29)
SCENARIOS = ("jack", "ched", "edam", "prov", "goud", "colb", "goat", "whiz", "swis")
FILES = tuple(f"en{n:02d}star.bwd" for n in range(1, 6))


def symbols(game_prj):
    data = game_prj.read_bytes()
    groups = {}
    for k in range(struct.unpack_from("<H", data, 24)[0]):
        tag, table = struct.unpack_from("<4s8xI", data, 26 + 24 * k)
        if tag not in (b"MEK\0", b"BWD\0"):
            continue
        capacity, count = struct.unpack_from("<HH", data, table + 16)
        entries = groups[tag[:3]] = {}
        for i in range(min(capacity, count)):
            name, ident = struct.unpack_from("<16sH", data, table + 22 + 18 * i)
            entries[name.split(b"\0", 1)[0].lower()] = ident
    return groups


def dos_stars(emu, brfs, ids, seed, settings):
    emu.reset_data()
    emu.uc.reg_write(UC_X86_REG_FPCW, 0x127f)
    emu.w32(0x87d58, seed)  # Watcom rand state.
    emu.w32(0xa9454, 1)     # Skip time-based seeding.
    scenario = SCENARIOS[emu.call(0x2cb90, edx=89) // 10]
    briefing = brfs[f"{scenario}brf2"]
    enemy_sdsc = briefing.index(b"SDSC", briefing.index(b"SDSC") + 4)
    emu.w32(0x7b728, struct.unpack_from("<I", briefing, enemy_sdsc + 8)[0])
    handles, files = [], {}

    def open_file(m):
        handles.append(m.read(m.reg("eax"), 16).split(b"\0", 1)[0].decode().lower())
        return len(handles)

    def read_file(m):
        assert handles[m.reg("ecx") - 1] == "mw2dif.cfg"
        m.write(m.reg("eax"), settings)
        return len(settings)

    def write_file(m):
        length = m.reg("ebx")
        files[handles[m.reg("ecx") - 1]] = m.read(m.reg("eax"), length)
        return length

    def format_text(m):
        fmt = m.read(m.arg(1), 16).split(b"\0", 1)[0]
        if fmt == b"%s00std":
            data = m.read(m.arg(2), 4).split(b"\0", 1)[0] + b"00std"
        else:
            assert fmt == b"en%02dstar.bwd"
            data = fmt % m.arg(2)
        m.write(m.arg(0), data + b"\0")
        return len(data)

    def find_id(m):
        group = b"BWD" if m.reg("eax") == 14 else b"MEK"
        name = m.read(m.reg("edx"), 16).split(b"\0", 1)[0].lower()
        return ids[group].get(name, -1)

    emu.stub(0x4c0b9, open_file)
    emu.stub(0x4d7ab, read_file)
    emu.stub(0x4cb85, write_file)
    emu.stub(0x4c14f)
    emu.stub(0x4ca56, format_text)
    emu.stub(0x118d0, find_id)
    # No friendly slots are needed. The original writer rolls all five enemy
    # stars when the shell's return state is 7.
    emu.call(0x1d0b0, ecx=emu.alloc(3 * 64), stack=[7])
    return scenario, files


def port_stars(binary, cd, clock, seed, settings):
    with tempfile.TemporaryDirectory(prefix="gbl-ia-") as directory:
        root = Path(directory)
        install = root / "install"
        install.mkdir()
        (root / "cd").symlink_to(cd, target_is_directory=True)
        (install / "MW2DIF.CFG").write_bytes(settings)
        cfg = root / "gblport.cfg"
        cfg.write_text(f"game={root}\n", encoding="utf-8")
        env = dict(os.environ, MW2_CONFIG=str(cfg), MW2_SAVE_DIR=str(install), LD_PRELOAD=str(clock), AUDIT_SEED=str(seed),
                   SDL_VIDEODRIVER="offscreen", SDL_AUDIODRIVER="dummy", SDL_AUDIO_DRIVER="dummy", MW2_SFX_WAV=os.devnull,
                   GBL_SCREEN="7", GBL_EVENTS="3:m 520 43;4:c;12:q", GBL_MAX_FRAMES="15", GBL_NO_SIM="1")
        run = subprocess.run([binary, directory], env=env, capture_output=True, text=True, timeout=20)
        launch = re.search(r"gbl: launch ([A-Z0-9_]+)", run.stdout)
        if run.returncode or not launch:
            raise RuntimeError(run.stderr or run.stdout or "The Combat Simulator did not launch.")
        return launch.group(1).lower()[:4], {name: (install / name.upper()).read_bytes() for name in FILES}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", type=Path, required=True, help="GBL install folder (MW2.PRJ)")
    parser.add_argument("--elf", default=os.environ.get("GBL_SHELL_ELF", "/home/claude/gbl/re/shellgbl.elf"))
    parser.add_argument("--bin", type=Path, default=Path("./gbl"))
    args = parser.parse_args()
    game_prj = args.game / "MW2.PRJ"
    emu = ShellEmu(args.elf)
    brfs, ids = prj_records(game_prj, "BWD"), symbols(game_prj)
    cd = args.game.resolve().parent / "cd"
    mismatches = 0
    difficulty_cases = ((0, 8), (1, 8), (2, 8), (2, 6), (0, 7))
    with tempfile.TemporaryDirectory(prefix="gbl-ia-clock-") as directory:
        clock_code = Path(directory) / "clock.c"
        clock_code.write_text(
            '#include <stdlib.h>\n#include <time.h>\n'
            'time_t time(time_t *out) {\n'
            '    time_t seed = (time_t)strtoll(getenv("AUDIT_SEED"), NULL, 10);\n'
            '    if (out) *out = seed;\n'
            '    return seed;\n}\n',
            encoding="utf-8",
        )
        clock = Path(directory) / "clock.so"
        subprocess.run(["cc", "-shared", "-fPIC", str(clock_code), "-o", str(clock)], check=True)
        for seed in SEEDS:
            for difficulty, config_size in difficulty_cases:
                settings = bytes((0, 0, 1, 1, 1, difficulty, 0, 0))[:config_size]
                scenario, expected = dos_stars(emu, brfs, ids, seed, settings)
                launched, actual = port_stars(args.bin.resolve(), cd, clock, seed, settings)
                bad = [name for name in FILES if expected[name] != actual[name]]
                if launched != scenario or bad:
                    mismatches += 1
                    print(f"Seed {seed}, difficulty {difficulty} ({config_size} bytes), DOS {scenario}, port {launched}, differing files {bad}")
    print(f"{len(SEEDS) * len(difficulty_cases)} Combat Simulator launches compared, {mismatches} differ")
    return 1 if mismatches else 0


if __name__ == "__main__":
    raise SystemExit(main())
