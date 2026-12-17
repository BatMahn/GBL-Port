#!/usr/bin/env python3
"""simdiff - differential tests: the original GBL MW2.EXE functions (run under unicorn by gblemu.py from the ELF image
of the LE executable, NOT in the repo: GBL_ELF=/path/mw2gbl.elf) against the port's C (tools/audit/build.sh builds the
shims into SIMDIFF_BUILD, default /tmp/simdiff_build).

  tools/audit/build.sh && python3 tools/audit/simdiff.py [-n cases] [-s seed] [test ...]

Each test drives both sides with the same random / edge inputs and prints PASS / FAIL with the first differences.
A test marked 'expect' documents a known, deliberate difference (and checks its size)."""
import ctypes, os, random, sys, struct, math
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gblemu

BUILD = os.environ.get('SIMDIFF_BUILD', '/tmp/simdiff_build')
TESTS = {}
def test(fn): TESTS[fn.__name__] = fn; return fn

_libs = {}
def lib(name):
    if name not in _libs: _libs[name] = ctypes.CDLL(os.path.join(BUILD, 'libshim_%s.so' % name))
    return _libs[name]

class Report:
    def __init__(self, name): self.name, self.n, self.bad, self.notes = name, 0, [], []
    def check(self, ok, what):
        self.n += 1
        if not ok and len(self.bad) < 12: self.bad.append(what)
        elif not ok: self.bad.append(None)
    def done(self):
        st = 'PASS' if not self.bad else 'FAIL'
        print('%-28s %s  %d checks, %d differ' % (self.name, st, self.n, len(self.bad)))
        for b in self.bad:
            if b: print('    ', b)
        for n in self.notes: print('     note:', n)
        return not self.bad

# ---------------------------------------------------------------------------------------------------------------------
# GBL globals (VA)
NOW, TICKS, PLAYER, DIFPTR = 0xa5c44, 0xa5c48, 0xa5c98, 0xa5c94

class ShimHeat(ctypes.Structure):
    _fields_ = [(n, ctypes.c_int) for n in ('heat16', 'sink16', 'ticks', 'add16', 'shutdown', 'pending', 'override',
                'latch', 'warn_latch', 'destroyed', 'msg_warn', 'msg_seq', 'msg_down', 'restarted')] + \
               [('seq_ticks', ctypes.c_float), ('heat', ctypes.c_float)]

@test
def masc_check(rep, rnd, n):
    """GBL rolls only after 182 elapsed ticks and adds a quarter of current heat on failure."""
    e = gblemu.Emu()
    unit, control, difficulty = e.alloc(0x100), e.alloc(0x140), e.alloc(8)
    frame = e.alloc(0x80) + 0x50
    e.w32(control, unit)
    e.w8(unit + 0x80, 2)
    e.w32(DIFPTR, difficulty)
    e.stub(0x5a8ce)
    e.stub(0x11020)
    e.stub(0x41740, pops=4)
    check = lib('msim').shim_masc_check
    I3 = ctypes.c_int32 * 3
    check.argtypes = (ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_uint32, I3)
    for elapsed in (0, 181, 182, 183, 184, 365):
        for offline, invulnerable in ((0, 0), (1, 0), (0, 1), (1, 1)):
            for roll in (11, 12, 59):
                checked = rnd.randint(0, 3000)
                tick = checked + elapsed
                heat = rnd.randint(0, 80 * 65536)
                draws = []
                e.stub(0x4af60, lambda em: draws.append(em.reg('eax')) or roll)
                e.w32(NOW, tick)
                e.w32(0xa66a8, checked)
                e.w32(0xa6688, 1)
                e.w32(control + 0xa4, 1 if offline else 2)
                e.w32(control + 0x9c, heat)
                e.w8(difficulty + 1, invulnerable)
                e.run(0x28298, 0x28389, esi=control, ebp=frame)
                want = (e.r32(0xa6688) == 0, e.r32(0xa66a8), len(draws), e.r32(control + 0x9c))
                seed = ((roll << 16) - 12345) * pow(1103515245, -1, 1 << 32) % (1 << 32)
                state = I3()
                malfunction = bool(check(tick, checked, offline, invulnerable, heat, seed, state))
                actual = (malfunction, *state)
                rep.check(actual == want and draws in ([], [60]),
                          f'elapsed {elapsed}, roll {roll}, offline {offline}, invulnerable {invulnerable}: DOS {want}, port {actual}')


@test
def heat_state(rep, rnd, n):
    """GBL 0x252b0 (the per-frame heat: sinking, warning, shutdown sequence, shutdown, restart) vs combat_tick, for the
    player, with the override path's roll kept out (heat_override_roll checks it): random frames of 1-20 whole ticks and
    random heat arriving, override pressed now and then while a sequence is pending. Every other case with the player
    invulnerable (MW2DIF +1): BlowAmmo (0x251e0) still runs from the shut-down branch."""
    e = gblemu.Emu(); L = lib('combat')
    L.shim_unit_new.restype = ctypes.c_void_p
    u = ctypes.c_void_p(L.shim_unit_new())
    for case in range(n):
        e.reset_data()
        calls = []
        e.stub(0x42e40, lambda em: calls.append(('msg', em.reg('eax'))) or 0)
        e.stub(0x41740, lambda em: calls.append(('snd', em.reg('eax'))) or 0, pops=4)
        e.stub(0x4af60, lambda em: calls.append(('rand', em.reg('eax'))) or 1)   # the override roll: stop the case
        e.stub(0x251e0, lambda em: calls.append(('blow', 0)) or 0)
        sink = rnd.choice([50, 70, 100, 45]) * rnd.randint(10, 30)
        inv = case & 1
        dif = e.alloc(8); e.write(dif, bytes([0, inv, 1, 0, 1, 1, 0, 0]))
        obj = e.alloc(0x80); e.w32(obj + 4, 0); e.w16(obj + 0x14, 0)
        c = e.alloc(0x200); e.w32(c, obj); e.w32(c + 0xa0, sink); e.w32(c + 0xa4, 2)
        e.w32(DIFPTR, dif); e.w32(PLAYER, 0); e.w32(0xa6670, 0); e.w32(0x10ce80, 0)
        now = 1000; e.w32(NOW, now)
        L.shim_heat_setup2(u, sink, 1, case + 1, inv)
        h = ShimHeat()
        for f in range(400):
            t = rnd.choice([1, 2, 3, 4, 5, 6, 8, 12, 20])
            add = rnd.choice([0, 0, 0, rnd.randint(0, 30) << 16, rnd.randint(0, 0x8000)])
            ovr = 0
            flags = e.r16(c + 0x110)
            if (flags & 4) and not (flags & 8) and e.rs32(c + 0xa4) != 3 and rnd.random() < 0.03: ovr = 1
            heat_before = e.rs32(c + 0x9c)
            if heat_before >> 16 > 100 and (flags & 8): ovr = 0   # keep out of the roll path
            now += t
            e.w32(NOW, now); e.w32(TICKS, t)
            e.w32(c + 0x94, 0); e.w32(c + 0x98, add)
            if ovr: e.w16(c + 0x110, flags | 8)
            calls.clear()
            e.call(0x252b0, eax=c)
            h.ticks, h.add16, h.override = t, add, 1 if (e.r16(c + 0x110) & 8 or ovr) else int(h.override)
            h.override = 1 if ovr else h.override
            L.shim_heat_frame(u, ctypes.byref(h))
            st = e.rs32(c + 0xa4); fl = e.r16(c + 0x110)
            dos = dict(heat=e.rs32(c + 0x9c) / 65536.0, shutdown=int(st == 3), pending=int(bool(fl & 4)),
                       override=int(bool(fl & 8)), latch=int(bool(fl & 0x1000)), warn_latch=e.r32(0xa6670),
                       msg_warn=int(('msg', 0) in calls), msg_seq=int(('msg', 3) in calls), msg_down=int(('msg', 0xd) in calls),
                       restarted=int(st == 0), blow=int(('blow', 0) in calls))
            prt = dict(heat=h.heat, shutdown=h.shutdown, pending=h.pending, override=h.override, latch=h.latch,
                       warn_latch=h.warn_latch, msg_warn=h.msg_warn, msg_seq=h.msg_seq, msg_down=h.msg_down,
                       restarted=h.restarted, blow=h.destroyed)
            if any(x[0] == 'rand' for x in calls): break   # the roll path (heat_override_roll)
            diff = [k for k in dos if (abs(dos[k] - prt[k]) > 0.01 if k == 'heat' else dos[k] != prt[k])]
            rep.check(not diff, 'case %d frame %d t=%d add=%.2f: %s' % (case, f, t, add / 65536.0,
                      ', '.join('%s dos %s port %s' % (k, dos[k], prt[k]) for k in diff)))
            if diff:  # resync the port to DOS and go on
                break
            if st == 0:   # the restart: DOS goes through the start-up (0x27b05 case 0); here up at once on both sides
                e.w32(c + 0xa4, 2); e.w32(c + 0x8c, now); L.shim_set_seq(u, ctypes.c_float(0))
            if dos['blow']: break
    L.shim_unit_free(u)

@test
def movement_heat(rep, rnd, n):
    """Walking adds heat per controller pass, while cooling uses whole ticks."""
    e = gblemu.Emu()
    control, obj, difficulty = (e.alloc(size) for size in (0x200, 0x80, 8))
    e.w32(control, obj)
    e.w32(DIFPTR, difficulty)
    e.w8(difficulty + 4, 1)
    I2 = ctypes.c_int * 2
    calc = lib('combat').shim_movement_heat
    calc.argtypes = (ctypes.c_int,) * 6 + (I2,)
    calc.restype = None
    throttle_values = [0, 1, 31, 32, 113, 565, 1024] + [rnd.randrange(1025) for _ in range(n)]
    for throttle in throttle_values:
        for ticks in (0, 1, 3, 6, 12, 38):
            sink = rnd.randrange(12000)
            heat = rnd.randrange(5, 55) * 65536
            input_heat = rnd.randrange(2 * 65536)
            for shutdown in (0, 1):
                e.w32(control + 0x4c, throttle + 1024)
                e.w32(control + 0x94, 0)
                e.w32(control + 0x98, input_heat)
                e.w32(control + 0x9c, heat)
                e.w32(control + 0xa0, sink)
                e.w32(control + 0xa4, 3 if shutdown else 2)
                e.w16(control + 0x110, 0)
                e.w32(TICKS, ticks)
                if not shutdown:
                    e.run(0x283f0, 0x2840d, esi=control)
                e.call(0x252b0, eax=control)
                expected = e.rs32(control + 0x9c), e.rs32(control + 0x94) - sink * ticks
                result = I2()
                calc(throttle, sink, heat, input_heat, ticks, shutdown, result)
                rep.check(expected == tuple(result), f'throttle {throttle}, ticks {ticks}, shutdown {shutdown}: DOS {expected}, port {tuple(result)}')


@test
def heat_blow_shutdown(rep, rnd, n):
    """GBL 0x25470..0x25496: shut down (state 3) above 100 heat for more than 0x71c ticks since the shutdown, BlowAmmo
    (0x251e0) runs every frame - for an invulnerable player too (no MW2DIF +1 test on this path, unlike the override's
    roll); vs combat_tick's shut-down branch. Heat, time since the shutdown, frame length, invulnerability, player / AI."""
    e = gblemu.Emu(); L = lib('combat'); L.shim_shutdown_blow.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_float, ctypes.c_float, ctypes.c_int]
    cases = [(inv, pl, h, since, t) for inv in (0, 1) for pl in (0, 1) for h in (100, 101, 150) for since in (0x71c - 6, 0x71c, 0x71d, 3000)
             for t in (1, 4)] + [(rnd.randint(0, 1), rnd.randint(0, 1), rnd.randint(90, 300), rnd.randint(0, 4000), rnd.randint(1, 12)) for _ in range(n)]
    for inv, pl, h, since, t in cases:
        e.reset_data()
        called = []
        e.stub(0x251e0, lambda em: called.append(1) or 0); e.stub(0x42e40, lambda em: 0); e.stub(0x41740, lambda em: 0, pops=4)
        e.stub(0x4af60, lambda em: 1)
        d = e.alloc(8); e.write(d, bytes([0, inv, 1, 1, 1, 1, 0, 0]))
        obj = e.alloc(0x40); e.w32(obj + 4, 0 if pl else 7); c = e.alloc(0x200); e.w32(c, obj)
        e.w32(c + 0xa4, 3); e.w16(c + 0x110, 4); e.w32(c + 0x9c, h << 16); e.w32(c + 0xa0, 0)
        now = 10000; e.w32(c + 0x8c, now - since - t)
        e.w32(DIFPTR, d); e.w32(PLAYER, 0); e.w32(NOW, now); e.w32(TICKS, t)
        e.call(0x252b0, eax=c)
        dos = bool(called)
        prt = bool(L.shim_shutdown_blow(inv, pl, ctypes.c_float(h), ctypes.c_float(since + t - t), t))
        rep.check(dos == prt, 'inv %d player %d heat %d since %d ticks %d: dos %s port %s' % (inv, pl, h, since, t, dos, prt))

@test
def heat_sink_tiers(rep, rnd, n):
    """GBL 0x4dc8d..0x4dd75 (the loader's dissipation per heat sinking point by player / difficulty / temperature) vs
    combat_sink_rate and the unit's rate as combat_init + combat_set_player_difficulty set it"""
    e = gblemu.Emu(); L = lib('combat'); L.shim_unit_sink.restype = ctypes.c_float
    temps = [-200, -101, -100, -99, -31, -30, -29, 0, 49, 50, 51, 120] + [rnd.randint(-150, 150) for _ in range(n)]
    for player in (0, 1):
        for dif in (0, 1, 2, 3):
            for t in temps:
                e.reset_data()
                d = e.alloc(8); e.write(d, bytes([0, 0, 1, 1, 1, dif, 0, 0]))
                obj = e.alloc(0x40); e.w32(obj + 4, 0 if player else 5)
                c = e.alloc(0x100); e.w32(c, obj)
                e.w32(DIFPTR, d); e.w32(PLAYER, 0); e.w32(0xa5bf8, t)
                e.run(0x4dc8d, 0x4dd75, edx=c)
                dos = gblemu.s32(e.reg('ebx'))
                prt = L.shim_sink_rate(player, dif, t)
                rep.check(dos == prt, 'player %d difficulty %d temp %d: dos %d port %d' % (player, dif, t, dos, prt))
                hs = rnd.randint(10, 40)
                u = L.shim_unit_sink(hs, player, dif, t)
                rep.check(abs(u * 65536 - dos * hs) < 0.02 * hs, 'unit rate player %d dif %d temp %d x%d: dos %d port %.2f'
                          % (player, dif, t, hs, dos * hs, u * 65536))

@test
def heat_override_roll(rep, rnd, n):
    """GBL 0x25430: compare the frame's modulus and cook-off on the same random draw."""
    e = gblemu.Emu(); L = lib('combat')
    L.shim_override_frame.argtypes = [ctypes.c_int, ctypes.c_uint, ctypes.c_int]
    for t in (0, 1, 3, 6, 12, 20, 66):
        for invulnerable in (0, 1):
            for draw in (0, 1, 500 * t - 1, 500 * t, 2 * 500 * t, 32767):
                if not 0 <= draw <= 32767:
                    continue
                e.reset_data()
                args, blows = [], []
                e.stub(0x4af60, lambda em: args.append(em.reg('eax')) or draw % em.reg('eax'))
                e.stub(0x251e0, lambda em: blows.append(1) or 0)
                e.stub(0x42e40, lambda em: 0); e.stub(0x41740, lambda em: 0, pops=4)
                d = e.alloc(8); e.write(d, bytes([0, invulnerable, 1, 1, 1, 1, 0, 0]))
                obj = e.alloc(0x40); c = e.alloc(0x200); e.w32(c, obj); e.w32(c + 0xa4, 2)
                e.w32(c + 0x9c, 105 << 16); e.w16(c + 0x110, 4 | 8); e.w32(c + 0x8c, 0)
                e.w32(DIFPTR, d); e.w32(PLAYER, 0); e.w32(NOW, 100); e.w32(TICKS, t)
                e.call(0x252b0, eax=c)
                # Choose the port RNG state that produces this first 15-bit sample.
                seed = ((draw << 16) - 12345) * pow(1103515245, -1, 1 << 32) % (1 << 32)
                port = bool(L.shim_override_frame(t, seed, invulnerable))
                want_args = [500 * t] if t and not invulnerable else []
                rep.check(args == want_args and bool(blows) == port,
                          f'ticks {t}, invulnerable {invulnerable}, draw {draw}: args {args}, DOS {bool(blows)}, port {port}')

@test
def ai_nav_turn(rep, rnd, n):
    """GBL 0x22ce0 (the nav steering: the leg-turn demand from the 16.16 heading error) vs ai_nav_turn"""
    e = gblemu.Emu(); L = lib('ai'); L.shim_nav_turn.restype = ctypes.c_int32; L.shim_nav_turn.argtypes = [ctypes.c_int32]
    errs = [0, 1, -1, 0xffff, -0xffff, 0x10000, -0x10000, 0x2d0000, 0x2e0000, -0x2d0000, -0x2e0000, 0xb40000, -0xb40000,
            0xb40001, -0xb40001] + [rnd.randint(-0xb40000, 0xb40000) for _ in range(n * 20)]
    c = e.alloc(0x100); inp = e.alloc(0x20); e.w32(c + 0x4c, inp)
    for err in errs:
        e.w32(c + 0xd4, err); e.w32(c + 0x60, 0)
        e.call(0x22ce0, eax=c)
        dos = gblemu.s32(e.r32(inp + 0xc))
        w = err - 0x1680000 if err > 0xb40000 else err + 0x1680000 if err < -0xb40000 else err   # the callers' wrap180
        prt = L.shim_nav_turn(w)
        rep.check(dos == prt, f'error {err}, DOS {dos}, port {prt}')

@test
def patrol_sweep(rep, rnd, n):
    """GBL 0x24a30 (the patrol torso sweep of states 5-8: 5 degrees every 0x40 / 0x20 ticks, turning at 45, the due time
    pulled in when the interval shortens) over runs of frames vs ai.c patrol_sweep"""
    e = gblemu.Emu(); L = lib('ai')
    F = ctypes.c_float
    for run in range(n):
        frames = 300
        ticks = [rnd.choice([1, 3, 6, 6, 6, 9, 12, 30]) for _ in range(frames)]
        thr = [rnd.choice([0, 0, 0x333, 0x400]) if rnd.random() < 0.1 or k == 0 else None for k in range(frames)]
        for k in range(1, frames):
            if thr[k] is None: thr[k] = thr[k - 1]
        torso0 = rnd.choice([0, 5, -45, 45, 40]) * 0x10000
        dir0 = rnd.randint(0, 1)
        now = 1000; due = now + rnd.randint(-20, 64)
        u = e.alloc(0x200); inp = e.alloc(0x40)
        e.w32(u, 1); e.w32(u + 0x4c, inp); e.w32(inp + 4, torso0); e.w32(u + 0x176, due); e.w32(u + 0x17e, dir0)
        dos = []
        for k in range(frames):
            now += ticks[k]
            e.w32(0xa5c44, now); e.w32(inp + 8, thr[k])
            e.call(0x24a30, eax=u)
            dos.append(gblemu.s32(e.r32(inp + 4)) / 65536.0)
        out = (F * frames)()
        L.shim_patrol_seq(frames, (F * frames)(*ticks), (F * frames)(*[t / 1024.0 for t in thr]), out,
                          1 if dir0 else -1, F(torso0 / 65536.0), F(float(due - 1000)))
        bad = [k for k in range(frames) if abs(out[k] - dos[k]) > 1e-3]
        rep.check(not bad, 'run %d: first differing frame %s dos %s port %s' %
                  (run, bad[0] if bad else '-', dos[bad[0]] if bad else '-', out[bad[0]] if bad else '-'))

@test
def leg_turn_demand(rep, rnd, n):
    """GBL 0x28054..0x280f0 (the leg turn demand c[0xe] walking: speed / 10000, the spot-turn rule for computer-run units
    and the immobile player, cos(min(80, kv)), airborne) vs msim_leg_demand"""
    e = gblemu.Emu(); L = lib('msim')
    L.shim_leg_demand.restype = ctypes.c_float
    L.shim_leg_demand.argtypes = [ctypes.c_float, ctypes.c_float, ctypes.c_int, ctypes.c_float, ctypes.c_int, ctypes.c_int, ctypes.c_float]
    spds = [0, 1, 9999, 10000, 10001, -9999, -10000, -10001, 19999, 80 * 10000, 81 * 10000, 200 * 10000, -300000]
    for k in range(n * 40):
        spd = rnd.choice(spds) if k < len(spds) * 6 else rnd.randint(-400000, 900000)
        inp = rnd.choice([0, 0x3333333, -0x3333333, 0x4000000, -0x4000000, 1023, -1023, 1024, -1025, rnd.randint(-0x4000000, 0x4000000)])
        player = rnd.randint(0, 1); gain = rnd.choice([0, 1, 0x6666, 0x10000]); air = int(rnd.random() < 0.15)
        ap = rnd.randint(0, 1); prev = rnd.randint(-0x500000, 0x500000)
        obj = e.alloc(0x100); ib = e.alloc(0x50); c = e.alloc(0x200)
        e.w32(c, obj); e.w32(obj + 0x4c, ib); e.w32(ib + 0xc, inp); e.w8(obj + 0x80, 4 if air else 0)
        e.w32(c + 0x2c, spd); e.w32(c + 0xb4, gain); e.w32(c + 0xc0, ap); e.w32(c + 0x38, prev)
        ebp = gblemu.STACK_TOP - 0x800
        e.w32(ebp - 4, player)
        e.run(0x28054, 0x280f0, esi=c, ebp=ebp)
        dos = gblemu.s32(e.r32(c + 0x38)) / 65536.0
        prt = L.shim_leg_demand(inp / 65536.0, spd / 65536.0 * 182.0, player, gain / 65536.0, air, ap, prev / 65536.0)
        rep.check(abs(dos - prt) < 0.01, 'spd %d input %.2f player %d gain %#x air %d ap %d: dos %.4f port %.4f'
                  % (spd, inp / 65536.0, player, gain, air, ap, dos, prt))
        if k % 50 == 49: e.reset_data()

@test
def servo_step(rep, rnd, n):
    """GBL 0x4a9d0 (the integer servo every controller servo uses: value += (target - value) x elapsed / T, idiv, the
    target once reached or passed) vs the port's float drive_servo (msim_servo) over random frame sequences; T 36 / 54 /
    91 / 109 ticks (0x4a990 for 0.2 / 0.3 s, the speed servo's 0x5b, 0.6 s). Tolerance: the integer step's truncation
    (T / ticks units of 1/65536 a frame)"""
    e = gblemu.Emu(); L = lib('msim')
    L.shim_servo.restype = ctypes.c_float; L.shim_servo.argtypes = [ctypes.c_float] * 4
    L.shim_angle_servo.restype = ctypes.c_float
    L.shim_angle_servo.argtypes = (ctypes.c_float, ctypes.c_float, ctypes.c_int32, ctypes.c_int32)
    for case in range(n * 4):
        T = rnd.choice([36, 54, 91, 109])
        sv = e.alloc(16); now = 1000
        v0 = rnd.randint(-0x5a0000, 0x5a0000)
        e.w32(sv, now); e.w32(sv + 8, v0); e.w32(sv + 12, T)
        pv = exact = v0 / 65536.0
        worst = worst_exact = 0
        for f in range(60):
            if f % 15 == 0: tgt = rnd.randint(-0x5a0000, 0x5a0000); e.w32(sv + 4, tgt)
            t = rnd.choice([1, 3, 4, 6, 9, 14, 20])
            now += t; e.w32(NOW, now)
            e.call(0x4a9d0, eax=sv)
            dv = e.rs32(sv + 8) / 65536.0
            pv = L.shim_servo(pv, tgt / 65536.0, float(T), float(t))
            exact = L.shim_angle_servo(exact, tgt / 65536.0, T, t)
            worst = max(worst, abs(dv - pv))
            worst_exact = max(worst_exact, abs(dv - exact))
        rep.check(worst < 0.01, 'T %d: worst |dos - port| %.5f (16.16 units %.0f)' % (T, worst, worst * 65536))
        rep.check(worst_exact == 0, f'T {T}: 16.16 angle servo differed by {worst_exact:.7f} degrees')
        e.reset_data()

@test
def turret_twist(rep, rnd, n):
    """GBL 0x2f193..0x2f1fa (a turret's twist demand, limit >= 360: the servo's value taken round to within 180 degrees of
    the demand) + the servo step 0x4a9d0 (T 145, 0x2eed0's 0.8 s) vs msim_twist_round, demands crossing behind (+-180)"""
    e = gblemu.Emu(); L = lib('msim')
    L.shim_twist_round.restype = ctypes.c_float; L.shim_twist_round.argtypes = [ctypes.c_float] * 4
    for case in range(n * 10):
        obj = e.alloc(0x100); ib = e.alloc(0x50); c = e.alloc(0x200)
        e.w32(c, obj); e.w32(obj + 0x4c, ib); e.w32(c + 0xe4, 0x1680000); e.w32(c + 0x10, 145)
        cur = rnd.randint(-0xb40000, 0xb40000); now = 5000
        e.w32(c + 0xc, cur); e.w32(c + 4, now)
        pc = cur / 65536.0
        for f in range(20):
            dem = rnd.choice([0xb30000, -0xb30000, 0xb40000, -0xb40000, rnd.randint(-0xb40000, 0xb40000)])
            e.w32(ib + 4, dem); e.w32(ib, 0)
            e.run(0x2f193, 0x2f1fa, edx=c)
            t = rnd.choice([3, 4, 6, 12]); now += t; e.w32(NOW, now)
            e.call(0x4a9d0, eax=c + 4)
            dv = gblemu.s32(e.r32(c + 0xc)) / 65536.0
            pc = L.shim_twist_round(pc, dem / 65536.0, 145.0, float(t))
            d = (dv - pc + 180.0) % 360.0 - 180.0
            rep.check(abs(d) < 0.02, 'case %d frame %d demand %.2f: dos %.3f port %.3f' % (case, f, dem / 65536.0, dv, pc))
        if case % 20 == 19: e.reset_data()

@test
def collision_damage(rep, rnd, n):
    """GBL 0x20ca0 (a wall: the unit's own velocity) and 0x20ae0 (a unit: the difference of the two velocities) -> 0x20b80
    (the location by the contact normal and bearing, the head x 4 x tonnage ratio) vs combat.c collide() fed the DOS length
    of the same velocity (the callers' msim_dos_len); damage per location (0x265e0 stubbed)"""
    e = gblemu.Emu(); L = lib('combat')
    L.shim_collide.argtypes = [ctypes.c_float, ctypes.POINTER(ctypes.c_float), ctypes.c_double,
                             ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_float)]
    out = (ctypes.c_float * 8)()
    def dlen(x, y, z):
        a = sorted([abs(x), abs(y), abs(z)], reverse=True)
        return (a[0] * 4 + a[1] + a[2]) >> 2
    for k in range(n * 30):
        hits = []
        e.stub(0x265e0, lambda em: hits.append((gblemu.s32(em.reg('ebx')), gblemu.s32(em.reg('edx')))) or 0)
        e.stub(0x52cd0, lambda em: 0, pops=12)
        d = e.alloc(8); e.write(d, bytes([0, 0, 1, 1, 1, 1, 0, 0])); e.w32(DIFPTR, d)
        obj = e.alloc(0x100); c = e.alloc(0x200); e.w32(c, obj)
        other = e.alloc(0x200)
        own_t, oth_t = rnd.choice([20, 35, 50, 75, 100]), rnd.choice([20, 35, 50, 75, 100])
        e.w32(c + 0xe8, own_t); e.w32(other + 0xe8, oth_t)
        v = [rnd.randint(-0x1800000 // 16, 0x1800000 // 16) for _ in range(3)]
        ov = [rnd.randint(-0x100000, 0x100000) for _ in range(3)] if rnd.random() < 0.5 else [0, 0, 0]
        for j in range(3): e.w32(c + 0x104 + 4 * j, v[j]); e.w32(other + 0x104 + 4 * j, ov[j])
        heading = rnd.randint(-0xb40000, 0xb40000); twist = rnd.randint(-0x3c0000, 0x3c0000)
        ang = rnd.uniform(-math.pi, math.pi); ny = rnd.choice([-0.95, -0.87, -0.8, 0.0, 0.3, 0.7, 0.72, 0.95, rnd.uniform(-1, 1)])
        boundaries = (-0xddb5, -0xddb4, -0xddb3, 0xb504, 0xb505, 0xb506)
        if k < len(boundaries):
            ny = boundaries[k] / 65536.0
            e.w32(c + 0x104, 1000000)
            v[0] = 1000000
        hl = math.sqrt(max(0.0, 1 - ny * ny))
        nx, nz = hl * math.sin(ang), hl * math.cos(ang)
        normal = tuple(int(x * 65536) for x in (nx, ny, nz))
        if 6 <= k < 12:
            yaw = gblemu.s32(e.call(0x3b475, eax=-normal[0], edx=-normal[2]))
            offset = (-135 * 65536 - 1, -135 * 65536, -135 * 65536 + 1,
                      45 * 65536 - 1, 45 * 65536, 45 * 65536 + 1)[k - 6]
            heading = ((yaw - offset + 180 * 65536) % (360 * 65536)) - 180 * 65536
            twist = 0
        e.w32(obj + 0x60, heading); e.w32(obj + 0x6c, twist)
        for j, value in enumerate(normal): e.w32(0xa5efc + 4 * j, value)
        unit = rnd.random() < 0.5
        if unit: e.call(0x20ae0, eax=c, edx=other)
        else:
            wall = e.alloc(0x40); e.call(0x20ca0, eax=c, edx=wall)
        dos = [0.0] * 8
        for loc, dmg in hits: dos[loc - 1] += dmg / 65536.0
        S = dlen(v[0] - ov[0], v[1] - ov[1], v[2] - ov[2]) if unit else dlen(*v)
        facing = (heading + twist) / 65536.0
        rel = math.degrees(math.atan2(-normal[0], -normal[2])) - facing
        while rel > 180: rel -= 360
        while rel < -180: rel += 360
        L.shim_collide(S / 65536.0, (ctypes.c_float * 3)(*(x / 65536.0 for x in normal)),
                       facing, oth_t if unit else 0, own_t, out)
        prt = list(out)
        ok = all(abs(a - b) < 0.02 + 0.002 * abs(a) for a, b in zip(dos, prt))
        rep.check(ok, '%s S %.3f ny %.3f rel %.1f tons %d/%d: dos %s port %s' % ('unit' if unit else 'wall', S / 65536.0, ny, rel,
                  oth_t, own_t, [round(x, 3) for x in dos], [round(x, 3) for x in prt]))
        if k % 50 == 49: e.reset_data()

@test
def manoeuvre_records(rep, rnd, n):
    """GBL 0x2c970 (a unit's manoeuvre record: a profile's, else &0xa6e38[class - 1], the jumper table for a 1-ton mech;
    {u16 rows, u16 first-pick range, rows of 9 shorts}) run on units of every class / tonnage / GPS skill, the record's
    rows read from the image, vs the record ai_gbl_profile + ai_set_class give"""
    e = gblemu.Emu(); L = lib('ai')
    buf = (ctypes.c_short * (13 * 9))(); first = ctypes.c_int()
    profiles = {100: 0xa6e80, 101: 0xa6e88, 102: 0xa6e90, 103: 0xa6e98}
    for cls in range(1, 9):
        for tons in (1, 20, 100):
            for skill in (0, 3, 100, 101, 102, 103):
                e.reset_data()
                u = e.alloc(0x200); c = e.alloc(0x200)
                e.w32(u, cls); e.w32(u + 0x20, c); e.w32(c + 0xe8, tons); e.w8(u + 0x155, 2)
                if skill in profiles: e.w32(u + 0x1ac, profiles[skill])   # 0x217b0 stores the profile's record first
                e.call(0x2c970, eax=u)
                rec = e.r32(u + 0x1ac)
                rows, fp, ptr = e.rs16(rec), e.rs16(rec + 2), e.r32(rec + 4)
                dos = [[e.rs16(ptr + r * 0x12 + 2 * k) for k in range(9)] for r in range(rows)]
                nr = L.shim_man_record(cls, tons, skill, buf, ctypes.byref(first))
                prt = [[buf[r * 9 + k] for k in range(9)] for r in range(nr)]
                rep.check(rows == nr and fp == first.value and dos == prt,
                          'class %d tons %d skill %d: dos %d rows / %d %s, port %d rows / %d %s' % (cls, tons, skill, rows, fp,
                          dos[:2], nr, first.value, prt[:2]))

@test
def seg_poly(rep, rnd, n):
    """GBL 0x1c9f0: compare hit decisions and integer contact points on generated faces."""
    e = gblemu.Emu(); L = lib('msim')
    F3 = ctypes.c_float * 3
    I3 = ctypes.c_int32 * 3
    for case in range(n * 40):
        e.reset_data()
        nv = rnd.randint(3, 6)
        # the face's plane: a random unit normal, a centre, two axes in the plane
        while True:
            nx, ny, nz = rnd.gauss(0, 1), rnd.gauss(0, 1), rnd.gauss(0, 1)
            if rnd.random() < 0.3: (nx, ny, nz) = rnd.choice([(0, 1, 0), (1, 0, 0), (0, 0, 1), (0, -1, 0), (1, 1, 0), (0, 1, 1)])
            l = math.sqrt(nx * nx + ny * ny + nz * nz)
            if l > 1e-3: break
        nrm = (nx / l, ny / l, nz / l)
        ax = (1, 0, 0) if abs(nrm[0]) < 0.9 else (0, 1, 0)
        u = (nrm[1] * ax[2] - nrm[2] * ax[1], nrm[2] * ax[0] - nrm[0] * ax[2], nrm[0] * ax[1] - nrm[1] * ax[0])
        lu = math.sqrt(sum(c * c for c in u)); u = tuple(c / lu for c in u)
        w = (nrm[1] * u[2] - nrm[2] * u[1], nrm[2] * u[0] - nrm[0] * u[2], nrm[0] * u[1] - nrm[1] * u[0])
        cen = [rnd.randint(-30000, 30000) for _ in range(3)]
        R = rnd.choice([200, 1000, 5000, 20000])
        angs = sorted(rnd.uniform(0, 2 * math.pi) for _ in range(nv))
        if rnd.random() < 0.5: angs.reverse()
        verts = [[int(round(cen[k] + R * (math.cos(a) * u[k] + math.sin(a) * w[k]))) for k in range(3)] for a in angs]
        # DOS records: the face (+2 count, +4 offset of the index bytes, +0x14 normal 2.29), the vertices (0x2c each,
        # world x / y / z at +0xc), the segment (0x38: start, end, delta, direction 16.16, length, +0x34 state)
        N = [int(round(c * (1 << 29))) for c in nrm]
        poly = e.alloc(0x60); vb = e.alloc(0x2c * nv); seg = e.alloc(0x40)
        e.w16(poly + 2, nv); e.w32(poly + 4, 0x40)
        for k in range(3): e.w32(poly + 0x14 + 4 * k, N[k])
        for j in range(nv):
            e.w8(poly + 0x40 + j, j)
            for k in range(3): e.w32(vb + 0x2c * j + 0xc + 4 * k, verts[j][k])
        # a segment from in front of the plane to behind it (now and then parallel, from behind, or short of it)
        a, b = rnd.uniform(0, 1.3), rnd.uniform(0, 1.3)
        q = [cen[k] + R * (a * math.cos(b * 6.28) * u[k] + a * math.sin(b * 6.28) * w[k]) for k in range(3)]
        d0 = rnd.choice([rnd.uniform(1, 3000), rnd.uniform(1, 50), rnd.uniform(-500, -1)])
        d1 = rnd.choice([rnd.uniform(-3000, -1), rnd.uniform(1, 400), -rnd.uniform(0, 30)])
        tilt = [rnd.uniform(-1500, 1500) for _ in range(3)]
        p0 = [int(round(q[k] + nrm[k] * d0 + tilt[k])) for k in range(3)]
        p1 = [int(round(q[k] + nrm[k] * d1 - tilt[k] * rnd.uniform(0, 1))) for k in range(3)]
        if p0 == p1: continue
        for k in range(3):
            e.w32(seg + 4 * k, p0[k]); e.w32(seg + 12 + 4 * k, p1[k]); e.w32(seg + 24 + 4 * k, p1[k] - p0[k])
        e.w32(seg + 0x34, 0)
        delta = sorted(abs(b - a) for a, b in zip(p0, p1))
        projectile_step = case % 2
        long_step = projectile_step and (4 * delta[2] + delta[1] + delta[0]) // 4 > 3000
        e.call(0x1dc40 if long_step else 0x1dbb0, eax=seg)
        if e.rs32(seg + 0x30) <= 0: continue
        dh = e.call(0x1c9f0, eax=poly, edx=vb, ebx=seg) != 0
        dpt = [e.rs32(seg + 12 + 4 * k) for k in range(3)]
        out = F3()
        vv = (ctypes.c_float * (3 * nv))(*[float(c) for vtx in verts for c in vtx])
        ph = L.shim_seg_poly(vv, nv, I3(*N), F3(*map(float, p0)), F3(*map(float, p1)), out, projectile_step) != 0
        ok = dh == ph and (not dh or list(out) == dpt)
        rep.check(ok, 'case %d nv %d R %d: dos %s %s, port %s %s (p0 %s p1 %s)' % (case, nv, R, dh, dpt if dh else '',
                  ph, [round(c, 1) for c in out] if ph else '', p0, p1))
    # edge inputs: axis-aligned faces (a wall, a floor) with integer corners, hit straight on at a corner, on an edge, just
    # inside / outside them (the DOS crossing rules count a point on an edge or a corner as inside)
    for case in range(n * 20 + 6):
        e.reset_data()
        axis = rnd.randint(0, 2); sgn = rnd.choice([1, -1])
        a1, a2 = [k for k in range(3) if k != axis]
        x0, z0 = rnd.randint(-5000, 5000), rnd.randint(-5000, 5000)
        wdt, hgt = rnd.randint(1, 3000), rnd.randint(1, 3000)
        lvl = rnd.randint(-3000, 3000)
        corners = [(x0, z0), (x0 + wdt, z0), (x0 + wdt, z0 + hgt), (x0, z0 + hgt)]
        if rnd.random() < 0.5: corners = [(x0, z0), (x0 + wdt, z0 + hgt // 2), (x0, z0 + hgt)]
        verts = []
        for (c1, c2) in corners:
            v = [0, 0, 0]; v[axis] = lvl; v[a1] = c1; v[a2] = c2; verts.append(v)
        nv = len(verts)
        nrm = [0.0, 0.0, 0.0]; nrm[axis] = float(sgn)
        pick = rnd.choice(['corner', 'edge', 'in1', 'out1', 'mid'])
        j = rnd.randrange(nv); A, B = verts[j], verts[(j + 1) % nv]
        if pick == 'corner': h = list(A)
        elif pick == 'mid': h = [sum(v[k] for v in verts) // nv for k in range(3)]
        else:
            f = rnd.uniform(0, 1); h = [int(round(A[k] + (B[k] - A[k]) * f)) for k in range(3)]
            if pick != 'edge':
                c = [sum(v[k] for v in verts) / nv for k in range(3)]
                for k in (a1, a2):
                    dd = 1 if c[k] > h[k] else -1 if c[k] < h[k] else 0
                    h[k] += dd if pick == 'in1' else -dd
        if case >= n * 20:
            # At z=8191 the right edge intersects at 8192 - 1/8192,
            # which rounds to 8192 in single precision before truncation.
            sign = 1 if case < n * 20 + 3 else -1
            x = sign * (8191 + (case - n * 20) % 3)
            axis, sgn, lvl = 1, 1, 0
            verts = [(sign * px, 0, z) for px, z in [(-100, 0), (0, 0), (8193, 8192), (-100, 8192)]]
            nv = len(verts)
            nrm, h, pick = (0, 1, 0), (x, 0, 8191), 'shallow slanted edge'
        d0, d1 = rnd.randint(1, 2000), rnd.randint(1, 2000)
        p0 = list(h); p0[axis] = lvl + sgn * d0
        p1 = list(h); p1[axis] = lvl - sgn * d1
        N = [int(round(c * (1 << 29))) for c in nrm]
        poly = e.alloc(0x60); vb = e.alloc(0x2c * nv); seg = e.alloc(0x40)
        e.w16(poly + 2, nv); e.w32(poly + 4, 0x40)
        for k in range(3): e.w32(poly + 0x14 + 4 * k, N[k])
        for jj in range(nv):
            e.w8(poly + 0x40 + jj, jj)
            for k in range(3): e.w32(vb + 0x2c * jj + 0xc + 4 * k, verts[jj][k])
        for k in range(3):
            e.w32(seg + 4 * k, p0[k]); e.w32(seg + 12 + 4 * k, p1[k]); e.w32(seg + 24 + 4 * k, p1[k] - p0[k])
        e.w32(seg + 0x34, 0)
        e.call(0x1dbb0, eax=seg)
        dh = e.call(0x1c9f0, eax=poly, edx=vb, ebx=seg) != 0
        out = F3()
        vv = (ctypes.c_float * (3 * nv))(*[float(c) for vtx in verts for c in vtx])
        ph = L.shim_seg_poly(vv, nv, I3(*N), F3(*map(float, p0)), F3(*map(float, p1)), out, 0) != 0
        rep.check(dh == ph, 'edge case %d (%s, axis %d): dos %s port %s, face %s, hit at %s' % (case, pick, axis, dh, ph, verts, h))

@test
def shot_terrain(rep, rnd, n):
    """GBL 0x1d720 tests fixed type-5 node bounds and current world vertices."""
    e = gblemu.Emu()
    L = lib('msim')
    L.shim_shot_terrain.restype = ctypes.c_float
    node = e.alloc(0x30)
    geo = e.alloc(0x18 + 4 * 0x2c)
    poly = e.alloc(0x44)
    seg = e.alloc(0x38)
    e.w32(node + 0x18, 1)
    e.w32(node + 0x2c, poly)
    e.w16(poly + 2, 4)
    e.w32(poly + 4, 0x40)
    e.w32(poly + 0x18, 1 << 29)
    for moving, kind in ((0, 2), (0, 5), (0, 7), (1, 5), (2, 5), (3, 5)):
        height = 1750 if moving else 1250
        span = 750 if moving == 3 else 250
        for i, bound in enumerate((-100, 100, 1250, 1750 if moving == 1 else 1250, -100, 100)):
            e.w32(node + 4 * i, bound)
        for i, (x, z) in enumerate(((-100, -100), (100, -100), (100, 100), (-100, 100))):
            e.w8(poly + 0x40 + i, i)
            for j, coordinate in enumerate((x, height, z)):
                e.w32(geo + 0x18 + i * 0x2c + 0xc + j * 4, coordinate)
        for back in (0, 1):
            start, end = (height - span, height + span) if back else (height + span, height - span)
            e.w32(seg + 4, start)
            e.w32(seg + 16, end)
            e.w32(seg + 28, end - start)
            e.w32(seg + 0x34, 0)
            e.call(0x1dbb0, eax=seg)
            if kind == 5:
                hit = e.call(0x1d720, eax=node, edx=geo, ebx=seg)
            else:
                hit = e.call(0x1c9f0, eax=poly, edx=geo + 0x18, ebx=seg)
            expected = (e.rs32(seg + 16) - start) / (end - start) if hit else -1
            for projectile in (0, 1):
                t = L.shim_shot_terrain(moving, kind, back, projectile)
                rep.check(t == expected, f'moving={moving}, type={kind}, back={back}, shot={projectile}: DOS {expected}, port {t}')

@test
def ground_polygon(rep, rnd, n):
    """GBL 0x1d900 probes terrain using the integer projected face boundary."""
    e = gblemu.Emu()
    check = lib('msim').shim_ground_polygon
    node, geo, face, height = (e.alloc(size) for size in (0x30, 0x18 + 4 * 0x2c, 0x44, 4))
    e.w32(node + 0x18, 1)
    e.w32(node + 0x2c, face)
    for i, bound in enumerate((-200000, 200000) * 3):
        e.w32(node + 4 * i, bound)
    e.w16(face + 2, 4)
    e.w32(face + 4, 0x40)
    for i in range(4):
        e.w8(face + 0x40 + i, i)
    for length in (8192, 16384, 32768):
        for sign in (1, -1):
            normal = (sign * -(1 << 22), 1 << 29, 1 << 23)
            for i, value in enumerate(normal):
                e.w32(face + 0x14 + 4 * i, value)
            for dx, dz in ((0, 0), (23419, -9875), (-8193, 15553)):
                vertices = [(dx + sign * x, 1200, dz + z) for x, z in
                            [(-100, 0), (0, 0), (length + 1, length), (-100, length)]]
                for i, vertex in enumerate(vertices):
                    for axis, value in enumerate(vertex):
                        e.w32(geo + 0x24 + i * 0x2c + axis * 4, value)
                v = (ctypes.c_int32 * 12)(*(value for vertex in vertices for value in vertex))
                nn = (ctypes.c_int32 * 3)(*normal)
                for edge in (length - 1, length, length + 1):
                    x, z = dx + sign * edge, dz + length - 1
                    e.call(0x1d900, eax=node, edx=geo, ebx=x, ecx=1500, stack=(z, height))
                    expected = e.rs32(height)
                    actual = check(v, nn, x, z)
                    rep.check(actual == expected, (length, sign, dx, dz, (x, z), expected, actual))

@test
def scenery_lod_contact(rep, rnd, n):
    """GBL 0x3d830 installs the authored mesh that the type 7 handler 0x1f310 uses."""
    e = gblemu.Emu()
    camera, obj, seg = e.alloc(0xbc), e.alloc(0x78), e.alloc(0x38)
    first, last = (e.alloc(0x18 + 4 * 0x2c + 0x44) for _ in range(2))
    e.w32(0xa795c, camera)
    e.w32(obj + 0x1c, first)
    e.w32(first + 0xc, last)
    e.call(0x3b630)
    for mesh, distance in ((first, 1), (last, 1000)):
        e.w32(mesh, distance)
        e.w16(mesh + 4, 4)
        e.w16(mesh + 6, 1)
        e.w32(mesh + 8, 0x18 + 4 * 0x2c)
        polygon = mesh + e.r32(mesh + 8)
        e.w16(polygon + 2, 4)
        e.w32(polygon + 4, 0x40)
        for v in range(4):
            e.w8(polygon + 0x40 + v, v)
    e.stub(0x3ec8e)
    e.stub(0x5a7d8, lambda em: em.alloc(em.reg('eax')))
    e.stub(0x5a7c0)
    e.call(0x50e10, eax=1, edx=1, ebx=1)
    e.call(0x50e50, eax=0)
    cursor = e.alloc(4)
    load_order = {}
    for fine_last in (0, 1):
        data = bytearray()
        for selector in ((1000, 1) if fine_last else (1, 1000)):
            name = ('face_%d' % selector).encode('ascii').ljust(16, b'\x00')
            data.extend(struct.pack('<4sI16sHHHH', b'WTBO', 100, name, 2, 0, 0x1000, 0))
            data.extend(struct.pack('<8i', 0, 0, 0, 0, 100, 0, 0, 0))
        source = e.alloc(len(data))
        e.write(source, bytes(data))
        e.w32(cursor, 0)
        geom = e.call(0x51410, eax=source, edx=cursor, ebx=len(data), ecx=0)
        load_order[fine_last] = first if e.r32(e.r32(geom + 0x20)) == 1 else last
    I2 = ctypes.c_int32 * 2
    run = lib('msim').shim_scenery_lod
    run.argtypes = (I2, I2, ctypes.c_int32, ctypes.c_int32, ctypes.c_int, ctypes.c_int, ctypes.c_int32, ctypes.c_int, ctypes.c_int)
    for _ in range(n * 4):
        heights = [rnd.randint(700, 1500), rnd.randint(1750, 2200)]
        sizes = [rnd.randint(25, 225), rnd.randint(250, 350)]
        scale = rnd.randint(32768, 262144)
        threshold = (1000 * scale + 32768) >> 16
        depth = threshold + rnd.choice((-1, 0, 1, 100, -100))
        x = rnd.randint(-400, 400)
        for mesh, height, size in zip((last, first), heights, sizes):
            for v, (vx, vz) in enumerate(((-size, -size), (size, -size), (size, size), (-size, size))):
                for axis, value in enumerate((vx, height, vz)):
                    e.w32(mesh + 0x18 + v * 0x2c + axis * 4, value)
                    e.w32(mesh + 0x18 + v * 0x2c + 0xc + axis * 4, value)
            e.call(0x38b30, eax=mesh + e.r32(mesh + 8), edx=mesh + 0x18)
        e.w32(camera + 0xb8, scale)
        e.call(0x3d830, eax=obj, edx=depth)
        selected = e.r32(obj + 0x20)
        for view, fine_last in ((0, 1), (1, 1), (-1, 1), (-1, 0)):
            e.w32(obj + 0x20, selected if view >= 0 else load_order[fine_last])
            for axis, (start, end) in enumerate(((x, x), (2500, 250), (0, 0))):
                for offset, value in ((0, start), (12, end), (24, end - start)):
                    e.w32(seg + axis * 4 + offset, value)
            e.w32(seg + 0x34, 0)
            e.call(0x1dbb0, eax=seg)
            expected = e.rs32(seg + 0x10) if e.call(0x1f310, eax=obj, edx=seg) else -1
            for moving, rebuild in ((0, 0), (1, 0), (0, 1)):
                actual = run(I2(*heights), I2(*sizes), depth, scale, moving, rebuild, x, view, fine_last)
                rep.check(actual == expected,
                          f'camera {depth}, threshold {threshold}, ray x {x}, moving {moving}, rebuild {rebuild}, '
                          f'view {view}, fine last {fine_last}: DOS {expected}, port {actual}')

@test
def projectile_scenery(rep, rnd, n):
    """GBL 0x1c640 chooses the first nearest clipped box or sphere in the collision list."""
    from unicorn.x86_const import UC_X86_REG_FPCW

    e = gblemu.Emu()
    e.uc.reg_write(UC_X86_REG_FPCW, 0x037f)
    head, seg, hit = e.alloc(0x78), e.alloc(0x38), e.alloc(4)
    objects = [(e.alloc(0x78), e.alloc(0x18)) for _ in range(4)]
    e.w32(0xa5f6c, head)
    e.w32(head + 0x10, objects[0][0])
    for i, (obj, box) in enumerate(objects):
        e.w16(obj, 0x200)   # Use cached box bounds.
        e.w32(obj + 0x44, box)
    I3, I11 = ctypes.c_int32 * 3, ctypes.c_int32 * 11
    Rows = I11 * 4
    run = lib('msim').shim_projectile_scenery
    run.argtypes = (I3, I3, Rows, ctypes.c_int, ctypes.c_int, I3, ctypes.POINTER(ctypes.c_int32))
    samples = [
        ((0, 0, 0), (800, 0, 0), [(1, 200, 300, -500, 500, -500, 500, 250, 0, 0, 710)] * 2),
        ((0, 0, 0), (10, 1, 2), [(6, -100, 100, -100, 100, -100, 100, 0, 0, 0, 100)]),
        ((0, 0, 0), (100, 0, 0), [(6, -100, 100, -100, 100, -100, 100, 0, 100, 0, 100)]),
    ]
    for _ in range(n * 8):
        parts = []
        pos = [rnd.randint(-40000, 40000) for _ in range(3)]
        step = [rnd.randint(-6500, 6500) for _ in range(3)]
        for i in range(rnd.randint(1, 4)):
            angle = rnd.uniform(-0.2, 1.4)
            centre = [a + round(b * angle) + rnd.randint(-700, 700) for a, b in zip(pos, step)]
            radius = rnd.randint(1, 2000)
            half = [rnd.randint(0, radius // 2) for _ in range(3)]
            bounds = [v for c, w in zip(centre, half) for v in (c - w, c + w)]
            parts.append((rnd.choice((0, 1, 3, 6)), *bounds, *centre, radius))
        if any(step):
            samples.append((pos, step, parts))
    samples = [(pos, step, parts, None) for pos, step, parts in samples]
    for _ in range(n * 4):
        yaw, pitch = rnd.uniform(0, 2 * math.pi), rnd.uniform(-0.5, 0.5)
        direction = tuple(round(value * 65536) for value in
                          (math.sin(yaw) * math.cos(pitch), math.sin(pitch), math.cos(yaw) * math.cos(pitch)))
        pos = [rnd.randint(-10000, 10000) for _ in range(3)]
        step = [(150000 * value + 32768) >> 16 for value in direction]
        parts = []
        for _ in range(rnd.randint(1, 4)):
            fraction = rnd.uniform(0.04, 0.55)
            centre = [x + round(fraction * d) + rnd.randint(-1000, 1000) for x, d in zip(pos, step)]
            radius = rnd.randint(500, 2500)
            half = rnd.randint(100, radius)
            bounds = [v for c in centre for v in (c - half, c + half)]
            parts.append((rnd.choice((0, 1, 3, 6)), *bounds, *centre, radius))
        samples.append((pos, step, parts, direction))
    for i, (pos, step, parts, direction) in enumerate(samples):
        mode = 0 if direction else i % 2
        for k, fields in enumerate(parts):
            obj, box = objects[k]
            e.w32(obj + 0x24, fields[0])
            e.w32(obj + 0x10, objects[k + 1][0] if k + 1 < len(parts) else 0)
            for j, value in enumerate(fields[1:7]):
                e.w32(box + j * 4, value)
            for j, value in enumerate(fields[7:]):
                e.w32(obj + 0x34 + j * 4, value)
        if direction:
            e.call(0x1daf0, eax=seg, edx=pos[0], ebx=pos[1], ecx=pos[2], stack=(*direction, 150000))
        else:
            for axis, (value, change) in enumerate(zip(pos, step)):
                for offset, coordinate in ((0, value), (12, value + change), (24, change)):
                    e.w32(seg + offset + axis * 4, coordinate)
            e.w32(seg + 0x34, 0)
            d = sorted(map(abs, step))
            e.call(0x1dc40 if mode and d[2] + (d[0] + d[1]) // 4 > 3000 else 0x1dbb0, eax=seg)
        found = e.call(0x1c640, eax=seg, edx=hit, ebx=-1)
        expected = (next(k for k, (obj, _) in enumerate(objects) if obj == e.r32(hit)),
                    tuple(e.rs32(seg + 12 + 4 * axis) for axis in range(3))) if found else None
        point = I3()
        winner = run(I3(*pos), I3(*step), Rows(*(I11(*row) for row in parts)), len(parts), mode, point,
                     I3(*direction) if direction else None)
        actual = (winner, tuple(point)) if winner >= 0 else None
        rep.check(actual == expected, f'case {i}, origin {pos}, delta {step}: DOS {expected}, port {actual}')


@test
def scenery_convergence(rep, rnd, n):
    """GBL's convergence scan only recognizes objects found through the collision list."""
    e = gblemu.Emu()
    head, screen, target, box, hit, segment = (
        e.alloc(size) for size in (0x78, 0x78, 0x78, 0x18, 4, 0x38)
    )
    e.w32(0xa5f6c, head)
    e.w32(head + 0x10, screen)
    e.w32(screen + 0x10, target)
    e.w32(screen + 0x44, box)
    e.w16(screen, 0x200)
    e.w32(target + 0x24, 6)
    e.w16(target + 2, 0x200)
    run = lib('msim').shim_scenery_convergence
    run.argtypes = (ctypes.c_int, ctypes.c_int32, ctypes.c_int32, ctypes.c_int32)
    for _ in range(n):
        screen_z = rnd.randint(1000, 4000)
        for target_z in (screen_z // 2, screen_z + rnd.randint(1500, 9000)):
            radius = rnd.randint(100, 330)
            for axis, bounds in enumerate(((-200, 200), (200, 1000), (screen_z, screen_z))):
                e.w32(box + axis * 8, bounds[0])
                e.w32(box + axis * 8 + 4, bounds[1])
            for obj, z, r in ((screen, screen_z, 447), (target, target_z, radius)):
                for axis, value in enumerate((0, 600, z, r)):
                    e.w32(obj + 0x34 + axis * 4, value)
            for obstacle in (0, 1, 2):
                e.w32(screen + 0x24, (4, 1, 6)[obstacle])
                e.w16(screen + 2, 0x50 if obstacle == 2 else 0)
                e.call(0x1daf0, eax=segment, edx=0, ebx=600, ecx=0, stack=(0, 0, 65536, 150000))
                found = e.call(0x1c640, eax=segment, edx=hit, ebx=-1)
                expected = e.rs32(segment + 0x30) if found and e.r32(hit) == target else -1
                actual = run(obstacle, screen_z, target_z, radius)
                rep.check(actual == expected,
                          f'target at {target_z}, screen at {screen_z}, obstacle={obstacle}: DOS {expected}, port {actual}')


@test
def scenery_fire_heat(rep, rnd, n):
    """Ground fires stack their heat inside the original 3D reach."""
    e = gblemu.Emu()
    head, fire1, fire2, u, actor, ctrl1, ctrl2, difficulty = (e.alloc(size) for size in
        (0x80, 0x80, 0x80, 0x80, 0x80, 0x100, 0x100, 8))
    for addr, value in ((0xa5f6c, head), (head + 8, fire1), (fire1 + 8, fire2),
                        (0xa6658, 2), (PLAYER, 0), (0x10a390, u), (0x10a394, actor),
                        (u + 0x20, ctrl1), (actor + 0x20, ctrl2), (DIFPTR, difficulty)):
        e.w32(addr, value)
    e.stub(0x530d0)
    I2, I3, I5 = (ctypes.c_int32 * size for size in (2, 3, 5))
    Cards = I5 * 2
    run = lib('msim').shim_scenery_fire_heat
    run.argtypes = (Cards, I3, ctypes.c_int32, ctypes.c_int32, ctypes.c_int, ctypes.c_int, I2)
    run.restype = None
    for case in range(n + 4):
        cards = ((-8534, 2116, 21756, 3645, 0x10),
                 (-9000, 2148, 22000, 2884, 0x10 if case & 1 else 0x60))
        radius = 600 if case < 4 else rnd.randint(100, 1000)
        reach = 3645 * 2 + radius
        dx = (0, reach - 1, reach, reach + 1)[case] if case < 4 else rnd.randint(-reach - 500, reach + 500)
        position = (cards[0][0] + dx, 2116 + (rnd.randint(-2000, 2000) if case >= 4 else 0), cards[0][2])
        ticks = rnd.randint(1, 22)
        active, destroyed = case < 4 or case % 5 != 0, case >= 4 and case % 7 == 0
        e.w32(TICKS, ticks)
        e.w8(difficulty + 4, active)
        e.w16(u + 0x14, 2 if destroyed else 0)
        for obj, centre_y, ctrl in ((u, position[1], ctrl1), (actor, position[1] + 1, ctrl2)):
            for offset, value in zip((0x50, 0x54, 0x58), (position[0], centre_y, position[2])):
                e.w32(obj + offset, value)
            e.w32(ctrl + 0x94, 0)
            e.w32(ctrl + 0xec, radius)
        for obj, card in zip((fire1, fire2), cards):
            e.w16(obj + 2, card[4])
            for offset, value in zip((0x34, 0x38, 0x3c, 0x40), card):
                e.w32(obj + offset, value)
        e.call(0x52670)
        expected = (e.rs32(ctrl1 + 0x94), e.rs32(ctrl2 + 0x94))
        actual = I2()
        run(Cards(*(I5(*card) for card in cards)), I3(*position), radius, ticks, int(active), int(destroyed), actual)
        rep.check(tuple(actual) == expected,
                  f'position {position}, radius {radius}, enabled {active}, wrecked {destroyed}: DOS {expected}, port {tuple(actual)}')


@test
def airborne_wreck(rep, rnd, n):
    """GBL 0x26d00 moves a wreck until collision, fast touchdown, or rest."""
    e = gblemu.Emu()
    ctrl, obj, controls, model, difficulty = (e.alloc(size) for size in (0x200, 0x100, 0x100, 0x100, 8))
    for addr, value in ((ctrl, obj), (ctrl + 0xa4, 4), (ctrl + 0xd0, 620),
                        (obj + 0x4c, controls), (obj + 0x40, model), (obj, 1), (obj + 4, 5),
                        (DIFPTR, difficulty), (0xa5bd8, 1940)):
        e.w32(addr, value)
    calls = []
    e.stub(0x20d60, lambda em: calls.append(em.reg('eax')) or 0)
    e.stub(0x1c370)
    e.stub(0x1e350, pops=4)
    for address in (0x1e6d0, 0x4a9d0, 0x28f60):
        e.stub(address)
    I3, I7 = ctypes.c_int32 * 3, ctypes.c_int32 * 7
    move_port = lib('msim').shim_wreck_move
    move_port.argtypes = (ctypes.c_int32, I3, ctypes.c_int32, ctypes.c_int, I7)
    move_port.restype = None

    def move_dos(em):
        for axis, delta in enumerate((em.reg('ecx'), em.arg(0), em.arg(1))):
            em.w32(em.arg(axis + 2), em.rs32(obj + 0x50 + 4 * axis) + gblemu.s32(delta))
        return collision

    e.stub(0x1fef0, move_dos, pops=20)
    cases = [(0, (-457654, -131072, 131072), 9, 0), (30, (4000, 0, -4000), 17, 0),
             (2, (-457654, -262144, 131072), 9, 0), (2, (-457654, -131072, 131072), 9, 0),
             (2, (0, -0x56276 + 1940, 0), 1, 0), (2, (0, -0x56277 + 1940, 0), 1, 0),
             (1500, (-457654, -131072, 0), 9, 1)]
    cases += [(rnd.randint(1, 8000), tuple(rnd.randint(-1000000, 1000000) for _ in range(3)),
               rnd.randint(1, 21), 0) for _ in range(n)]
    for y, speed, ticks, collision in cases:
        calls.clear()
        for addr, value in ((obj + 0x50, 1000), (obj + 0x54, y + 620), (obj + 0x58, 1200),
                            (obj + 0x74, 0), (obj + 0x78, int(y == 0)), (ctrl + 0xf8, speed[0]),
                            (ctrl + 0xfc, speed[1]), (ctrl + 0x100, speed[2]), (TICKS, ticks)):
            e.w32(addr, value)
        e.call(0x26d00, eax=ctrl)
        expected = tuple(e.rs32(obj + offset) for offset in (0x50, 0x54, 0x58))
        expected += (int(calls == [ctrl]),)
        actual = I7()
        move_port(y, I3(*speed), ticks, collision, actual)
        state = (*actual[:3], actual[4])
        rep.check(state == expected,
                  f'height {y}, speed {speed}, ticks {ticks}, collision {collision}: DOS {expected}, port {state}')
        if not collision:
            rep.check(actual[3] == e.rs32(ctrl + 0xfc),
                      f'DOS vertical velocity {e.rs32(ctrl + 0xfc)}, port {actual[3]}')
        if y > 0 and not calls:
            dos_velocity = (e.rs32(ctrl + 0xf8), e.rs32(ctrl + 0x100))
            rep.check(tuple(actual[5:]) == dos_velocity, f'DOS velocity {dos_velocity}, port {tuple(actual[5:])}')

    # Class 2 units keep the absolute altitude from MGEO. Their ground contact
    # still depends on the tentative displacement relative to that altitude.
    I8 = ctypes.c_int32 * 8
    fly_port = lib('msim').shim_flight_wreck
    fly_port.argtypes = (ctypes.c_int32, ctypes.c_int32, I3, ctypes.c_int32, ctypes.c_int, I8)
    fly_port.restype = None
    e.w32(obj, 2)
    e.stub(0x1c370, lambda em: floor)
    for altitude, floor, speed, ticks, airborne in [
        (18470, ground, velocity, step, flying)
        for ground in (0, -22, -600)
        for velocity in ((35743, 0, -113143), (327680, -400000, 131072), (131072, 65536, -65536))
        for step in (1, 6, 12, 24)
        for flying in (0, 1)
    ]:
        collision = 0
        calls.clear()
        for addr, value in ((ctrl + 0xd0, altitude), (obj + 0x50, 1000), (obj + 0x54, altitude),
                            (obj + 0x58, 1200), (obj + 0x74, floor), (obj + 0x78, 1 - airborne),
                            (ctrl + 0xf8, speed[0]), (ctrl + 0xfc, speed[1]), (ctrl + 0x100, speed[2]),
                            (TICKS, ticks)):
            e.w32(addr, value)
        e.call(0x26d00, eax=ctrl)
        actual = I8()
        fly_port(altitude, floor, I3(*speed), ticks, airborne, actual)
        expected = tuple(e.rs32(obj + offset) for offset in (0x50, 0x54, 0x58)) + (int(bool(calls)),)
        rep.check((*actual[:3], actual[4]) == expected,
                  f'flight wreck, floor {floor}, speed {speed}, ticks {ticks}, airborne {airborne}: DOS {expected}, port {tuple(actual)}')
        if not calls:
            expected = tuple(e.rs32(ctrl + offset) for offset in (0xfc, 0xf8, 0x100)) + (1 - e.rs32(obj + 0x78),)
            rep.check((*actual[3:4], *actual[5:]) == expected,
                      f'flight wreck state: DOS {expected}, port {tuple(actual)}')


@test
def air_horizontal_motion(rep, rnd, n):
    """GBL 0x26f12..0x2738c applies directional jets before moving the unit."""
    e = gblemu.Emu()
    ctrl, unit, inputs = (e.alloc(size) for size in (0x200, 0x100, 0x50))
    for addr, value in ((ctrl, unit), (ctrl + 0xa4, 2), (ctrl + 0xc4, 1820), (unit + 0x4c, inputs),
                        (0xa5bd8, 1940), (0xa6674, 2000)):
        e.w32(addr, value)
    ebp = gblemu.STACK_TOP - 0x800
    I = ctypes.c_int32
    I2 = I * 2
    run = lib('msim').msim_dos_air_motion
    run.argtypes = (I, I, I, ctypes.c_int, I, I2, I2)
    run.restype = None
    for k in range(n * 4):
        heading = rnd.randint(-180 * 65536, 180 * 65536)
        thrust = rnd.choice((0, 1941, 7760, 11579))
        walk = rnd.randint(350, 1325)
        direction = k % 5
        ticks = rnd.randint(1, 28)
        vx, vz = (rnd.randint(-2500000, 2500000) for _ in range(2))
        sin_yaw = e.call(0x3b2c8, eax=heading) >> 13
        cos_yaw = e.call(0x3b338, eax=heading) >> 13
        for addr, value in ((ctrl + 0x88, walk), (ctrl + 0xf0, thrust), (ctrl + 0xf8, vx),
                            (ctrl + 0xfc, 0), (ctrl + 0x100, vz), (unit + 0xb8, cos_yaw),
                            (unit + 0xbc, sin_yaw), (ebp + 0x7e, ctrl), (ebp + 0x2e, vx), (ebp + 0x36, vz),
                            (ebp + 0x32, 0), (ebp + 0x76, 0), (ebp + 0x7a, -1940), (TICKS, ticks)):
            e.w32(addr, value)
        for key in range(5):
            e.w8(inputs + 0x1d + key, int(direction != 0 and (key == 0 or key == direction)))
        e.run(0x26f12, 0x2738c, ebp=ebp, esi=0, edi=0)
        expected = tuple(e.rs32(ebp + offset) for offset in (0x1a, 0x4a, 0x2e, 0x36))
        v, d = I2(vx, vz), I2()
        run(heading, thrust, walk, direction, ticks, v, d)
        rep.check((*d, *v) == expected,
                  f'direction {direction}, velocity {(vx, vz)}, thrust {thrust}, ticks {ticks}: DOS {expected}, port {(*d, *v)}')


@test
def wreck_effects(rep, rnd, n):
    """Compare initial and secondary wreck effects, including the DOS jitter stream."""
    I10 = ctypes.c_int32 * 10
    for turret in (0, 1):
        e = gblemu.Emu()
        e.call(0x4aed0)
        ctrl, obj = e.alloc(0x200), e.alloc(0x100)
        e.w32(ctrl, obj)
        for offset, value in ((0x50, 1000), (0x54, 1200), (0x58, 1200)):
            e.w32(obj + offset, value)
        calls = []
        e.stub(0x174a0)
        def wreck_effect(em):
            kind = em.reg('eax')
            calls.append((kind, *(gblemu.s32(em.arg(i)) for i in range(3))))
            if kind in (3, 0x10b):
                em.w32(0xaf964, (em.r32(0xaf964) + 4 * 6) % 127)
            return 0

        e.stub(0x51fb0, wreck_effect, pops=12)
        ticks = list(range(100, 1916, 3)) + [1919, 1920, 1921, 2000]
        I = ctypes.c_int32 * len(ticks)
        Results = I10 * len(ticks)
        actual = Results()
        run = lib('msim').shim_wreck_effects
        run.argtypes = (I, ctypes.c_int, ctypes.c_int, Results)
        run.restype = None
        run(I(*ticks), len(ticks), turret, actual)
        for at, result in zip(ticks, actual):
            calls.clear()
            e.w32(NOW, at)
            if turret:
                e.run(0x2f2b3, 0x2f2e5, edx=ctrl)
            else:
                e.run(0x285d5, 0x2861d, esi=ctrl)
            expected = (*[value for event in calls for value in event], e.rs32(ctrl + 0x8c))
            got = (*result[1:1 + 4 * result[0]], result[9])
            rep.check(got == expected, f'turret {turret}, tick {at}: DOS {expected}, port {got}')


@test
def debris_launch(rep, rnd, n):
    """DOS launches debris from the Gaussian table in X, Z, Y order."""
    I6 = ctypes.c_int32 * 6
    for gravity in (692, 1940, 3460):
        e = gblemu.Emu()
        e.call(0x4aed0)
        body = 0x10df74
        e.w32(body + 1, e.alloc(0x80))
        e.w32(0xa5bdc, gravity * 65536 // 1940)
        count = max(24, n)
        Result = I6 * count
        run = lib('msim').shim_debris_launch
        run.argtypes = (ctypes.c_int32, ctypes.c_int, Result)
        run.restype = None
        actual = Result()
        run(gravity, count, actual)
        for i, got in enumerate(actual):
            e.call(0x2b770, eax=0)
            expected = tuple(e.rs32(body + offset) for offset in (5, 9, 13, 17, 21, 25))
            rep.check(tuple(got) == expected, f'gravity {gravity}, launch {i}: DOS {expected}, port {tuple(got)}')


@test
def debris_motion(rep, rnd, n):
    """The debris step depends on the planet, radius and bounce branch."""
    e = gblemu.Emu()
    obj, body = e.alloc(0x80), 0x10df74
    e.stub(0x1e150, lambda em: em.reg('eax'))
    for address in (0x1c370, 0x1e400, 0x1e490, 0x1e6d0):
        e.stub(address)
    moved = []
    e.stub(0x1e210, lambda em: moved.extend(gblemu.s32(em.reg(axis)) for axis in ('edx', 'ebx', 'ecx')) or 0)
    I6, I16 = ctypes.c_int32 * 6, ctypes.c_int32 * 16
    run = lib('msim').shim_debris_motion
    run.argtypes = (ctypes.c_int32, ctypes.c_int32, I6, ctypes.c_int32, ctypes.c_int32, ctypes.c_uint32, I16)
    run.restype = None
    max_rotation_error = 0
    for case in range(n + 16):
        ticks, gravity = rnd.randint(1, 18), rnd.choice((762, 1940, 3400))
        radius = rnd.randint(1, 1000)
        y = radius // 2 + (case - 8 if case < 16 else rnd.randint(0, 200))
        movement = [rnd.randint(-1000000, 1000000) for _ in range(3)] + [rnd.randint(-64000, 64000) for _ in range(3)]
        if case < 16:
            movement[1] = ((0, -0x8ca8, -0x8ca7, 9000, -1, 1, -64540, 101000)[case // 2]) + gravity * ticks
        roll = case & 1
        seed = ((roll << 16) - 12345) * pow(1103515245, -1, 1 << 32) % (1 << 32)
        e.stub(0x4af60, ret=roll)
        e.w32(TICKS, ticks)
        e.w32(body + 1, obj)
        e.w32(body + 0x1d, -gravity)
        e.w32(obj + 0x38, y)
        e.w32(obj + 0x40, radius)
        e.w32(obj + 0x78, 1000)
        for i, value in enumerate((0, 0, 1 << 29, 0, 1 << 29, 0, -(1 << 29), 0, 0)):
            e.w32(obj + 0xc + 4 * i, value)
        for i, value in enumerate(movement):
            e.w32(body + 5 + i * 4, value)
        moved.clear()
        e.call(0x2bcb0, eax=0)
        expected = (*moved, *(e.rs32(obj + 0xc + 4 * i) for i in range(9)),
                    *(e.rs32(body + i) for i in (5, 9, 13)), int(e.r32(body + 1) != 0))
        actual = I16()
        run(y, radius, I6(*movement), ticks, gravity, seed, actual)
        # Allow the low-bit error of the port's DOS sine table.
        rotation_error = max(abs(actual[i] - expected[i]) for i in range(3, 12))
        max_rotation_error = max(max_rotation_error, rotation_error)
        rep.check((*actual[:3], *actual[12:]) == (*expected[:3], *expected[12:]) and rotation_error <= 96,
                  f'height {y}, radius {radius}, ticks {ticks}, roll {roll}: DOS {expected}, port {tuple(actual)}')
    rep.notes.append(f'maximum orientation difference {max_rotation_error} units in 2.29 fixed point')


@test
def chunk_lifetime(rep, rnd, n):
    """An expired XPLO chunk keeps bouncing and can restart in its existing motion slot."""
    e = gblemu.Emu()
    e.call(0x4aed0)
    obj, shape, config = e.alloc(0x80), e.alloc(0x80), e.alloc(16)
    xp = 0x16af50
    body = 0x10df74 + 33 * 5
    e.w32(0xa5c94, config)
    e.w32(0xa5bd8, 1940)
    e.w32(0xa5bdc, 65536)
    e.w32(TICKS, 10)
    e.w32(xp, obj)
    e.w32(xp + 0x14, 10)
    e.w32(xp + 0x18, 1)
    e.w32(xp + 0x24, 0x0b)
    e.w32(body + 1, obj)
    e.w32(body + 9, -65536)
    e.w32(body + 29, -1940)
    e.w32(shape + 0x38, 2)
    for i, value in enumerate((0, 0, 1 << 29, 0, 1 << 29, 0, -(1 << 29), 0, 0)):
        e.w32(obj + 0xc + 4 * i, value)
    e.stub(0x1e150, ret=shape)
    e.stub(0x1c370)
    e.call(0x52670)
    e.call(0x2bcb0, eax=5)
    expected = [e.r32(xp + 0x18), int(e.r32(body + 1) == obj), e.r32(0xaf960), e.rs32(body + 9)]
    e.call(0x52dd0, eax=10, edx=20, ebx=30, ecx=1)
    active = [i for i in range(128) if e.r32(0x10df75 + i * 33) == obj]
    expected.extend((len(active), active[0], e.rs32(obj + 0x14), *(e.rs32(obj + 0x30 + i * 4) for i in range(3))))
    I10 = ctypes.c_int32 * 10
    run = lib('msim').shim_chunk_lifetime
    run.argtypes = (I10,)
    run.restype = None
    actual = I10()
    run(actual)
    rep.check(list(actual) == expected, f'DOS {expected}, port {list(actual)}')


@test
def detached_lifetime(rep, rnd, n):
    """A detached part gets its last bounce before expiry and stays during mission end."""
    e = gblemu.Emu()
    e.call(0x4aed0)
    obj, shape = e.alloc(0x80), e.alloc(0x80)
    piece, body = 0x10eff4, 0x10df74
    e.w32(TICKS, 10)
    e.w32(shape + 0x38, 2)
    e.stub(0x1e150, ret=shape)
    e.stub(0x1c370)
    e.stub(0x2c280)
    I4 = ctypes.c_int32 * 4
    run = lib('msim').shim_detached_lifetime
    run.argtypes = (ctypes.c_int32, ctypes.c_int, I4)
    run.restype = None
    for now in (3639, 3640, 3641, 3900):
        for ending in (0, 1):
            e.w32(NOW, now)
            e.w32(0xa669c, ending)
            e.w32(0xaf960, 0)
            e.w8(piece, 1)
            e.w32(piece + 1, obj)
            e.w32(body + 1, obj)
            e.w32(body + 5, 65536)
            e.w32(body + 9, -65536)
            e.w32(body + 29, -1940)
            e.w32(obj + 0x30, 0)
            for i, value in enumerate((1 << 29, 0, 0, 0, 1 << 29, 0, 0, 0, 1 << 29)):
                e.w32(obj + 0xc + 4 * i, value)
            e.call(0x2bac0)
            expected = (e.r8(piece), int(e.r32(body + 1) != 0), e.r32(0xaf960), e.rs32(obj + 0x30))
            result = I4()
            run(now, ending, result)
            rep.check(tuple(result) == expected, (now, ending, expected, tuple(result)))


@test
def blast_order(rep, rnd, n):
    """Area damage runs in XPLO pool order even if impacts arrived in a different order."""
    e = gblemu.Emu()
    obj, geom, difficulty = e.alloc(0x80), e.alloc(0x48), e.alloc(8)
    e.w32(obj + 0x6c, geom)
    e.w32(geom + 0x40, 50)
    e.w32(DIFPTR, difficulty)
    e.w32(TICKS, 6)
    e.stub(0x530d0)
    e.stub(0x52900, pops=8)
    e.stub(0x2c180, pops=4)
    I3, I4 = ctypes.c_int * 3, ctypes.c_int * 4
    run = lib('msim').shim_blast_order
    run.argtypes = (I3, I4)
    run.restype = None
    for pool in ((2, 0, 1), (8, 40, 4), (0, 1, 2), (99, 65, 11)):
        calls = []
        e.stub(0x52a70, lambda em: calls.append(em.reg('eax') // 2000) or 0, pops=4)
        for i, slot in enumerate(pool):
            base = 0x16af50 + slot * 40
            for offset, value in ((0, obj), (8, i * 2000), (0x14, 16), (0x18, 1), (0x24, (3, 4, 12)[i])):
                e.w32(base + offset, value)
        e.call(0x52670)
        actual = I4()
        run(I3(*pool), actual)
        rep.check(actual[0] == len(calls) and list(actual[1:]) == calls, f'pool {pool}: DOS {calls}, port {list(actual)}')
        for slot in pool:
            e.w32(0x16af50 + slot * 40 + 0x18, 0)


@test
def chained_blasts(rep, rnd, n):
    """A later XPLO slot can hit other structures immediately."""
    e = gblemu.Emu()
    obj, geom, difficulty = e.alloc(0x80), e.alloc(0x48), e.alloc(8)
    e.w32(obj + 0x6c, geom)
    e.w32(geom + 0x40, 1000)
    e.w32(DIFPTR, difficulty)
    e.w32(TICKS, 6)
    for address, pop in ((0x530d0, 0), (0x52900, 8), (0x2c180, 4)):
        e.stub(address, pops=pop)
    I3 = ctypes.c_int32 * 3
    run = lib('msim').shim_blast_chain
    run.argtypes = (ctypes.c_int, ctypes.c_int, I3)
    run.restype = None

    def start(slot, kind, position, life):
        base = 0x16af50 + slot * 40
        for offset, value in ((0, obj), (8, position), (0x14, life), (0x18, 1), (0x24, kind)):
            e.w32(base + offset, value)

    for initial, chain in ((30, 5), (5, 30), (0, 254), (254, 0)):
        destroyed = set()
        remaining = 0x16af50 + chain * 40 + 0x14

        def structure_damage(em):
            if em.reg('eax') == 0 and 0 not in destroyed:
                destroyed.add(0)
                start(chain, 0x0d, 600, 582 + 6)
            elif em.reg('eax') == 600:
                destroyed.add(1)
            return 0

        e.stub(0x52a70, structure_damage, pops=4)
        start(initial, 3, 0, 254 + 6)
        e.call(0x52670)
        expected = [2 - len(destroyed), e.rs32(remaining)]
        e.call(0x52670)
        expected.append(2 - len(destroyed))
        actual = I3()
        run(initial, chain, actual)
        rep.check(list(actual) == expected, f'slots {initial}, {chain}: DOS {expected}, port {list(actual)}')
        for slot in (initial, chain):
            e.w32(0x16af50 + slot * 40 + 0x18, 0)


@test
def ordnance_and_effects(rep, rnd, n):
    """GBL's camera candidates, impact chunks, and blast timing."""
    L = lib('msim')
    e = gblemu.Emu()
    for weapon in (0, 4, 28, 32, 34, 10):
        kind = e.r32(0xafecc + 0x68 * weapon + 0x10)
        for owner in (-1, 0):
            want = 99 if owner >= 0 else int(kind in (3, 4, 9, 10, 12))
            got = L.shim_ordnance_candidate(weapon, owner)
            rep.check(got == want, f'weapon {weapon}, owner {owner}: candidate {got}, expected {want}')
    for weapon in (12, 11):
        for flags in (0x100, 0x200, 0x400):
            e.reset_data()
            counts = []
            e.stub(0x52dd0, lambda em: counts.append(em.reg('ecx')) or 0)
            # 0x5191c marks the heavy slug only when it strikes a unit.
            extra = 0x1000 if weapon == 11 and flags == 0x100 else 0
            e.call(0x52040, edx=0x0b | extra | flags, stack=(0,) * 8)
            for slots in (0, 3, 32):
                lifetime = ctypes.c_int()
                got = L.shim_slug_chunks(weapon, flags, slots, ctypes.byref(lifetime))
                want = min(slots, counts[0])
                rep.check(got == want and lifetime.value == (e.r32(0xb0ee8) if want else 0),
                          f'weapon {weapon}, flags {flags:#x}, slots {slots}: got {got} with life {lifetime.value}')
    rep.check(L.shim_blast_expiry() == 9, 'the final blast frame must damage the structure before expiry')
    rep.check(L.shim_headless_unit_impact() == 1, 'headless unit impact must start and age its explosion')
    rep.check(L.shim_effect_expiry_order() == 1, 'impacts see the old slot until the effect pass')
    frame, slot = e.alloc(0x80) + 0x40, e.alloc(0x28)
    spec = 0xb0d04 + 0xe * 0x2c
    for ticks in (1, 3, 6, 22, 36):
        for after_pass in (0, 1):
            e.w32(TICKS, ticks)
            e.run(0x523a1, 0x523b5, ebp=frame, eax=spec, edi=slot)
            if not after_pass:
                e.run(0x527b3, 0x527c0, esi=slot)
            expected = e.r32(slot + 0x14)
            actual = L.shim_effect_lifetime(ticks, after_pass)
            rep.check(actual == expected, (ticks, after_pass, expected, actual))
    impact = L.shim_structure_damage
    impact.argtypes = (ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_int))
    entry, obj = e.alloc(0x60), e.alloc(0x60)
    thing = 0x106410
    e.stub(0x371e0, ret=obj)
    e.stub(0x52c00)
    for type_ in (0xa0, 0xb0, 0xb6):
        e.w16(obj + 2, type_)
        for hp in (0, 1, 40):
            for damage in (0, 1, 39, 40, 255):
                effects = []
                e.stub(0x52040, lambda em: effects.append(em.reg('edx')) or 0, pops=28)
                e.w16(thing, 0)
                e.w32(thing + 8, hp)
                e.call(0x52cd0, eax=entry, edx=damage, stack=(0,))
                want = (e.rs32(thing + 8), effects[0] if effects else -1)
                effect_type = ctypes.c_int()
                actual = (impact(hp, type_, damage, ctypes.byref(effect_type)), effect_type.value)
                rep.check(actual == want, f'structure {type_:#x} hp {hp}, damage {damage}: DOS {want}, port {actual}')

@test
def damage_rolls(rep, rnd, n):
    """Centre torso hits and critical checks advance the mission's DOS random cursor."""
    e = gblemu.Emu()
    e.call(0x4aed0)
    obj, controller, parts = e.alloc(0x100), e.alloc(0x118), e.alloc(8 * 40)
    e.w32(PLAYER, 0)
    e.w32(obj + 4, 1)
    e.w32(controller, obj)
    e.w32(controller + 0x58, parts)
    e.w32(0xafebc, 0xffffffff)
    e.stub(0x1ea30)  # Display damage on the piece is outside this fixture.
    I16 = ctypes.c_int32 * 16
    port = lib('msim').shim_damage_rolls
    port.argtypes = (ctypes.c_int, ctypes.c_int, ctypes.c_int32, ctypes.c_int32, I16)
    for case in range(n):
        cursor = rnd.randrange(127)
        loc = 3 if case % 2 else rnd.randrange(1, 9)
        armor = rnd.randrange(0, 1 << 19)
        damage = rnd.randrange(1, armor + (1 << 18))
        for i in range(8):
            e.w32(parts + i * 40, armor)
            e.w32(parts + i * 40 + 8, 30 << 16)
        e.w32(0xaf960, cursor)
        e.call(0x265e0, eax=controller, ebx=loc, edx=damage)
        expected = [e.rs32(parts + i * 40 + offset) for i in range(8) for offset in (0, 8)]
        state = I16()
        got = port(cursor, loc, armor, damage, state)
        rep.check(list(state) == expected and got == e.r32(0xaf960),
                  f'hit at {loc}, cursor {cursor}: DOS {e.r32(0xaf960)}, port {got}')


@test
def aim_convergence(rep, rnd, n):
    """The eye's yaw and controller pitch form a fixed-point convergence ray."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    unit, control, eye, ray = (e.alloc(size) for size in (0x200, 0x200, 0x200, 0x40))
    e.w32(unit + 0x20, control)
    e.w32(unit + 0x44, eye)
    def rotation(em):
        em.w32(em.reg('edx'), eye_pitch)
        em.w32(em.reg('ebx'), yaw)
        em.w32(em.reg('ecx'), roll)
        return 0
    def position(em):
        for reg, value in zip(('edx', 'ebx', 'ecx'), origin):
            em.w32(em.reg(reg), value)
        return 0
    e.stub(0x1e190, rotation)
    e.stub(0x1e1b0, position)
    I3, I6 = ctypes.c_int32 * 3, ctypes.c_int32 * 6
    point = lib('msim').shim_aim_point
    point.argtypes = (ctypes.c_int32, ctypes.c_int32, I3, ctypes.c_int32, I6)
    angles = [(0, 0), (45 << 16, -30 << 16), (-30 << 16, 15 << 16), (90 << 16, 0)]
    angles += [(rnd.randint(-46080, 46080) * 256, rnd.randint(-15360, 15360) * 256) for _ in range(n)]
    for yaw, pitch in angles:
        origin = tuple(rnd.randint(-200000, 200000) for axis in range(3))
        eye_pitch, roll = (rnd.randint(-60, 60) << 16 for _ in range(2))
        distance = rnd.randint(2000, 150000)
        e.w32(control + 0x1c, -pitch)
        e.call(0x545e0, eax=unit, edx=ray)
        e.call(0x1dcf0, eax=ray, edx=distance)
        expected = tuple(e.rs32(ray + offset) for offset in (36, 40, 44, 12, 16, 20))
        actual = I6()
        point(yaw, pitch, I3(*origin), distance, actual)
        rep.check(tuple(actual) == expected, (yaw, pitch, origin, distance, expected, tuple(actual)))


@test
def arm_convergence(rep, rnd, n):
    """The arm assembly pitches toward the eye ray independently of the torso."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    obj, controller, gun, eye = (e.alloc(0x200) for _ in range(4))
    frame = e.alloc(0x200) + 0x80
    for address, value in ((frame + 0x7e, controller), (controller, obj), (controller + 0x64, gun),
                           (obj + 0x44, eye), (obj + 0x20, controller)):
        e.w32(address, value)
    def rotation(em):
        for reg, value in (('edx', 0), ('ebx', yaw), ('ecx', 0)):
            em.w32(em.reg(reg), value)
        return 0

    def position(em):
        p = eye_pos if em.reg('eax') == eye else pivot
        for reg, value in zip(('edx', 'ebx', 'ecx'), p):
            em.w32(em.reg(reg), value)
        return 0

    e.stub(0x1e190, rotation)
    e.stub(0x1e1b0, position)
    turns = []
    e.stub(0x1e350, lambda em: turns.append(-gblemu.s32(em.reg('edx'))) or 0, pops=4)
    I3 = ctypes.c_int32 * 3
    port = lib('msim').shim_arm_pitch
    port.argtypes = (ctypes.c_int32, ctypes.c_int32, I3, I3, ctypes.c_int32)
    for case in range(n):
        yaw = (-90, 0, 90, 180)[case % 4] << 16
        pitch = rnd.randint(-(60 << 16), 60 << 16)
        eye_pos = tuple(rnd.randint(-100000, 100000) for _ in range(3))
        pivot = tuple(value + rnd.randint(-500, 500) for value in eye_pos)
        distance = rnd.randint(2000, 70000)
        e.w32(controller + 0x1c, -pitch)
        e.w32(obj + 0xa0, distance)
        turns.clear()
        e.run(0x27971, 0x27a34, ebp=frame)
        actual = port(yaw, pitch, I3(*eye_pos), I3(*pivot), distance)
        rep.check(turns == [actual], (yaw, pitch, distance, turns, actual))


@test
def aim_hull(rep, rnd, n):
    """The DOS ray reports contact against a unit piece, and the player latches the hit before target validation."""
    e = gblemu.Emu()
    root, piece, ray, query, found, shooter, previous, unit = (e.alloc(0x100) for _ in range(8))
    e.w32(0xa5f6c, root)
    e.w32(root + 0x10, piece)
    e.w16(piece + 2, 0x100)
    e.w16(piece + 0x14, 1)
    e.w8(piece + 0x24, 6)
    e.w32(PLAYER, 0)
    e.w32(0xa6658, 2)
    e.w32(0x10a394, unit)
    e.stub(0x4a9d0)

    def trace_aim(em):
        em.write(em.reg('edx'), em.read(ray, 0x38))

    e.stub(0x545e0, trace_aim)
    I3, I4 = ctypes.c_int32 * 3, ctypes.c_int32 * 4
    hull = lib('msim').shim_aim_sphere
    hull.argtypes = (I3, I3, I4, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_int32))
    cases = [((0, 0, 65536), (0, 0, z, 400)) for z in (-400, 0, 399, 400, 401, 9000, 150300, 150400)]
    for _ in range(n):
        angle = rnd.uniform(-math.pi, math.pi)
        pitch = rnd.uniform(-1.0, 1.0)
        direction = tuple(round(x * 65536) for x in (math.sin(angle) * math.cos(pitch), math.sin(pitch), math.cos(angle) * math.cos(pitch)))
        along = rnd.randint(250, 150200)
        centre = tuple(round(x * along / 65536) + rnd.randint(-5000, 5000) for x in direction)
        cases.append((direction, (*centre, rnd.randint(300, 6500))))
    for direction, model in cases:
        eye = tuple(rnd.randint(-50000, 50000) for _ in range(3))
        sphere = tuple(eye[i] + model[i] for i in range(3)) + (model[3],)
        for axis, component in enumerate(sphere):
            e.w32(piece + 0x34 + 4 * axis, component)
        e.call(0x1daf0, eax=ray, edx=eye[0], ebx=eye[1], ecx=eye[2], stack=(*direction, 150000))
        e.write(query, e.read(ray, 0x38))
        contact = e.call(0x1c640, eax=query, edx=found, ebx=0)
        distance = e.call(0x1db90, eax=query) if contact else -1
        for player, wreck in ((1, 0), (1, 1), (0, 1)):
            e.w32(shooter + 4, 0 if player else 2)
            e.w16(unit + 0x14, 6 if wreck else 0)
            e.w32(0x16d798, previous)
            e.w32(shooter + 0xb0, 0)
            hit = e.call(0x544b0, eax=shooter) == piece
            expected_latch = 0 if e.r32(0x16d798) == piece else 1
            latched = ctypes.c_int32()
            actual = hull(I3(*eye), I3(*direction), I4(*sphere), player, wreck, ctypes.byref(latched))
            rep.check((actual, latched.value) == (distance, expected_latch),
                      (eye, direction, sphere, player, wreck, distance, expected_latch, actual, latched.value))
        if hit:
            # The DOS selector rejects a wreck after the collision routine has latched it.
            rep.check(gblemu.s32(e.call(0x2a590, eax=0, edx=1)) == -3, 'wreck is not targetable')


@test
def flight_drive(rep, rnd, n):
    """Class 2 drive acceleration and steering use the DOS fixed-point values."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    frame, control, unit, inputs = (e.alloc(0x200) for _ in range(4))
    frame += 0x80
    e.w32(frame + 0x7e, control)
    e.w32(control, unit)
    e.w32(unit + 0x4c, inputs)
    I2, I5 = ctypes.c_int32 * 2, ctypes.c_int32 * 5
    drive = lib('msim').shim_flight_drive
    drive.argtypes = (ctypes.c_int32, ctypes.c_int32, ctypes.c_int32, ctypes.c_int32, ctypes.c_int, I2, I5)
    drive.restype = None
    cases = [(10485763, 169400, 53687088, 24, (0, 0))]
    cases += [(0, speed, -53687091, ticks, (4095, -4096))
              for speed in (-10000, -32, -31, 31, 32, 9999, 10000, 900000) for ticks in (0, 6, 44, 45, 81)]
    cases += [(rnd.randint(-180 << 16, 180 << 16), rnd.randint(-900000, 900000),
               rnd.randint(-819 << 16, 819 << 16), rnd.randint(1, 80),
               (rnd.randint(-900000, 900000), rnd.randint(-900000, 900000))) for _ in range(n)]
    for yaw, speed, turn, ticks, velocity in cases:
        e.w32(TICKS, ticks)
        e.w32(control + 0x2c, speed)
        e.w32(inputs + 0xc, turn)
        sine = e.call(0x3b2c8, eax=yaw)
        cosine = e.call(0x3b338, eax=yaw)
        e.w32(unit + 0xbc, sine >> 13)
        e.w32(unit + 0xb8, cosine >> 13)
        for grounded in (0, 1):
            e.w32(unit + 0x78, grounded)
            e.w32(frame + 0x76, 0)
            for axis, ctl_off, pos_off, velocity_off in ((0, 0xf8, 0x1a, 0x2e), (1, 0x100, 0x4a, 0x36)):
                e.w32(control + ctl_off, velocity[axis])
                e.w32(frame + pos_off, 0)
                e.w32(frame + velocity_off, velocity[axis])
            e.run(0x26e17, 0x27054, ebp=frame, eax=unit, esi=0)
            e.run(0x272fa, 0x2738c, ebp=frame, esi=e.reg('esi'))
            e.run(0x28063, 0x280f0, ebp=frame, esi=control)
            expected = tuple(e.rs32(frame + offset) for offset in (0x2e, 0x36, 0x1a, 0x4a)) + (e.rs32(control + 0x38),)
            actual = I5()
            drive(yaw, speed, turn, ticks, grounded, I2(*velocity), actual)
            rep.check(tuple(actual) == expected, (yaw, speed, turn, ticks, grounded, velocity, expected, tuple(actual)))


@test
def effect_audio(rep, rnd, n):
    """Ground-impact sound is probabilistic and the jet cue replaces the normal sound on one burn frame."""
    e = gblemu.Emu()
    frame, unit, control = e.alloc(0x80) + 0x40, e.alloc(0x200), e.alloc(0x200)
    sounds = []
    e.stub(0x39ec0)
    e.stub(0x417e0, lambda em: sounds.append(em.reg('ecx')) or 0, pops=4)
    e.stub(0x41740, lambda em: sounds.append(em.reg('eax')) or 0, pops=4)
    sound = lib('msim').shim_effect_sound
    sound.argtypes = (ctypes.c_int, ctypes.c_uint32)
    for type_ in list(range(36)) + [9] * n:
        seed = rnd.getrandbits(32)
        roll = (((seed * 1103515245 + 12345) >> 16) & 0x7fff) % 100
        e.stub(0x4af60, ret=roll)
        e.w32(frame - 4, 0xb0d04 + type_ * 0x2c)
        sounds.clear()
        e.run(0x5260d, 0x5265b, ebp=frame)
        expected = sounds[0] if sounds else -1
        actual = sound(type_, seed)
        rep.check(actual == expected, (type_, roll, expected, actual))
    e.w32(control, unit)
    e.w32(PLAYER, 0)
    for who in (0, 1):
        e.w32(unit + 4, who)
        for ticks in (1, 6, 22, 36):
            for fuel in (400, 455 - ticks - 1, 455 - ticks, 455 - ticks + 1, 454, 455, 456):
                sounds.clear()
                e.w32(control + 0xc4, fuel)
                e.w32(TICKS, ticks)
                e.run(0x28ef9, 0x28f57, ebp=frame, esi=control)
                actual = lib('msim').shim_jet_sound(int(who == 0), fuel, ticks)
                rep.check(sounds == [actual], (who, fuel, ticks, sounds, actual))
    state = (ctypes.c_int32 * 2)()
    lib('msim').shim_idle_jet_sound(state)
    rep.check(tuple(state) == (0xdf, 1400), ('AI burning jets between shots', tuple(state)))


@test
def player_missile_lock(rep, rnd, n):
    """The DOS target gate, NARC bypass, range endpoints and lock countdown."""
    e = gblemu.Emu()
    L = lib('msim')
    I3 = ctypes.c_int32 * 3
    lock = L.shim_player_lock
    lock.argtypes = (ctypes.c_int, ctypes.c_int, I3, ctypes.c_float, ctypes.c_float, ctypes.c_int, ctypes.POINTER(ctypes.c_int32))
    for target, beacon, distance, ticks, timer in (
        (-1, 0, 40000, 1, -1), (-1, 1, 40000, 4, -1),
        (0, 1, 100101, 3, -1), (0, 0, 7500, 3, -1), (0, 0, 7501, 3, -1),
        (0, 0, 100100, 3, -1), (0, 0, 100101, 3, -1),
        (0, 0, 40000, 6, 5), (0, 0, 40000, 6, 0),
        (0, 0, 100101, 6, 360),
    ):
        e.reset_data()
        control, source, slot, unit, unit_control = [e.alloc(0x200) for _ in range(5)]
        e.w32(control, source); e.w32(control + 0x54, slot)
        e.w32(source + 0x54, 1250)
        e.w32(source + 0xcc, 1250); e.w32(source + 0xd0, distance)
        e.w16(control + 0x112, 1)  # the player has been tagged
        if target >= 0:
            e.w32(source + 0xdc, 0x200)
            e.w32(0x10a390, unit); e.w32(unit + 0x20, unit_control)
            e.w16(unit_control + 0x112, beacon)
        if timer >= 0:
            e.w16(control + 0x110, 0x8040); e.w32(control + 0x8c, timer)
        e.w32(TICKS, ticks)
        e.call(0x54160, eax=control)
        want = (e.r16(control + 0x110), e.rs32(control + 0x8c))
        out = ctypes.c_int(timer)
        got = (lock(target, beacon, I3(0, 0, distance), 0, 0, ticks, ctypes.byref(out)), out.value)
        rep.check(got == want, f'target {target}, beacon {beacon}, range {distance}, timer {timer}: DOS {want}, port {got}')

@test
def ground_contact(rep, rnd, n):
    """GBL 0x1de90 clips the failed terrain query's projectile segment."""
    L = lib('msim')
    e = gblemu.Emu()
    F3 = ctypes.c_float * 3
    L.shim_ground_contact.argtypes = [F3, F3, ctypes.c_float, F3]
    for case in range(n):
        e.reset_data()
        start = [rnd.randint(-10000, 10000), rnd.randint(1, 300), rnd.randint(-10000, 10000)]
        move = [rnd.randint(-5000, 5000), -rnd.randint(400, 700), rnd.randint(-5000, 5000)]
        end = [a + b for a, b in zip(start, move)]
        level = rnd.randint(end[1] + 1, 0)
        seg = e.alloc(0x40)
        for k in range(3):
            e.w32(seg + k * 4, start[k])
            e.w32(seg + 12 + k * 4, end[k])
            e.w32(seg + 24 + k * 4, move[k])
        a, b, c = sorted(map(abs, move))
        e.call(0x1dc40 if (4 * c + b + a) // 4 > 3000 else 0x1dbb0, eax=seg)
        e.call(0x1de90, eax=seg, edx=level)
        want = [e.rs32(seg + 12 + k * 4) for k in range(3)]
        got = F3()
        L.shim_ground_contact(F3(*start), F3(*move), level, got)
        rep.check(list(got) == want, f'case {case}: DOS {want}, port {list(got)}')
    got = F3(200, 300, 400)
    L.shim_bullet_position(F3(0, 0, 0), F3(0, 0, 500), got)
    rep.check(list(got) == [200, 300, 300], f'machine gun unit effect position: {list(got)}')

@test
def slot_point(rep, rnd, n):
    """GBL 0x2d350 (a point d cm out in a 16-way slot of a unit: (d / 0xa6804[k], d / 0xa6808[k]) through the unit's object
    matrix 0x3b98c, 2.29 fixed with the shrd / adc rounding) vs ai.c slot_point, every slot, d 10000 / 15000, random
    units and headings (the matrix built for the heading as manoeuvre 1's rotation); and 0x2ced0 case 7 (manoeuvre 7's
    start): 0x2d2f0 gets the unit's OWN code (+4 | 0x200), slot 3 / 15 (target 40 m or more away) or 4 / 12, d 10000 -
    the port's manoeuvre 7 point is checked against that point round the unit"""
    e = gblemu.Emu(); L = lib('ai')
    F2 = ctypes.c_float * 2
    for case in range(n * 4):
        e.reset_data()
        idx = rnd.randint(0, 20)
        cx, cy, cz = rnd.randint(-300000, 300000), rnd.randint(-5000, 20000), rnd.randint(-300000, 300000)
        h = rnd.choice([0.0, 90.0, 180.0, -90.0, rnd.uniform(-180, 180)])
        a = math.radians(h); c, s_ = math.cos(a), math.sin(a)
        rec = e.alloc(0x200); obj = e.alloc(0x100)
        e.w32(0x10a390 + 4 * idx, rec); e.w32(rec + 0x40, obj); e.w32(rec + 0x60, 0x12345)
        M = [c, 0, s_, 0, 1, 0, -s_, 0, c]
        for k in range(9): e.w32(obj + 0x3c + 4 * k, int(round(M[k] * (1 << 29))))
        for k, t in enumerate((cx, cy, cz)): e.w32(obj + 0x3c + 0x24 + 4 * k, t)
        for d in (10000, 15000):
            for k in range(16):
                px, pz, py = e.alloc(4), e.alloc(4), e.alloc(4)
                e.call(0x2d350, eax=idx | 0x200, edx=k, ebx=px, ecx=pz, stack=(py, d))
                out = F2(); L.shim_slot_point(ctypes.c_float(cx), ctypes.c_float(cz), ctypes.c_float(h), k, ctypes.c_float(d), out)
                dx, dz = e.rs32(px), e.rs32(pz)
                rep.check(abs(dx - out[0]) <= 1.5 and abs(dz - out[1]) <= 1.5,
                          'slot %d d %d h %.1f: dos (%d, %d) port (%.1f, %.1f)' % (k, d, h, dx - cx, dz - cz, out[0] - cx, out[1] - cz))
    # 0x2ced0 case 7: what goes to 0x2d2f0
    for case in range(n):
        for dist in (3999, 4000, rnd.randint(0, 3999), rnd.randint(4000, 90000)):
            for r in (0, 1):
                e.reset_data()
                u = e.alloc(0x200); e.w32(u + 4, 5); e.w8(u + 0x170, 7); e.w32(u + 0xc0, dist)
                got = []
                e.stub(0x4af60, lambda em, r=r: r)
                e.stub(0x2d2f0, lambda em: got.append((em.reg('edx'), em.reg('ebx') & 0xffff, em.reg('ecx'))) or 0)
                e.call(0x2ced0, eax=u)
                want = (5 | 0x200, (3 if r else 15) if dist >= 4000 else (4 if r else 12), 10000)
                rep.check(got == [want], 'case 7 dist %d rand %d: 0x2d2f0 got %s, the port\'s rule %s' % (dist, r, got, want))
    # the port's manoeuvre 7 point is one of the rule's two slot points round the unit itself
    for case in range(n * 4):
        sx, sz, h = rnd.uniform(-1e5, 1e5), rnd.uniform(-1e5, 1e5), rnd.uniform(-180, 180)
        dist = rnd.choice([rnd.uniform(0, 3999), rnd.uniform(4000, 50000)])
        out = F2(); L.shim_man7(ctypes.c_float(sx), ctypes.c_float(sz), ctypes.c_float(h), ctypes.c_float(dist), rnd.randint(1, 1 << 30), out)
        opts = (3, 15) if dist >= 4000 else (4, 12)
        best = min(math.hypot(out[0] - q[0], out[1] - q[1]) for q in
                   [(lambda o: (o[0], o[1]))((lambda o: (L.shim_slot_point(ctypes.c_float(sx), ctypes.c_float(sz), ctypes.c_float(h), k, ctypes.c_float(10000), o), o)[1])(F2())) for k in opts])
        rep.check(best < 0.5, 'manoeuvre 7 at (%.0f, %.0f) h %.1f dist %.0f: point (%.0f, %.0f) not slot %s' % (sx, sz, h, dist, out[0], out[1], opts))

@test
def contact_rule(rep, rnd, n):
    """GBL 0x2cb80 (the manoeuvre pick: a class 1 unit in contact backs off with 10 - unless its reverse input +0x2f is 1,
    +0x194 is set or its manoeuvre +0x170 is 10) and 0x2eb20 (the same test ending a running manoeuvre, 0x2c590) on every
    combination, vs ai.c contact_rule / choose_manoeuvre. The port had backed off on contact alone"""
    e = gblemu.Emu(); L = lib('ai')
    ends = ctypes.c_int()
    for contact in (0, 1):
        for rev in (0, 1):
            for j in (0, 1):
                for man in (-1, 0, 4, 10):
                    e.reset_data()
                    e.stub(0x22b50, ret=0)
                    u = e.alloc(0x200); obj = e.alloc(0x200); inp = e.alloc(0x60)
                    e.w32(u, 1); e.w32(u + 0x20, obj); e.w32(obj, u); e.w32(u + 0x4c, inp)
                    e.w32(obj + 0xa8, contact); e.w8(inp + 0x2f, rev); e.w32(u + 0x194, j); e.w8(u + 0x170, man & 0xff)
                    e.w16(u + 0x14a, 0x105)   # a nav point: the pick returns 0 after the contact rule
                    dos = e.call(0x2cb80, eax=u)
                    dend = e.call(0x2eb20, eax=obj)
                    prt = L.shim_contact_pick(contact, rev, j, man, ctypes.byref(ends))
                    rep.check(dos == prt and (dend != 0) == (ends.value != 0),
                              'contact %d reverse %d +0x194 %d man %d: dos pick %d end %d, port pick %d end %d' % (contact, rev, j, man, dos, dend, prt, ends.value))

@test
def ai_landing_manoeuvre_pick(rep, rnd, n):
    """Match the post-jump choice on the ground and the narrow-traverse choice."""
    e = gblemu.Emu()
    actor, controller = e.alloc(0x200), e.alloc(0x112)
    e.w32(actor, 1)
    e.w32(actor + 0x20, controller)
    e.w16(actor + 0x14a, 0x201)
    e.w32(actor + 0x1ac, 0xa6e78)
    e.w32(controller + 0xf0, 1)
    e.stub(0x22b50)
    choose = lib('ai').shim_manoeuvre_landing_pick
    choose.argtypes = (ctypes.c_int, ctypes.c_uint) + (ctypes.c_int,) * 3 + (ctypes.c_float,)
    for roll in range(3):
        e.stub(0x4af60, ret=roll)
        e.w8(actor + 0x171, 4)
        for queued in (0, 1):
            for standing in (0, 1):
                for fuel in (0, 5, 6, 1820):
                    e.w32(actor + 0x182, queued)
                    e.w32(actor + 0x78, standing)
                    e.w32(controller + 0xc4, fuel)
                    e.w32(controller + 0xe4, 90 << 16)
                    expected = e.call(0x2cb80, eax=actor)
                    actual = choose(4, roll, queued, fuel, standing, 90)
                    rep.check(actual == expected, (roll, queued, standing, fuel, expected, actual))
    e.stub(0x4af60)
    e.w8(actor + 0x171, 11)   # Its only follow-up is manoeuvre 3.
    for limit in (0, 1, 9, 10, 90, 360):
        e.w32(controller + 0xe4, limit << 16)
        expected = e.call(0x2cb80, eax=actor)
        actual = choose(11, 0, 0, 10, 1, limit)
        rep.check(actual == expected, (limit, expected, actual))


@test
def ai_jump_phases(rep, rnd, n):
    """GBL manoeuvre 9 releases, steers, then brakes its descent at the original speeds."""
    e = gblemu.Emu()
    actor, controller, inputs = (e.alloc(size) for size in (0x200, 0x112, 0x60))
    e.w32(actor + 0x20, controller)
    e.w32(actor + 0x4c, inputs)
    e.w32(NOW, 200)
    for addr in (0x22b50, 0x233f0, 0x2eb60, 0x22ce0, 0x5a8ce, 0x4ae90):
        e.stub(addr)
    e.stub(0x4af60, ret=1)
    I9, I3 = ctypes.c_int32 * 9, ctypes.c_int32 * 3
    run = lib('ai').shim_ai_jump_phase
    run.argtypes = (I9, I3)
    run.restype = None
    cases = [(phase, held, 0, 19999, -899860, 20, 1, blocked, expired)
             for phase in (0, 1) for held in (0, 1) for blocked in (0, 1) for expired in (0, 1)]
    cases.extend((2, held, standing, y, vy, fuel, thrust, 0, 0)
                 for held in (0, 1) for standing in (0, 1) for y in (19999, 20000)
                 for vy in (-1058659, -899860, -899859, -793993, -793992, 0)
                 for fuel in (-2, 0, 20) for thrust in (0, 1))
    for state in cases:
        phase, held, standing, y, velocity, fuel, thrust, blocked, expired = state
        e.w32(actor + 0x17e, phase)
        e.w32(actor + 0x17a, 200 - expired)
        e.w32(actor + 0x172, 0)
        e.w32(actor + 0x54, y)
        e.w32(actor + 0x78, standing)
        e.w32(controller + 0xc4, fuel)
        e.w32(controller + 0xf0, thrust)
        e.w32(controller + 0xfc, velocity)
        e.w8(inputs + 0x1d, held)
        e.stub(0x2dd50, ret=blocked)
        done = e.call(0x2d8c0, eax=actor)
        expected = (e.r32(actor + 0x17e), e.r8(inputs + 0x1d), done)
        actual = I3()
        run(I9(*state), actual)
        rep.check(tuple(actual) == expected, (state, expected, tuple(actual)))


@test
def flank_pick(rep, rnd, n):
    """GBL 0x2e9f0 (manoeuvre 1's slot: the sector of the attacker's bearing off the target's facing - 0x233f0 stubbed with
    the angle - and the counters +0x1a0..+0x1a7: the front case on the attacker's OWN record, the others on the target's)
    vs ai.c flank_pick, random and sector-edge angles, random counters, both rand(2) results. The port had tested the
    front case on the target's counters (one shared set: the player's) and rounded the sector half to even"""
    e = gblemu.Emu(); L = lib('ai')
    I8 = ctypes.c_int * 8
    for case in range(n * 40):
        e.reset_data()
        rel = rnd.choice([rnd.uniform(-180, 180), rnd.randint(-8, 8) * 22.5, rnd.randint(-4, 4) * 45.0, 180.0])
        err = int(round(rel * 65536))
        r2 = rnd.randint(0, 1)
        own = [rnd.choice([0, 0, 1]) for _ in range(8)]
        tgt = [rnd.choice([0, 0, 1, 2]) for _ in range(8)]
        me, t = 3, 7
        u = e.alloc(0x200); tr = e.alloc(0x200)
        e.w32(u + 4, me); e.w16(u + 0x14a, 0x200 | t); e.w32(0x10a390 + 4 * t, tr); e.w32(tr + 0xdc, 0x200 | me)
        for k in range(8): e.w8(u + 0x1a0 + k, own[k]); e.w8(tr + 0x1a0 + k, tgt[k])
        e.stub(0x22b50, ret=0)
        e.stub(0x233f0, ret=err & 0xffffffff)
        e.stub(0x4af60, ret=r2)
        dos = e.call(0x2e9f0, eax=u) & 0xffff
        prt = L.shim_flank_pick(ctypes.c_float(rel), r2, I8(*own), I8(*tgt)) * 2
        rep.check(dos == prt, 'rel %.3f r2 %d own %s tgt %s: dos slot %d port %d' % (rel, r2, own, tgt, dos, prt))

@test
def projectile_step(rep, rnd, n):
    """GBL 0x51728..0x51788 moves three axes using signed 16.16 velocity and integer centimetres."""
    e = gblemu.Emu()
    step = lib('msim').shim_projectile_axis_step
    step.argtypes = (ctypes.c_double, ctypes.c_double, ctypes.c_int, ctypes.POINTER(ctypes.c_double))
    step.restype = ctypes.c_float
    frame = e.alloc(0x88)
    shot = e.alloc(0x58)
    I3 = ctypes.c_int32 * 3
    shot_frame = lib('msim').shim_shot_frame
    shot_frame.argtypes = (ctypes.c_int, ctypes.c_int, I3, I3, I3)
    shot_frame.restype = None
    pos_offsets = (0x46, 0x4a, 0x4e)
    vel_offsets = (0x3a, 0x5a, 0x42)
    e.w32(frame + 0x7e, shot)
    # Slow forward motion with small corrections in opposite directions.
    cases = [(ticks, (10 << 16, -1, 1), (-23, -1, 1)) for ticks in (0, 1, 5, 17, 36)]
    cases += [(ticks, (560201, -145, 224585), (0, 0, 0)) for ticks in (37, 53, 143)]
    # Live PETE frames from DOSBox, with the torpedo initially unguided and then under guidance.
    cases += [(35, (-28880, 8410, 646150), (0, 0, 0)),
              (34, (-7570, 2200, 652940), (-520, 406, -231))]
    for _ in range(n):
        velocities = tuple(rnd.randint(-2000 << 16, 2000 << 16) for _ in range(3))
        accelerations = tuple(rnd.randint(-2 << 16, 2 << 16) for _ in range(3))
        cases.append((rnd.randint(1, 48), velocities, accelerations))
    for ticks, velocities, accelerations in cases:
        e.w32(frame + 0x56, ticks)
        positions = (2000, 10000, -3000) if not any(accelerations) else tuple(rnd.randint(-200000, 200000) for _ in range(3))
        for axis in range(3):
            e.w32(frame + pos_offsets[axis], positions[axis])
            e.w32(frame + vel_offsets[axis], velocities[axis])
            e.w32(shot + 0x18 + 4 * axis, accelerations[axis])
        e.run(0x51728, 0x51788, ebp=frame, esi=frame + 0x46)
        for axis in range(3):
            next_velocity = ctypes.c_double()
            delta = step(velocities[axis] / 65536, accelerations[axis] / 65536, ticks, ctypes.byref(next_velocity))
            want = (e.rs32(frame + pos_offsets[axis]) - positions[axis], e.rs32(frame + vel_offsets[axis]) / 65536)
            got = (delta, next_velocity.value)
            rep.check(got == want, 'ticks %d axis %d: dos %s port %s' % (ticks, axis, want, got))
        if not any(accelerations):
            end = I3()
            shot_frame(22, ticks, I3(*positions), I3(*velocities), end)
            expected = tuple(e.rs32(frame + offset) for offset in pos_offsets)
            rep.check(tuple(end) == expected, f'{ticks}-tick laser step: DOS {expected}, port {tuple(end)}')

    # MARO's large laser projectiles before and after the DOS frame.
    for ticks, start, velocity, expected in (
        (21, (40446, 507, -32448), (-18141480, 358120, 479360), (34632, 621, -32295)),
        (22, (40444, 504, -32451), (-18164440, 318920, 426720), (34346, 611, -32308)),
        (21, (40443, 502, -32454), (-18181800, 288680, 386120), (34616, 594, -32331)),
    ):
        end = I3()
        shot_frame(22, ticks, I3(*start), I3(*velocity), end)
        rep.check(tuple(end) == expected, f'large laser at {start}: DOS {expected}, port {tuple(end)}')


@test
def projectile_pool_order(rep, rnd, n):
    """GBL visits active projectiles in the mission pool's global slot order."""
    e = gblemu.Emu()
    visits = []
    table = 0x1657a8
    slots = (191, 32, 33)
    for index in slots:
        e.w32(table + index * 0x58 + 0x30, 1)
        e.w32(table + index * 0x58 + 0x3c, 1)
    e.w32(TICKS, 1)

    def visit(em):
        index = em.reg('eax')
        visits.append(index)
        if index == 32:
            em.w32(table + index * 0x58 + 0x3c, 0)

    e.stub(0x516b0, visit)
    e.call(0x51660)
    e.call(0x51660)
    I5 = ctypes.c_int32 * 5
    order = lib('msim').shim_projectile_pool_order
    order.argtypes = (I5,)
    actual = I5()
    order(actual)
    rep.check(list(actual) == visits, f'DOS {visits}, port {list(actual)}')

    e.reset_data()
    player, friendly, slot, weapon = (e.alloc(0x200) for _ in range(4))
    e.w32(PLAYER, 0)
    e.w32(0x10a390, player)
    e.w32(0x10a394, friendly)
    e.w32(player + 4, 0)
    e.w32(friendly + 4, 1)
    e.w32(player + 0x48, 1)
    e.w32(friendly + 0x48, 1)
    e.w32(slot + 0x20, 0xffffffff)
    e.w32(weapon + 0x10, 0x7fffffff)
    e.w32(weapon + 0x24, 1)
    for unit in (player, friendly):
        rep.check(e.call(0x53820, eax=unit, edx=weapon, ebx=slot) == 1,
                  'a full pool still completes the weapon release')
    full = (ctypes.c_int32 * 4)()
    lib('msim').shim_full_projectile_pool(full)
    expected = (0, 0, e.r16(0xb6f93), e.r16(0xb6faa))
    rep.check(tuple(full) == expected, f'full pool counters: DOS {expected}, port {tuple(full)}')


@test
def missile_guidance(rep, rnd, n):
    """GBL 0x51cd0 missile and torpedo steering at and beyond the proximity threshold."""
    e = gblemu.Emu()
    e.stub(0x1e350, ret=0, pops=4)
    e.stub(0x3b475, ret=0)
    e.stub(0x3b347, ret=0)
    guidance = lib('msim').shim_missile_guidance
    F3 = ctypes.c_float * 3
    guidance.argtypes = (F3, F3, F3, F3, ctypes.c_int, ctypes.c_int)
    slot, target = e.alloc(0x58), e.alloc(0x5c)
    e.w32(0x10a390 + 4 * 4, target)
    e.w32(slot + 0x34, 4)
    e.w32(slot + 0x38, 0x200)
    cases = [(99, 3, 4), (99, 4, 4), (100, 0, 3), (100, -4, 3), (101, 0, 0)]
    cases += [tuple(rnd.randint(-20000, 20000) for _ in range(3)) for _ in range(n)]
    for i, offset in enumerate(cases):
        ticks = (0, 1, 6, 18, 37, 45)[i % 6]
        e.w32(TICKS, ticks)
        origin = tuple(rnd.randint(-100000, 100000) for _ in range(3))
        centre = tuple(o + d for o, d in zip(origin, offset))
        velocity = [0, 0, 0] if i % 8 == 0 else [rnd.randint(-40 << 16, 40 << 16) for _ in range(3)]
        accel = [rnd.randint(-65536, 65536) for _ in range(3)]
        for torpedo in (0, 1):
            e.w32(slot + 4, torpedo * 0x10)
            e.w32(slot + 0x3c, 0)
            for j in range(3):
                e.w32(slot + 0x0c + 4 * j, velocity[j])
                e.w32(slot + 0x18 + 4 * j, accel[j])
                e.w32(target + 0x50 + 4 * j, centre[j])
            e.call(0x51cd0, eax=slot, edx=origin[0], ebx=origin[1], ecx=origin[2])
            want = (int(bool(e.r8(slot + 0x3d) & 0x80)), tuple(e.rs32(slot + 0x18 + 4 * j) for j in range(3)))
            out = F3(*(a / 65536 for a in accel))
            prox = guidance(F3(*origin), F3(*centre), F3(*(v / 65536 for v in velocity)), out, ticks, torpedo)
            got = (prox, tuple(int(a * 65536) for a in out))
            rep.check(got == want, f'torpedo {torpedo}, ticks {ticks}, offset {offset}: DOS {want}, port {got}')


@test
def ai_follow(rep, rnd, n):
    """GBL 0x2366f resolves a self-follow order and 0x23064 clears idle throttle."""
    e = gblemu.Emu()
    e.stub(0x22080, ret=0)
    run = lib('ai').shim_ai_follow
    i32 = ctypes.c_int32
    run.argtypes = (ctypes.c_int, ctypes.c_int, ctypes.POINTER(i32), ctypes.POINTER(i32))
    unit, inputs, frame = e.alloc(0x200), e.alloc(0x50), e.alloc(0x80)
    e.w32(unit + 4, 4)
    e.w32(unit + 0x4c, inputs)
    e.w32(frame + 0x7a, unit)
    for leader in (0, 1):
        e.stub(0x2b500, ret=4 if leader else 1)
        for reference in (0x2200, 0x2201, 0x2202):
            e.w32(inputs + 8, 65536)
            e.w32(inputs + 12, 4096)
            e.run(0x2366f, 0x236ad, esi=unit, edi=5, ebx=reference)
            state = e.reg('edx') & 0xffff
            if state == 0:
                e.run(0x23064, 0x2307e, ebp=frame)
                e.call(0x227d0, eax=unit)
            want = (state, e.rs32(inputs + 8), e.rs32(inputs + 12))
            throttle, turn = i32(65536), i32(4096)
            got = (run(leader, reference, ctypes.byref(throttle), ctypes.byref(turn)), throttle.value, turn.value)
            rep.check(got == want, f'leader={leader}, ref={reference:#x}: DOS {want}, port {got}')


@test
def pose_eye(rep, rnd, n):
    """PETE DOSBox root and EYEO positions for the Wolf Sub and the player's Executioner."""
    pose = lib('msim').shim_pose_eye
    I3, F3 = ctypes.c_int32 * 3, ctypes.c_float * 3
    pose.argtypes = (ctypes.c_int, ctypes.c_int, I3, ctypes.c_float,
                     ctypes.POINTER(ctypes.c_int32), ctypes.c_int, F3)
    cases = (
        (2, 18470, (4437, 18470, 90977), 160.0,
         (0, 0, 0, 0, 470, -309, 0, 50, 939, 0, -196, 838, 0, -3, 20),
         (5052, 18321, 89289)),
        (1, 721, (4437, 25495, 80977), 0.0,
         (0, 0, 0, 0, 721, 0, 0, 51, 0, -8, 412, 110),
         (4429, 26679, 81087)),
    )
    for unit_class, centre, origin, heading, offsets, want in cases:
        out = F3()
        status = pose(unit_class, centre, I3(*origin), heading,
                      (ctypes.c_int32 * len(offsets))(*offsets), len(offsets) // 3, out)
        rep.check(status == 0 and tuple(out) == want, 'class %d eye: dos %s port %s' % (unit_class, want, tuple(out)))


@test
def pose_weapon_mount(rep, rnd, n):
    """GBL 0x3bfb2 and 0x3be55 compose a POFO below a pitched arm and twisted torso."""
    e = gblemu.Emu()
    I3, I4, I12 = (ctypes.c_int32 * size for size in (3, 4, 12))
    F3, F9 = ctypes.c_float * 3, ctypes.c_float * 9
    mount = lib('msim').shim_pose_weapon_mount
    mount.argtypes = (I4, I3, I12, F3, F9)
    world, local = e.alloc(48), e.alloc(48)
    for i in range(max(n, 20) * 4):
        heading, torso_pitch, twist, gun_pitch = (rnd.randint(-a << 16, a << 16) if i else 0
                                                 for a in (180, 90, 90, 90))
        # The live port stores 16.16 angles in a float. Give both sides the same representable input.
        angles = tuple(round(ctypes.c_float(a / 65536).value * 65536)
                       for a in (heading, torso_pitch, twist, gun_pitch))
        heading, torso_pitch, twist, gun_pitch = angles
        origin = tuple(rnd.randint(-70000, 70000) for _ in range(3))
        offsets = tuple(rnd.randint(-2500, 2500) for _ in range(12))
        e.call(0x3bfb2, stack=(world, 0, heading, 0, *origin, 0))
        nodes = ((0, 0, offsets[:3], 0), (-torso_pitch, twist, offsets[3:6], 1),
                 (-gun_pitch, 0, offsets[6:9], 0), (0, 0, offsets[9:], 0))
        for j, (pitch, yaw, translation, mode) in enumerate(nodes):
            e.call(0x3bfb2, stack=(local, pitch, yaw, 0, *translation, mode))
            e.call(0x3be55, eax=world, edx=local, ecx=world)
            if j == 0:  # the first child has no offset and the root receives the mech centre height.
                e.w32(world + 0x28, e.rs32(world + 0x28) + 900)
        want = tuple(e.rs32(world + 0x24 + axis * 4) for axis in range(3))
        want_rot = tuple(ctypes.c_float(e.rs32(world + j * 4) / (1 << 29)).value for j in range(9))
        pos, rotation = F3(), F9()
        status = mount(I4(*angles), I3(*origin), I12(*offsets), pos, rotation)
        rep.check(status == 0 and tuple(pos) == want and tuple(rotation) == want_rot,
                  f'angles {angles}, DOS {want}, port {tuple(pos)}')


@test
def dos_anim_track(rep, rnd, n):
    """The 0x1ad20 track task carries integer position and key remainders through pauses and loops."""
    e = gblemu.Emu()
    owner, node, track, spec, task = (e.alloc(size) for size in (0xa0, 0x80, 0x28, 0x14, 4))
    e.stub(0x17520)
    e.stub(0x176b0, ret=task)
    e.stub(0x1e6d0)  # World propagation is covered by pose_weapon_mount.
    e.w32(task, track)
    rate = 37
    count = max(n, 80)
    Frame, Result = ctypes.c_int32 * 4, ctypes.c_int32 * 7
    step = lib('msim').shim_dos_anim_track
    step.argtypes = (ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int, ctypes.POINTER(Frame),
                     ctypes.c_int, ctypes.POINTER(Result))
    for loop in (0, 0x2):
        # Walk 0-4, run 5-9. Key 2 can change to the run (continue below its
        # 0x200 marker); key 7 can go back to walk on stop.
        flags = ((1, 0), (0x200 | loop, 1 << 24), (0x40, 1 << 8), (4, 0xffffff00), (0x400, 0),
                 (1, 1), (0x200 | loop, 0), (0x100, 0), (4, 0xffffff01), (0x400, 0))
        keys = (0, 91, -73, -18, 0, 0, -89, 137, -48, 0)
        delta = e.alloc(len(keys) * 4)
        key_data = e.alloc(len(keys) * 8)
        raw_deltas = struct.pack('<10i', *keys)
        raw_keys = b''.join(struct.pack('<2I', *key) for key in flags)
        e.write(delta, raw_deltas)
        e.write(key_data, raw_keys)
        e.write(spec, struct.pack('<5I', 0, len(keys), 1, delta, key_data))
        e.write(track, struct.pack('<10I', spec, node, owner, rate, 0, 0, 0, 1, 0xffffffff, 1))
        e.w32(owner + 0x80, 0)
        e.w32(owner + 0x84, -1)
        e.w32(owner + 0x94, rate)
        e.w32(node + 0x34, 0)
        data = struct.pack('<4i', 1, len(keys), 0, 1) + raw_deltas + raw_keys
        frames = (Frame * count)()
        for i, frame in enumerate(frames):
            band = i % 80
            req = -1 if band < 2 or band >= 63 else 1 if 8 <= band < 43 else 0
            frame[:] = (rnd.choice((0, 3, 4, 7, 27, 41, 130)), req, (0, 1, 3)[req + 1], i % 23 == 21)
        got = (Result * count)()
        if step(data, len(data), rate, frames, count, got) != 0:
            rep.check(False, 'ANIM fixture did not parse')
            continue
        clock = 0
        for i, (ticks, req, gait, held) in enumerate(frames):
            clock += ticks
            if held: e.w8(owner + 0x80, e.r8(owner + 0x80) & ~1)
            e.w32(owner + 0x88, req)
            e.w32(owner + 0x8c, gait)
            e.call(0x1ad20, eax=1, ebx=clock)
            want = (e.r8(owner + 0x80) & 1, e.rs32(track + 0x20), e.rs32(owner + 0x84),
                    e.rs32(track + 0x10), e.rs32(owner + 0x94), e.rs32(track + 0x14), e.rs32(node + 0x34))
            rep.check(tuple(got[i]) == want, f'loop marker {loop}, frame {i}: DOS {want}, port {tuple(got[i])}')


@test
def dos_anim_rotation(rep, rnd, n):
    """The 0x1e390 rotation tasks multiply their joint's Q29 matrix in task order."""
    e = gblemu.Emu()
    node = e.alloc(0x7c)
    e.call(0x3bf51, eax=node + 0xc)
    e.w32(node + 0x78, 128)
    Frame, Result = ctypes.c_int32 * 3, ctypes.c_int32 * 10
    count = max(n, 140) * 3
    frames = (Frame * count)()
    for i, frame in enumerate(frames):
        frame[:] = (i % 17 != 13, rnd.randint(-4 << 16, 4 << 16), rnd.randint(-4 << 16, 4 << 16))
    got = (Result * count)()
    dos_rotate = lib('msim').shim_dos_anim_rotation
    dos_rotate.argtypes = (ctypes.POINTER(Frame), ctypes.c_int, ctypes.POINTER(Result))
    dos_rotate(frames, count, got)
    for i, (active, pitch, yaw) in enumerate(frames):
        if active:
            # Use the same interval as the port. The original staggers
            # intervals across objects through a shared scheduler counter.
            for p, y in ((0, yaw), (pitch, 0)):
                e.w32(0xa5f0c, 128)
                e.call(0x1e390, eax=node, edx=p, ebx=y, stack=(0,))
        want = tuple(e.rs32(node + 0xc + 4*j) for j in range(9)) + (e.r32(node + 0x78),)
        rep.check(tuple(got[i]) == want, f'frame {i}: DOS {want}, port {tuple(got[i])}')


@test
def pool_geometry_radius(rep, rnd, n):
    """GBL 0x51410 loads WTB meshes and 0x389f0 sizes the first selector."""
    e = gblemu.Emu()
    e.stub(0x5a7d8, lambda em: em.alloc(em.reg('eax')))
    e.stub(0x5a7c0)
    I4, F3 = ctypes.c_int32 * 4, ctypes.c_float * 3
    sphere = lib('msim').fx_wtb_sphere
    sphere.argtypes = (ctypes.c_char_p, ctypes.c_size_t, F3, I4)
    flags = ((0, 0, 0), (0x1000, 0, 0x1000), (0, 0x1000, 0x1000),
             (0x1000, 0x2000, 0), (0x2000, 0x1000, 0))
    for case in range(max(n, 20)):
        e.reset_data()
        variant = flags[case % len(flags)]
        scales = tuple(rnd.randint(1, 4) for _ in range(3))
        data = bytearray()
        for i, flag in enumerate(variant):
            # The first fixture resembling BULLET.WTB has a tracer with
            # selector 3 and a single origin point with selector 0.
            if case == 1:
                selector = (3, 0, 5)[i]
                points = ((0, 0, 0),) if i == 1 else ((0, 0, 0), (0, 0, 1000))
            else:
                selector = rnd.randrange(5)
                points = tuple(tuple(rnd.randint(-1000, 1000) for _ in range(3)) for _ in range(3))
            name = bytes(-ch & 0xff for ch in f'OBJECT_{selector}'.encode())
            checksum = sum(sum(point) for point in points) & 0xffffffff
            data.extend(struct.pack('<4sI16sHHI', b'WTBO', checksum, name, len(points), 0, flag))
            for point in points:
                data.extend(struct.pack('<4i', *point, 0))
        data = bytes(data)
        address, cursor = e.alloc(len(data)), e.alloc(4)
        e.write(address, data)
        e.call(0x50e10, eax=scales[0], edx=scales[1], ebx=scales[2])
        e.call(0x50e50, eax=0)
        geom = e.call(0x51410, eax=address, edx=cursor, ebx=len(data))
        got = I4()
        status = sphere(data, len(data), F3(*scales), got)
        want = tuple(e.rs32(geom + off) for off in (0x28, 0x2c, 0x30, 0x40))
        rep.check(status == 0 and tuple(got) == want,
                  f'case {case}, scales {scales}, flags {variant}: DOS {want}, port {tuple(got)}')


@test
def posed_eye_aim(rep, rnd, n):
    """GBL 0x54650 derives launch yaw from an articulated eye's matrix."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    unit, control, eye, local, result = (e.alloc(size) for size in (0x50, 0x30, 0x80, 48, 16))
    e.w32(unit + 0x20, control)
    e.w32(unit + 0x44, eye)
    world = eye + 0x3c
    I4, I5 = ctypes.c_int32 * 4, ctypes.c_int32 * 5
    aim = lib('msim').shim_player_eye_aim
    aim.argtypes = (I5, I4)
    for _ in range(max(n, 20) * 3):
        angles = tuple(rnd.randint(-a * 65536, a * 65536) for a in (180, 12, 30, 90, 60))
        heading, gait, tilt, twist, pitch = angles
        e.call(0x3bfb2, stack=(world, 0, heading, 0, 0, 0, 0, 0))
        e.call(0x3bfb2, stack=(local, gait, 0, 0, 0, 0, 0, 0))
        e.call(0x3be55, eax=world, edx=local, ecx=world)
        e.call(0x3bfb2, stack=(local, -tilt, twist, 0, 0, 0, 0, 1))
        e.call(0x3be55, eax=world, edx=local, ecx=world)
        e.call(0x1e190, eax=eye, edx=result + 4, ebx=result, ecx=result + 8)
        e.w32(control + 0x1c, -pitch)
        e.call(0x54650, eax=unit, edx=result + 4, ebx=result + 8, ecx=result + 12)
        want = tuple(e.rs32(result + i * 4) for i in range(4))
        got = I4()
        aim(I5(*angles), got)
        rep.check(tuple(got) == want, f'angles {angles}: DOS {want}, port {tuple(got)}')


@test
def class2_contact(rep, rnd, n):
    """GBL 0x20320 uses the authored radius, destination, and octagonal fixed-point normal."""
    e = gblemu.Emu()
    contact = lib('msim').shim_class2_contact
    I3, I9 = ctypes.c_int32 * 3, ctypes.c_int32 * 9
    contact.argtypes = (I3, I3, I3, ctypes.c_int, ctypes.c_int, I3, I3, I9)
    own, other = e.alloc(0x200), e.alloc(0x200)
    own_ctl, other_ctl = e.alloc(0x200), e.alloc(0x200)
    dest, found = e.alloc(12), e.alloc(4)
    e.w32(0xa6658, 2)
    e.w32(0x10a390, own)
    e.w32(0x10a394, other)
    e.w32(own_ctl, own)
    e.w32(own + 0x20, own_ctl)
    e.w32(other_ctl, other)
    e.w32(other + 0x20, other_ctl)
    e.w32(other + 4, 7)
    e.w32(other + 0x7c, 0xffffffff)
    centre = (4437, 25000, 90977)
    for j, value in enumerate(centre):
        e.w32(other + 0x50 + 4 * j, value)
    e.w32(own_ctl + 0xec, 715)
    e.w32(other_ctl + 0xec, 15000)
    points = [(4437, 21793, 80977), centre, (4437, 25000, 75262), (4437, 25000, 75263)]
    points += [tuple(c + rnd.randint(-16000, 16000) for c in centre) for _ in range(n)]
    for index, after in enumerate(points):
        # Approach and departure have the same result when the destination is inside.
        before = (after[0], after[1] + 1, after[2])
        attempted = (0, -468556, 0) if index == 0 else tuple(rnd.randint(-3000000, 3000000) for _ in range(3))
        other_v = (0, 0, 0) if index == 0 else tuple(rnd.randint(-3000000, 3000000) for _ in range(3))
        for j, value in enumerate(after):
            e.w32(dest + 4 * j, value)
            e.w32(own_ctl + 0x104 + 4 * j, attempted[j])
            e.w32(other_ctl + 0x104 + 4 * j, other_v[j])
        dos_hit = e.call(0x20320, eax=own_ctl, edx=dest, ebx=dest + 4, ecx=dest + 8, stack=(found,))
        dos_state = tuple(e.rs32(base + 4 * j) for base in (0xa5efc, dest, own_ctl + 0xf8)
                          for j in range(3)) if dos_hit else ()
        state = I9()
        hit = contact(I3(*before), I3(*after), I3(*centre), 715, 15000, I3(*attempted), I3(*other_v), state)
        port_state = tuple(state) if hit else ()
        rep.check((hit, port_state) == (dos_hit, dos_state),
                  'destination %s: dos %s/%s port %s/%s' % (after, dos_hit, dos_state, hit, port_state))

    # Move the other unit first and end exactly on the shared contact surface.
    e.w32(0x10a390, other)
    e.w32(0x10a394, own)
    e.w32(own + 4, 1)
    e.w32(other + 4, 0)
    e.w32(own_ctl + 0xec, 5000)
    e.w32(other_ctl + 0xec, 5000)
    reciprocal = lib('msim').shim_reciprocal_flight_contact
    reciprocal.argtypes = (ctypes.c_int, I3, I3)
    other_v = (22461, 14004, -148320)
    for partner in (-1, 1):
        e.w32(other + 0x7c, partner)
        for axis, value in enumerate((0, 15000, 0)):
            e.w32(other + 0x50 + 4 * axis, value)
            e.w32(other_ctl + 0x104 + 4 * axis, other_v[axis])
            e.w32(own_ctl + 0x104 + 4 * axis, 0)
            e.w32(dest + 4 * axis, (0, 25000, 0)[axis])
        dos_hit = e.call(0x20320, eax=own_ctl, edx=dest, ebx=dest + 4, ecx=dest + 8, stack=(found,))
        actual = I3()
        port_hit = reciprocal(partner, I3(*other_v), actual) >= 0
        rep.check(port_hit == bool(dos_hit) and (not dos_hit or tuple(actual) == other_v),
                  ('reciprocal contact', partner, dos_hit, port_hit, tuple(actual)))


def load_target_geometry_tables(e):
    # Recreate the x87 tables from 0x3b522's constants. Unicorn rounds the
    # transcendental results to single precision before the integer stores.
    sin_step, sin_scale, atan_step, atan_scale = struct.unpack('<4d', e.read(0xa1044, 32))
    for index in range(256):
        e.w32(0x10fb44 + 4 * index, int(math.sin(index * sin_step) * sin_scale))
        e.w32(0x10ff4c + 4 * index, int(math.atan(index * atan_step) * atan_scale))


@test
def collision_lods(rep, rnd, n):
    """GBL 0x37fa0 selects collision geometry from the camera and whole-centimetre unit centres."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    e.stub(0x37a80, ret=1)  # All representations can be loaded.
    camera, player = e.alloc(0xc0), e.alloc(0x100)
    units = [e.alloc(0x100) for _ in range(24)]
    e.w32(0xa795c, camera)
    e.w32(PLAYER, 0)
    e.w32(0x10a390, player)
    for i, unit in enumerate(units, 1):
        e.w32(0x10a390 + 4 * i, unit)
    calc = lib('msim').shim_collision_lods
    I3 = ctypes.c_int32 * 3
    calc.argtypes = (ctypes.c_int, ctypes.c_int32, I3, ctypes.POINTER(I3),
                     ctypes.POINTER(ctypes.c_ubyte), ctypes.POINTER(ctypes.c_int32), ctypes.POINTER(ctypes.c_ubyte))
    calc.restype = None
    for case in range(n * 4):
        scale = rnd.choice((32768, 65536, 131072, 209715, rnd.randint(32768, 0x100000)))
        point = tuple(rnd.randint(-1000000, 1000000) for _ in range(3))
        e.w32(camera + 0xb8, scale)
        for axis, value in enumerate(point):
            e.w32(camera + 4 * axis, value)
        satellite = case % 2 == 1
        # The overhead draw at 0x11a68 temporarily sets view mode 6. The
        # player enters the ranking and competes for the detailed hulls.
        e.stub(0x39ec0, ret=6 if satellite else 0)
        player_pos = I3(point[0] + rnd.randint(-600, 600), point[1] - rnd.randint(1200, 150000),
                        point[2] + rnd.randint(-600, 600))
        for axis, value in enumerate(player_pos):
            e.w32(player + 0x50 + 4 * axis, value)
        e.w32(player + 0x1c, 0xff)
        count = rnd.randint(0, len(units))
        e.w32(0xa6658, count + 1)
        positions = (I3 * count)()
        dead = (ctypes.c_ubyte * count)()
        for i, unit in enumerate(units[:count]):
            if case % 3 == 0:
                edge = (scale * rnd.choice((3600, 8500, 22500)) + 32768) >> 16
                delta = (edge + rnd.randint(-3, 3), rnd.randint(-30, 30), rnd.randint(-500, 500))
            else:
                delta = (rnd.randint(-200000, 200000), rnd.randint(-10000, 10000), rnd.randint(-200000, 200000))
            for axis, (origin, shift) in enumerate(zip(point, delta)):
                positions[i][axis] = origin + shift
                e.w32(unit + 0x50 + 4 * axis, positions[i][axis])
            dead[i] = rnd.randrange(10) == 0
            e.w16(unit + 0x14, dead[i] * 2)
            e.w32(unit + 0x1c, 0xff)
        e.call(0x37fa0)
        actual = (ctypes.c_ubyte * (count + 1))()
        calc(count, scale, I3(*point), positions, dead, player_pos if satellite else None, actual)
        want_player = e.r32(player + 0x1c)
        rep.check(actual[count] == want_player,
                  f'case {case}, satellite {satellite}, player {tuple(player_pos)}: DOS {want_player}, port {actual[count]}')
        for i, unit in enumerate(units[:count]):
            original = e.r32(unit + 0x1c)
            rep.check(actual[i] == original,
                      f'case {case}, scale {scale}, camera {point}, unit {tuple(positions[i])}: DOS {original}, port {actual[i]}')


@test
def target_geometry(rep, rnd, n):
    """DOS AI forms bearing, elevation, and ranges from the same fixed-point angles."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    calc = lib('msim').shim_target_geometry
    I4 = ctypes.c_int32 * 4
    calc.argtypes = (ctypes.c_int32,) * 3 + (I4,)
    calc.restype = None
    bearing, pitch, planar, slant = (e.alloc(4) for _ in range(4))
    offsets = [(0, 0, 0), (0, 25000, 0), (0, -1000, 0), (0, 100, 10000),
               (0, -6530, -10000), (10000, 0, 0), (-12000, 10000, 12000), (1, 65536, 0)]
    offsets += [tuple(rnd.randint(-400000, 400000) for _ in range(3)) for _ in range(n * 10)]
    for x, y, z in offsets:
        e.call(0x2aee0, eax=x, edx=y, ebx=z, ecx=bearing, stack=(slant, planar, pitch))
        expected = tuple(e.rs32(p) for p in (bearing, pitch, planar, slant))
        out = I4()
        calc(x, y, z, out)
        rep.check(tuple(out) == expected, f'offset {(x, y, z)}: DOS {expected}, port {tuple(out)}')


@test
def inspect_unit(rep, rnd, n):
    """DOS validates a selected unit before checking the inspection flag or range."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    player, unit, controller, controls = (e.alloc(size) for size in (0x200, 0x200, 0x160, 0x80))
    e.stub(0x1e150, ret=1)
    e.w32(PLAYER, 0)
    e.w32(0xa6658, 2)
    e.w32(0x10a390, player)
    e.w32(0x10a394, unit)
    e.w32(player + 0x4c, controls)
    e.w32(unit + 4, 1)
    e.w32(unit + 0x20, controller)
    e.w32(unit + 0x40, 1)
    e.w32(controller + 0xec, 450)
    inspect = lib('msim').shim_inspect_unit
    inspect.argtypes = (ctypes.c_int32, ctypes.c_int32, ctypes.c_int, ctypes.POINTER(ctypes.c_ubyte))
    offsets = [(50, 0), (20449, 0), (20450, 0), (0, 20451), (12323, -15200)]
    for x, z in offsets:
        for destroyed in (0, 1):
            for was_inspected in (0, 1):
                flags = 0x400 | destroyed * 2 | was_inspected * 0x20
                e.w16(unit + 0x14, flags)
                e.w32(unit + 0x50, x)
                e.w32(unit + 0x58, z)
                e.w32(player + 0xdc, 0x201)
                e.w8(controls + 0x3a, 1)
                e.w32(0xa671c, 0)
                e.call(0x2a9f0, eax=player)
                expected = (e.r32(0xa671c), bool(e.r16(unit + 0x14) & 0x20))
                inspected = ctypes.c_ubyte(was_inspected)
                actual = (inspect(x, z, destroyed, ctypes.byref(inspected)), bool(inspected.value))
                rep.check(actual == expected, f'offset {(x, z)}, flags {flags:#x}: DOS {expected}, port {actual}')


@test
def move_extension(rep, rnd, n):
    """DOS 0x20042 extends moving collision probes along fixed-point directions."""
    e = gblemu.Emu()
    frame, controller = e.alloc(0x200) + 0x50, e.alloc(0x200)
    I3 = ctypes.c_int32 * 3
    calc = lib('msim').shim_move_extension
    calc.argtypes = (I3, ctypes.c_int32, ctypes.c_int32, I3)
    calc.restype = None
    cases = [(453, -10970, 958), (0, -10970, 0), (178, 10970, 343), (-1, 0, 1)]
    cases += [tuple(rnd.randint(-16000, 16000) for _ in range(3)) for _ in range(n)]
    for dx, dy, dz in cases:
        height, radius = rnd.randrange(500, 25000), rnd.randrange(450, 15001)
        for off, v in ((0x4e, dx), (0x4a, dy), (0x46, dz), (0x52, 0), (0x56, 0)):
            e.w32(frame + off, v)
        e.w32(controller + 0xd0, height)
        e.w32(controller + 0xec, radius)
        e.run(0x20042, 0x200ab, ebp=frame, esi=controller, edi=0)
        expected = tuple(e.rs32(frame - 0x3a + off) for off in (12, 16, 20))
        actual = I3()
        calc(I3(dx, dy, dz), height, radius, actual)
        rep.check(tuple(actual) == expected, f'offset {(dx, dy, dz)}: DOS {expected}, port {tuple(actual)}')


@test
def ai_missile_lock(rep, rnd, n):
    """Both controllers use the DOS range, angular window, and whole frame ticks."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    control, source, slot = (e.alloc(0x200) for _ in range(3))
    bearing, pitch, planar, slant = (e.alloc(4) for _ in range(4))
    e.w32(control, source)
    e.w32(control + 0x54, slot)
    e.w32(source + 0xdc, 0x400)  # valid, without a unit's NARC shortcut
    I3 = ctypes.c_int32 * 3
    calc = lib('msim').shim_ai_missile_lock
    calc.argtypes = (I3, ctypes.c_int32, ctypes.c_int32, ctypes.c_int, ctypes.POINTER(ctypes.c_int32))
    player_lock = lib('msim').shim_player_lock
    player_lock.argtypes = (ctypes.c_int, ctypes.c_int, I3, ctypes.c_float, ctypes.c_float, ctypes.c_int, ctypes.POINTER(ctypes.c_int32))
    offsets = [(0, 0, z) for z in (7499, 7500, 7501, 40000, 100099, 100100, 100101)]
    offsets += [tuple(rnd.randint(-70000, 70000) for _ in range(3)) for _ in range(n)]
    for x, y, z in offsets:
        e.call(0x2aee0, eax=x, edx=y, ebx=z, ecx=bearing, stack=(slant, planar, pitch))
        direction, elevation = e.rs32(bearing), e.rs32(pitch)
        for yaw_offset, pitch_offset in ((0, 0), (16 << 16, 0), (-(16 << 16) + 1, 0),
                                          ((16 << 16) - 1, 0), (0, -(16 << 16)), (0, (16 << 16) - 1)):
            yaw = (direction + yaw_offset) % (360 << 16)
            aim_pitch = elevation + pitch_offset
            for addr, val in zip((0xc8, 0xcc, 0xd0, 0xd4, 0xd8, 0x60), (x, y, z, direction, -elevation, yaw)):
                e.w32(source + addr, val)
            timer, ticks = rnd.choice((-1, 0, 4, 364)), rnd.randrange(0, 66)
            e.w32(control + 0x1c, aim_pitch)
            e.w16(control + 0x110, 0x8040 if timer >= 0 else 0)
            e.w32(control + 0x8c, max(0, timer))
            e.w32(TICKS, ticks)
            e.call(0x54160, eax=control)
            expected = (e.r16(control + 0x110), e.rs32(control + 0x8c))
            out = ctypes.c_int32(timer)
            actual = (calc(I3(x, y, z), yaw, aim_pitch, ticks, ctypes.byref(out)), out.value)
            rep.check(actual == expected, f'offset {(x, y, z)}, angles {(yaw_offset, pitch_offset)}: DOS {expected}, port {actual}')
            # The front end supplies its view angles as float degrees.
            player_yaw = ctypes.c_float(yaw / 65536.0).value
            player_pitch = ctypes.c_float(aim_pitch / 65536.0).value
            e.w32(source + 0x60, round(player_yaw * 65536) % (360 << 16))
            e.w32(control + 0x1c, round(player_pitch * 65536))
            e.w16(control + 0x110, 0x8040 if timer >= 0 else 0)
            e.w32(control + 0x8c, max(0, timer))
            e.call(0x54160, eax=control)
            expected = (e.r16(control + 0x110), e.rs32(control + 0x8c))
            out = ctypes.c_int32(timer)
            actual = (player_lock(0, 0, I3(x, y, z), player_yaw, player_pitch, ticks, ctypes.byref(out)), out.value)
            rep.check(actual == expected, f'player offset {(x, y, z)}, aim {(player_yaw, player_pitch)}: DOS {expected}, port {actual}')


@test
def ai_selected_missile_lock(rep, rnd, n):
    """Compare the lock bit and random draw when the AI selects a weapon."""
    e = gblemu.Emu()
    frame = e.alloc(0x40) + 0x30
    actor, controller = e.alloc(0x200), e.alloc(0x140)
    e.w32(actor + 0x20, controller)
    e.w16(actor + 0x14a, 0x201)  # A non-player target, so no radio call.
    calc = lib('msim').shim_ai_selected_missile_lock
    calc.argtypes = (ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_uint32))
    for weapon in range(35):
        e.w32(frame - 0x10, weapon)
        for skill in range(7):
            e.w8(actor + 0x154, max(1, skill) + 1)
            for seed in (0, 1, rnd.getrandbits(32)):
                dos_rng = seed

                def roll(em):
                    nonlocal dos_rng
                    dos_rng = (dos_rng * 1103515245 + 12345) & 0xffffffff
                    return ((dos_rng >> 16) & 32767) % em.reg('eax')

                e.stub(0x4af60, roll)
                e.w16(controller + 0x110, 0)
                e.run(0x2ee1a, 0x2ee75, ebx=controller, ecx=actor, ebp=frame)
                expected = bool(e.r16(controller + 0x110) & 0x80), dos_rng
                port_rng = ctypes.c_uint32(seed)
                locked = calc(weapon, skill, ctypes.byref(port_rng))
                actual = bool(locked), port_rng.value
                rep.check(actual == expected, f'weapon {weapon} skill {skill}: DOS {expected}, port {actual}')


@test
def ai_fire_deadline(rep, rnd, n):
    """The controller waits for the whole-tick firing deadline even on long frames."""
    e = gblemu.Emu()
    actor, inputs = e.alloc(0x200), e.alloc(0x50)
    deadline_at = actor + 0x156
    e.w32(actor + 0x4c, inputs)
    e.w8(actor + 0x154, 5)
    e.stub(0x22c70, lambda em: 0)
    e.stub(0x22ca0, lambda em: 0)
    calc = lib('ai').shim_ai_fire_deadline
    calc.argtypes = (ctypes.c_int32, ctypes.c_int32, ctypes.c_float, ctypes.c_uint)
    for _ in range(n):
        now, dt, roll = rnd.randrange(1, 100000), rnd.randrange(1, 80) / 182.0, rnd.randrange(5)
        for deadline in (now - 1, now, now + 1, now + 18):
            e.w32(NOW, now)
            e.w32(deadline_at, deadline)
            e.stub(0x4af60, lambda em: roll)
            e.call(0x2eb60, eax=actor, edx=10 << 16)
            expected = e.r32(deadline_at)
            actual = calc(now, deadline, dt, roll)
            rep.check(actual == expected, f'clock {now}, deadline {deadline}: DOS {expected}, port {actual}')


@test
def ai_aim_inputs(rep, rnd, n):
    """The firing controller writes quantized yaw and pitch angles."""
    e = gblemu.Emu()
    unit, inputs = e.alloc(0x200), e.alloc(0x50)
    e.w32(unit + 0x4c, inputs)
    e.w32(unit + 0x156, 2)
    e.w32(NOW, 1)
    I2 = ctypes.c_int32 * 2
    aim = lib('ai').shim_ai_aim
    aim.argtypes = (ctypes.c_int32, ctypes.c_int32, I2)
    aim.restype = None
    cases = [(yaw, pitch) for yaw in (-0xb40000, -0x2d00, -1, 0, 1, 0x2d00, 0xb40000)
             for pitch in (-0x400000, -0xf00, -1, 0, 1, 0xf00, 0x400000)]
    cases.extend((rnd.randint(-0xb40000, 0xb40000), rnd.randint(-0x5a0000, 0x5a0000)) for _ in range(n))
    for yaw, pitch in cases:
        e.w32(unit + 0xd8, pitch)
        e.call(0x2eb60, eax=unit, edx=yaw)
        expected = (e.rs32(inputs + 4), -e.rs32(inputs))
        out = I2()
        aim(yaw, pitch, out)
        rep.check(tuple(out) == expected, f'angles {(yaw, pitch)}: DOS {expected}, port {tuple(out)}')


@test
def attack_open(rep, rnd, n):
    """GBL enters the opening manoeuvre before it changes controls or requests fire."""
    e = gblemu.Emu()
    unit, inputs, control = e.alloc(0x200), e.alloc(0x60), e.alloc(0x100)
    e.w32(unit + 0x20, control)
    e.w32(unit + 0x4c, inputs)
    e.w8(unit + 0x170, 0xff)
    e.w32(inputs + 8, 512)
    e.w32(inputs + 12, 100 * 65536)
    calls = []
    for address in (0x2cb80, 0x2ced0, 0x2d4e0, 0x2eb60):
        e.stub(address, lambda em, addr=address: calls.append(addr) or 0)
    e.call(0x2c590, eax=unit)
    I3 = ctypes.c_int32 * 3
    open_attack = lib('ai').shim_attack_open
    open_attack.argtypes = (I3,)
    out = I3()
    actual = (open_attack(out), *out)
    expected = (e.r8(unit + 0x170), e.r32(inputs + 8), e.r32(inputs + 12), e.r8(inputs + 0x25))
    rep.check(actual == expected and calls == [0x2cb80, 0x2ced0],
              f'DOS {expected}, calls {calls}, port {actual}')

    e.stubs.pop(0x2ced0, None)
    e.stub(0x22b50)
    e.stub(0x23420)
    e.stub(0x236d0)
    I8 = ctypes.c_int32 * 8
    attack_exit = lib('ai').shim_attack_exit
    attack_exit.argtypes = (ctypes.c_int, I8)
    for manoeuvre in (0, 1, 4, 5, 7, 8, 10, 11, 12):
        e.w16(unit + 0x146, 3)
        e.w8(unit + 0x170, manoeuvre)
        e.w8(unit + 0x171, 0xff)
        e.w32(inputs, 12 << 16)
        e.w32(inputs + 4, 30 << 16)
        e.w32(inputs + 12, 100 << 16)
        e.w8(inputs + 0x1d, 1)
        e.w8(inputs + 0x25, 1)
        e.w8(inputs + 0x2f, int(manoeuvre in (8, 10)))
        e.call(0x22d90, eax=unit)
        expected = (e.r8(unit + 0x170), e.r8(unit + 0x171),
                    e.rs32(inputs + 12), e.r8(inputs + 0x25),
                    e.rs32(inputs + 4), e.rs32(inputs), e.r8(inputs + 0x1d),
                    e.r8(inputs + 0x2f))
        out = I8()
        attack_exit(manoeuvre, out)
        rep.check(tuple(out) == expected, f'exit from manoeuvre {manoeuvre}: DOS {expected}, port {tuple(out)}')


@test
def attack_finish(rep, rnd, n):
    """The approach handler issues its controls before the absolute deadline ends it."""
    e = gblemu.Emu()
    unit, inputs, control = e.alloc(0x200), e.alloc(0x60), e.alloc(0x100)
    e.w32(unit + 0x20, control)
    e.w32(unit + 0x4c, inputs)
    e.w32(unit + 0x1a8, 15000)
    for address in (0x2ddc0, 0x22b50, 0x2de80, 0x2eb60, 0x2e600):
        e.stub(address)
    I4 = ctypes.c_int32 * 4
    finish = lib('ai').shim_attack_finish
    finish.argtypes = (ctypes.c_int32,) * 5 + (I4,)
    for deadline in (0, 799, 800, 801):
        for distance in (4000, 10000, 17000, 50000):
            for degrees in (-63, -24, 0, 18, 80):
                now, bearing, turn = 800, degrees << 16, -230 << 16
                e.w32(0xa5c44, now)
                e.w8(unit + 0x170, 0)
                e.w32(unit + 0x172, 0)
                e.w32(unit + 0x176, deadline)
                e.w32(unit + 0xc0, distance)
                e.w32(unit + 0xd4, bearing)
                e.w32(inputs + 8, 256)
                e.w32(inputs + 12, turn)
                e.call(0x2c590, eax=unit)
                expected = (0, e.r8(unit + 0x170), e.r32(inputs + 8), e.rs32(inputs + 12))
                result = I4()
                finish(now, deadline, distance, bearing, turn, result)
                rep.check(tuple(result)[:3] == expected[:3] and abs(result[3] - expected[3]) <= 8,
                          f'deadline {deadline}, distance {distance}, bearing {degrees}: DOS {expected}, port {tuple(result)}')


@test
def ai_rule_stack(rep, rnd, n):
    """An accepted rule transition clears the saved state before the next mission order."""
    e = gblemu.Emu()
    unit = e.alloc(0x200)
    e.stub(0x23580, lambda em: int(em.reg('edx') in (2, 3)))
    e.stub(0x22d90)
    e.stub(0x22080)
    e.stub(0x22ef0, lambda em: em.w16(unit + 0x146, em.reg('edx')))
    e.stub(0x21ce0)
    step = lib('ai').shim_ai_rule_stack
    step.argtypes = (ctypes.c_int,) * 3
    for depth in (0, 1):
        for action, entry in enumerate((0x229b0, 0x229c0, 0x229e0)):
            for next_state in (2, 3, 7):
                e.w16(unit + 0x13c, depth)
                e.w16(unit + 0x146, 2)
                e.call(entry, eax=unit)
                e.call(0x235e0, eax=unit, edx=next_state, ecx=0)
                expected = e.r16(unit + 0x146) << 8 | e.r16(unit + 0x13c)
                actual = step(depth, action, next_state)
                rep.check(actual == expected, f'depth {depth}, action {action}, next {next_state}: DOS {expected:#x}, port {actual:#x}')

    def enter(em):
        em.w16(unit + 0x146, em.reg('edx'))
        em.w16(unit + 0x14a, em.reg('ebx'))

    e.stub(0x22ef0, enter)
    A5, A6 = ctypes.c_int32 * 5, ctypes.c_int32 * 6
    pop = lib('ai').shim_ai_pop
    pop.argtypes = (A5, A5, ctypes.c_int, A6)
    orders = ((2, 0x200, (2, -1, 0, 1, 0)),
              (3, 0x202, (3, 1, 0, 1, 0)),
              (7, 0x412, (7, -2, 0x40012, 0, 0)),
              (8, 0x108, (8, -2, 0x10008, 0, 1)))
    e.stub(0x23580, ret=1)
    for index, (state, target, first) in enumerate(orders):
        state2, target2, second = orders[(index + 1) % len(orders)]
        for push_twice in (False, True):
            e.w16(unit + 0x13c, 0)
            e.w16(unit + 0x146, state)
            e.w16(unit + 0x14a, target)
            e.call(0x229e0, eax=unit)
            if push_twice:
                e.w16(unit + 0x146, state2)
                e.w16(unit + 0x14a, target2)
                e.call(0x229e0, eax=unit)
            e.w16(unit + 0x146, 3)
            e.w16(unit + 0x14a, 0x233)
            dos = e.call(0x22a40, eax=unit)
            saved_state, saved_target, restored = orders[(index + int(push_twice)) % len(orders)]
            expected = (saved_state, saved_target, 0)
            actual = (e.r16(unit + 0x146), e.r16(unit + 0x14a), e.r16(unit + 0x13c))
            out = A6()
            result = pop(A5(*first), A5(*second), push_twice, out)
            rep.check(actual == expected and result == dos and tuple(out) == (*restored, 0),
                      f'pop after {index} and optional second push {push_twice}: DOS {actual}, port {tuple(out)}')


@test
def startup_random_table(rep, rnd, n):
    """The DOS startup calls share the seeded 127-entry table and wrap its cursor."""
    e = gblemu.Emu()
    e.call(0x4aed0)
    limits = [364, 10, 10, 364, 10, 364, 10, 364, 364, 364, 364]
    limits.extend(rnd.choice((1, 2, 5, 10, 364, 32768)) for _ in range(254 + n))
    array = ctypes.c_uint * len(limits)
    roll = lib('msim').shim_boot_rolls
    roll.argtypes = (array, array, ctypes.c_int)
    roll.restype = None
    actual = array()
    roll(array(*limits), actual, len(limits))
    for i, (modulus, draw) in enumerate(zip(limits, actual)):
        expected = e.call(0x4af60, eax=modulus, edx=0)
        rep.check(draw == expected, f'call {i}, modulus {modulus}: DOS {expected}, port {draw}')


@test
def ordered_target(rep, rnd, n):
    """Player and mission assignments take precedence over nearby alternatives."""
    select = lib('msim').shim_ordered_target
    select.argtypes = (ctypes.c_int,) * 3
    for order, target, destroyed, expected in ((0, -1, 0, 1), (2, 2, 0, 2), (2, 2, 1, -2), (2, -1, 0, -2), (2, 3, 0, -2)):
        actual = select(order, target, destroyed)
        rep.check(actual == expected, f'order {order}, target {target}, destroyed {destroyed}: expected {expected}, port {actual}')
    for destroyed, expected in ((0, 2), (1, -2)):
        actual = select(-1, 2, destroyed)
        rep.check(actual == expected, f'mission assignment, destroyed {destroyed}: expected {expected}, port {actual}')


@test
def ai_sighting(rep, rnd, n):
    """Condition 7 can select BRAN's invisible turret root, including while it is held."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    units = [e.alloc(0x200) for _ in range(4)]
    root = e.alloc(0x90)
    for slot, (unit, group, alliance, x, z) in enumerate(zip(units, (0, 1, 2, 1), (0, 1, 0, 1),
                                                           (-26045, -22261, -17000, 0), (4900, 8736, 8160, 0))):
        e.w32(0x10a390 + slot * 4, unit)
        e.w32(unit + 4, slot)
        e.w32(unit + 8, group)
        e.w32(unit + 0x40, root)
        e.w32(unit + 0x50, x)
        e.w32(unit + 0x58, z)
        e.w8(0x10ced9 + 0x26 * group, alliance)
    e.w32(PLAYER, 0)
    e.w32(0xa6658, len(units))
    e.w32(0xe5944, 0)
    e.w32(0xa62d0, 1)
    e.w32(0xa6720, 0)
    e.stub(0x1e150, ret=1)

    def roster(em):
        out = em.reg('edx')
        em.w32(out, units[1])
        em.w32(out + 4, units[3])
        return 2

    e.stub(0x24270, roster)
    select = lib('msim').shim_sighting
    select.argtypes = (ctypes.c_int,) * 5
    offsets = [(-17000, 8160), (-22261, 3736)]
    offsets.extend((-22261 + rnd.randrange(-8000, 8001), 8736 + rnd.randrange(-8000, 8001)) for _ in range(n))
    e.w16(units[3] + 0x14a, 0x202)
    for x, z in offsets:
        e.w32(units[2] + 0x50, x)
        e.w32(units[2] + 0x58, z)
        for groupmate, (state, flags) in enumerate(((0, 0x400), (2, 0x400), (2, 0x410))):
            e.w16(units[3] + 0x146, state)
            e.w16(units[3] + 0x14, flags)
            for destroyed, radius in ((0, 25000), (0, 5300), (1, 25000)):
                e.w16(units[2] + 0x14, 0xc10 | (4 if destroyed else 0))
                e.w32(units[1] + 0x15e, radius)
                dos = e.call(0x226d0, eax=units[1], edx=0x4201, ebx=-1) & 0xffff
                expected = dos & 0xff if dos & 0x200 else -1
                actual = select(x, z, destroyed, radius, groupmate)
                rep.check(actual == expected, f'turret at {(x, z)}, destroyed {destroyed}, radius {radius}, groupmate {groupmate}: DOS {expected}, port {actual}')


@test
def objective_range(rep, rnd, n):
    """GBL 0x16280 measures mission reach from the unit object centre in 3D."""
    e = gblemu.Emu()
    leader, target, ref = e.alloc(0x200), e.alloc(0x200), e.alloc(2)
    nav, roster, table = 0x10a480, 0x10a390, 0x10cecc
    e.w32(PLAYER, 0)
    e.w32(roster, leader)
    e.w32(roster + 4, target)
    e.w32(table, 0)
    e.w32(table + 0x26, 0)
    e.stub(0x41740, pops=4)
    point = (0, 0, 0)

    def thing_centre(em):
        for register, axis in (('edx', 0), ('ebx', 1), ('ecx', 2)):
            em.w32(em.reg(register), point[axis])

    e.stub(0x37210, thing_centre)
    I3 = ctypes.c_int32 * 3
    reach = lib('msim').shim_objective_range
    reach.argtypes = (ctypes.c_int, ctypes.c_int, I3, I3, ctypes.c_int, ctypes.c_int, ctypes.c_int)
    start = (1635, 850, -7881)
    for axis, coordinate in enumerate(start):
        e.w32(leader + 0x50 + 4 * axis, coordinate)
    for side in (0, 1):
        for kind in (1, 2, 4):
            e.w16(ref, kind << 8 | (kind == 2))
            cases = [((0, height, 0), radius) for radius in (0, 3000, 20000)
                     for height in (radius or 20000, (radius or 20000) + 1, -(radius or 20000))]
            cases += [((12000, 16000, z), 20000) for z in (0, 1, -1)]
            cases.extend((tuple(rnd.randint(-22000, 22000) for _ in range(3)), rnd.choice((0, 3000, 20000)))
                         for _ in range(n))
            for delta, radius in cases:
                point = tuple(a + b for a, b in zip(start, delta))
                for axis, coordinate in enumerate(point):
                    e.w32(target + 0x50 + 4 * axis, coordinate)
                    e.w32(nav + 0x18 + 4 * axis, coordinate)
                e.w32(nav + 0x10, radius)
                for shown, online in ((0, 1), (1, 0), (1, 1)):
                    e.w32(nav, shown)
                    e.w16(nav + 0x24, 0)
                    e.w16(leader + 0x14, 0x2000 if online else 0)
                    e.w32(PLAYER, side + 1 if side else 0)
                    dos = e.call(0x16280, eax=ref, edx=side)
                    expected = dos | (2 if e.r16(nav + 0x24) & 0x20 else 0)
                    port = reach(side, kind, I3(*start), I3(*point), radius, shown, online)
                    rep.check(port == expected, f'leader table {side} target {kind}, delta {delta}, radius {radius}: DOS {expected}, port {port}')


@test
def ordered_structure(rep, rnd, n):
    """DOS dispatches Attack and Defend with a structure target, and the port aims or patrols there."""
    e = gblemu.Emu()
    player = e.alloc(0x100)
    e.w32(PLAYER, 0)
    e.w32(0x10a390, player)
    e.w32(player + 0xdc, 0x400)
    e.stub(0x23a80, ret=1)
    e.stub(0x42da0)
    calls = []
    e.stub(0x23af0, lambda em: calls.append((em.reg('ebx'), em.reg('ecx'))) or 0)
    output = ctypes.c_int * 4
    command = lib('msim').shim_order_thing
    command.argtypes = (ctypes.c_int, ctypes.c_int, ctypes.c_int, output)
    for order, expected in ((2, (-3, 1200, 300, 7000)), (7, (4, -23800, 0, 7000))):
        calls.clear()
        dos = e.call(0x23c40, eax=1, edx=order)
        rep.check(dos == 1 and calls == [(order, 0x400)], f'DOS order {order}: returned {dos}, dispatched {calls}')
        result = output()
        actual = command(order, 100, 0, result)
        rep.check(actual == dos and tuple(result) == expected, f'order {order}: returned {actual}, result {tuple(result)}')
        for hp, hidden in ((0, 0), (100, 1)):
            rep.check(not command(order, hp, hidden, result), f'order {order}: accepted unavailable target ({hp}, {hidden})')


@test
def volley_warning_roll(rep, rnd, n):
    """The AI's volley start rolls before checking its weapon or target type."""
    e = gblemu.Emu()
    controller, shooter, mate, slot = (e.alloc(size) for size in (0x200, 0x200, 0x200, 0x68))
    e.w32(controller, shooter)
    e.w32(shooter + 0x10, 2)
    e.w32(0x10a390 + 4 * 2, mate)
    e.stub(0x2e6d0, ret=0)
    launch = lib('msim').shim_volley_warning_roll
    launch.argtypes = (ctypes.c_int,) * 4 + (ctypes.c_uint,)
    launch.restype = ctypes.c_uint
    for level in (1, 2, 3, 8):
        for weapon in (0, 20, 21, 22, 32):
            for dos_target, target in ((0x200, -1), (0x202, 1), (0x411, -2)):
                for started in (0, 1):
                    seed = expected = rnd.getrandbits(32)

                    def roll(em):
                        nonlocal expected
                        expected = (expected * 1103515245 + 12345) & 0xffffffff
                        return ((expected >> 16) & 32767) % em.reg('eax')

                    e.stub(0x4af60, roll)
                    e.w8(shooter + 0x19c, 4 if level <= 2 else 0)
                    e.w32(shooter + 0xdc, dos_target)
                    e.w32(slot + 4, weapon)
                    if started:
                        e.call(0x2e750, eax=slot, edx=controller)
                    actual = launch(level, weapon, target, started, seed)
                    rep.check(actual == expected, f'level {level} weapon {weapon}, target {dos_target:#x}, started {started}: DOS {expected:#x}, port {actual:#x}')


@test
def group_volley_warning(rep, rnd, n):
    """Group fire gives warning and dodge rolls to weapons in DOS selection order."""
    e = gblemu.Emu()
    controller, shooter, target = (e.alloc(0x200) for _ in range(3))
    slots = e.alloc(14 * 0x68)
    e.w32(controller, shooter)
    e.w32(controller + 0x54, slots)
    e.w32(controller + 0xac, 3)
    e.w32(shooter + 4, 1)
    e.w32(shooter + 0x10, 2)
    e.w32(shooter + 0xdc, 0x202)
    e.w8(shooter + 0x19c, 4)
    e.w32(0x10a390 + 4 * 2, target)
    e.w8(target + 0x19c, 2)
    e.stub(0x2e6d0, ret=1)
    e.stub(0x22b50)
    e.stub(0x233f0)
    e.stub(0x2e230, pops=8)
    e.stub(0x1c640, ret=0)
    run = lib('msim').shim_group_volley_warning
    run.argtypes = (ctypes.c_int, ctypes.c_uint, ctypes.POINTER(ctypes.c_int))
    run.restype = ctypes.c_uint
    for selection in range(3):
        for seed in range(max(32, n)):
            dos_rng = seed

            def roll(em):
                nonlocal dos_rng
                dos_rng = (dos_rng * 1103515245 + 12345) & 0xffffffff
                return ((dos_rng >> 16) & 32767) % em.reg('eax')

            e.stub(0x4af60, roll)
            e.w32(controller + 0xb0, selection)
            e.w32(target + 0x172, 0)
            for i in range(14):
                slot = slots + i * 0x68
                e.w32(slot, 1 if i < 3 else -1)
                e.w32(slot + 4, (0, 22, 21)[i] if i < 3 else -1)
                e.w32(slot + 8, 1)
            e.call(0x54030, eax=controller)
            actual = ctypes.c_int()
            native_rng = run(selection, seed, ctypes.byref(actual))
            expected = e.r32(target + 0x172)
            rep.check((actual.value, native_rng) == (expected, dos_rng),
                      f'selected {selection} seed {seed}: DOS {expected}/{dos_rng}, port {actual.value}/{native_rng}')


@test
def boss_group_fire(rep, rnd, n):
    """The group-fire boss starts every ready weapon in its default group without changing selection."""
    e = gblemu.Emu()
    controller, table = e.alloc(0x200), e.alloc(0x68 * 14)
    e.w32(controller + 0x54, table)
    slots = []
    e.stub(0x2e750, lambda em: slots.append((em.reg('eax') - table) // 0x68) or 0)
    I = ctypes.POINTER(ctypes.c_int)
    calc = lib('combat').shim_group_trigger
    masks = ctypes.c_uint32 * 2
    calc.argtypes = (I, I, ctypes.c_int, ctypes.c_int, masks)
    for _ in range(n):
        count = rnd.randint(2, 14)
        weapons = [0] + [rnd.choice((0, 11, 25, 28, 32)) for _ in range(count - 1)]
        states = [1] + [rnd.choice((-1, 0, 1, 1, 2, 3)) for _ in range(count - 1)]
        e.w32(controller + 0xac, count)
        e.w32(controller + 0xb0, 0)
        for i in range(14):
            slot = table + 0x68 * i
            e.w32(slot, 1 if i < count else -1)
            e.w32(slot + 4, weapons[i] if i < count else -1)
            e.w32(slot + 8, states[i] if i < count else -1)
        slots.clear()
        e.call(0x54030, eax=controller)
        expected = (e.r32(controller + 0xb0), tuple(e.rs32(table + 0x68 * i + 8) for i in range(count)))
        array = ctypes.c_int * count
        out = array(*states)
        pushes = masks()
        actual = (calc(array(*weapons), out, count, 0, pushes), tuple(out))
        desired_pushes = (sum(1 << slot for slot in slots), 0)
        rep.check(actual == expected and tuple(pushes) == desired_pushes,
                  f'loadout {weapons}, states {states}: DOS {expected}/{desired_pushes}, port {actual}/{tuple(pushes)}')


@test
def startup_timer(rep, rnd, n):
    """The DOS controller stays offline through the absolute startup deadline."""
    e = gblemu.Emu()
    actor, control = e.alloc(0x200), e.alloc(0x200)
    e.w32(control, actor)
    ready_at = lib('msim').shim_startup_ready_at
    ready_at.argtypes = (ctypes.c_int32, ctypes.c_uint)
    # The first-frame player and second-frame SUBD deadlines from the PETE trace.
    cases = [(36, 0), (88, 249)]
    cases += [(rnd.randint(0, 100000), rnd.randrange(364)) for _ in range(n)]
    for start_tick, roll in cases:
        delay = 0x444 + roll
        end_tick = start_tick + delay
        e.w32(control + 0x8c, end_tick)
        ready_ms = ready_at((start_tick * 1000 + 181) // 182, delay)
        for now_ms in (ready_ms - 1, ready_ms, ready_ms + 30):
            e.w32(NOW, now_ms * 182 // 1000)
            e.w32(control + 0xa4, 1)
            e.run(0x285a8, 0x2861d, esi=control)
            rep.check((e.r32(control + 0xa4) == 2) == (now_ms >= ready_ms),
                      f'start {start_tick}, roll {roll}, ms {now_ms}, ready {ready_ms}')


@test
def actor_contact_retry(rep, rnd, n):
    """A scenery contact on the retry restores position and doubles the first rebound."""
    e = gblemu.Emu()
    retry = lib('msim').shim_contact_retry
    I3 = ctypes.c_int32 * 3
    retry.argtypes = (I3, I3, ctypes.c_int, ctypes.c_int, I3)
    own, other, ctl, other_ctl, dent, found, scenery_id = (e.alloc(0x200) for _ in range(7))
    e.w32(0xa6658, 2)
    start = (4437, 18470, 90977)
    centre = (4437, 25000, 90977)
    for i, (unit, control, coords, radius) in enumerate(((own, ctl, start, 2500), (other, other_ctl, centre, 15000))):
        e.w32(0x10a390 + 4 * i, unit)
        e.w32(unit + 4, i)
        e.w32(unit + 0x20, control)
        e.w32(unit + 0x7c, -1)
        e.w32(control, unit)
        e.w32(control + 0xec, radius)
        e.w32(control + 0xa4, 2)
        for axis, value in enumerate(coords):
            e.w32(unit + 0x50 + 4 * axis, value)
    e.stub(0x1c760)
    frame = gblemu.STACK_TOP - 0x800
    offsets = (6, -18), (15, -44), (4, -45), (-25, -25)
    offsets += tuple((rnd.randint(-60, 60), rnd.randint(-60, 60)) for _ in range(n))
    for dx, dz in offsets:
        end = start[0] + dx, start[1], start[2] + dz
        for scenery in (0, 1):
            def world_sphere(em):
                if scenery:
                    em.w32(em.arg(0), scenery_id)
                return scenery

            e.stub(0x207c0, world_sphere, pops=4)
            e.w32(ctl + 0xa8, 1)
            for axis, value in enumerate(end):
                e.w32(dent + 4 * axis, value)
                e.w32(ctl + 0x104 + 4 * axis, 0)
            assert e.call(0x20320, eax=ctl, edx=dent, ebx=dent + 4, ecx=dent + 8, stack=(found,))
            for i, (result, movement) in enumerate(zip((0x22, 0x26, 0x2a), (0x1a, 0x1e, 0x4a))):
                projected = e.rs32(dent + 4 * i)
                e.w32(frame + result, projected)
                e.w32(frame + movement, projected - start[i])
                e.w32(frame + 0x2e + 4 * i, 1)
            e.w32(frame + 0x3a, 0)
            e.w32(frame + 0x7e, ctl)
            e.run(0x27450, 0x274d8, ebp=frame)
            expected = tuple(e.rs32(frame + offset) for offset in (0x22, 0x26, 0x2a))
            refused = e.rs32(frame + 0x2e) == 2
            out = I3()
            for player in (0, 1):
                port = retry(I3(*start), I3(*end), scenery, player, out)
                rep.check((port, tuple(out)) == (refused, expected),
                          f'move {dx}, {dz}, scenery {scenery}, player {player}: DOS {(refused, expected)}, port {(port, tuple(out))}')


@test
def turn_jet(rep, rnd, n):
    """GBL 0x2e600 holds the jet input during an active obstacle turn or while airborne."""
    e = gblemu.Emu()
    e.stub(0x22b50)
    actor, controller, controls = (e.alloc(size) for size in (0x1a0, 0xf4, 0x30))
    e.w32(actor + 0x20, controller)
    e.w32(actor + 0x4c, controls)
    jet = lib('ai').shim_turn_jet
    jet.argtypes = (ctypes.c_int,) * 11
    cases = [(held, standing, avoiding, level, man, jumping, fuel, thrust, heat, bearing, limit)
             for held in (0, 1) for standing in (0, 1) for avoiding in (0, 1)
             for level in (3, 4) for man in (0, 10) for jumping in (0, 1)
             for fuel, thrust, heat in ((5, 65536, 19), (6, 65536, 20), (6, 0, 19), (6, 65536, 19))
             for bearing, limit in ((45, 45), (44, 45), (-135, 90))]
    for held, standing, avoiding, level, man, jumping, fuel, thrust, heat, bearing, limit in cases:
        e.w8(controls + 0x1d, held)
        e.w32(actor + 0x78, standing)
        e.w16(actor + 0x18e, avoiding)
        e.w8(actor + 0x19c, level < 4)
        e.w8(actor + 0x170, man)
        e.w32(actor + 0x194, jumping)
        e.w32(controller + 0xc4, fuel)
        e.w32(controller + 0xf0, thrust)
        e.w32(controller + 0x9c, heat << 16)
        e.w32(controller + 0xe4, limit << 16)
        e.stub(0x233f0, ret=bearing << 16)
        e.call(0x2e600, eax=actor)
        want = e.r8(controls + 0x1d)
        actual = jet(held, standing, avoiding, level, man, jumping, fuel, thrust, heat << 16, bearing << 16, limit << 16)
        rep.check(actual == want, f'{(held, standing, avoiding, level, man, jumping, fuel, thrust, heat, bearing, limit)}: DOS {want}, port {actual}')


@test
def avoid_geometry(rep, rnd, n):
    """Centred probes and the autopilot's wall probes use the original endpoints."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    actor, control, matrix, ray = (e.alloc(0x200) for _ in range(4))
    e.w32(actor + 0x20, control)
    e.stub(0x1e790, ret=matrix)
    I3, I6 = ctypes.c_int32 * 3, ctypes.c_int32 * 6
    port = lib('msim')
    port.shim_avoid_probe.argtypes = (I3, ctypes.c_int32, ctypes.c_int32, ctypes.c_int, ctypes.c_int, ctypes.c_int, I6)
    port.shim_avoid_probe.restype = None
    for i in range(max(1, n)):
        position = tuple(rnd.randint(-300000, 300000) for _ in range(3))
        yaw = rnd.randint(-180 << 16, 180 << 16)
        radius = rnd.choice((450, 545, 600, 2500, 4500, 15000))
        e.w32(control + 0xec, radius)
        vx, vz = (0, 0) if i == 0 else tuple(rnd.randint(-1500000, 1500000) for _ in range(2))
        e.call(0x3c31b, stack=(matrix, 0, yaw, 0, 0, 0, 0))
        for axis, value in enumerate(position):
            e.w32(matrix + 0x24 + axis * 4, value)
            e.w32(actor + 0x50 + axis * 4, value)
        for mech in (0, 1):
            e.w32(actor, 1 if mech else 2)
            e.w32(control + 0xf8, vx)
            e.w32(control + 0x100, vz)
            e.run(0x2deea, 0x2df62, eax=control, esi=actor)
            length = e.rs32(actor + 0x190) * 5000 >> 16
            actual = port.shim_avoid_length(vx, vz, mech)
            rep.check(actual == length, ('probe length', vx, vz, mech, length, actual))
        for side in (-1, 1):
            for step in range(4):
                for offset in (0, 1):
                    e.call(0x2e230, eax=actor, edx=ray, ebx=side, ecx=step, stack=(length, offset))
                    expected = tuple(e.rs32(ray + axis * 4) for axis in range(6))
                    points = I6()
                    port.shim_avoid_probe(I3(*position), yaw, length, side, step, radius if offset else 0, points)
                    rep.check(tuple(points) == expected,
                              ('probe endpoints', yaw, length, side, step, offset, expected, tuple(points)))


@test
def avoid_deadline(rep, rnd, n):
    """GBL 0x2de80 expires a remembered obstacle on the mission clock."""
    e = gblemu.Emu()
    actor, control, inputs = e.alloc(0x200), e.alloc(0x200), e.alloc(0x50)
    e.w32(actor, 2)
    e.w32(actor + 4, 4)
    e.w32(actor + 0x20, control)
    e.w32(actor + 0x4c, inputs)
    e.stub(0x2e230, pops=8)
    e.stub(0x1c640)
    e.stub(0x233f0)
    check = lib('msim').shim_avoid_deadline
    controls_type = ctypes.c_int32 * 2
    check.argtypes = (ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_int32), ctypes.POINTER(ctypes.c_int),
                      controls_type)
    check.restype = ctypes.c_int
    for _ in range(n):
        due = rnd.randint(100, 50000)
        for tick in (due - 1, due, due + rnd.randint(1, 800)):
            for reverse, immobile, old_side in ((0, 0, 1), (1, 0, 1), (0, 1, 1), (0, 0, 0)):
                e.w32(NOW, tick)
                e.w32(actor + 0x186, old_side)
                e.w32(actor + 0x18a, due)
                e.w16(actor + 0x18e, old_side)
                e.w32(control + 0x88, 0 if immobile else 525)
                previous = (rnd.randint(-500, 500) * 65536, 256 if old_side else 0)
                e.w32(inputs + 8, previous[1])
                e.w32(inputs + 12, previous[0])
                e.w8(inputs + 0x2f, reverse)
                avoidance = e.call(0x2de80, eax=actor)
                deadline, side = ctypes.c_int32(due), ctypes.c_int(old_side)
                controls = controls_type(*previous)
                active = check((tick * 1000 + 181) // 182, reverse, immobile, ctypes.byref(deadline), ctypes.byref(side), controls)
                expected = (avoidance, e.r32(actor + 0x18a), e.rs16(actor + 0x18e),
                            *(previous if avoidance else (60 * 65536, 512)))
                actual = (active, deadline.value, side.value, *controls)
                rep.check(actual == expected, (tick, due, reverse, immobile, old_side, expected, actual))


@test
def avoid_turn_side(rep, rnd, n):
    """GBL 0x2e360 turns away from the collision centre using the DOS bearing."""
    e = gblemu.Emu()
    actor, entry = e.alloc(0x200), e.alloc(0x50)
    port = lib('msim').shim_avoid_turn_side
    port.argtypes = (ctypes.c_int32, ctypes.c_int32, ctypes.c_int32)
    cases = [(x, z, h * 65536) for x, z in ((0, 1), (0, -1), (0, 0), (1, 0), (-1, 0))
             for h in (-360, -180, -90, 0, 90, 180, 360)]
    cases += [(rnd.randint(-40000, 40000), rnd.randint(-40000, 40000), rnd.randint(-360 * 65536, 360 * 65536)) for _ in range(n * 5)]
    for x, z, heading in cases:
        e.w32(actor + 0x60, heading)
        e.w32(entry + 0x34, x)
        e.w32(entry + 0x3c, z)
        dos = e.call(0x2e360, eax=actor, edx=entry, stack=(0,))
        actual = port(x, z, heading)
        rep.check(actual == dos, f'x {x}, z {z}, heading {heading}: DOS {dos}, port {actual}')


@test
def contact_partner(rep, rnd, n):
    """GBL picks the first overlapping unit and uses its full world velocity."""
    e = gblemu.Emu()
    contact = lib('msim').shim_contact_partner
    I3, I4, I6 = (ctypes.c_int32 * k for k in (3, 4, 6))
    contact.argtypes = (I6, I3, I4, ctypes.c_int32, ctypes.c_int32, I6)
    units = [e.alloc(0x200) for _ in range(3)]
    controls = [e.alloc(0x200) for _ in units]
    own = controls[0]
    dest, found = e.alloc(12), e.alloc(4)
    e.w32(0xa6658, len(units))
    for i, (unit, control) in enumerate(zip(units, controls)):
        e.w32(0x10a390 + i * 4, unit)
        e.w32(unit + 4, i)
        e.w32(unit + 0x20, control)
        e.w32(unit + 0x7c, -1)
        e.w32(control, unit)
    radii = ((715, 15000), (600, 690), (410, 410))
    for i in range(n * len(radii)):
        player_radius, other_radius = radii[(i // n) % len(radii)]
        reach = player_radius + other_radius
        for j, control in enumerate(controls):
            e.w32(control + 0xec, player_radius if j == 0 else other_radius)
        after = (3000, 15000, -1000)
        near = tuple(c + rnd.randint(-reach // 3, reach // 3) for c in after)
        offset = reach * 2 // 3 if i % 3 != 2 else reach * 2
        far = (after[0] + offset, after[1] + 400, after[2] - 100)
        centres = (near + far) if i % 3 == 1 else (far + near)
        velocities = tuple(rnd.randint(-32, 32) * 65536 for _ in range(4))
        for k, value in enumerate(after):
            e.w32(dest + 4 * k, value)
            e.w32(own + 0x104 + 4 * k, 0)
        for j, (unit, control) in enumerate(zip(units[1:], controls[1:])):
            for k in range(3):
                e.w32(unit + 0x50 + 4 * k, centres[3 * j + k])
            e.w32(control + 0x104, velocities[2 * j])
            e.w32(control + 0x10c, velocities[2 * j + 1])
        dos_hit = e.call(0x20320, eax=own, edx=dest, ebx=dest + 4, ecx=dest + 8, stack=(found,))
        partner = units.index(e.r32(found)) - 1 if dos_hit else -2
        expected = tuple(e.rs32(own + 0xf8 + 4 * k) for k in range(3))
        expected += tuple(e.rs32(dest + 4 * k) for k in range(3))
        state = I6()
        hit = contact(I6(*centres), I3(*after), I4(*velocities), player_radius, other_radius, state)
        rep.check((hit, tuple(state)) == (partner, expected),
                  f'centres {centres}, radii {player_radius}, {other_radius}: DOS {partner, expected} port {hit, tuple(state)}')


@test
def ams_intercept(rep, rnd, n):
    """GBL 0x54940 and 0x54bb0 agree on acquisition, intercept distance and rolls."""
    e = gblemu.Emu()
    e.stub(0x2b5c0, lambda em: int(em.reg('eax') != 0))
    e.stub(0x2e750, ret=0)
    I3 = ctypes.c_int32 * 3
    ams = lib('msim').shim_ams
    ams.argtypes = (I3, I3, ctypes.c_int, ctypes.c_uint32, ctypes.c_int, I3)
    ams.restype = ctypes.c_uint32
    slot = 0x1657a8
    unit, controller, weapon, object_ = [e.alloc(0x100) for _ in range(4)]
    e.w32(slot, 9)
    e.w32(slot + 0x30, object_)
    e.w32(slot + 0x44, 1)
    cases = [((0, 0, d), (0, 0, 10 * 65536), -1)
             for d in (0, 2499, 2500, 2501, 2599, 2600, 2699, 2700, 50000, 50001)]
    cases += [((0, 0, 2500), (0, 0, -10 * 65536), 2700)]
    for _ in range(n * 8):
        delta = tuple(rnd.randint(-60000, 60000) for _ in range(3))
        velocity = tuple(rnd.randint(-4000000, 4000000) for _ in range(3))
        cases.append((delta, velocity, rnd.choice([-1, -1, 0, 5000, 45000])))
    for i, (centre, velocity, threshold) in enumerate(cases):
        seed = dos_rng = 0 if i < 11 else rnd.getrandbits(32)
        def roll(em):
            nonlocal dos_rng
            dos_rng = (dos_rng * 1103515245 + 12345) & 0xffffffff
            return ((dos_rng >> 16) & 32767) % em.reg('eax')
        e.stub(0x4af60, roll)
        e.w32(slot + 0x54, threshold)
        e.w32(slot + 0x3c, 1)
        e.w32(weapon + 8, 1)
        for j in range(3):
            e.w32(unit + 0x50 + 4 * j, centre[j])
            e.w32(slot + 0x0c + 4 * j, velocity[j])
        e.call(0x54940, eax=unit, edx=controller, ebx=weapon)
        e.call(0x54bb0, eax=unit)
        want = (int(e.r32(weapon + 8) == 2), e.rs32(slot + 0x54), int(bool(e.r8(slot + 0x3d) & 0x80)))
        for class_ in range(4) if i < 11 else (i % 4,):
            got = I3()
            port_rng = ams(I3(*centre), I3(*velocity), threshold, seed, class_, got)
            rep.check(tuple(got) == want and port_rng == dos_rng,
                      f'class {class_}, {centre}, {velocity}, {threshold}: DOS {want} rng {dos_rng}, port {tuple(got)} rng {port_rng}')


@test
def weapon_frame_clock(rep, rnd, n):
    """A release uses the integer frame clock and an already-empty slot fires nothing."""
    e = gblemu.Emu()
    frame, slot, unit = e.alloc(0x80) + 0x40, e.alloc(0x68), e.alloc(0x200)
    data = 0xafecc + 32 * 0x68
    interval = e.r32(data + 0x58)
    e.w32(frame - 4, data)
    e.w32(unit + 0x48, 1)
    release = lib('combat').shim_volley_clock
    release.argtypes = (ctypes.c_int, ctypes.c_int, ctypes.c_int)
    for ticks in (0, 1, 2, 6, 11, 23, 42, interval):
        for elapsed in (0, interval - 1, max(0, interval - ticks)):
            e.w32(TICKS, ticks)
            e.w32(slot + 0x10, elapsed)
            due = elapsed + ticks >= interval
            e.run(0x535e6, 0x53602 if due else 0x537d4, ebp=frame, edi=slot)
            expected = e.r32(frame - 8) >= interval
            actual = release(elapsed, ticks, 1)
            rep.check(actual == expected, f'elapsed {elapsed}, frame {ticks}: DOS {expected}, port {actual}')
    e.w32(slot + 0x20, 0)
    expected = e.call(0x53820, eax=unit, ebx=slot) != 0
    actual = release(interval - 1, 1, 0)
    rep.check(actual == expected, f'empty slot: DOS {expected}, port {actual}')


@test
def pulse_repeat(rep, rnd, n):
    """The last pulse checks all inputs. The repeat deadline checks the selection and group inputs."""
    e = gblemu.Emu()
    frame, ctrl, obj, inputs, slots = (e.alloc(size) for size in (0x80, 0x200, 0x200, 64, 2 * 0x68))
    frame += 0x40
    spec = 0xafecc + 26 * 0x68
    refire, interval, count = (e.r32(spec + offset) for offset in (0x54, 0x58, 0x2c))
    e.w32(frame - 4, spec)
    e.w32(ctrl, obj)
    e.w32(ctrl + 0x54, slots)
    e.w32(obj + 0x4c, inputs)
    e.w32(PLAYER, 0)
    e.w32(obj + 4, 1)
    releases = []
    e.stub(e.r32(spec + 4), lambda em: releases.append(em.reg('ebx')) or 1)
    e.stub(0x52010)
    e.stub(0x41690, pops=4)
    e.stub(0x41780, pops=8)
    I4 = ctypes.c_int * 4
    repeat = lib('combat').shim_pulse_repeat
    repeat.argtypes = (ctypes.c_int,) * 7 + (I4,)
    for state in (2, 3):
        for selected in (0, 1):
            for single in (0, 1):
                for group in (0, 0x27, 0x28, 0x29, 0x2a):
                    ticks = rnd.randint(1, interval)
                    for early in (0, 1):
                        now = 300 + ticks
                        elapsed = (interval if state == 2 else refire) - ticks - early
                        if elapsed < 0:
                            continue
                        shots = 1 if state == 2 else count
                        e.w32(TICKS, ticks)
                        e.w32(NOW, now)
                        e.w32(ctrl + 0xb0, selected)
                        e.w32(frame - 0x10, 0)
                        e.w8(inputs + 0x25, single)
                        for offset in range(0x27, 0x2b):
                            e.w8(inputs + offset, int(offset == group))
                        for offset, value in ((8, state), (0x10, elapsed if state == 2 else now - ticks - elapsed),
                                              (0x20, -1), (0x24, shots)):
                            e.w32(slots + offset, value)
                        releases.clear()
                        e.run(0x53520, 0x53804, edi=slots, esi=ctrl, ebp=frame)
                        end, timer, remaining = (e.r32(slots + offset) for offset in (8, 0x10, 0x24))
                        expected = (end, now - timer if end == 3 else timer, remaining, len(releases))
                        actual = I4()
                        repeat(state, elapsed, shots, selected, single, bool(group), ticks, actual)
                        rep.check(expected == tuple(actual), (state, selected, single, group, early, expected, tuple(actual)))


@test
def missing_weapon_mount(rep, rnd, n):
    """An unmounted weapon clears the fire latch when its first round is due."""
    e = gblemu.Emu()
    ctrl, obj, inputs, slots = (e.alloc(size) for size in (0x200, 0x200, 64, 14 * 0x68))
    e.w32(ctrl, obj)
    e.w32(ctrl + 0x54, slots)
    e.w32(ctrl + 0xa4, 2)
    e.w32(ctrl + 0xac, 1)
    e.w32(obj + 4, 1)
    e.w32(obj + 0x4c, inputs)
    e.w32(PLAYER, 0)
    e.w8(inputs + 0x25, 1)
    e.stub(0x2e750)
    for i in range(1, 14):
        e.w32(slots + i * 0x68 + 4, -1)

    output = ctypes.c_int32 * 5
    release = lib('combat').shim_missing_weapon_mount
    release.argtypes = (ctypes.c_int, ctypes.c_int, ctypes.c_int, output)
    for index in (2, 21, 24, 26, 32):
        interval = e.r32(0xafecc + index * 0x68 + 0x58)
        for _ in range(max(3, n // 5)):
            ticks = rnd.randint(1, interval * 2)
            ammo = rnd.choice((-1, 1, 7))
            for offset, value in ((0, 1), (4, index), (8, 1), (0x10, 0), (0x20, ammo),
                                  (0x24, 0), (0x28, 2)):
                e.w32(slots + offset, value)
            e.w32(ctrl + 0x110, 0)
            e.w32(NOW, 5000)
            e.w32(TICKS, ticks)
            e.call(0x53200, eax=ctrl)
            expected = (e.rs32(slots + 8), e.r32(slots + 0x24), e.rs32(slots + 0x20),
                        e.r32(ctrl + 0x110) & 1, 0)
            actual = output()
            release(index, ticks, ammo, actual)
            rep.check(tuple(actual) == expected, (index, ticks, ammo, expected, tuple(actual)))


@test
def player_trigger_order(rep, rnd, n):
    """Process one trigger latch before recycling, including a switch from chain to group fire."""
    e = gblemu.Emu()
    ctrl, obj, inputs, slots = (e.alloc(size) for size in (0x200, 0x200, 64, 14 * 0x68))
    e.w32(ctrl, obj)
    e.w32(ctrl + 0x54, slots)
    e.w32(ctrl + 0xa4, 2)
    e.w32(ctrl + 0xac, 2)
    e.w32(obj + 4, 1)
    e.w32(obj + 0x4c, inputs)
    e.w32(obj + 0xdc, 0x20d)
    e.w32(PLAYER, 0)
    e.stub(0x2e750)
    e.stub(0x41740, pops=4)
    e.stub(0x41780, pops=8)
    e.stub(0x41690, pops=4)
    e.stub(0x52010)
    spec = 0xafecc + 2 * 0x68
    e.stub(e.r32(spec + 4), ret=1)
    refire, interval = (e.r32(spec + offset) for offset in (0x54, 0x58))
    for i in range(2, 14):
        e.w32(slots + i * 0x68 + 4, -1)
    for _ in range(max(8, n // 4)):
        ticks = rnd.randint(1, interval)
        start = 5000
        elapsed = refire - ticks
        for i in (0, 1):
            slot = slots + i * 0x68
            for offset, value in ((0, i), (4, 2), (8, i), (0x10, start - elapsed if i == 0 else 0),
                                  (0x18, 0), (0x1c, 0), (0x20, 100), (0x24, 0)):
                e.w32(slot + offset, value)
        e.w32(ctrl + 0x110, 0x80)
        frames = [(0, 1, 0, ticks), (1, 0, 1, ticks), (0, 0, 0, ticks),
                  (0, 0, 1, ticks), (1, 1, 0, ticks), (1, 0, 0, ticks)]
        expected = []
        for selected, single, group, ticks in frames:
            start += ticks
            e.w32(NOW, start)
            e.w32(TICKS, ticks)
            e.w32(ctrl + 0xb0, selected)
            e.w8(inputs + 0x25, single)
            e.w8(inputs + 0x27, group)
            e.call(0x53200, eax=ctrl)
            for i in (0, 1):
                slot = slots + i * 0x68
                state = e.rs32(slot + 8)
                expected += [state, e.r32(slot + 0x24), e.r32(slot + 0x18) if state == 2 else 0]
        args = (ctypes.c_int * (4 * len(frames)))(*(x for frame in frames for x in frame))
        actual = (ctypes.c_int * len(expected))()
        lib('combat').shim_player_trigger(args, len(frames), elapsed, actual)
        for i, frame in enumerate(frames):
            lo, hi = 6 * i, 6 * (i + 1)
            rep.check(expected[lo:hi] == list(actual[lo:hi]), (frame, expected[lo:hi], list(actual[lo:hi])))


@test
def offline_weapon_latch(rep, rnd, n):
    """Cancel pending bursts during power transitions while keeping the last online trigger level."""
    e = gblemu.Emu()
    ctrl, slots = (e.alloc(size) for size in (0x200, 14 * 0x68))
    e.w32(ctrl + 0x54, slots)
    release = lib('combat').shim_offline_weapon_latch
    for status in (1, 2):
        for state in (-1, 0, 1, 2, 3):
            for latch in (0, 1):
                for single, group in ((0, 0), (1, 0), (0, 1), (1, 1)):
                    e.w32(slots + 8, state)
                    e.w32(ctrl + 0x110, 0x80 | latch)
                    e.call(0x531a0, eax=ctrl)
                    expected = (e.r32(ctrl + 0x110) & 1, e.rs32(slots + 8))
                    result = ctypes.c_int()
                    actual = (release(status, state, latch, single, group, ctypes.byref(result)), result.value)
                    rep.check(actual == expected, (status, state, latch, single, group, expected, actual))


@test
def pulse_effects(rep, rnd, n):
    """Each successful release flashes and the first-shot sound marker crosses weapon slots."""
    e = gblemu.Emu()
    ctrl, obj, inputs, slots, eye = (e.alloc(size) for size in (0x200, 0x200, 64, 14 * 0x68, 12))
    e.w32(ctrl, obj)
    e.w32(ctrl + 0x54, slots)
    e.w32(ctrl + 0xa4, 2)
    e.w32(obj + 4, 1)
    e.w32(obj + 0x4c, inputs)
    e.w32(PLAYER, 0)
    e.w32(0xa795c, eye)
    for i in range(2, 14):
        e.w32(slots + i * 0x68 + 4, -1)
    def released(em):
        slot = em.reg('ebx')
        return 0 if em.r32(slot + 0x20) == 1 else 1
    e.stub(0x53820, released)
    sounds, flashes = [], []
    e.stub(0x41690, lambda em: sounds.append(em.reg('ecx')) or 0, pops=4)
    e.stub(0x52010, lambda em: flashes.append(em.reg('eax')) or 0)
    for _ in range(n * 5):
        ticks = rnd.choice((1, 8, 12, 22, 51))
        data = []
        for i, weapon in enumerate(rnd.sample((0, 2, 4, 25, 26), 2)):
            spec = 0xafecc + weapon * 0x68
            interval, count = (e.r32(spec + offset) for offset in (0x58, 0x2c))
            age, remaining = rnd.choice((0, 1, interval - 1)), rnd.choice((count, count, count - 1))
            ammo = rnd.choice((1, 100, 100)) if e.r32(spec + 0x30) != 0xffffffff else -1
            data.extend((weapon, age, remaining, ammo))
            for offset, value in ((4, weapon), (8, 2), (0x10, age), (0x20, ammo), (0x24, remaining)):
                e.w32(slots + i * 0x68 + offset, value)
        flashes.clear()
        sounds.clear()
        e.w32(TICKS, ticks)
        e.call(0x53200, eax=ctrl)
        actual = (ctypes.c_int * 3)()
        count = lib('combat').shim_pulse_effects((ctypes.c_int * 8)(*data), ticks, actual)
        rep.check(len(flashes) == 2 * actual[0] and sounds == list(actual[1:1 + count]),
                  (data, ticks, len(flashes), sounds, actual[0], list(actual[1:1 + count])))


@test
def projectile_armour_side(rep, rnd, n):
    """GBL 0x51958 tests the fixed-point incoming bearing against the hull heading."""
    e = gblemu.Emu()
    rear = lib('msim').shim_projectile_rear
    rear.argtypes = (ctypes.c_int32,) * 3
    frame, shot, unit = (e.alloc(size) for size in (0x82, 0x58, 0x64))
    e.w32(frame + 0x7e, shot)
    e.w32(0x10a390, unit)
    edge = (-90 << 16, 90 << 16)
    cases = [(angle + offset, 0, 10000 << 16) for angle in edge for offset in (-1, 0, 1)]
    cases += [(angle, vx, vz) for angle in (-350 << 16, 0, 350 << 16)
              for vx, vz in ((0, 0), (0, -65536), (65536, 0), (0, 65536))]
    cases += [(rnd.randint(-360 * 256, 360 * 256) * 256, rnd.randint(-200000000, 200000000),
               rnd.randint(-200000000, 200000000)) for _ in range(n * 4)]
    for heading, vx, vz in cases:
        e.w8(frame + 0x63, 0)
        e.w32(unit + 0x60, heading)
        e.w32(shot + 0xc, vx)
        e.w32(shot + 0x14, vz)
        e.run(0x51945, 0x51998, ebp=frame, esi=0)
        expected = e.r8(frame + 0x63) != 0
        rep.check(rear(heading, vx, vz) == expected, (heading, vx, vz, expected))


@test
def ai_fire_line(rep, rnd, n):
    """Check the torso's forward hemisphere and the first unit on the firing line."""
    e = gblemu.Emu()
    unit = e.alloc(0x200)
    e.w32(unit + 0xd0, 20000)
    e.stub(0x1c640)
    sector = lib('msim').shim_fire_sector
    sector.argtypes = (ctypes.c_int32,) * 3
    cases = [(0, 0, angle + edge) for angle in (-90 << 16, 90 << 16) for edge in (-1, 0, 1)]
    cases += [(0, -180 << 16, (180 << 16) + edge) for edge in (-1, 0, 1)]
    cases.append((1500485, -10886095, 21617613))
    cases += [(rnd.randint(0, 360 << 16), rnd.randint(-180 << 16, 180 << 16),
               rnd.randint(0, 360 << 16)) for _ in range(n)]
    for heading, twist, bearing in cases:
        for offset, value in ((0x60, heading), (0x6c, twist), (0xd4, bearing)):
            e.w32(unit + offset, value)
        expected = e.call(0x2c2a0, eax=unit, edx=1)
        actual = sector(heading, twist, bearing)
        rep.check(actual == expected, (heading, twist, bearing, expected, actual))
    fire = lib('msim').shim_fire_line_unit
    for level in (1, 4, 5, 6):
        for z in (10000, 28000):
            rep.check(fire(level, z) == (level > 4 or z > 20000), (level, z))

    debris = e.alloc(0x44)
    e.w32(debris + 2, 0x50)
    for offset in (0x60, 0x6c, 0xd4):
        e.w32(unit + offset, 0)
    I2 = ctypes.c_int32 * 2
    fire_past = lib('msim').shim_fire_line_debris
    fire_past.argtypes = (ctypes.c_int32, I2)

    def hit_detached(em):
        em.w32(em.reg('edx'), debris)
        return 1

    for z, blocked in ((10000, True), (28000, False)):
        e.stub(0x1c640, hit_detached if blocked else None)
        expected = e.call(0x2c2a0, eax=unit, edx=1)
        trace = I2()
        result = fire_past(z, trace)
        rep.check(result == expected and tuple(trace) == ((3, 1) if blocked else (0, 0)),
                  ('detached part', z, expected, result, tuple(trace)))

    # 0x259ef selects representation 1 for the destroyed unit. Its wreck pieces
    # remain in the collision list, with the same owner, until they detach.
    head, player_piece = e.alloc(0x44), e.alloc(0x44)
    e.w32(0xa5f6c, head)
    e.w16(player_piece + 2, 0x100)
    e.w32(player_piece + 0x24, 6)
    e.w32(player_piece + 0x3c, 10000)
    e.w32(player_piece + 0x40, 200)
    e.w32(unit + 4, 1)
    e.w32(unit + 0xdc, 0x202)
    e.stubs.pop(0x1c640)
    fire_past_player = lib('msim').shim_fire_line_player
    fire_past_player.argtypes = (ctypes.c_int,) * 5
    for cockpit_x, wreck_x in ((0, 1000), (1000, 0), (0, 0), (1000, 1000)):
        for destroyed, intact, scattered in ((0, 0, 0), (1, 1, 0), (1, 0, 0), (1, 0, 1)):
            e.w32(head + 0x10, 0 if scattered else player_piece)
            e.w32(player_piece + 0x34, wreck_x if destroyed and not intact else cockpit_x)
            expected = e.call(0x2c2a0, eax=unit, edx=1)
            result = fire_past_player(destroyed, intact, scattered, cockpit_x, wreck_x)
            rep.check(result == expected, ('player hull', cockpit_x, wreck_x, destroyed, intact, scattered, expected, result))


@test
def ai_jump_target_probe(rep, rnd, n):
    """Check the two jump probes at the placed centre heights and the exact 8 m boundary."""
    e = gblemu.Emu()
    actor, controller, head, low, high = (e.alloc(size) for size in (0x200, 0x112, 0x44, 0x44, 0x44))
    e.w32(0xa5f6c, head)
    e.w32(actor + 0x20, controller)
    e.w32(actor + 0xdc, 0x201)
    e.w32(actor + 0xd0, 20000)
    for sphere in (low, high):
        e.w16(sphere + 2, 0x50)
        e.w32(sphere + 0x24, 6)
        e.w32(sphere + 0x3c, 10000)
        e.w32(sphere + 0x40, 80)
    probe = lib('msim').shim_jump_target_probe
    probe.argtypes = (ctypes.c_int,) * 5
    cases = [(feet, a, b) for feet in (0, 500, 799, 800, 801, 1100, 1500)
             for a, b in ((500, 500), (600, 900), (900, 600))]
    for feet, own_centre, enemy_centre in cases:
        own_y, enemy_y = 1000 + own_centre, 1000 + feet + enemy_centre
        e.w32(actor + 0x54, own_y)
        e.w32(actor + 0xcc, enemy_y)
        e.w32(low + 0x38, (own_y + enemy_y) // 2)
        e.w32(high + 0x38, enemy_y)
        for blockers in range(4):
            e.w32(head + 0x10, low if blockers & 1 else high if blockers & 2 else 0)
            e.w32(low + 0x10, high if blockers & 2 else 0)
            blocked_low = bool(e.call(0x2dd50, eax=actor))
            reachable = blocked_low and bool(e.call(0x2e450, eax=actor, edx=enemy_y))
            actual = probe(1000, 1000 + feet, own_centre, enemy_centre, blockers)
            expected = blocked_low | (reachable << 1)
            rep.check(actual == expected, (feet, own_centre, enemy_centre, blockers, expected, actual))


@test
def ai_finish_volley(rep, rnd, n):
    """A queued round launches without a target and starts moving on the next frame."""
    e = gblemu.Emu()
    interval = e.r32(0xafecc + 21 * 0x68 + 0x58)
    I5 = ctypes.c_int32 * 5
    finish = lib('msim').shim_finish_ai_volley
    finish.argtypes = (ctypes.c_int, I5)
    for rounds in (0, 1):
        state = I5()
        shots = finish(rounds, state)
        ages = (interval - 1, interval) if rounds else (-1, -1)
        rep.check(shots == rounds and state[0] == 0 and state[1] == 0 and (state[2] > 0) == bool(rounds) and tuple(state[3:]) == ages,
                  f'{rounds} rounds queued: launched {shots}, state {tuple(state)}')


@test
def launch_state(rep, rnd, n):
    """GBL 0x53957 copies weapon elapsed ticks to projectile age and subtracts them from lifetime."""
    e = gblemu.Emu()
    launch = lib('msim').shim_launch_state
    I2 = ctypes.c_int32 * 2
    launch.argtypes = (ctypes.c_int, ctypes.c_int, I2)
    launch.restype = ctypes.c_uint32
    frame = e.alloc(0x68) + 4
    weapon, table, projectile = [e.alloc(0x68) for _ in range(3)]
    e.w32(frame - 4, table)
    for index, expected_rng in ((21, 1), (32, 1103527590)):
        # Read the lifetime from the original GBL weapon table.
        life = e.r32(0xafecc + index * 0x68 + 0x5c)
        e.w32(table + 0x5c, life)
        for age in (0, 1, 27, 45, 100):
            e.w32(weapon + 0x10, age)
            e.run(0x53957, 0x5396b, ebp=frame, ebx=weapon, esi=projectile)
            want = (e.rs32(projectile + 0x24), e.rs32(projectile + 0x28))
            out = I2()
            got_rng = launch(index, age, out)
            rep.check(tuple(out) == want and got_rng == expected_rng,
                      'weapon %d age %d: dos %s rng %d, port %s rng %d' %
                      (index, age, want, expected_rng, tuple(out), got_rng))

@test
def outer_hull(rep, rnd, n):
    """A part beyond the walker broad phase is still in the large submarine's collision hull."""
    hull = lib('msim').shim_outer_hull
    hull.argtypes = (ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_float))
    for torpedo in (0, 1):
        for distance in (0, 1900, 2100, 7000, 14999):
            t = ctypes.c_float()
            result = hull(distance, torpedo, ctypes.byref(t))
            rep.check(result == 3 and t.value == 0.25, 'outer hull at %d cm: group %d fraction %.3f' %
                      (distance, result, t.value))


@test
def model_sphere(rep, rnd, n):
    """GBL 0x389f0 determines the centre and radius from the hull's vertices."""
    e = gblemu.Emu()
    model_sphere = lib('msim').shim_model_sphere
    I4 = ctypes.c_int32 * 4
    model_sphere.argtypes = (ctypes.POINTER(ctypes.c_int32), ctypes.c_int, I4)
    samples = [[(0, 0, 0)], [(-4, -2, 0), (1, 1, 3)], [(-5, 3, 7), (4, 5, -8), (3, -21, 2)]]
    samples += [[tuple(rnd.randint(-20000, 20000) for _ in range(3))
                 for _ in range(rnd.randint(2, 48))] for _ in range(n)]
    for vertices in samples:
        e.reset_data()
        part = e.alloc(0x50)
        model = e.alloc(0x18 + 0x2c * len(vertices))
        e.w32(part + 0x1c, model)
        e.w16(model + 4, len(vertices))
        for i, vertex in enumerate(vertices):
            for axis, value in enumerate(vertex):
                e.w32(model + 0x18 + 0x2c * i + 0xc + 4 * axis, value)
        e.call(0x389f0, eax=part)
        want = tuple(e.rs32(part + 0x34 + 4 * i) for i in range(4))
        data = (ctypes.c_int32 * (3 * len(vertices)))(*(value for vertex in vertices for value in vertex))
        out = I4()
        model_sphere(data, len(vertices), out)
        rep.check(tuple(out) == want, f'{len(vertices)} vertices: DOS {want}, port {tuple(out)}')


@test
def scenery_sphere_contact(rep, rnd, n):
    """GBL 0x207c0 tests and projects a unit's movement endpoint against scenery."""
    e = gblemu.Emu()
    head, sphere, ctrl, end, hit = (e.alloc(size) for size in (0x44, 0x44, 0x120, 12, 4))
    e.w32(0xa5f6c, head)
    e.w32(head + 0x10, sphere)
    e.w32(sphere + 0x24, 6)
    I = ctypes.c_int32
    I3, I4, I6 = I * 3, I * 4, I * 6
    project = lib('msim').shim_scenery_sphere_contact
    project.argtypes = (I3, I, I4, I6)
    samples = [((0, 0, 0), 600, (20, -10, 40, 500)),
               ((20, -10, 40), 600, (20, -10, 40, 500)),
               ((1120, -10, 40), 600, (20, -10, 40, 500))]
    for _ in range(n * 4):
        centre = tuple(rnd.randint(-30000, 30000) for _ in range(3))
        destination = tuple(v + rnd.randint(-1400, 1400) for v in centre)
        samples.append((destination, rnd.randint(250, 700), (*centre, rnd.randint(200, 1200))))
    for destination, radius, bounds in samples:
        e.w32(ctrl + 0xec, radius)
        for axis, value in enumerate(destination):
            e.w32(end + axis * 4, value)
        for axis, value in enumerate(bounds):
            e.w32(sphere + 0x34 + axis * 4, value)
        found = bool(e.call(0x207c0, eax=ctrl, edx=end, ebx=end + 4, ecx=end + 8, stack=(hit,)))
        want = (*(e.rs32(end + i * 4) for i in range(3)), *(e.rs32(0xa5efc + i * 4) for i in range(3))) if found else None
        result = I6()
        actual = tuple(result) if project(I3(*destination), radius, I4(*bounds), result) else None
        rep.check(actual == want, f'destination {destination}, radius {radius}, sphere {bounds}: DOS {want}, port {actual}')


@test
def objective_reach(rep, rnd, n):
    """GBL 0x16280 tests the full 3D radius and the player's scripted visit flag."""
    e = gblemu.Emu()
    player, token = e.alloc(0x200), e.alloc(4)
    nav = 0x10a480
    e.w32(0x10cecc, 0)
    e.w32(0x10a390, player)
    e.w32(PLAYER, 0)
    e.w16(token, 0x100)
    e.stub(0x41740, pops=4)
    I3 = ctypes.c_int32 * 3
    reach = lib('msim').shim_objective_reach
    reach.argtypes = (I3, I3, ctypes.c_int32, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_int))
    cases = [((0, 0, 0), (x, 675, z), radius)
             for x, z in ((0, 0), (10000, 0), (0, 20000), (0, 20001), (65536, 0))
             for radius in (-1, 0, 675, 20000)]
    cases.append(((0, 0, 0), (65536, 20000, 0), 20000))
    for _ in range(n * 2):
        origin = [rnd.randint(-180000, 180000) for _ in range(3)]
        target = [c + rnd.randint(-20000, 20000) for c in origin]
        cases.append((origin, target, rnd.randint(100, 40000)))
    for origin, target, radius in cases:
        e.w32(nav + 0x10, radius)
        for axis, (a, b) in enumerate(zip(origin, target)):
            e.w32(player + 0x50 + 4 * axis, a)
            e.w32(nav + 0x18 + 4 * axis, b)
        for online, shown in ((0, 1), (1, 1), (1, 0)):
            e.w16(player + 0x14, 0x2000 if online else 0)
            e.w32(nav, shown)
            e.w32(nav + 0x24, 0)
            found = e.call(0x16280, eax=token, edx=0)
            expected = bool(found), bool(e.r8(nav + 0x24) & 0x20)
            visited = ctypes.c_int()
            result = reach(I3(*origin), I3(*target), radius, online, shown, ctypes.byref(visited))
            actual = bool(result), bool(visited.value)
            rep.check(actual == expected, f'{origin} to {target}, radius {radius}, online={online}, shown={shown}: DOS {expected}, port {actual}')


@test
def ai_nav_approach(rep, rnd, n):
    """GBL 0x22b80/0x22bd0 clamp the AI nav radius and select approach throttle."""
    e = gblemu.Emu()
    controller, inputs, unit = e.alloc(0x100), e.alloc(0x10), e.alloc(0x100)
    e.w32(controller + 0x4c, inputs)
    e.w32(controller + 0x20, unit)
    approach = lib('msim').shim_ai_nav_approach
    approach.argtypes = (ctypes.c_int32, ctypes.c_int32)
    for raw in (0, 100, 200, 10000, 20000, *(100 * rnd.randint(1, 65535) for _ in range(n))):
        e.w32(0x10a490, raw)
        radius = e.call(0x22b80, eax=0x100)
        for distance in (0, radius - 1, radius, 2 * radius, 2 * radius + 1):
            e.w32(controller + 0xc0, distance)
            expected = e.call(0x22bd0, eax=controller, edx=radius)
            actual = approach(raw, distance)
            rep.check(actual == expected, f'radius {raw}, distance {distance}: DOS {expected}, port {actual}')


@test
def ai_nav_geometry(rep, rnd, n):
    """AI steering and throttle share DOS's quantized waypoint geometry."""
    e = gblemu.Emu()
    load_target_geometry_tables(e)
    controller, inputs, unit = e.alloc(0x100), e.alloc(0x10), e.alloc(0x100)
    bearing, pitch, planar, slant = (e.alloc(4) for _ in range(4))
    e.w32(controller + 0x4c, inputs)
    e.w32(controller + 0x20, unit)
    I3 = ctypes.c_int32 * 3
    drive = lib('msim').shim_ai_nav_geometry
    drive.argtypes = (ctypes.c_int32, ctypes.c_int32, ctypes.c_int32, I3)
    drive.restype = None
    cases = [(x, z) for x, z in ((0, 0), (0, 10000), (7071, 7071), (14142, 14142),
                                (14143, 14143), (-11000, 31200), (-50, -10000))]
    cases += [(rnd.randint(-250000, 250000), rnd.randint(-250000, 250000)) for _ in range(n * 4)]
    for x, z in cases:
        e.call(0x2aee0, eax=x, edx=0, ebx=z, ecx=bearing, stack=(slant, planar, pitch))
        distance = e.rs32(planar)
        heading = rnd.randint(-180, 180) * 65536
        e.w32(controller + 0xc0, distance)
        e.w32(controller + 0xd4, e.r32(bearing))
        e.w32(controller + 0x60, heading)
        e.w32(inputs + 0xc, 0)
        throttle = e.call(0x22bd0, eax=controller, edx=10000)
        e.call(0x22ce0, eax=controller)
        turn = int(ctypes.c_float(e.rs32(inputs + 0xc)).value)  # AI input stored as float degrees.
        actual = I3()
        drive(x, z, heading, actual)
        expected = (distance, turn, throttle)
        rep.check(tuple(actual) == expected, f'goal {(x, z)}, heading {heading}: DOS {expected}, port {tuple(actual)}')


@test
def camera_jolt(rep, rnd, n):
    """GBL 0x28ff0 and 0x406b0 generate the camera's whole-tick impact offsets."""
    from unicorn.x86_const import UC_X86_REG_FPCW

    e = gblemu.Emu()
    e.uc.reg_write(UC_X86_REG_FPCW, 0x127f)   # The original C runtime's x87 control word.
    camera = e.alloc(0x200)
    e.w32(0xa795c, camera)
    e.w32(0xa669c, 1)
    I = ctypes.c_int32
    run = lib('msim').shim_camera_jolt
    run.argtypes = (I * 3, ctypes.POINTER(I), ctypes.c_int, ctypes.POINTER(I))
    run.restype = None
    samples = [((0, 620800, 0), [step] * 70) for step in (2, 3, 6, 12, 36, 32, 90)]
    for _ in range(n):
        direction = tuple(rnd.randint(-4 * 65536, 4 * 65536) for _ in range(3))
        samples.append((direction, rnd.choices((1, 2, 3, 6, 12, 17, 32, 55), k=40)))
    for direction, steps in samples:
        e.w32(0xa7a0c, 0)
        for axis in range(6):
            e.w32(camera + 4 * axis, 0)
        now = 1000
        e.w32(NOW, now)
        e.call(0x28ff0, eax=direction[0], edx=direction[1], ebx=direction[2])
        result = (I * (5 * len(steps)))()
        run((I * 3)(*direction), (I * len(steps))(*steps), len(steps), result)
        for i, step in enumerate(steps):
            if i:
                now += step
            e.w32(NOW, now)
            e.w32(TICKS, step)
            active = e.call(0x406b0)
            offsets = [e.rs32(camera + offset) for offset in (0, 4, 8, 0x10)] if active else [0] * 4
            want = (active, *offsets)
            actual = tuple(result[5 * i:5 * i + 5])
            rep.check(actual == want, f'direction {direction}, frame {i}, step {step}: DOS {want}, port {actual}')


@test
def scenery_box_segment(rep, rnd, n):
    """GBL 0x1eeb0 clips a segment to a box with fixed-point lengths and axis normals."""
    e = gblemu.Emu()
    obj, box, seg = e.alloc(0x78), e.alloc(0x18), e.alloc(0x38)
    e.w16(obj, 0x200)   # The world bounds are cached.
    e.w32(obj + 0x44, box)
    I3, I6, I7 = (ctypes.c_int32 * size for size in (3, 6, 7))
    clip = lib('msim').shim_scenery_box_segment
    clip.argtypes = (I3, I3, I6, I7)
    samples = [
        ((29359, 780, -32833), (-709, -12, -54), (27001, 28654, 0, 7000, -40000, -32000)),
        ((10, 10, 10), (15, 0, 0), (0, 100, 0, 100, 0, 100)),
        ((-100, -100, -100), (150, 150, 150), (0, 100, 0, 100, 0, 100)),
        ((-100, 100, 100), (100, 0, 0), (0, 100, 0, 100, 0, 100)),
    ]
    for case in range(n * 8):
        centre = [rnd.randint(-50000, 50000) for _ in range(3)]
        sizes = [rnd.randint(0, 1800) for _ in range(3)]
        bounds = [v for c, w in zip(centre, sizes) for v in (c - w, c + w)]
        start = [c + rnd.randint(-3000, 3000) for c in centre]
        delta = [c - v + rnd.randint(-2600, 2600) for c, v in zip(centre, start)]
        if case % 4 == 0:
            delta[case % 3] = rnd.choice((-1, 0, 1))
        if any(delta):
            samples.append((start, delta, bounds))
    for start, delta, bounds in samples:
        for i, value in enumerate(bounds):
            e.w32(box + 4 * i, value)
        for i, (value, change) in enumerate(zip(start, delta)):
            e.w32(seg + 4 * i, value)
            e.w32(seg + 12 + 4 * i, value + change)
            e.w32(seg + 24 + 4 * i, change)
        e.w32(seg + 0x34, 0)
        e.call(0x1dbb0, eax=seg)
        hit = e.call(0x1eeb0, eax=obj, edx=seg)
        want = (e.rs32(seg + 0x30), *(e.rs32(seg + 12 + 4 * i) for i in range(3)),
                *(e.rs32(0xa5ee4 + 4 * i) for i in range(3))) if hit else None
        out = I7()
        got = tuple(out) if clip(I3(*start), I3(*delta), I6(*bounds), out) else None
        rep.check(got == want, f'box {bounds}, start {start}, delta {delta}: DOS {want}, port {got}')


@test
def scenery_box_impact(rep, rnd, n):
    """GBL 0x1fef0 uses the clipped box ray even when entry is zero."""
    e = gblemu.Emu()
    head, obj, box, unit, control, scenery, unit_hit, out = (
        e.alloc(nbytes) for nbytes in (0x78, 0x78, 0x18, 0x80, 0x200, 4, 4, 12))
    e.w32(0xa5f6c, head)
    e.w32(head + 0x10, obj)
    e.w16(obj, 0x200)
    e.w32(obj + 0x24, 1)
    e.w32(obj + 0x44, box)
    e.w32(obj + 0x40, 3465)
    e.w32(control, unit)
    e.w32(control + 0xa4, 2)
    e.w32(control + 0xec, 600)
    e.w32(control + 0xd0, 675)
    e.stub(0x20320, pops=4)
    e.stub(0x207c0, pops=4)
    for i, coordinate in enumerate((-2000, 2000) * 3):
        e.w32(box + 4 * i, coordinate)
    impact = lib('msim').shim_scenery_box_impact
    I3, I6 = ctypes.c_int32 * 3, ctypes.c_int32 * 6
    impact.argtypes = (I3, I3, I3, I6)

    def move(change):
        e.w32(scenery, 0)
        count = e.call(0x1fef0, eax=control, edx=scenery, ebx=unit_hit, ecx=change[0],
                       stack=(*change[1:], out, out + 4, out + 8))
        return count, e.r32(scenery), tuple(e.rs32(out + 4 * axis) for axis in range(3))

    cases = [
        ((2000, 200, 500), (-10, 1, 3), (-90000, 10000, 40000)),
        ((1000, 200, 500), (-10, 1, 3), (-90000, 10000, 40000)),
        ((2600, 200, 500), (-10, 1, 3), (-90000, 10000, 40000)),
        ((2000, -2000, 500), (1, 0, 2), (-90000, 0, 40000)),
        ((2000, 2001, 500), (-10, -4, 3), (-90000, -24000, 40000)),
    ]
    for _ in range(n):
        start = (rnd.randint(1600, 2450), rnd.randint(-1750, 1750), rnd.randint(-1750, 1750))
        delta = (-rnd.randint(2, 250), rnd.randint(-90, 90), rnd.randint(-90, 90))
        velocity = tuple(value * 4700 for value in delta)
        cases.append((start, delta, velocity))
    for start, delta, velocity in cases:
        e.w32(control + 0xa8, 0)
        for i, (coordinate, speed) in enumerate(zip(start, velocity)):
            e.w32(unit + 0x50 + 4 * i, coordinate)
            e.w32(control + 0x104 + 4 * i, speed)
        hit, obj1, dest = move(delta)
        if hit:
            rebound = tuple(e.rs32(control + 0xf8 + 4 * i) for i in range(3))
            hit2, obj2, _ = move(tuple(b - a for a, b in zip(start, dest)))
            if hit2:
                rebound = tuple(v * 2 for v in rebound)
                if obj2 != obj1:
                    dest = start
        else:
            rebound = velocity
        port = I6()
        port_hit = impact(I3(*start), I3(*delta), I3(*velocity), port)
        expected = (bool(hit), dest + rebound)
        actual = (bool(port_hit), tuple(port))
        rep.check(actual == expected, f'start {start}, delta {delta}: DOS {expected}, port {actual}')


@test
def scenery_wall_contact(rep, rnd, n):
    """Reproduce the six original GBL wall contacts from the Maro jet replay."""
    I = ctypes.c_int32
    I2, I4 = I * 2, I * 4
    rebound = lib('msim').shim_scenery_wall_contact
    rebound.argtypes = (I2, I2, I2, I4)
    rebound.restype = None
    samples = [
        ((37714, -30211), (-35, 99), (-372990, 1098102), (37681, -30122, 96719, 276869)),
        ((37681, -30122), (8, 27), (96191, 314153), (37682, -30135, -23304, 79556)),
        ((37682, -30135), (-3, 9), (-23250, 118166), (37678, -30122, 19082, 57850)),
        ((37678, -30122), (1, 7), (19040, 96526), (37675, -30157, -3491, 24741)),
        ((37675, -30157), (-1, 4), (0, 63507), (37669, -30133, 7468, 30242)),
        ((37669, -30133), (0, 2), (6478, 26210), (37669, -30178, 0, 7032)),
    ]
    for start, step, velocity, want in samples:
        result = I4()
        rebound(I2(*start), I2(*step), I2(*velocity), result)
        actual = tuple(result)
        rep.check(actual == want, f'start {start}, step {step}: DOS {want}, port {actual}')


@test
def free_fall(rep, rnd, n):
    """GBL 0x2731a integrates unpowered vertical motion in whole centimetres."""
    e = gblemu.Emu()
    I2 = ctypes.c_int32 * 2
    fall = lib('combat').shim_fall
    fall.argtypes = (ctypes.c_int32, ctypes.c_int32, ctypes.c_int32, I2)
    frame = e.alloc(0x82)
    fixtures = [(0, 388, 37), (-455124, 388, 48), (-70329, 388, 45),
                (0, 388, 1), (0, 388, 0), (0x10000, 388, 1)]
    fixtures += [(rnd.randint(-4000000, 4000000), rnd.randint(0, 8000), rnd.randrange(100))
                 for _ in range(n * 4)]
    for velocity, gravity, ticks in fixtures:
        e.w32(TICKS, ticks)
        e.w32(frame + 0x7a, -gravity)
        e.w32(frame + 0x32, velocity)
        e.w32(frame + 0x1e, 0)
        e.run(0x2731a, 0x2733b, ebp=frame)
        want = (e.rs32(frame + 0x1e), e.rs32(frame + 0x32))
        out = I2()
        fall(velocity, gravity, ticks, out)
        rep.check(tuple(out) == want, f'v={velocity}, g={gravity}, ticks={ticks}: DOS {want}, port {tuple(out)}')


@test
def cheat_blast(rep, rnd, n):
    """Check the kaboom cheat's position, capped radius, duration, and wave damage."""
    e = gblemu.Emu()
    target, effect, geometry = (e.alloc(size) for size in (0x78, 0x70, 0x44))
    e.w32(effect + 0x6c, geometry)
    slot = 0x16af50 + 254 * 40
    e.w32(slot + 0x24, 0x16)
    e.stub(0x3f280)
    e.stub(0x52040, pops=28)
    damage = 0

    def note_damage(em):
        nonlocal damage
        damage += (em.arg(0) * em.rs32(TICKS)) >> 2

    e.stub(0x52900, note_damage, pops=8)
    e.stub(0x52a70, pops=4)
    e.stub(0x2c180, pops=4)
    I3 = ctypes.c_int32 * 3
    blast = lib('msim').shim_cheat_blast
    blast.argtypes = (I3, ctypes.c_int32, ctypes.POINTER(ctypes.c_int32), ctypes.c_int32,
                      ctypes.POINTER(ctypes.c_int32))
    for _ in range(n):
        p = tuple(rnd.randrange(-80000, 80000) for _ in range(3))
        radius = rnd.choice((0, 75, 650, 4200))
        ticks = [rnd.choice((1, 7, 30, 51, 701)) for _ in range(48)]
        for axis, coord in enumerate(p):
            e.w32(target + 0x50 + 4 * axis, coord)
        e.w32(slot, effect if radius else 0)
        e.w32(geometry + 0x40, radius)
        e.call(0x53010, eax=target)
        expected = [e.rs32(0x165778 + 4 * i) for i in range(3)] + [e.rs32(0x1657a4)]
        damage = 0
        for t in ticks:
            e.w32(TICKS, t)
            e.call(0x530d0)
            expected.extend((e.rs32(0x165784), e.rs32(0xafec8), damage))
        out = (ctypes.c_int32 * len(expected))()
        blast(I3(*p), radius, (ctypes.c_int32 * len(ticks))(*ticks), len(ticks), out)
        rep.check(tuple(out[:4]) == tuple(expected[:4]), (p, radius, expected[:4], out[:4]))
        for i, t in enumerate(ticks):
            at = 4 + i * 3
            rep.check(out[at:at+3] == expected[at:at+3], (p, radius, i, t, expected[at:at+3], out[at:at+3]))


@test
def detached_damage(rep, rnd, n):
    """The detached part pool takes direct and expanding area damage."""
    e = gblemu.Emu()
    part = e.alloc(0x78)
    mesh = e.alloc(0x44)
    row = 0x10eff4 + 17 * 3
    e.write(0x10eff4, bytes(17 * 129))
    e.w32(part + 0x6c, mesh)
    e.w32(row + 1, part)
    I3 = ctypes.c_int32 * 3
    damage_part = lib('msim').shim_debris_damage
    damage_part.argtypes = (I3, I3) + (ctypes.c_int32,) * 5
    e.stub(0x2bb80, lambda em: em.w8(row, 0))
    for i in range(n * 6):
        impact = tuple(rnd.randrange(-10000, 10000) for _ in range(3))
        radius, blast_radius = rnd.randint(50, 1200), rnd.randint(150, 8000)
        x = rnd.choice((0, radius + blast_radius, radius + blast_radius - 1, radius + blast_radius + 1))
        centre = (impact[0] + x, impact[1] + rnd.choice((0, 500)), impact[2])
        ticks, rate = rnd.randint(1, 200), rnd.randrange(0, 65536)
        point_damage = (rate * ticks + 32768) >> 16
        direct = i % 2
        if direct:
            point_damage = rnd.randrange(1, 30) << 16
        hp = rnd.choice((0x100000, point_damage, max(0, point_damage - 1), point_damage + 1))
        e.w8(row, 1)
        e.w32(row + 9, hp)
        e.w32(mesh + 0x40, radius)
        for axis, coordinate in enumerate(centre):
            e.w32(mesh + 0x34 + 4 * axis, coordinate)
        if direct:
            e.call(0x2bc80, eax=3, edx=point_damage)
        else:
            e.w32(TICKS, ticks)
            e.call(0x2c180, eax=impact[0], edx=impact[1], ebx=impact[2], ecx=blast_radius, stack=(rate,))
        expected = e.rs32(row + 9) if e.r8(row) else -1
        got = damage_part(I3(*centre), I3(*impact), radius, blast_radius, hp, point_damage, direct)
        rep.check(got == expected, (centre, impact, radius, blast_radius, hp, point_damage, direct, expected, got))

    projectile = lib('msim').shim_debris_projectile
    projectile.argtypes = (ctypes.c_int32, I3)
    for hp in (0x100000, 18 << 16, 20 << 16):
        e.w8(row, 1)
        e.w32(row + 9, hp)
        e.call(0x2bc80, eax=3, edx=18 << 16)
        expected = (0, e.rs32(row + 9) if e.r8(row) else -1, 0)
        result = I3()
        projectile(hp, result)
        rep.check(tuple(result) == expected, (hp, expected, tuple(result)))


@test
def landing_damage(rep, rnd, n):
    """GBL 0x2777b applies the fixed-point landing impact to both legs."""
    e = gblemu.Emu()
    frame, controller, difficulty = e.alloc(0x82), e.alloc(0xf4), e.alloc(8)
    e.w32(frame + 0x7e, controller)
    e.w32(DIFPTR, difficulty)
    e.w8(difficulty + 3, 1)
    hits = []
    e.stub(0x265e0, lambda em: hits.append((em.reg('ebx'), gblemu.s32(em.reg('edx')))))
    impact = lib('combat').shim_landing_impact
    impact.argtypes = (ctypes.c_int32,)
    cases = [-0x102762 + i for i in range(-64, 65)]
    cases += [rnd.randint(-0x2000000, 0x200000) for _ in range(n * 3)]
    for velocity in cases:
        hits.clear()
        e.w32(frame + 0x32, velocity)
        e.run(0x2777b, 0x277c7, ebp=frame)
        damage = impact(velocity)
        want = [(8, damage), (7, damage)] if velocity < -0x102762 else []
        rep.check(hits == want, f'{velocity}: DOS {hits}, port {want}')


@test
def landing_contact(rep, rnd, n):
    """GBL sets ground contact at exact equality and clamps vertical motion below the surface."""
    e = gblemu.Emu()
    I4 = ctypes.c_int32 * 4
    frame, controller, unit, difficulty = (e.alloc(size) for size in (0x82, 0xf4, 0xc0, 8))
    e.w32(frame + 0x7e, controller)
    e.w32(controller, unit)
    e.w32(DIFPTR, difficulty)
    e.stub(0x28f60)
    step = lib('combat').shim_landing_contact
    step.argtypes = (ctypes.c_int32,) * 3 + (I4,)
    for _ in range(n):
        velocity, ticks = rnd.randint(-3200000, -1000), rnd.randint(1, 45)
        end_velocity = velocity - 1940 * ticks
        for clearance in (-1, 0, 1):
            e.w32(frame + 0x26, clearance)
            e.w32(frame + 0x32, end_velocity)
            e.run(0x276db, 0x277ec, ebp=frame, eax=unit, esi=clearance)
            y = e.rs32(frame + 0x26)
            want = y, e.rs32(frame + 0x32), end_velocity if y > clearance else 0, e.r32(unit + 0x78)
            out = I4()
            step(velocity, ticks, clearance, out)
            rep.check(tuple(out) == want, f'{(velocity, ticks, clearance)}: DOS {want}, port {tuple(out)}')


@test
def jet_lift(rep, rnd, n):
    """GBL 0x270a6 damps lift as the unit rises, then 0x2731a advances the vertical motion."""
    e = gblemu.Emu()
    I2 = ctypes.c_int32 * 2
    lift = lib('combat').shim_jet_lift
    lift.argtypes = (ctypes.c_int32,) * 6 + (I2,)
    frame, controller, unit, controls = (e.alloc(size) for size in (0x82, 0xf4, 0xc0, 0x30))
    e.w32(frame + 0x7e, controller)
    e.w32(controller, unit)
    e.w32(unit + 0x4c, controls)
    cases = [(0, 1940, 6467, 2000, 0, 22), (99594, 1940, 6467, 2000, 0, 22),
             (78765, 1940, 6467, 2000, 1, 22), (-76252, 1940, 6467, 2000, 1, 22)]
    cases += [(rnd.randint(-1000000, 1000000), rnd.randint(0, 8000), rnd.randint(0, 35000),
               rnd.choice((2000, 10000, 20000, 100000)), rnd.randrange(3), rnd.randrange(64))
              for _ in range(n * 6)]
    for velocity, gravity, thrust, damping, direction, ticks in cases:
        e.w32(TICKS, ticks)
        e.w32(0xa5bd8, gravity)
        e.w32(0xa6674, damping)
        e.w32(controller + 0xf0, thrust)
        e.w32(controls + 0xc, int(direction == 1))
        e.w8(controls + 0x20, int(direction == 2))
        e.w32(frame + 0x7a, -gravity)
        e.w32(frame + 0x32, velocity)
        e.w32(frame + 0x1e, 0)
        e.run(0x270a6, 0x2733b, ebp=frame, ecx=velocity, edx=0, esi=0, edi=0)
        want = e.rs32(frame + 0x1e), e.rs32(frame + 0x32)
        out = I2()
        lift(velocity, gravity, thrust, damping, int(direction != 0), ticks, out)
        rep.check(tuple(out) == want, f'{(velocity, gravity, thrust, damping, direction, ticks)}: DOS {want}, port {tuple(out)}')


@test
def jet_burn(rep, rnd, n):
    """GBL 0x27f27 consumes fuel and adds heat on whole ticks while the jets are held."""
    e = gblemu.Emu()
    I4 = ctypes.c_int32 * 4
    burn = lib('combat').shim_jet_burn
    burn.argtypes = (ctypes.c_int,) * 4 + (I4,)
    frame, controller, unit, controls = (e.alloc(size) for size in (0x10, 0xf4, 0xc0, 0x30))
    frame += 8
    e.w32(controller, unit)
    e.w32(controller + 0xa4, 2)
    e.w32(unit + 0x4c, controls)
    e.w8(controls + 0x1d, 1)
    e.stub(0x28e50)
    cases = [(fuel, 2, infinite, ticks) for ticks in (0, 1, 6, 7, 22)
             for fuel in (-2, 0, max(0, ticks - 1), ticks, ticks + 1) for infinite in (0, 1)]
    cases += [(rnd.randint(0, 1820), rnd.randint(1, 12), rnd.randrange(2), rnd.randint(0, 120))
              for _ in range(n * 3)]
    for fuel, jets, infinite, ticks in cases:
        e.w32(TICKS, ticks)
        e.w32(0xa667c, infinite)
        e.w32(frame - 4, 1)
        e.w32(controller + 0x94, 0)
        e.w32(controller + 0xc4, fuel)
        e.w32(controller + 0xc8, jets)
        e.w8(unit + 0x80, 5)
        e.run(0x27f27, 0x28007, esi=controller, ebp=frame)
        active = int(e.r8(unit + 0x80) == 0)
        want = active, active, e.rs32(controller + 0xc4), e.rs32(controller + 0x94)
        out = I4()
        burn(fuel, jets, infinite, ticks, out)
        rep.check(tuple(out) == want, f'{(fuel, jets, infinite, ticks)}: DOS {want}, port {tuple(out)}')


@test
def jet_refill(rep, rnd, n):
    """DOS recharge uses a quarter of a frame's whole ticks and caps a full tank."""
    e = gblemu.Emu()
    refill = lib('combat').shim_jet_refill
    refill.argtypes = (ctypes.c_int,) * 3
    controller = e.alloc(0xc8)
    cases = [(fuel, ticks) for fuel in (-2, 0, 1819, 1820, 1825) for ticks in range(4, 33)]
    cases += [(rnd.randrange(1821), rnd.randrange(4, 121)) for _ in range(n)]
    for fuel, ticks in cases:
        e.w32(TICKS, ticks)
        e.w32(controller + 0xc4, fuel)
        e.run(0x27f27 if fuel < 0 else 0x27fd7, 0x28007, esi=controller)
        want = e.rs32(controller + 0xc4)
        actual = refill(fuel, ticks, 1)
        rep.check(actual == want, f'{(fuel, ticks)}: DOS {want}, port {actual}')
    for ticks in (1, 2, 3):
        actual = refill(0, ticks, 182)
        rep.check(abs(actual - 30 * ticks) <= 1, f'{ticks}: short-frame refill after 182 frames: {actual}')


@test
def dos_unit_probe(rep, rnd, n):
    """DOS AI probes use 0x3b1d5 with the ordinary segment length, even on long segments."""
    e = gblemu.Emu()
    port = lib('msim')
    probe = port.shim_dos_probe
    obstacle = port.shim_dos_obstacle
    I3 = ctypes.c_int32 * 3
    probe.argtypes = (I3, I3, I3, ctypes.c_int32)
    obstacle.argtypes = (I3, I3, I3, ctypes.c_int32, ctypes.c_int)
    obj, seg = e.alloc(0x44), e.alloc(0x38)
    head, result = e.alloc(0x44), e.alloc(4)
    e.w32(0xa5f6c, head)
    e.w32(head + 0x10, obj)
    e.w32(obj + 0x24, 6)
    start = (4437, 18470, 90977)
    cases = [((0, -8000, 0), (4437, 16000, 90977), 500),
             ((0, 0, 1000), start, 600),
             ((0, 0, 2000), (5700, 18470, 91977), 500)]
    for _ in range(n * 5):
        move = tuple(rnd.randint(-8000, 8000) for _ in range(3))
        centre = tuple(x + delta // 2 + rnd.randint(-1200, 1200) for x, delta in zip(start, move))
        cases.append((move, centre, rnd.randint(100, 2000)))
    for move, centre, radius in cases:
        for i in range(3):
            e.w32(seg + 4 * i, start[i])
            e.w32(seg + 12 + 4 * i, start[i] + move[i])
            e.w32(seg + 24 + 4 * i, move[i])
            e.w32(obj + 0x34 + 4 * i, centre[i])
        e.w32(seg + 0x34, 0)
        e.w32(obj + 0x40, radius)
        e.call(0x1dbb0, eax=seg)
        hit = e.call(0x3b1d5, eax=obj, edx=seg) != 0x7fffffff
        got = probe(I3(*start), I3(*move), I3(*centre), radius)
        rep.check(got == hit, f'move {move}, sphere {centre, radius}: DOS {hit}, port {got}')
        for cockpit_class in (0, 0x50, 0xa0):
            # GBL 0x2dfd3 checks the class of the nearest entry.
            e.w32(obj + 0x2, cockpit_class)
            for axis in range(3):
                e.w32(seg + 12 + 4 * axis, start[axis] + move[axis])
                e.w32(seg + 24 + 4 * axis, move[axis])
            e.w32(seg + 0x34, 0)
            e.call(0x1dbb0, eax=seg)
            nearest = bool(e.call(0x1c640, eax=seg, edx=result, ebx=1))
            expected = (1 | (2 if cockpit_class == 0x50 else 0)) if nearest else 0
            actual = obstacle(I3(*start), I3(*move), I3(*centre), radius, cockpit_class)
            rep.check(actual == expected,
                      f'move {move}, sphere {centre, radius}, class={cockpit_class:#x}: DOS {expected}, port {actual}')



@test
def projectile_sphere(rep, rnd, n):
    """GBL 0x3b1d5 against the same integer projectile segment and collision sphere."""
    from unicorn.x86_const import UC_X86_REG_FPCW

    e = gblemu.Emu()
    # Use the x87 reset precision for 0x1dc40's sqrt and 0.5 rounding.
    e.uc.reg_write(UC_X86_REG_FPCW, 0x037f)
    I3 = ctypes.c_int32 * 3
    run = lib('msim').shim_projectile_sphere
    run.argtypes = (I3, I3, I3, ctypes.c_int32)
    run.restype = ctypes.c_int32
    # Type-6 Wolf Sub pieces as the player torpedo passes them in PETE.
    samples = [
        ((3872, 18600, 82856), (-96, 323, 465), (5132, 18372, 84607), 1344),
        ((3872, 18600, 82856), (-96, 323, 465), (3712, 18583, 83415), 551),
        ((3931, 18279, 82406), (-91, 518, 484), (3765, 18583, 83337), 551),
        ((3950, 18400, 83200), (-3, 4, 5), (3765, 18583, 83337), 551),
        ((69307, -24952, -66598), (-1272, -2969, -3581), (67467, -27729, -69610), 1320),
    ]
    for case in range(n * 15):
        start = [rnd.randint(-100000, 100000) for _ in range(3)]
        delta = [rnd.randint(-5000, 5000) // (1 if case % 2 else 10) for _ in range(3)]
        centre = [a + d + rnd.randint(-600, 600) for a, d in zip(start, delta)]
        radius = rnd.randint(0, 2000)
        samples.append((start, delta, centre, radius))
    for start, delta, centre, radius in samples:
        e.reset_data()
        obj = e.alloc(0x44)
        seg = e.alloc(0x38)
        for k in range(3):
            e.w32(seg + k * 4, start[k])
            e.w32(seg + 12 + k * 4, start[k] + delta[k])
            e.w32(seg + 24 + k * 4, delta[k])
            e.w32(obj + 0x34 + k * 4, centre[k])
        e.w32(obj + 0x40, radius)
        a, b, c = sorted(map(abs, delta))
        e.call(0x1dc40 if c + (a + b) // 4 > 3000 else 0x1dbb0, eax=seg)
        if e.rs32(seg + 0x30) <= 0: continue
        want = e.call(0x3b1d5, eax=obj, edx=seg)
        got = run(I3(*start), I3(*delta), I3(*centre), radius)
        rep.check(want == got, f'entry DOS {want}, port {got}: {(start, delta, centre, radius)}')

    # 0x516b0 uses the nearest-object query for every projectile. A short
    # step starting inside a sphere still takes the original 10 cm entry.
    unit_contact = lib('msim').shim_projectile_unit_contact
    unit_contact.argtypes = (I3, I3, I3, ctypes.c_int32, I3)
    debris_contact = lib('msim').shim_debris_contact
    debris_contact.argtypes = unit_contact.argtypes
    head, lump, ray, hit_object = (e.alloc(0x44), e.alloc(0x44), e.alloc(0x38), e.alloc(4))
    e.w32(0xa5f6c, head)
    e.w32(head + 0x10, lump)
    e.w32(lump + 0x24, 6)
    starts = [((60, 80, 400), (0, 0, 2), (60, 80, 400), 250),
              ((100, 80, 400), (0, 0, 10), (60, 80, 400), 250),
              ((100, 80, 400), (0, 0, 2), (60, 80, 800), 250),
              ((0, 0, 0), (0, 0, 500), (0, 0, 210), 250),
              ((0, 0, 0), (0, 0, 500), (200, 0, 400), 250)]
    for _ in range(n * 3):
        origin = tuple(rnd.randint(-4000, 4000) for _ in range(3))
        delta = tuple(rnd.randint(-500, 500) for _ in range(3))
        centre = tuple(x + d // 2 + rnd.randint(-250, 250) for x, d in zip(origin, delta))
        starts.append((origin, delta, centre, rnd.randint(50, 400)))
    for index, (origin, delta, centre, radius) in enumerate(starts):
        for axis in range(3):
            e.w32(ray + axis * 4, origin[axis])
            e.w32(ray + 0xc + axis * 4, origin[axis] + delta[axis])
            e.w32(ray + 0x18 + axis * 4, delta[axis])
            e.w32(lump + 0x34 + axis * 4, centre[axis])
        e.w32(ray + 0x34, 0)
        e.w32(lump + 0x2, 0x50 if index % 2 else 0x100)
        e.w32(lump + 0x40, radius)
        e.call(0x1dbb0, eax=ray)
        hit = bool(e.call(0x1c640, eax=ray, edx=hit_object, ebx=2))
        expected = tuple(e.rs32(ray + 0xc + axis * 4) for axis in range(3)) if hit else None
        actual = I3()
        group = unit_contact(I3(*origin), I3(*delta), I3(*centre), radius, actual)
        rep.check(group == (3 if hit else 0) and (not hit or tuple(actual) == expected),
                  f'start {origin}, step {delta}, sphere {centre, radius}: DOS {expected}, port {group, tuple(actual)}')
        debris = I3()
        found = debris_contact(I3(*origin), I3(*delta), I3(*centre), radius, debris)
        rep.check(bool(found) == hit and (not hit or tuple(debris) == expected),
                  f'detached sphere {centre, radius}: DOS {expected}, port {found, tuple(debris)}')

@test
def projectile_launch(rep, rnd, n):
    """GBL 0x40500 and 0x54730, same mount, aim point, object radius, and dispersion roll."""
    e = gblemu.Emu()
    e.stub(0x1e350, ret=0, pops=4)
    e.stub(0x3b475, ret=0)
    e.stub(0x3b347, ret=0)
    launch = lib('msim').shim_projectile_launch
    F3, I6 = ctypes.c_float * 3, ctypes.c_int32 * 6
    launch.argtypes = (F3, F3, ctypes.c_int, ctypes.c_int, ctypes.c_int, I6)
    origin, course, owner, shot, table, mesh = [e.alloc(0x80) for _ in range(6)]
    e.w32(owner + 0x48, origin)
    e.w32(shot + 0x6c, mesh)
    directions = [(0, 0, 1), (0, 1, 0), (11, -42, 99), (-653, 41, -771), (0, 0, 0)]
    directions += [tuple(rnd.randint(-100000, 100000) for _ in range(3)) for _ in range(n)]
    for i, offset in enumerate(directions):
        dispersion = (-100, -1, 0, 14, 99)[i % 5]
        radius = (0, 306, 530)[i % 3]
        start = tuple(rnd.randint(-100000, 100000) for _ in range(3))
        end = tuple(p + d for p, d in zip(start, offset))
        for axis in range(3):
            e.w32(origin + 0x60 + axis * 4, start[axis])
            e.w32(course + axis * 4, offset[axis])
        e.w32(mesh + 0x40, radius)
        e.w32(shot + 0x74, 0)
        e.call(0x40500, eax=course, edx=course + 4, ebx=course + 8)
        direction = tuple(e.rs32(course + axis * 4) for axis in range(3))
        for speed, spread, no_push in ((10, True, False), (227, False, False), (456, False, True)):
            calls = []
            e.stub(0x4af60, lambda em: calls.append(em.reg('eax')) or dispersion + 100)
            e.w8(table + 8, 0x40 if no_push else 0)
            e.call(0x54730, eax=owner, edx=shot, ebx=direction[0], ecx=direction[1],
                   stack=(direction[2], int(spread), table))
            velocity = tuple(int(ctypes.c_float(v * speed).value) for v in direction)
            want = tuple(e.rs32(shot + 0x30 + axis * 4) for axis in range(3)) + velocity
            out = I6()
            launch(F3(*start), F3(*end), speed, 0 if no_push else radius, dispersion if spread else 0, out)
            rep.check(tuple(out) == want and calls == ([200] if spread else []),
                      f'course {offset} radius {radius} speed {speed} roll {dispersion}: DOS {want}, port {tuple(out)}')


def main():
    args = sys.argv[1:]
    n, seed = 30, 1
    while args and args[0].startswith('-'):
        o = args.pop(0)
        if o == '-n': n = int(args.pop(0))
        elif o == '-s': seed = int(args.pop(0))
    names = args or list(TESTS)
    ok = True
    for nm in names:
        rep = Report(nm)
        TESTS[nm](rep, random.Random(seed), n)
        ok &= rep.done()
    sys.exit(0 if ok else 1)

if __name__ == '__main__':
    main()
