#!/usr/bin/env python3
"""Check the CLAI briefing and replay handoff using an installed GBL game folder."""

import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def check_clai(binary, game, *, replay, wing_mech, wing_loadout, expected, run_mission=False):
    prefix = 'gbl-clai-$edition-' if run_mission else 'gbl-clai-'
    with tempfile.TemporaryDirectory(prefix=prefix) as directory:
        root = Path(directory)
        install = root / 'install'
        install.mkdir()
        (root / 'cd').symlink_to(game / 'cd', target_is_directory=True)
        cfg = root / 'gblport.cfg'
        cfg.write_text(f'game={root}\n')
        pilots = bytearray(20 * 0x20e)
        for offset, value in ((0, 1), (4, 1), (0xc, 2), (0x5a, 2), (0x66, 2),
                              (0x6a, 2), (0x6e, 100), (0x72, 12), (0xb2, wing_mech), (0x206, 1)):
            struct.pack_into('<i', pilots, offset, value)
        for offset, value in ((0x3d, b'CLAI TEST'), (0x76, b'grz00std'), (0xb6, wing_loadout)):
            pilots[offset:offset + len(value)] = value
        (install / 'MW2REG.CFG').write_bytes(pilots)
        (install / 'MW2SND.CFG').write_bytes(bytes(0x40))
        if replay:
            result = bytearray(0x9d4)
            struct.pack_into('<i', result, 0x10, 3)
            (install / 'MW2MSN.CFG').write_bytes(result)
        enter = '3:m 595 312;4:c' if replay else '3:m 320 180;4:c'
        # The wing's arrows must leave the slot occupied before launch.
        events = enter + ';475:m 407 368;476:c;550:m 596 118;551:c;680:q'
        env = dict(os.environ, MW2_CONFIG=str(cfg), SDL_VIDEODRIVER='offscreen',
                   SDL_AUDIO_DRIVER='dummy', SDL_AUDIODRIVER='dummy', GBL_NO_SIM='1',
                   GBL_PILOT='0', GBL_SCREEN='3' if replay else '1', GBL_EVENTS=events, GBL_MAX_FRAMES='685',
                   MW2_SAVE_DIR=str(install))
        if run_mission:
            env.pop('GBL_NO_SIM')
            env.pop('MW2_SIM', None)
            env.update(MW2_AUTOPILOT=f'1,0,-999,0,{root}/final.ppm,1', MW2_TEST_SPARSE='1')
        run = subprocess.run([binary, str(root)], env=env, check=True, capture_output=True, timeout=30)
        if b'gbl: launch CLAISCN1 ' not in run.stdout:
            raise AssertionError(run.stdout + run.stderr)
        data = (install / 'USERSTAR.BWD').read_bytes()
        slots = []
        offset = 12
        while offset < len(data):
            tag, size = struct.unpack_from('<4sI', data, offset)
            assert 8 <= size <= len(data) - offset, (tag, size)
            if tag == b'GPS\0':
                slots.append(struct.unpack_from('<8sx8s', data, offset + 36))
            offset += size
        assert slots == [(b'grizzly\0', b'grz00std'), (b'summoner', expected)], slots
        if run_mission:
            assert (install / 'MW2MSN.CFG').stat().st_size == 0x9d4, run.stdout + run.stderr


if __name__ == '__main__':
    game = Path(sys.argv[1]).resolve()
    binary = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else Path(__file__).resolve().parents[2] / 'gbl'
    check_clai(binary, game, replay=False, wing_mech=21, wing_loadout=b'drw00std', expected=b'smn00std',
               run_mission=os.name == 'posix')
    check_clai(binary, game, replay=True, wing_mech=21, wing_loadout=b'drw00std', expected=b'smn00std')
    check_clai(binary, game, replay=True, wing_mech=13, wing_loadout=b'smn01std', expected=b'smn01std')
    print('CLAI briefing and replay both launch the locked Summoner starmate')
