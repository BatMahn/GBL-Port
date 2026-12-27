#!/usr/bin/env python3
"""GBL HUD check (agent K, 2026-10-21): the 14-weapon list and the target viewer on GBL's CPIT layout.

    python3 tests/gbl/gbl_hud_check.py [GBL_GAME_DIR]      (default /home/claude/GBL-game: install/ = the GBL files)

Runs glview headless on BASSSCN1 and checks, from the TEST ONLY hooks in tools/glview.c:
  - MW2_WEAPON_ORDER: a Dire Wolf DRW00USR (14 weapons) cycles row by row, left then right, over GBL's 7-row columns
    (windows 3-9 / 10-16, GBL MW2.EXE 0x32be0) and never stops on the AMS (0x53af0: table flags +0x08 bit 4) - the
    order DOSBox shows (/home/claude/gbl/ref/K_dw_c*.png);
  - a Timber Wolf TBR00STD (10 weapons) gets the same windows as DOSBox K_tb_*.png (left LLASER MLASER SLASER MPLAS
    LRM20, right LLASER MLASER MGun LRM20 MGun);
  - MW2_HUD_RECTS: the target viewer is CPIT rect 17 (10,145,52,34 -> 20,348 - 124,430 at 640x480), not rect 13 (a
    right-column weapon window in GBL's layout).
  - Overlapping group keys share a trigger latch, and cockpit damage slot 17 controls the target viewer.
  - Group Fire follows the selected weapon, Ctrl+Z stays reset, and Ctrl+Up looks down.
  - Target camera draws the model against black inside the same frame as the wireframe view.
  - Titanium Image Enhancement draws coloured outlines and black polygon interiors.
Exits 1 on a failure, 2 if the game folder or the program is missing.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
GAME = sys.argv[1] if len(sys.argv) > 1 else '/home/claude/GBL-game'
GLVIEW = os.path.join(REPO, 'glview')


def userstar(path, skel, mek, bwd_id, mek_id):
    """A one-GPS USERSTAR.BWD (src/lance.c layout: +8 MEK id, +10 BWD id, +36 skeleton, +45 loadout)."""
    g = bytearray(92)
    g[0:4] = b'GPS\0'
    g[4:8] = struct.pack('<I', 92)
    g[8:12] = struct.pack('<HH', mek_id, bwd_id)
    g[13] = 1   # the lance leader; +14 0 = the player
    g[32:36] = struct.pack('<HH', 6, 0x400)
    g[36:36 + len(skel)] = skel.encode()
    g[45:45 + len(mek)] = mek.encode()
    g[54:58] = b'Test'
    rev = b'REV\0' + struct.pack('<I', 12) + b'1.22'
    dtbl = b'DTBL' + struct.pack('<I', 28) + bytes(20)
    body = rev + dtbl + bytes(g)
    with open(path, 'wb') as f:   # header: tag, file size, 0x5c (as tools/mkstar / the shell write it)
        f.write(b'BWD\0' + struct.pack('<II', 12 + len(body), 0x5c) + body)


def run(inst, extra, titanium=None, scene='BASSSCN1', startup=False):
    e = {k: v for k, v in os.environ.items() if not k.startswith('MW2_')}
    e.update({'MW2_INSTALL_DIR': inst, 'MW2_CD_DIR': os.path.join(GAME, 'cd'), 'MW2_CD_DATA': 'GBL',
              'MW2_EDITION': 'dos', 'SDL_VIDEODRIVER': 'offscreen', 'SDL_AUDIO_DRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy',
              'MW2_SIZE': '640x480', 'MW2_AUTOPILOT': '1.5,0,-999,0,%s,1' % os.path.join(inst, 'final.ppm')})
    if not startup:
        e['MW2_NO_STARTUP'] = '1'
    e.update(extra)
    prj = os.path.join(inst, 'MW2.PRJ')
    p = subprocess.run([GLVIEW, prj, titanium or prj, 'titanium' if titanium else 'dos', '@', scene],
                       env=e, cwd=REPO, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=180)
    return p.stdout.decode('latin-1')


def main():
    src = os.path.join(GAME, 'install')
    if not os.path.isfile(os.path.join(src, 'MW2.PRJ')) or not os.path.isfile(GLVIEW):
        print('SKIP: need %s/MW2.PRJ and %s (make glview)' % (src, GLVIEW))
        return 2
    work = tempfile.mkdtemp(prefix='gblhud_')
    inst = os.path.join(work, 'install')
    os.makedirs(inst)
    for e in os.listdir(src):
        if e.upper() in ('INPUT.MAP', 'MW2MSN.CFG'):
            continue
        p = os.path.join(src, e)
        os.symlink(os.path.realpath(p), os.path.join(inst, e))
    with open(os.path.join(inst, 'INPUT.MAP'), 'w', encoding='ascii') as f:
        f.write('weapon_fire_group_1 {\n\t+ keyboard\tNUMLock\n}\n'
                'weapon_fire_group_2 {\n\t+ keyboard\tGreySlash\n}\n')
    fails = 0

    def check(name, ok, detail=''):
        nonlocal fails
        print('%s %s %s' % ('PASS' if ok else 'FAIL', name, detail if not ok else ''))
        fails += not ok

    def with_star(skel, mek, bwd_id, mek_id, extra):
        sp = os.path.join(inst, 'USERSTAR.BWD')
        if os.path.lexists(sp):
            os.remove(sp)
        userstar(sp, skel, mek, bwd_id, mek_id)
        return run(inst, extra)

    # GBL-Port #4. The DOS projection puts level aim one row above the midpoint.
    # At heights above 768 the sprite grows, but its anchor stays on the aim ray.
    for width, height in ((1024, 768), (3440, 1440)):
        size = f'{width}x{height}'
        log = with_star('timbrwlf', 'tbr00std', 38, 105, {
            'MW2_SIZE': size, 'MW2_HUD_RECTS': '1',
            'MW2_AUTOPILOT': '0.01,0,-999,0,%s,1' % os.path.join(work, 'reticle.ppm'),
        })
        anchors = re.findall(r'^RETICLE_PX (.*)$', log, re.M)
        expected = f'{width // 2} {height // 2 - 1} projected=1'
        check('level reticle at ' + size, anchors and all(a == expected for a in anchors),
              str(anchors) if anchors else log[-500:])

    # The Dire Wolf archive IDs take priority over stale Timber Wolf names.
    out = with_star('timbrwlf', 'tbr00std', 17, 153, {'MW2_WEAPON_ORDER': '1', 'MW2_DEBUG_LOADOUT': '1'})
    check('GPS archive IDs take priority over stale names', 'player loadout DRW00USR\n' in out)
    order = [(m.group(1), int(m.group(2))) for m in re.finditer(r'^weapon \d+ (.+) window (\d+)$', out, re.M)]
    want = [('Torpedo', 3), ('MGun', 4), ('Inf SRM', 11)]   # L1, L2, R2 (R1 = AMS skipped)
    wins = [w for _, w in order]
    check('direwolf weapon count', len(order) == 14, str(order))
    check('direwolf starts Torpedo L1, L2, R2', order[:3] == want, str(order[:3]))
    check('direwolf order row by row', wins[:12] == [3, 4, 11, 5, 12, 6, 13, 7, 14, 8, 15, 9], str(wins))
    check('direwolf never the AMS', not any(n == 'AMS' for n, _ in order), str(order))
    # Timber Wolf TBR00STD (MEK id 105, BWD TIMBRWLF 38): 10 weapons, 5 a side
    out = with_star('timbrwlf', 'tbr00std', 38, 105, {
        'MW2_WEAPON_ORDER': '1', 'MW2_HUD_RECTS': '1', 'MW2_TEST_TARGET': '0',
        'MW2_GROUPS': '2:1', 'MW2_HOLD': '0.15-0.4:numlock,0.15-0.65:kpdivide,0.9-1.15:kpdivide',
        'MW2_TEST_DISPLAY': '0.5:17:3', 'MW2_KEYS': '0.8:ctrl+t', 'MW2_STATE_DUMP': '/0.05', 'MW2_TEST_FPS': '20',
        'MW2_TEST_SPARSE': '1', 'MW2_TEST_PASSIVE': '1',
    })
    order = [(m.group(1), int(m.group(2))) for m in re.finditer(r'^weapon \d+ (.+) window (\d+)$', out, re.M)]
    left = [n for n, w in sorted(order, key=lambda x: x[1]) if 3 <= w <= 9]
    right = [n for n, w in sorted(order, key=lambda x: x[1]) if 10 <= w <= 16]
    check('timberwolf left column', left == ['LLASER', 'MLASER', 'SLASER', 'MPLAS', 'LRM20'], str(left))
    check('timberwolf right column', right == ['LLASER', 'MLASER', 'MGun', 'LRM20', 'MGun'], str(right))
    vr = [l for l in out.splitlines() if l.startswith('HUDRECT viewer')]
    check('target viewer is CPIT rect 17', bool(vr) and vr[0].split()[3:7] == ['20', '348', '124', '430'], str(vr[:1]))
    states = [dict(re.findall(r'\b(\w+)=([^ ]+)', line)) for line in out.splitlines() if line.startswith('STATE ')]
    armed = [float(frame['t']) for frame in states if frame['weapons'].split(';')[1].split(':')[1] == '2']
    check('lower-priority group waits for a fresh press', bool(armed) and 0.9 <= min(armed) < 1.15, str(armed))
    final = states[-1] if states else {}
    check('damage at slot 17 fills the target viewer with static after clearing the target',
          final.get('lvl') == '0,0,3' and final.get('snow') == '0,1' and
          all(final.get(field) == '-1' for field in ('tgt', 'thing', 'nav')))

    # SACH DOS replay: keyboard enhancement waits through startup, the Systems menu
    # can set it early, and each vision mode can be switched off independently.
    out = run(inst, {
        'MW2_AUTOPILOT': '11.5,-9,0,0,%s,1' % os.path.join(work, 'vision.ppm'),
        'MW2_KEYS': ('0.6:backspace,0.7:quote,0.8:n,0.9:backslash,1:w,2:l,3:w,4:u,4.5:2,5:1,5.5:esc,'
                     '9:w,9.5:l,10:w,10.5:quote,10.7:backslash,11.1:6'),
        'MW2_GROUPS': '2:1',
        'MW2_STATE_DUMP': '/0.05', 'MW2_TEST_FPS': '20', 'MW2_TEST_SPARSE': '1',
    }, scene='SACHSCN1', startup=True)
    states = [dict(re.findall(r'\b(\w+)=([^ ]+)', line)) for line in out.splitlines() if line.startswith('STATE ')]
    times = (1.3, 2.3, 3.3, 4.8, 5.3, 9.3, 9.8, 10.3)
    vision = []
    powers = []
    for t in times:
        frame = next((state for state in states if float(state['t']) >= t), {})
        vision.append(frame.get('vision'))
        powers.append(frame.get('pow'))
    check('DOS vision modes follow keyboard startup and Systems menu rules',
          vision == ['0', '1', '1', '3', '2', '0', '1', '3'] and powers == ['1'] * 5 + ['2'] * 3,
          'vision %s, power %s' % (vision, powers))
    check('Waypoint input during startup is discarded',
          bool(states) and all(state.get('nav') == '-1' for state in states))
    group_states = [next(((state['curgrp'], state['group']) for state in states if float(state['t']) >= t), None)
                    for t in (0.5, 1.3, 10.4, 10.6, 10.8)]
    check('Weapon group controls wait for the reactor to come online',
          group_states == [('0', '0'), ('0', '0'), ('0', '0'), ('1', '0'), ('1', '1')], str(group_states))
    check('Player discards the reverse input during startup',
          bool(states) and float(states[-1].get('throttle', '0')) > 0)

    wire = os.path.join(work, 'wire.ppm')
    camera = os.path.join(work, 'camera.ppm')
    os.remove(os.path.join(inst, 'USERSTAR.BWD'))
    input_map = os.path.join(inst, 'INPUT.MAP')
    with open(input_map, 'w', encoding='ascii') as f:
        for action, key in (('advance_target', 'G'), ('advance_target', 'T'), ('reset_target', 'H'),
                            ('advance_nav', 'N'), ('previous_nav', 'Y'), ('reset_nav', 'P'),
                            ('autopilot', 'A'), ('reset_gamepiece', 'B'),
                            ('previous_gamething', 'V'), ('weapon_cycle_group', 'Quote'),
                            ('toggle_group_fire', 'BackSlash')):
            f.write('%s {\n\t+ keyboard\t%s\n}\n' % (action, key))
    out = run(inst, {
        'MW2_AUTOPILOT': '5.25,0,-999,0,%s,1' % os.path.join(work, 'custom-input.ppm'),
        'MW2_GROUPS': '1:1;2:2;3:3',
        'MW2_HOLD': '0.25-0.4:t,0.60-0.75:g,0.95-1.1:h,1.3-1.45:p,1.65-1.8:n,1.95-2.1:y,2.55-2.7:p,2.9-3.05:a,'
                    '3.25-3.4:g,3.65-3.8:v,4.05-4.2:b,4.6-4.75:quote,4.9-5.05:backslash',
        'MW2_KEYS': '0.25:t,1.65:n,2.25:n,2.9:a,4.6:quote,4.9:backslash', 'MW2_STATE_DUMP': '/0.05',
        'MW2_TEST_FPS': '20', 'MW2_TEST_SPARSE': '1', 'MW2_TEST_PASSIVE': '1',
    }, scene='MAROSCN1')
    states = [dict(re.findall(r'\b(\w+)=([^ ]+)', line)) for line in out.splitlines() if line.startswith('STATE ')]
    moments = (0.45, 0.8, 1.15, 1.55, 1.8, 2.15, 2.4, 2.75, 3.1, 3.5, 3.95, 4.35, 4.8, 5.1)
    frames = [next((state for state in states if float(state['t']) >= t), {}) for t in moments]
    targets = [(frame.get('tgt', '-1'), frame.get('thing', '-1')) for frame in frames[:3]]
    navs = [frame.get('nav') for frame in frames[3:8]]
    check('Target advances once with both maps bound and INPUT.MAP resets to the first target',
          ('-1', '-1') not in targets and targets[0] != targets[1] and targets[0] == targets[2], str(targets))
    check('Waypoint advances once with both maps bound and INPUT.MAP follows the waypoint order',
          navs == ['8', '9', '8', '9', '8'], str(navs))
    check('Autopilot toggles once with both maps bound and disengages when targeting a unit',
          frames[8].get('autopilot') == '1' and frames[9].get('autopilot') == '0' and
          frames[9].get('nav') == '-1' and frames[9].get('tgt', '-1') != '-1',
          str([{key: frame.get(key) for key in ('tgt', 'thing', 'autopilot', 'nav')} for frame in frames[8:10]]))
    filtered = [(frame.get('tgt', '-1'), frame.get('thing', '-1')) for frame in frames[10:12]]
    check('INPUT.MAP can select structures and units independently',
          int(filtered[0][1]) >= 0 and filtered[0][0] == '-1' and filtered[1] == targets[0], str(filtered))
    group_states = [(frame.get('curgrp', '-1'), frame.get('group', '-1')) for frame in frames[11:]]
    check('Weapon group and fire mode change once with both maps bound',
          int(group_states[0][0]) >= 0 and int(group_states[1][0]) == (int(group_states[0][0]) + 1) % 3 and
          group_states[1][1] == '0' and group_states[2][1] == '1', str(group_states))
    os.remove(input_map)
    os.symlink(os.path.realpath(os.path.join(src, 'INPUT.MAP')), input_map)
    gamekey = os.path.join(inst, 'GAMEKEY.MAP')
    with open(gamekey, encoding='ascii') as f:
        stock_keys = f.read()
    os.remove(gamekey)
    with open(gamekey, 'w', encoding='ascii') as f:
        f.write('RESET_TARGET h\nRESET_NAVPOINT p\nRADAR_RESET_ZOOM j\n'
                'RESET_GAMEPIECE b\nNEXT_GAMEPIECE k\nRESET_GAMETHING v\nPREV_GAMETHING g\n' + stock_keys)
    out = run(inst, {
        'MW2_AUTOPILOT': '5.55,0,-999,0,%s,1' % os.path.join(work, 'reset-controls.ppm'),
        'MW2_KEYS': '0.2:t,0.5:t,0.8:h,1.1:ctrl+t,1.4:n,1.7:n,2:p,2.3:x,2.6:j,2.9:f3,3.2:x,3.5:j,'
                    '3.8:f3,4:b,4.3:k,4.6:v,4.9:g,5.2:b',
        'MW2_STATE_DUMP': '/0.05', 'MW2_TEST_FPS': '20', 'MW2_TEST_SPARSE': '1', 'MW2_TEST_PASSIVE': '1',
    }, scene='MAROSCN1')
    states = [dict(re.findall(r'\b(\w+)=([^ ]+)', line)) for line in out.splitlines() if line.startswith('STATE ')]
    moments = (0.35, 0.65, 0.95, 1.25, 1.55, 1.85, 2.15, 2.45, 2.75, 3.35, 3.65, 4.15, 4.45, 4.75, 5.05, 5.35)
    frames = [next((state for state in states if float(state['t']) >= t), {}) for t in moments]
    targets = [(frame.get('tgt', '-1'), frame.get('thing', '-1')) for frame in frames[:4]]
    check('GAMEKEY.MAP reset selects the first target and Ctrl+T clears it',
          targets[0] != ('-1', '-1') and targets[0] == targets[2] and
          targets[0] != targets[1] and targets[3] == ('-1', '-1'), str(targets))
    navs = [frame.get('nav') for frame in frames[4:7]]
    check('GAMEKEY.MAP reset selects the first waypoint', navs == ['8', '9', '8'], str(navs))
    ranges = [(frame.get('radar_i'), frame.get('satmap'), frame.get('sat_i')) for frame in frames[7:11]]
    check('GAMEKEY.MAP radar reset applies to the active display',
          ranges == [('1', '0', '0'), ('2', '0', '0'), ('2', '1', '1'), ('2', '1', '0')], str(ranges))
    filtered = [(frame.get('tgt', '-1'), frame.get('thing', '-1')) for frame in frames[11:]]
    check('GAMEKEY.MAP can cycle and reset units and structures independently',
          all(int(unit) >= 0 and thing == '-1' for unit, thing in (filtered[0], filtered[1], filtered[4])) and
          all(unit == '-1' and int(thing) >= 0 for unit, thing in filtered[2:4]) and
          filtered[0] == filtered[4] == targets[0], str(filtered))
    os.remove(gamekey)
    os.symlink(os.path.realpath(os.path.join(src, 'GAMEKEY.MAP')), gamekey)
    out = run(inst, {
        'MW2_AUTOPILOT': '2.45,0,-999,0,%s,1' % os.path.join(work, 'autopilot.ppm'),
        'MW2_KEYS': '0.9:t,1.2:a,2:t', 'MW2_STATE_DUMP': '/0.05',
        'MW2_TEST_FPS': '20', 'MW2_TEST_SPARSE': '1', 'MW2_TEST_PASSIVE': '1',
    }, scene='MAROSCN1')
    states = [dict(re.findall(r'\b(\w+)=([^ ]+)', line)) for line in out.splitlines() if line.startswith('STATE ')]
    selections = [next((state for state in states if float(state['t']) >= t), {}) for t in (1.05, 1.5, 2.2)]
    first, flying, final = selections
    check('autopilot and combat targeting share one selector',
          first.get('autopilot') == '0' and int(first.get('tgt', '-1')) >= 0 and
          flying.get('autopilot') == '1' and int(flying.get('nav', '-1')) >= 0 and
          flying.get('tgt') == '-1' and flying.get('thing') == '-1' and
          final.get('autopilot') == '0' and final.get('nav') == '-1' and int(final.get('tgt', '-1')) >= 0,
          str([{key: frame.get(key) for key in ('tgt', 'thing', 'autopilot', 'nav')} for frame in selections]))
    ticks = os.path.join(work, 'autopilot-ticks')
    with open(ticks, 'w', encoding='ascii') as f:
        f.write('6\n' * 270)
    turn = run(inst, {
        'MW2_AUTOPILOT': '8.4,-9,0,0,%s,1' % os.path.join(work, 'autopilot-turn.ppm'),
        'MW2_KEYS': '7.91208791:a', 'MW2_TEST_FRAME_TICKS': ticks, 'MW2_TEST_SPARSE': '1',
        'MW2_STATE_DUMP': '/0.01', 'MW2_SIZE': '320x200', 'MW2_RENDER': '320x200',
    }, scene='NEWCSCN1', startup=True)
    # The Alshain DOS replay first moves west by one centimetre at tick 1464.
    first_step = re.search(r'^STATE .*? now=8044 .*? x=(-?\d+) z=(-?\d+)', turn, re.M)
    check('Autopilot starts stepping on the DOS frame', first_step is not None and
          first_step.groups() == ('36372', '3058'), first_step.group(0) if first_step else '')

    out = run(inst, {
        'MW2_AUTOPILOT': '1.1,0,-999,0,%s,1' % os.path.join(work, 'nav-range.ppm'),
        'MW2_KEYS': '0.5:n', 'MW2_TEST_TARGET_RANGE': '1',
        'MW2_TEST_FPS': '20', 'MW2_TEST_SPARSE': '1', 'MW2_TEST_PASSIVE': '1',
    }, scene='BRANSCN1')
    # Nav Alpha is about 145 m from the airlock horizontally and about 188 m in 3D.
    ranges = [int(m) for m in re.findall(r'^HUDRANGE \d+\s+(\d+)m$', out, re.M)]
    check('Target viewer includes the elevation of Nav Alpha',
          bool(ranges) and all(187 <= value <= 191 for value in ranges), str(ranges))
    out = run(inst, {
        'MW2_AUTOPILOT': '1.1,0,-999,0,%s,1' % os.path.join(work, 'structure-compass.ppm'),
        'MW2_TEST_THING': '0.25:0', 'MW2_DEBUG_CMP': '1',
        'MW2_TEST_FPS': '20', 'MW2_TEST_SPARSE': '1', 'MW2_TEST_PASSIVE': '1',
    }, scene='MAROSCN1')
    check('Compass shows the bearing of a selected structure',
          bool(re.search(r'^cmp rel \d+(?:\.\d+)? mx \S+ tex [1-9]\d*$', out, re.M)),
          str([line for line in out.splitlines() if line.startswith('cmp ')]))
    snd_cfg = os.path.join(inst, 'MW2SND.CFG')
    if os.path.lexists(snd_cfg):
        os.remove(snd_cfg)
    volume_cfg = os.path.join(inst, 'mw2snd.cfg')
    if os.path.lexists(volume_cfg):
        os.remove(volume_cfg)
    with open(volume_cfg, 'wb') as f:
        snd_data = bytearray(64)
        struct.pack_into('<I', snd_data, 8, 32768)  # Half voice volume, effects and music off.
        snd_data[0x10] = 0x8f
        struct.pack_into('<I', snd_data, 0x3c, 1)
        f.write(snd_data)
    out = run(inst, {
        'MW2_AUTOPILOT': '22,0,-999,0,%s,1' % os.path.join(work, 'radio.ppm'),
        'MW2_TEST_RADIO': '0.15:BET5,0.35:ZZNOSPEECH,0.35:|Radio without a recording,0.35:BET10,0.4:ZZNOCOCKPIT',
        'MW2_KEYS': '0.45:a', 'MW2_SFX_SIMCLOCK': '1', 'MW2_SFX_LOG': '1', 'MW2_STATE_DUMP': '1',
        'MW2_TEST_FPS': '20', 'MW2_TEST_SPARSE': '1', 'MW2_TEST_PASSIVE': '1',
    }, scene='MAROSCN1')
    radio = {name: int(time) for time, name in re.findall(r'^RADIO now=(\d+) (\S+) id=', out, re.M)}
    cockpit = re.search(r'^SFXLOG ([\d.]+) snd 65 .* voice$', out, re.M)
    check('Unavailable radio lines retire on the same update as the next playable line',
          'BET10' in radio and radio.get('ZZNOSPEECH') == radio['BET10'] and
          cockpit is not None and radio.get('ZZNOCOCKPIT') == round(float(cockpit[1]) * 1000), str(radio))
    check('Caption-only radio lines are skipped with Voice enabled',
          'Radio without a recording' not in out)
    voice_levels = [(int(i), v) for i, v in re.findall(r'^SFXLOG [\d.]+ snd (\d+) vol ([\d.]+) voice$', out, re.M)]
    check('Mission speech and both halves of the cockpit announcement use the DOS voice level',
          all((i, '0.40') in voice_levels for i in (12, 65, 80)), str(voice_levels))
    with open(volume_cfg, 'wb') as f:
        muted = bytearray(snd_data)
        struct.pack_into('<I', muted, 8, 0)
        f.write(muted)
    out = run(inst, {
        'MW2_KEYS': '0.25:a', 'MW2_STATE_DUMP': '1', 'MW2_SFX_LOG': '1',
        'MW2_SFX_SIMCLOCK': '1', 'MW2_TEST_SPARSE': '1', 'MW2_TEST_PASSIVE': '1',
    })
    check('An enabled Voice flag holds the radio channel even with the slider at zero',
          bool(re.search(r'^SFXLOG [\d.]+ snd 369 vol 0\.00 voice$', out, re.M)) and
          not re.search(r'^MSG now=\d+ Autopilot engaged\.$', out, re.M))
    map_log = run(inst, {
        'MW2_AUTOPILOT': '9,0,-999,0,%s,1' % os.path.join(work, 'radar.ppm'),
        'MW2_KEYS': '0.1:f3,3.5:f3,4:f3',
        'MW2_TEST_DISPLAY': '0.5:0:1', 'MW2_TEST_PASSIVE': '1',
        'MW2_TEST_SPARSE': '1', 'MW2_STATE_DUMP': '/0.05',
    })
    widths = [int(w) for w in re.findall(r'^STATE .*\bsatmap=1 .*\bsat_rect=\d+,\d+,(\d+),\d+', map_log, re.M)]
    first_small = next((i for i, w in enumerate(widths) if w < 640), len(widths))
    check('Damaged Satellite View alternates between full and clipped maps',
          640 in widths[:first_small] and 640 in widths[first_small:] and
          len({w for w in widths if w < 640}) > 2 and all(95 <= w <= 640 for w in widths), str(sorted(set(widths))))
    with open(volume_cfg, 'wb') as f:
        captions = bytearray(snd_data)
        captions[0x10] &= ~2
        f.write(captions)
    out = run(inst, {
        'MW2_KEYS': '0.25:a', 'MW2_STATE_DUMP': '1', 'MW2_SFX_LOG': '1',
        'MW2_TEST_SPARSE': '1', 'MW2_TEST_PASSIVE': '1',
    })
    check('The DOS Voice flag selects captions even with a positive slider level',
          bool(re.search(r'^MSG now=\d+ Autopilot engaged\.$', out, re.M)) and
          not re.search(r'^SFXLOG .* snd 369 .* voice$', out, re.M))
    out = run(inst, {
        'MW2_KEYS': '0.1:esc,0.2:3,0.3:2,0.4:3,0.5:0,0.6:0',
        'MW2_SFX_LOG': '1', 'MW2_TEST_PASSIVE': '1', 'MW2_TEST_SPARSE': '1',
    })
    with open(volume_cfg, 'rb') as f:
        updated = f.read()
    struct.pack_into('<I', snd_data, 8, 32768 + 0x199a)
    struct.pack_into('<I', snd_data, 4, 0x199a)
    check('The audio menu updates the existing file without replacing other sound settings',
          not os.path.lexists(snd_cfg) and updated == snd_data)
    check('Effects and Voice sliders play their original mission previews',
          bool(re.search(r'^SFXLOG [\d.]+ snd 210 vol 0\.09$', out, re.M)) and
          bool(re.search(r'^SFXLOG [\d.]+ snd 54 vol 0\.48$', out, re.M)))
    os.remove(volume_cfg)
    if os.path.isfile(os.path.join(src, 'MW2SND.CFG')):
        os.symlink(os.path.realpath(os.path.join(src, 'MW2SND.CFG')), snd_cfg)
    out = run(inst, {
        'MW2_TEST_TARGET': '0', 'MW2_TEST_PASSIVE': '1',
        'MW2_KEYS': '0.1:f8,0.25:f5,0.5:f4,0.85:ctrl+z,1.06:shift+2,1.1:backslash',
        'MW2_HOLD': '0.55-0.8:z,0.85-1.04:ctrl+z,1.2-1.45:ctrl+up,1.55-1.84:space,2-3:ctrl+up,3.4-4.5:ctrl+down',
        'MW2_AUTOPILOT': '5,0,-999,0,%s,1' % os.path.join(inst, 'final.ppm'),
        'MW2_SHOT': '0.4:%s,0.8:%s' % (wire, camera),
        'MW2_STATE_DUMP': '/0.05', 'MW2_TEST_SPARSE': '1',
    })
    states = [dict(re.findall(r'\b(\w+)=([^ ]+)', line)) for line in out.splitlines() if line.startswith('STATE ')]

    def during(start, end):
        return [frame for frame in states if start <= float(frame['t']) < end]

    down_view = during(0.15, 0.25)
    damage_view = during(0.3, 0.45)
    check('F5 returns directly from F8 to the damage display',
          bool(down_view) and all(f['vport'] == '2' for f in down_view) and
          bool(damage_view) and all(f['vport'] == '0' and f['dmg_off'] == '0' for f in damage_view))
    zoomed = during(0.71, 0.84)
    reset = during(0.9, 1.04)
    check('Ctrl+Z stays at 1x while held',
          bool(zoomed) and any(float(f['zoom']) > 1.2 for f in zoomed) and
          bool(reset) and all(f['zoom'] == '1.00' for f in reset))
    out = run(inst, {
        'MW2_TEST_FPS': '120', 'MW2_HOLD': '0.25-0.6:z', 'MW2_RAMP_TRACE': '1', 'MW2_TEST_SPARSE': '1',
    })
    zoom_samples = [(float(t), float(z)) for t, z in re.findall(r'^RAMP t=([\d.]+).*zoom=([\d.]+)', out, re.M)]
    held = [z for t, z in zoom_samples if 0.32 <= t < 0.55]
    released = [z for t, z in zoom_samples if 0.65 <= t < 0.8]
    check('Cockpit zoom advances on every 120 FPS frame and stops on release',
          len(held) >= 20 and all(a < b for a, b in zip(held, held[1:])) and
          len(released) >= 10 and len(set(released)) == 1, str((held, released)))
    aimed_down = during(1.35, 1.49)
    check('Ctrl+Up looks down without pitching the torso',
          bool(aimed_down) and all(float(f['campitch']) < -1 and float(f['pitch']) == 0 for f in aimed_down))
    down_limit = [float(f['campitch']) for f in during(3.15, 3.35)]
    up_limit = [float(f['campitch']) for f in during(4.7, 4.95)]
    check('Pilot look reaches the DOS limit of 60 degrees up and down',
          any(-60.1 < pitch < -59.5 for pitch in down_limit) and any(59.5 < pitch < 60.1 for pitch in up_limit),
          str((down_limit, up_limit)))
    firing = [f for f in during(1.55, 1.84) if f['attacks'] == '1']
    check('Group Fire uses the selected group 2 weapon',
          bool(firing) and all(f['curgrp'] == '1' for f in firing) and
          any(f['weapons'].split(';')[int(f['sel'])].split(':')[1] == '2' for f in firing),
          str([(f['t'], f['sel'], f['curgrp'], f['group']) for f in during(1.55, 1.84)]))

    if os.path.isfile(wire) and os.path.isfile(camera):
        def viewer_pixels(path):
            with open(path, 'rb') as f:
                f.readline()
                width, _ = map(int, f.readline().split())
                f.readline()
                rgb = f.read()
            def pixel(x, y):
                start = (y * width + x) * 3
                return rgb[start:start + 3]
            border = [pixel(x, 349) for x in range(20, 123)]
            inset = [pixel(x, y) for x in range(21, 122) for y in range(350, 427)]
            return border, inset
        wire_border, _ = viewer_pixels(wire)
        camera_border, inset = viewer_pixels(camera)
        black = inset.count(bytes(3))
        check('target camera shares the wireframe border and shows the model on black',
              all(r > 0 and g == b == 0 for r, g, b in wire_border + camera_border) and
              0.25 * len(inset) < black < 0.98 * len(inset),
              'wire border %r, camera border %r, %d black pixels' %
              (wire_border[0], camera_border[0], black))
    else:
        check('target camera screenshot', False, out[-1000:])

    forward, partway, sideways = (os.path.join(work, name + '.ppm')
                                  for name in ('aim-forward', 'aim-partway', 'aim-sideways'))
    # Wait for the mission fade so the reticle uses its normal palette.
    reticle_log = with_star('timbrwlf', 'tbr00std', 38, 105, {
        'MW2_HOLD': '2.1-3.2:ctrl+left', 'MW2_TEST_PASSIVE': '1', 'MW2_TEST_SPARSE': '1',
        'MW2_AUTOPILOT': '3.3,0,-999,0,%s,1' % os.path.join(inst, 'final.ppm'),
        'MW2_SHOT': '2:%s,2.33:%s,3.15:%s' % (forward, partway, sideways),
    })
    if all(os.path.isfile(path) for path in (forward, partway, sideways)):
        def aim_pixels(path):
            with open(path, 'rb') as f:
                f.readline()
                width, _ = map(int, f.readline().split())
                f.readline()
                rgb = f.read()
            points = []
            for y in range(219, 260):
                for x in range(250, width - 15):
                    at = 3 * (y * width + x)
                    r, g, b = rgb[at:at + 3]
                    if g > 160 and r < 20 and b < 20:
                        points.append(x)
            return points
        centre, panned, offscreen = (aim_pixels(path) for path in (forward, partway, sideways))
        check('Cockpit reticle follows the aim point when looking sideways',
              centre and 315 <= sum(centre) / len(centre) <= 325 and
              panned and sum(panned) / len(panned) > 345 and not offscreen,
              str([(len(p), round(sum(p) / len(p), 1) if p else None) for p in (centre, panned, offscreen)]))
    else:
        check('Cockpit reticle captures', False, reticle_log[-1000:])

    ti = os.path.join(GAME, 'titanium', 'MW2.PRJ')
    if os.path.isfile(ti):
        # The compass uses leg heading. Titanium's reticle must use torso heading
        # even when the two point in different directions.
        for twist in (-30, 30):
            log = run(inst, {
                'MW2_EDITION': 'titanium', 'MW2_SIZE': '3440x1440',
                'MW2_STATE_DUMP': '/0.01',
                'MW2_HUD_RECTS': '1', 'MW2_TEST_PASSIVE': '1',
                'MW2_AUTOPILOT': f'0.01,0,{twist},0,{work}/twist.ppm,1',
            }, titanium=ti)
            anchors = re.findall(r'^RETICLE_PX (.*)$', log, re.M)
            check(f'Titanium reticle at {twist} degrees of torso twist',
                  'twist=%.1f ' % twist in log and anchors == ['1720 719 projected=0'],
                  str(anchors) if anchors else log[-500:])
        log = run(inst, {
            'MW2_EDITION': 'titanium', 'MW2_TEST_TARGET': '2', 'MW2_TEST_PASSIVE': '1',
            'MW2_HOLD': '2.1-3.3:ctrl+left', 'MW2_STATE_DUMP': '/0.05',
            'MW2_AUTOPILOT': '3.4,0,-999,0,%s,1' % os.path.join(work, 'titanium-target.ppm'),
        }, titanium=ti)
        states = [dict(re.findall(r'\b(\w+)=([^ ]+)', line))
                  for line in log.splitlines() if line.startswith('STATE ')]
        front = [frame for frame in states if 1.9 <= float(frame['t']) < 2.1]
        left = [frame for frame in states if 3.05 <= float(frame['t']) < 3.28]
        check('Titanium target marker follows the camera off-screen',
              front and all(f['bracket'] == '1' for f in front) and
              left and all(f['tgt'] == '2' and f['bracket'] == '4' for f in left))

        shot = os.path.join(work, 'enhancement.ppm')
        cfg = os.path.join(work, 'enhancement.cfg')
        with open(cfg, 'w', encoding='utf-8') as f:
            f.write('game=%s\naa=2\nrender=native\n' % os.path.abspath(GAME))
        out = run(inst, {
            'MW2_CONFIG': cfg, 'MW2_EDITION': 'enhanced', 'MW2_TEXTURES': 'titanium', 'MW2_VISION': '2',
            'MW2_SKYGND': os.path.join(os.path.dirname(ti), 'SKYGND.PAR'),
            'MW2_SIZE': '960x720', 'MW2_AUTOPILOT': '1.8,0.35,0,1,%s,1' % shot,
            'MW2_TEST_SPARSE': '1',
        }, titanium=ti)
        if os.path.isfile(shot):
            with open(shot, 'rb') as f:
                magic, size, maximum = [f.readline().strip() for _ in range(3)]
                pixels = f.read()
            count = 960 * 720
            black = red = blue = 0
            for r, g, b in zip(pixels[0::3], pixels[1::3], pixels[2::3]):
                black += r == g == b == 0
                red += r > 40 and g == b == 0
                blue += b > 100 and r == 0 and g > 0
            check('Titanium Image Enhancement leaves polygon interiors black',
                  'world objects with a Titanium model' in out and
                  (magic, size, maximum) == (b'P6', b'960 720', b'255') and len(pixels) == 3 * count and
                  black > 0.88 * count and red > 500 and blue > 500,
                  '%d black, %d red outline, %d blue outline pixels' % (black, red, blue))
        else:
            check('Titanium Image Enhancement capture', False, out[-1000:])
    air = run(inst, {'MW2_TEST_WATCH': '0.1:3,0.7:4', 'MW2_STATE_DUMP': '/0.1',
                     'MW2_TEST_PASSIVE': '1', 'MW2_TEST_SPARSE': '1'}, scene='UMBESCN1')
    altitudes = [(int(i), int(y)) for i, y in re.findall(r'\ba_index=(\d+) a_centre_y=(-?\d+)', air)]
    check('Umbra gunships both use the altitude in their referenced geometry record',
          {i for i, _ in altitudes} == {3, 4} and all(10000 <= y <= 10200 for _, y in altitudes), str(altitudes))
    red = run(inst, {'MW2_TEST_WATCH': '0.1:7', 'MW2_STATE_DUMP': '/0.1', 'MW2_TEST_SPARSE': '1'}, scene='RED_SCN1')
    turret = [int(y) for y in re.findall(r'\ba_index=7 a_centre_y=(-?\d+)', red)]
    check("Red's dropship turret retains its signed vertical offset", bool(turret) and set(turret) == {-2500}, str(turret))

    # Start south of the first enemy and force a reverse manoeuvre while it powers up.
    # The offline controller clears reverse. The old port backed away after startup.
    ambush = run(inst, {
        'MW2_AUTOPILOT': '9.45,0,-999,0,%s,1' % os.path.join(work, 'startup-reverse.ppm'),
        'MW2_KILL_ACTOR': '0', 'MW2_TEST_STANDOFF': '5500', 'MW2_TEST_MAN': '0.35:0:8',
        'MW2_TEST_WATCH': '0.1:0', 'MW2_STATE_DUMP': '/0.05',
        'MW2_TEST_SPARSE': '1', 'MW2_TEST_FPS': '30',
    }, startup=True)
    enemy_z = re.findall(r'\ba_index=0 .*?\ba_z=(-?\d+)', ambush)
    check('AI discards the reverse input during startup', bool(enemy_z) and int(enemy_z[-1]) < int(enemy_z[0]),
          'first/last enemy z %s' % (enemy_z[:1] + enemy_z[-1:]))

    # A custom PROV launch with no NPCs must still advance and draw the cockpit.
    prov = next((p for p in (os.path.join(src, 'PROVSCN1.BWD'),
                            os.path.join(GAME, 'cd', 'GBL', 'PROVSCN1.BWD')) if os.path.isfile(p)), None)
    if prov:
        staged = os.path.join(inst, 'PROVSCN1.BWD')
        if os.path.lexists(staged):
            os.unlink(staged)
        os.symlink(os.path.realpath(prov), staged)
        empty = b'BWD\0' + struct.pack('<II', 52, 28) + b'REV\0' + struct.pack('<I', 12) + b'1.22'
        empty += b'DTBL' + struct.pack('<I', 28) + bytes(20)
        sp = os.path.join(inst, 'USERSTAR.BWD')
        if os.path.lexists(sp):
            os.unlink(sp)
        userstar(sp, 'timbrwlf', 'tbr00std', 38, 105)
        for slot in range(1, 6):
            star = os.path.join(inst, 'EN%02dSTAR.BWD' % slot)
            if os.path.lexists(star):
                os.unlink(star)
            with open(star, 'wb') as f:
                f.write(empty)
        out = run(inst, {'MW2_STATE_DUMP': '1.3', 'MW2_LIST_ACTORS': '1', 'MW2_TEST_SPARSE': '1'}, scene='PROVSCN1')
        now = re.search(r'^STATE final .*? now=(\d+)', out, re.M)
        check('mission clock advances without NPCs',
              now is not None and int(now[1]) >= 1400 and not re.search(r'^actor \d+', out, re.M), out[-1000:])

    shutil.rmtree(work, ignore_errors=True)
    print('%d failed' % fails if fails else 'all passed')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
