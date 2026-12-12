"""lab_diff - the Mech Lab's masses: GBL MW2SHELL.EXE's design load FUN_00034b30 executed under unicorn (from the ELF image
Ghidra made of it - not in the repo: GBL_SHELL_ELF, default /home/claude/gbl/re/shellgbl.elf) against the port's
gl_masses (gbl with GBL_LAB_DUMP), for every stock design (*STD MEK record) in a GBL MW2.PRJ.

  python3 tools/audit/lab_diff.py --game <GBL install folder> --bin ./gbl [names...]
  Add --editor to compare deleting items and saving the design.

The original's globals after the load (1/100 t): 0xabe58 tonnage, 0xabe5c used, 0xabe68 rating, 0xabe6c engine, 0xabe78
gyro, 0xabe7c cockpit, 0xabe80 heat sink type (2 double), 0xabe84 heat sinks beyond 10, 0xabe90 jump jets, 0xabe9c internal,
0xabea8 armour, 0xabeb8 weapons, 0xabec0 ammunition, 0xabec8 equipment - the rows the page prints (0x2fa40..: "%d.%d%d T"
of each, the sinks "%d" / "%d (%d)" of (0xabe84 + 50) / 100 + 10). Stubbed: the PRJ read 0x1ca60 (returns the record) and
its release 0x1cac0."""
import argparse, os, struct, subprocess, sys, tempfile
from pathlib import Path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gblemu
from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_HOOK_MEM_INVALID


class ShellEmu(gblemu.Emu):
    """gblemu.Emu over MW2SHELL's image (no sim tables to build)"""
    def __init__(self, path):
        self.img = open(path, 'rb').read()
        self.uc = Uc(UC_ARCH_X86, UC_MODE_32)
        self.segs = []
        phoff, phnum = struct.unpack_from('<I', self.img, 28)[0], struct.unpack_from('<H', self.img, 44)[0]
        for i in range(phnum):
            t, off, va, pa, fs, ms = struct.unpack_from('<6I', self.img, phoff + 32 * i)
            if t != 1: continue
            lo, hi = va & ~0xfff, (va + ms + 0xfff) & ~0xfff
            self.uc.mem_map(lo, hi - lo)
            self.uc.mem_write(va, self.img[off:off + fs])
            self.segs.append((va, va + ms, off))
        self.uc.mem_map(gblemu.STACK_BASE, gblemu.STACK_TOP - gblemu.STACK_BASE)
        self.uc.mem_map(gblemu.HEAP, gblemu.HEAP_SIZE)
        self.uc.mem_map(gblemu.RET_MAGIC, 0x1000)
        self.uc.mem_write(gblemu.RET_MAGIC, b'\xf4' * 0x1000)
        self.err = None; self.stubs = {}; self.writes = []; self.record = False; self.heap_ptr = gblemu.HEAP
        self.uc.hook_add(UC_HOOK_CODE, self._code)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._wr)
        self.uc.hook_add(UC_HOOK_MEM_INVALID, self._bad)
        # a flat 32-bit GDT: the library's push / pop of es / fs / gs (0x4b7aa) reloads the segment caches, and with
        # unicorn's empty ones the stack would turn 16-bit
        from unicorn.x86_const import (UC_X86_REG_GDTR, UC_X86_REG_SS, UC_X86_REG_DS, UC_X86_REG_ES, UC_X86_REG_FS,
                                       UC_X86_REG_GS)
        self.uc.mem_map(0x1000, 0x1000)
        self.uc.mem_write(0x1000, struct.pack('<3Q', 0, 0x00cf9a000000ffff, 0x00cf92000000ffff))
        self.uc.reg_write(UC_X86_REG_GDTR, (0, 0x1000, 0x17, 0))
        for r in (UC_X86_REG_SS, UC_X86_REG_DS, UC_X86_REG_ES, UC_X86_REG_FS, UC_X86_REG_GS):
            self.uc.reg_write(r, 0x10)
        self.pristine = {va: bytes(self.uc.mem_read(va, hi - va)) for va, hi, _ in self.segs if va >= 0x70000}


def prj_records(path, tag):
    d = open(path, 'rb').read()
    out = {}
    for i in range(struct.unpack_from('<H', d, 24)[0]):
        tg = d[26 + i * 24:30 + i * 24].rstrip(b'\0').decode('latin1')
        io = struct.unpack_from('<I', d, 30 + i * 24)[0]
        if tg != tag: continue
        for k in range(struct.unpack_from('<H', d, io + 16)[0]):
            o, s = struct.unpack_from('<2I', d, io + 22 + k * 8)
            if o and s >= 62: out[d[o + 30:o + 46].split(b'\0')[0].decode('latin1').lower()] = d[o + 62:o + s]
    return out


def dos_masses(emu, meks, name):
    emu.reset_data()
    def load(em):
        b = meks.get(bytes(em.uc.mem_read(em.reg('edx'), 16)).split(b'\0')[0].decode('latin1').lower())
        if b is None: return 0
        a = em.alloc(len(b) + 0x800)
        em.write(a, b)
        return a
    emu.stub(0x1ca60, load)
    emu.stub(0x1cac0, None, 0)
    na = emu.alloc(16)
    emu.write(na, name.encode() + b'\0')
    emu.call(0x34b30, eax=na, limit=50_000_000)
    g = emu.rs32
    e84 = g(0xabe84)
    return {'ton': g(0xabe58), 'used': g(0xabe5c), 'rating': g(0xabe68), 'engine': g(0xabe6c), 'gyro': g(0xabe78),
            'cockpit': g(0xabe7c), 'sinks': e84, 'count': int((e84 + 50) / 100) + 10,   # C idiv (0x2fd70: truncated)
            'dbl': int(g(0xabe80) == 2),
            'jets': g(0xabe90), 'internal': g(0xabe9c), 'armor': g(0xabea8), 'weapons': g(0xabeb8), 'ammo': g(0xabec0),
            'equip': g(0xabec8)}


def port_masses(binary, game, names):
    game = os.path.abspath(game)
    root = os.path.dirname(game) if os.path.basename(game).lower() == 'install' else game
    with tempfile.TemporaryDirectory(prefix='gbl-lab-audit-') as directory:
        cfg = os.path.join(directory, 'gblport.cfg')
        with open(cfg, 'w', encoding='utf-8') as f:
            f.write(f'game={root}\ninstall={game}\n')
        env = dict(os.environ, MW2_CONFIG=cfg, SDL_VIDEODRIVER='offscreen',
                   SDL_AUDIO_DRIVER='dummy', SDL_AUDIODRIVER='dummy', MW2_SFX_WAV=os.devnull,
                   GBL_LAB_DUMP=','.join(names))
        run = subprocess.run([binary], cwd=game, env=env, capture_output=True, text=True, timeout=300)
    if run.returncode != 0:
        raise RuntimeError(run.stderr.strip() or f'{binary} exited with status {run.returncode}')
    res = {}
    for line in run.stdout.splitlines():
        f = line.split()
        if len(f) > 2 and f[1] == 'ton':
            res[f[0]] = {f[i]: int(f[i + 1]) for i in range(1, len(f) - 1, 2)}
    return res


def item_layout(mek):
    items, links = struct.unpack_from('<IH', mek, 16)
    weapons = [struct.unpack_from('<I', mek, 344 + 8 * k)[0] for k in range(items)]
    records = [struct.unpack_from('<Ii', mek, 344 + 8 * k) for k in range(items, items + links)]
    slots = []
    for loc in range(8):
        for slot, token in enumerate(struct.unpack_from('<12H', mek, 36 + 40 * loc)):
            if 0 < token < 5000 or token >= 10000:
                slots.append((loc, slot, token))
    return weapons, records, slots


def dos_item_delete(emu, meks, name, weapon, action):
    dos_masses(emu, meks, name)
    emu.w32(0xabf78, weapon)
    emu.call(action)
    emu.write(0xa9a64, bytes(112 + 200))
    emu.run(0x38979, 0x38b4a, ecx=0xffffffff)  # Serialize the items, links, and criticals.
    items, links = emu.r32(0xa991c), emu.r32(0xa9920)
    # DOS serializes these into separate fixed-capacity buffers, then writes
    # only the used entries of each.
    return item_layout(bytes(emu.uc.mem_read(0xa990c, 344)) +
                       bytes(emu.uc.mem_read(0xa9a64, 8 * items)) +
                       bytes(emu.uc.mem_read(0xa9ad4, 8 * links)))


def port_edit(binary, game, name, events, save_frame=22):
    source = Path(game).resolve()
    with tempfile.TemporaryDirectory(prefix='gbl-lab-editor-') as directory:
        root = Path(directory)
        install = root / 'install'
        install.mkdir()
        (root / 'cd').symlink_to(source.parent / 'cd', target_is_directory=True)
        cfg = root / 'gblport.cfg'
        cfg.write_text(f'game={root}\n', encoding='utf-8')
        env = dict(os.environ, MW2_CONFIG=str(cfg), SDL_VIDEODRIVER='offscreen',
                   SDL_AUDIO_DRIVER='dummy', SDL_AUDIODRIVER='dummy', MW2_SFX_WAV=os.devnull,
                   GBL_SCREEN='9', GBL_CTX='2',
                   GBL_EVENTS=events + f';{save_frame}:m 68 429;{save_frame + 1}:c;{save_frame + 18}:q',
                   GBL_MAX_FRAMES=str(save_frame + 23))
        subprocess.run([binary, directory], env=env, check=True, timeout=20, capture_output=True)
        return (install / 'mek' / f'{name[:5]}usr.mek').read_bytes()


def dos_critical_layout(emu, base):
    return [(loc, slot, token) for loc in range(8) for slot in range(12)
            if base < (token := emu.r32(0xabf80 + 48 * loc + 4 * slot)) < base + 100]


def saved_critical_layout(mek, base):
    return [(loc, slot, token) for loc in range(8)
            for slot, token in enumerate(struct.unpack_from('<12H', mek, 36 + 40 * loc))
            if base < token < base + 100]


def dos_assign_critical(emu, location):
    emu.w32(0xabf7c, location)
    emu.call(0x338b0, eax=emu.alloc(40))  # Assign the first unassigned critical.


def dos_naga_arrow(emu, meks):
    dos_masses(emu, meks, 'nga01std')
    row = emu.alloc(40)
    emu.stub(0x3dd70)  # The location controls play a shell click.
    emu.w32(row + 36, 4)
    emu.call(0x33890, eax=row)  # Select Right Arm from the Armor page diagram.
    emu.w32(row + 36, 2)
    emu.call(0x33a10, eax=row)  # Unassign the Arrow IV in the same location on Criticals.
    for _ in range(5):
        emu.call(0x33860)  # Cycle the Criticals caption to Right Torso.
    emu.call(0x338b0, eax=emu.alloc(40))
    return dos_critical_layout(emu, 3400)


def port_naga_arrow(binary, game):
    events = ('2:m 297 441;3:c;5:c;8:m 459 441;9:c;12:m 65 412;13:c;16:m 65 177;17:c;'
              '20:m 244 291;21:c;24:m 65 266;25:c;28:m 233 104;29:c;'
              '32:m 235 68;33:c;35:c;37:c;39:c;41:c;44:m 455 90;45:c')
    mek = port_edit(binary, game, 'nga00std', events, save_frame=49)
    return saved_critical_layout(mek, 3400)


def dos_raven_sinks(emu, meks):
    dos_masses(emu, meks, 'rvn00std')
    emu.call(0x311b0)  # Engine Slower.
    dos_assign_critical(emu, 3)  # Left Torso.
    return emu.r32(0xabed0), dos_critical_layout(emu, 6000)


def port_raven_sinks(binary, game):
    chassis = ';'.join(f'{3 + 2 * k}:c' for k in range(10))  # Timber Wolf -> Raven.
    events = (f'2:m 297 441;{chassis};24:m 65 412;25:c;28:m 460 177;29:c;'
              '32:m 65 266;33:c;36:m 351 280;37:c;40:m 456 90;41:c')
    mek = port_edit(binary, game, 'rvn00std', events, save_frame=44)
    return struct.unpack_from('<I', mek, 4)[0], saved_critical_layout(mek, 6000)


def dos_raven_armor(emu, meks):
    dos_masses(emu, meks, 'rvn00std')
    emu.stub(0x3dd70)
    emu.call(0x33860)  # Cycle the Armor caption from Head to Right Torso.
    emu.call(0x33bd0)  # Increase rear armor.
    return [struct.unpack('<2I', emu.uc.mem_read(705408 + 16 * loc, 8)) for loc in (1, 2, 3)]


def port_raven_armor(binary, game):
    chassis = ';'.join(f'{3 + 2 * k}:c' for k in range(10))  # Timber Wolf -> Raven.
    events = (f'2:m 297 441;{chassis};24:m 65 412;25:c;28:m 70 177;29:c;'
              '32:m 455 188;33:c;36:m 581 170;37:c')
    mek = port_edit(binary, game, 'rvn00std', events, save_frame=41)
    return [struct.unpack_from('<2I', mek, 24 + 40 * loc) for loc in (1, 2, 3)]


def dos_jenner_jets(emu, meks):
    dos_masses(emu, meks, 'jnr00std')
    emu.call(0x31bd0)  # Delete Jump Jet.
    return emu.r32(0xabed8), dos_critical_layout(emu, 7000)


def port_jenner_jets(binary, game):
    chassis = ';'.join(f'{3 + 2 * k}:c' for k in range(10))  # Timber Wolf -> Jenner IIC.
    events = f'2:m 181 441;{chassis};24:m 65 412;25:c;28:m 70 155;29:c;32:m 456 135;33:c'
    mek = port_edit(binary, game, 'jnr00std', events, save_frame=38)
    return struct.unpack_from('<I', mek, 8)[0], saved_critical_layout(mek, 7000)


def dos_equipment_toggle(emu, item, enabled):
    widget, state = emu.alloc(44), emu.alloc(4)
    emu.w32(widget + 36, state)
    emu.w32(widget + 40, item)
    emu.w32(state, enabled)
    emu.call(0x33c80, eax=widget)


def dos_executioner_masc(emu, meks):
    dos_masses(emu, meks, 'exe00std')
    dos_equipment_toggle(emu, 5000, 1)
    return dos_critical_layout(emu, 5000)


def port_executioner_masc(binary, game):
    chassis = ';'.join(f'{3 + 2 * k}:c' for k in range(6))  # Timber Wolf -> Executioner.
    events = f'2:m 297 441;{chassis};17:m 65 412;18:c;21:m 70 213;22:c;26:m 455 102;27:c'
    mek = port_edit(binary, game, 'exe00std', events, save_frame=34)
    return saved_critical_layout(mek, 5000)


def dos_horned_owl_actuator(emu, meks):
    dos_masses(emu, meks, 'prg00std')
    dos_equipment_toggle(emu, 5451, 0)  # Add a right hand actuator.
    dos_assign_critical(emu, 1)  # Move the displaced Ferro-Fibrous into Right Torso.
    return dos_critical_layout(emu, 9000)


def port_horned_owl_actuator(binary, game):
    chassis = ';'.join(f'{3 + 2 * k}:c' for k in range(11))  # Timber Wolf -> Horned Owl.
    events = (f'2:m 181 441;{chassis};26:m 65 412;27:c;30:m 70 213;31:c;34:m 455 123;35:c;'
              '38:m 70 266;39:c;42:m 269 283;43:c;46:m 455 90;47:c')
    mek = port_edit(binary, game, 'prg00std', events, save_frame=50)
    return saved_critical_layout(mek, 9000)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--game', required=True, help='the GBL install folder (MW2.PRJ)')
    ap.add_argument('--bin', default='./gbl')
    ap.add_argument('--elf', default=os.environ.get('GBL_SHELL_ELF', '/home/claude/gbl/re/shellgbl.elf'))
    ap.add_argument('--editor', action='store_true', help='also compare Mech Lab edits in saved MEKs')
    ap.add_argument('names', nargs='*')
    a = ap.parse_args()
    meks = prj_records(os.path.join(a.game, 'MW2.PRJ'), 'MEK')
    names = a.names or sorted(n for n in meks if n.endswith('std'))
    emu = ShellEmu(a.elf)
    try:
        port = port_masses(os.path.abspath(a.bin), a.game, names)
    except RuntimeError as ex:
        ap.error(str(ex))
    keys = ('ton', 'used', 'rating', 'engine', 'gyro', 'cockpit', 'sinks', 'count', 'dbl', 'jets', 'internal', 'armor',
            'weapons', 'ammo', 'equip')
    bad = 0
    for n in names:
        try:
            d = dos_masses(emu, meks, n)
        except RuntimeError as ex:
            print('%s: original did not run (%s)' % (n, ex)); bad += 1; continue
        p = port.get(n)
        if not p:
            print('%s: port has no result' % n); bad += 1; continue
        diff = ['%s %d/%d' % (k, d[k], p[k]) for k in keys if d[k] != p[k]]
        if diff:
            bad += 1
            print('%s DIFFERS (original/port): %s' % (n, ', '.join(diff)))
    print('%d designs, %d differ' % (len(names), bad))
    if a.editor:
        cases = [
            # Customize Summoner and delete its second LRM-15 ammo bin.
            ('Summoner ammo deletion', 'smn00std', 101, 0x33540,
             '2:m 181 440;3:c;6:m 65 412;7:c;10:m 70 190;11:c;'
             '14:m 230 101;15:c;18:m 331 267;19:c'),
            # Customize Timber Wolf and delete the first of two machine guns.
            ('Timber Wolf weapon deletion', 'tbr00std', 1001, 0x32f50,
             '6:m 65 412;7:c;10:m 70 190;11:c;14:m 230 155;15:c;18:m 233 267;19:c'),
            # The DOS fitted row's second click invokes the same deletion.
            ('Timber Wolf double-click deletion', 'tbr00std', 1001, 0x32f50,
             '6:m 65 412;7:c;10:m 70 190;11:c;14:m 230 155;15:c;17:c'),
        ]
        for label, name, weapon, action, events in cases:
            expected = dos_item_delete(emu, meks, name, weapon, action)
            try:
                actual = item_layout(port_edit(os.path.abspath(a.bin), a.game, name, events))
            except (OSError, subprocess.SubprocessError) as ex:
                ap.error(f'could not exercise the port Mech Lab: {ex}')
            if expected == actual:
                print(f'{label}: saved weapons, ammo links and critical slots match DOS')
            else:
                for part, dos_value, port_value in zip(('weapons', 'ammo links', 'critical slots'), expected, actual):
                    if dos_value != port_value:
                        print(f'{label} differs in {part} (DOS/port): {dos_value}/{port_value}')
                bad += 1
        for label, dos_edit, replay in (
            ('Raven slower engine', dos_raven_sinks, port_raven_sinks),
            ('Raven rear armor transfer', dos_raven_armor, port_raven_armor),
            ('Jenner IIC jump jet deletion', dos_jenner_jets, port_jenner_jets),
            ('Executioner MASC removal', dos_executioner_masc, port_executioner_masc),
            ('Horned Owl right hand actuator', dos_horned_owl_actuator, port_horned_owl_actuator),
            ('Naga Arrow IV reassignment', dos_naga_arrow, port_naga_arrow),
        ):
            expected = dos_edit(emu, meks)
            try:
                actual = replay(os.path.abspath(a.bin), a.game)
            except (OSError, subprocess.SubprocessError) as ex:
                ap.error(f'could not save {label}: {ex}')
            if expected == actual:
                print(f'{label}: saved values match DOS')
            else:
                print(f'{label} differs (DOS/port): {expected}/{actual}')
                bad += 1
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
