#!/usr/bin/env python3
"""Compares the game's physics at any frame rate, steady or not, with 30 FPS.

  python tools/physics_test.py build --build build-opt                     make the test program beside the normal one
  python tools/physics_test.py run --root bench --build build-opt          launch objects and move Link at every rate
  python tools/physics_test.py report --root bench                         show the last results again
  python tools/physics_test.py run --root bench2 --build build-opt --pack FPS++
                                                                           the same with Cemu's own FPS++ pack instead of our hooks
                                                                           PROBE_VALUES=1 also compares every value of the pack with ours, bit by bit

bench is a folder made by "speed_test.py setup". Every object starts from the same place with the same speed at every
frame rate, so what differs afterwards comes from the frame rate. 30 FPS runs twice: that shows what is only chance.
"""
import argparse
import json
import math
import os
import random
import re
import shlex
import shutil
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]
HERE = PROJECT / 'tools' / 'physics'
PROGRAM = 'PhysicsTest.exe'
MODES = {
    '30': '30', '30again': '30', '60': '60', '120': '120', '160': '160',
    **{n: n for n in ('20', '24', '37', '45', '52', '75', '90', '100', '144', '200', '240')},
    'uneven': '0 5 33', 'fastmix': '0 4 12', 'hitches': '0 7 10 60 45', 'slow': '0 20 50', '10': '0 100 100', '12': '0 83.3 83.3', '15': '0 66.7 66.7', 'slower': '0 60 100', 'stutter': '0 15 18 100 30', 'pauses': '0 15 18 600 200', 'weak': '0 50 72 133 8',
}
OBJECTS = {
    'crate': 'Kibako_Contain_01', 'barrel': 'Barrel', 'boulder': 'FldObj_PushRock_A_M_01', 'apple': 'Item_Fruit_A', 'orb': 'DgnObj_AncientBall_02',
}
LAUNCHES = [((5, 6, 0), (0, 2, 0)), ((3, 3, 0), (3, 1, -2)), ((9, 8, 0), (-2, 0, 6)), ((0, 0, 0), (0, 0, 0)), ((7, 2, 0), (0, 0, -3)), ((2, 8, 0), (1, 4, 1))]
PLAIN = '''vsync=0 gfx.scale=25 gfx.frame_rate=30 cheat.health=1 cheat.stamina=0 fullscreen=0 window_w=1280 window_h=720
master_volume=0 gfx.frame_gen=0 gfx.upscaler=0 gfx.aa=0 loading_screen=0 start_first=0 mouse_look=0 background_input=0'''.split()


def tap(at, button, long=0.12):
    return ['%.2f:hold %s' % (at, button), '%.2f:release %s' % (at + long, button)]


LINK = {
    'arrow': (7, ['0:look -63.5 12', '1.2:look stop', '1.3:shots', '1.4:hold zr', '3.2:release zr']),
    'windbomb': (7, ['0:look -63.5 -5', '1:look stop', '1.2:lift 60'] + tap(2.2, 'x', 0.2) + ['2.5:stick l 0 1 100000', '4:boost 40']),
    'cucco': (11, ['0:look -63.5 -5', '1.5:look stop', '1.6:stick l 0 1 100000', '1.75:release all', '2.4:make Animal_Kokko_A -0.45 0.3 0.65'] + tap(4.2, 'a', 0.1) + ['4.6:shot cucco0.png', '5.2:shot cucco1.png', '5.8:shot cucco2.png'] + tap(6.4, 'x', 0.2) + ['6.6:shot cucco3.png'] + tap(8, 'x', 0.2)),
    'surfjumps': (13, ['0:look 0 -10', '1.8:look stop', '2:stick l 0 1 100000', '3:hold zl'] + tap(4, 'x') + tap(4.25, 'a') + tap(6.5, 'x', 0.2) + tap(8, 'x', 0.2) + tap(9.5, 'x', 0.2) + tap(11, 'x', 0.2)),
    'quickarrow': (6, ['0:look -63.5 12', '1.2:look stop', '1.3:shots', '1.4:hold zr', '1.9:release zr']),
    'jump': (2.2, tap(0.5, 'x')),
    'runjump': (3.6, ['0:look -63.5 -5', '1:look stop', '1.1:stick l 0 1 100000'] + tap(2.3, 'x')),
    'run': (4.5, ['0:look 116.5 -5', '1:look stop', '1.1:stick l 0 1 100000', '3.6:release all']),
    'sprint': (4.5, ['0:look -63.5 -5', '1:look stop', '1.1:stick l 0 1 100000', '1.2:hold b', '3.6:release all']),
    'magnesis': (5, ['0.2:hold up'] + [a for k in range(4) for a in ('%.2f:stick r -1 0 100000' % (1 + k * 0.6), '%.2f:stick r 0 0 1' % (1.15 + k * 0.6))] + ['3.8:shot rune.png', '4:release all']),
    'door': (14, ['0.2:put 45 37.7 -13', '0.3:watch door 55 43 -13 9', '0.5:look 90 5', '2:look stop', '2.2:shot door0.png'] + tap(2.5, 'l') + ['3.8:shot door1.png'] + tap(4, 'a') + ['5:shot door2.png', '5.2:stick l 0 -1 100000', '8:shot door3.png', '8.2:release all'] + tap(10, 'a')),
    'bowl': (14, ['0.2:put 12 0.1 9', '0.3:watch bowl 12 0 3 6', '0.5:look 180 -10', '2:look stop', '2.2:make DgnObj_BowlIron_A 0 2.5 -6', '4:shot bowl0.png', '13:shot bowl1.png']),
    'turn': (6, ['0:look -63.5 0', '1.4:look stop', '2:stick r 1 0 100000', '3:stick r 0 0 1', '4:stick r 0.5 0 100000', '5:stick r 0 0 1']),
    'scope': (8, ['0:look -63.5 0', '1.4:look stop'] + tap(1.6, 'rstick') + ['3.5:shot scope.png', '4:stick r 1 0 100000', '5:stick r 0 0 1', '6:stick r 0.5 0 100000', '6.8:shot scope2.png', '7:stick r 0 0 1', '7.3:hold b', '7.6:release b']),
    'bowaim': (6, ['0:look -63.5 0', '1.2:look stop', '1.4:hold zr', '2:shot bowaim.png', '2.4:stick r 1 0 100000', '3.4:stick r 0 0 1', '4:stick r 0.5 0 100000', '5:stick r 0 0 1', '5.3:hold b', '5.5:release all']),
    'motionaim': (9, ['0:look -63.5 0', '1.2:look stop', '1.4:hold zr', '3:tilt 1 0 0.5', '4:tilt 0 1 0.3', '4.8:shot motionaim.png', '5:tilt 0 -1 0.3', '6:tilt -1 0 0.5', '7.5:hold b', '7.8:release all']),
    'motionscope': (8, ['0:look -63.5 0', '1.4:look stop'] + tap(1.6, 'rstick') + ['3:tilt 1 0 0.5', '4:tilt 0 1 0.3', '5:tilt 0 -1 0.3', '6:tilt -1 0 0.5', '7.3:hold b', '7.6:release b']),
    'swim': (9, ['0.2:put 12 0.1 9', '0.5:look 90 -5', '1.8:look stop', '2:stick l 0 1 100000', '4:release all', '5.5:stick l 0 -1 100000'] + tap(6.5, 'x') + ['8:release all']),
    'belt': (8, ['0.2:put -24.5 5.5 -23', '0.3:watch belt -24.5 2 -23 5', '3:shot belt.png']),
    'lift': (16, ['0.2:put 12 1 16.3', '2:shot lift.png']),
    'swarm': (45, ['0:look -63.5 -5', '1.5:look stop', '1.6:stick l 0 1 100000', '1.75:release all'] + ['%g:make Animal_Kokko_A -1.1 0.3 0.55' % (2.4 + k * 4) for k in range(3)] + [a for k in range(45) for a in tap(3.5 + k * 0.6, 'y', 0.1)] + ['8:shot swarm0.png', '20:shot swarm1.png', '40:shot swarm2.png']),
    'scopetrace': (12, ['0:trace 1', '0.1:look -63.5 0', '1.4:look stop', '1.5:stick r 1 0 100000', '2:stick r 0.5 0.3 100000', '3:release all', '3.1:stick r 0 0 1', '3.5:trace 2'] + tap(4, 'rstick') + ['6:trace 3', '6.1:stick r 0.5 0 100000', '7:stick r 0 0.5 100000', '8:stick r 0 0 1', '8.3:trace 0', '9:hold b', '9.4:release b']),
    'slowscope': (13, ['0:look -63.5 0', '1.4:look stop'] + tap(1.6, 'rstick') + ['3.5:shot slow.png', '4:stick r 0.5 0 100000', '6:stick r 0 0 1', '7:stick r 0.35 0 100000', '9:stick r 0 0 1', '9.4:stick r 0 0.5 100000', '10.4:stick r 0 0 1', '11:hold b', '11.4:release b']),
    'pickcamera': (3.5, ['0.2:hold up', '1:stick r -1 0 100000', '1.15:stick r 0 0 1', '1.8:shot pick.png', '2:release all']),
    'slowphoto': (13, ['0:look -63.5 0', '1.4:look stop'] + tap(1.6, 'l') + ['3.5:shot photo.png', '4:stick r 0.5 0 100000', '6:stick r 0 0 1', '7:stick r 0.35 0 100000', '9:stick r 0 0 1', '9.4:stick r 0 0.5 100000', '10.4:stick r 0 0 1', '11:hold b', '11.4:release b']),
    'phototrace': (8, ['0:trace 1', '0.1:look -63.5 0', '1.4:look stop', '1.5:trace 2'] + tap(1.6, 'l') + ['4:trace 0', '5:hold b', '5.4:release b']),
    'see': (9, ['0.2:shot see0.png', '1:look 90 -5', '2.6:look stop', '2.8:shot see1.png', '3:hold up', '4:shot see2.png', '4.2:release up', '5:hold l', '6:shot see3.png', '6.2:release l']),
    'census': (8.8, ['0.3:census', '8.4:count']),
    'turning': (9, ['0.2:watch turning 0 0 0 100000', '6:shot turning.png']),
    'pictures': (22, ['0:look -63.5 0', '1.4:look stop'] + tap(1.6, 'rstick') + ['3:shot scope0.png', '4:hold b', '4.3:release b', '5:look 100 5', '6.4:look stop', '6.8:shot before.png'] + tap(7, 'plus') + ['7.25:shot pause0.png', '8.5:shot pause1.png', '9:hold b', '9.3:release b',
        '10.5:look -20 5', '12:look stop', '12.4:shot before2.png'] + tap(12.6, 'plus') + ['14:shot pause2.png', '14.5:hold b', '14.8:release b'] + tap(16, 'minus') + ['17.5:shot map.png', '18:hold b', '18.3:release b'] + ['19.5:hold zr', '20.4:shot aim.png', '20.6:hold b', '20.8:release all']),
    'pausing': (27, ['0:look -63.5 0', '1.4:look stop', '1.5:stick l 0 1 100000'] + tap(3, 'plus') + ['4.5:hold b', '4.8:release b']
        + [x for k in range(5) for x in ['%g:look %d 0' % (6 + k * 4, 60 * k), '%g:look stop' % (7.4 + k * 4), '%g:shot move%d.png' % (7.7 + k * 4, k)] + tap(8 + k * 4, 'plus')
           + ['%g:shot open%d.png' % (8.06 + k * 4 + k * 0.05, k), '%g:shot settled%d.png' % (9 + k * 4, k), '%g:hold b' % (9.4 + k * 4), '%g:release b' % (9.7 + k * 4)]] + ['26.8:release all']),
    'scope': (6, ['0:look -63.5 0', '1.4:look stop'] + tap(1.6, 'rstick') + ['3:shot scope0.png', '3.1:panes', '3.3:panes 37', '4:hold b', '4.3:release b']),
    'wade': (16, [x for k in range(8) for x in tap(0.6 + 1.9 * k, 'x', 0.15) + (['%g:stick l 0 0.7 700' % (1.7 + 1.9 * k)] if k < 7 else [])] + ['0.3:shot wade0.png', '8.0:shot wade1.png', '15.5:shot wade2.png']),
    'deeper': (16, [x for k in range(8) for x in tap(0.6 + 1.9 * k, 'x', 0.15) + (['%g:stick l 0 0.45 350' % (1.7 + 1.9 * k)] if k < 7 else [])]),
    'watertrace': (7.2, [x for k in range(4) for x in tap(0.6 + 1.9 * k, 'x', 0.15) + (['%g:stick l 0 0.45 350' % (1.7 + 1.9 * k)] if k < 3 else [])] + ['5.8:trace 1', '6.25:trace 2', '6.6:trace 0']),
    'hilljumps': (22, ['%g:stick l %s 100000' % (0.2 + 5.4 * i, d) for i, d in enumerate(('0 1', '1 0', '0 -1', '-1 0'))] + [x for k in range(14) for x in tap(1 + 1.5 * k, 'x', 0.15)]),
    'standjumps': (22, [x for k in range(11) for x in tap(0.6 + 1.9 * k, 'x', 0.15) + ['%g:stick l %s 500' % (1.7 + 1.9 * k, ('0 1', '1 0', '0 -1', '-1 0')[k // 3])]]),
    'twojumps': (4, ['0.2:stick l 0 1 100000'] + tap(1, 'x', 0.15) + tap(2.5, 'x', 0.15)),
    'swimdash': (9, ['0.2:stick l 0 1 100000'] + [x for k in range(4) for x in tap(2 + 1.5 * k, 'x', 0.15)] + ['8.2:release all']),
    'sidehop': (5, ['0:look -63.5 0', '1:look stop', '1.2:hold zl', '1.7:stick l 1 0 700'] + tap(1.8, 'x') + ['3.4:release all']),
    'backflip': (5, ['0:look -63.5 0', '1:look stop', '1.2:hold zl', '1.7:stick l 0 -1 700'] + tap(1.8, 'x') + ['3.4:release all']),
    'jumpattack': (5, ['0:look -63.5 0', '1:look stop', '1.2:stick l 0 1 100000'] + tap(2.2, 'x') + tap(2.5, 'y') + ['2.7:release all']),
    'attacks': (6, ['0:look -63.5 0', '1:look stop'] + tap(1.2, 'y') + tap(1.75, 'y') + tap(2.3, 'y') + tap(2.85, 'y')),
    'sneak': (5, ['0:look -63.5 0', '1:look stop'] + tap(1.2, 'lstick') + ['1.6:stick l 0 1 100000', '4.2:release all']),
    'mount': (9, ['0:look -63.5 -5', '0.2:make GameRomHorse00L -1.2 0.3 0.6', '1.5:look stop', '1.6:stick l 0 1 100000', '1.9:release all'] + tap(3, 'a') + ['%g:shot mount%d.png' % (3.3 + 0.7 * k, k) for k in range(6)] + tap(5, 'a')),
    'climbup': (9, ['0:look -152 -5', '2.4:look stop', '2.5:stick l 0 1 100000', '7.5:shot climbup.png', '8.8:release all']),
    'climbtrace': (6.6, ['0:trace 1', '0:look -152 -5', '2.4:look stop', '2.5:stick l 0 1 100000', '6:trace 2', '6.4:trace 0', '6.5:release all']),
    'climbseek': (6.6, ['0:look -152 -5', '2.4:look stop', '2.5:stick l 0 1 100000', '6:trace 1', '6.1:trace 2', '6.3:trace 0', '6.5:release all']),
    'climbways': (14, ['0:look -152 -5', '2.4:look stop', '2.5:stick l 0 1 100000', '6.5:stick l 1 0 100000', '8:stick l -1 0 100000', '9.5:stick l 0 -1 100000', '10.8:stick l 0 1 100000']
                  + tap(11.6, 'x') + ['13.8:release all']),
    'ride': (15, ['0:look -63.5 -5', '0.2:make GameRomHorseEpona -1.2 0.3 0.6', '1.5:look stop', '1.6:stick l 0 1 100000', '1.9:release all'] + tap(3, 'a')
             + [x for k in range(4) for x in tap(4.8 + 0.6 * k, 'l', 0.1)] + ['4.5:shot ride0.png', '7.5:look -63.5 -5', '8.5:look stop', '8.6:stick l 0 1 100000'] + tap(9.5, 'a') + ['11.5:shot ride.png', '14:release all']),
    'raft': (20, ['0.2:actors Obj_RaftWood', '3:shot raft.png']),
    'sky': (25, ['0.2:actors RemainsWind', '1:shot sky.png']),
    'dragons': (15, ['0.2:actors Enemy_Dragon']),
    'around': (5, [a for k in range(8) for a in ('%g:look %d 10' % (0.1 + k * 0.6, k * 45 - 180), '%g:shot around%d.png' % (0.55 + k * 0.6, k))]),
    'horse': (13, ['0:look -63.5 -5', '0.2:make GameRomHorse00L -1.2 0.3 0.6', '1.5:look stop', '1.6:stick l 0 1 100000', '1.9:release all'] + tap(3, 'a') + ['5:shot horse.png', '6:stick l 0 1 100000'] + tap(8, 'a') + tap(9.5, 'a') + ['12:release all']),
    'climb': (14, ['0:look -135 -5', '1:look stop', '1.2:stick l 0 1 100000', '6:shot climb1.png'] + tap(9, 'x') + tap(11, 'x') + ['12:shot climb2.png', '13.5:release all']),
    'throw': (6, ['0:look -63.5 0', '0.2:make Barrel -0.45 0.3 0.65', '1:look stop'] + tap(1.8, 'a') + ['3.2:actors Barrel', '3.3:shot throw0.png'] + tap(3.5, 'r') + ['4.1:shot throw1.png']),
    'spin': (6, ['0:look -63.5 0', '1:look stop'] + tap(1.1, 'y') + ['%.4f:stick l %.3f %.3f 100000' % (3 + k / 60, math.sin(k * math.pi / 15), math.cos(k * math.pi / 15)) for k in range(61)] + tap(4.02, 'y', 0.1) + ['4.1:release all', '4.4:shot spin.png']),
    'fall': (4, ['0.5:lift 14']),
    'glide': (12, ['0:look -63.5 -5', '1:look stop', '1.2:lift 40'] + tap(2.2, 'x', 0.2) + ['2.5:stick l 0 1 100000']),
}
LINK = {name: (seconds, sorted(events, key=lambda e: float(e.split(':')[0]))) for name, (seconds, events) in LINK.items()}


def commands(build, program):
    text = subprocess.run(['ninja', '-C', str(build), '-t', 'compdb'], capture_output=True, text=True, check=True).stdout
    every = json.loads(text)
    compiles = {Path(c['file'].replace('\\', '/')).name: c['command'] for c in every if '/runtime/game/' in c['file'].replace('\\', '/')}
    text = subprocess.run(['ninja', '-C', str(build), '-t', 'compdb', '-x'], capture_output=True, text=True, check=True).stdout
    return compiles, next(c['command'] for c in json.loads(text) if c['output'] == program)


def build(o):
    folder = Path(o.build).resolve()
    out = folder / 'physics_test'
    out.mkdir(exist_ok=True)
    compiles, link = commands(folder, 'SheikahRecomp.exe')
    made, running = {}, []
    for name in ('tweaks', 'play'):
        words = shlex.split(re.sub(r'\\(?!")', '/', compiles[name + '.cpp']))
        words = words[next(i for i, w in enumerate(words) if 'clang++' in w or 'g++' in w):]
        object_file = words[words.index('-o') + 1]
        for flag in ('-o', '-MF', '-MT', '-c'):
            if flag in words:
                at = words.index(flag)
                del words[at:at + 2]
        words = [w for w in words if w not in ('-MD', '-MMD')]
        made[object_file] = out / (name + '.obj')
        running.append(subprocess.Popen(words + ['-I' + str(PROJECT / 'runtime'), '-I' + str(PROJECT / 'runtime' / 'game'), '-I' + str(HERE),
                                                 '-c', str(HERE / ('probe_%s.cpp' % name)), '-o', str(made[object_file])], cwd=folder))
    if any([p.wait() for p in running]):
        sys.exit('The probe could not be compiled')
    link = link.replace('\\', '/')
    link = link[link.index('clang++.exe') + 11:].split(' && ')[0].rstrip('"')
    for old, new in made.items():
        assert old in link, old
        link = link.replace(old, '"%s"' % new.as_posix())
    link = re.sub(r'-Wl,--out-implib,\S+', '', link).replace('-o SheikahRecomp.exe', '-o ' + PROGRAM)
    (out / 'link.rsp').write_text(link)
    if subprocess.run(['clang++.exe', '@' + (out / 'link.rsp').as_posix()], cwd=folder).returncode:
        sys.exit('The test program could not be linked')
    print('Ready:', folder / PROGRAM)


def launch(i, k):
    if not k and i < len(LAUNCHES): return LAUNCHES[i]
    chance = random.Random(1000 * k + i)
    return ((round(chance.uniform(2, 8), 2), round(chance.uniform(0, 7), 2), 0), tuple(round(chance.uniform(-5, 5), 2) for _ in range(3)))


def tour_script(places, modes):
    lines = ['say time 11']
    for place in places:
        lines += ['say goto ' + place if place[0] in '-0123456789' else 'say inside %s Entrance_1' % place, 'say arrive', 'say time 11', 'say base']
        for i, mode in enumerate(modes):
            lines += ['rate %s %s' % (mode, MODES[mode]), 'link census.%s@%d %g %s' % (place.replace(' ', ','), i, LINK['census'][0], ';'.join(LINK['census'][1]))]
    return '\n'.join(lines) + '\n'


def script(o, modes):
    lines = (['say goto ' + o.place] if o.place else []) + ['say time 11', 'say time 11'] + ['say ' + c for c in o.say.split(';') if c] + ['say base']
    for mode in modes:
        lines.append('rate %s %s' % (mode, MODES[mode]))
        names = []
        for one in o.objects.split(',') if o.objects else []:
            name, _, times = one.partition('*')
            names += [(name, k) for k in range(int(times or 1))]
        for i in range(o.launches if names else 0):
            for lane, (name, k) in enumerate(names):
                speed, spin = launch(i, k)
                where = [a + lane * b for a, b in zip(o.start, o.lane)]
                lines.append('object %s.%d %s %s' % (name, i + 100 * k, OBJECTS.get(name, name), ' '.join('%g' % v for v in (*where, *speed, *spin, o.seconds))))
            lines.append('wait -')
        for name in o.link.split(',') if o.link else []:
            name, own, rest = name.partition('=')
            seconds, acts = (float(rest.split(':', 1)[0]), rest.split(':', 1)[1].split(';')) if own else LINK[name]
            for i in range(o.repeats):
                lines.append('link %s.%d %g %s' % (name, i, seconds, ';'.join(acts)))
    return '\n'.join(lines) + '\n'


def play(o, root, name, modes, wait, text=None):
    time.sleep(wait)
    mine = root / 'physics' / name
    mine.mkdir(parents=True, exist_ok=True)
    if not (mine / 'cache').exists():
        shutil.copytree(root / 'cache', mine / 'cache')
    shutil.rmtree(mine / 'save', ignore_errors=True)
    shutil.copytree(root / 'save', mine / 'save')
    settings = (root / 'template' / 'settings.ini').read_text(encoding='utf-8', errors='replace')
    values = dict(l.split('=', 1) for l in settings.splitlines() if '=' in l and l.split('=')[0] in ('base', 'update', 'dlc'))
    values.update(p.split('=', 1) for p in PLAIN + o.set.split())
    (mine / 'settings.ini').write_text(''.join('%s=%s\n' % p for p in values.items()), encoding='utf-8')
    (mine / 'trials.in').write_text(text or script(o, modes), encoding='utf-8')
    (mine / 'trials.txt').unlink(missing_ok=True)
    shutil.rmtree(mine / 'mods', ignore_errors=True)
    (mine / 'mods').mkdir()
    if o.pack: shutil.copytree(o.pack, mine / 'mods' / 'FPS++')
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith('SHEIKAH_')}
    env.update(PATH='C:\\Windows\\System32;C:\\Windows', SHEIKAH_USER_ROOT=str(mine), SHEIKAH_HIDDEN='1', SHEIKAH_BENCH='3000,12,600', SHEIKAH_DEV='1',
               SDL_AUDIO_DRIVER='dummy', SHEIKAH_MODS=str(mine / 'mods'), SHEIKAH_TRIALS=str(mine / 'trials.in'))
    if o.pack: env['PROBE_PACK'] = '1'
    begun = time.time()
    game = subprocess.Popen([str(Path(o.build).resolve() / os.environ.get('PHYSICS_PROGRAM', PROGRAM)), '--seconds', str(o.limit)], cwd=mine, env=env, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL, creationflags=getattr(subprocess, 'BELOW_NORMAL_PRIORITY_CLASS', 0))
    try:
        ended = game.wait(o.limit + 30)
    except subprocess.TimeoutExpired:
        game.kill()
        ended = 'stopped'
    text = (mine / 'trials.txt').read_text() if (mine / 'trials.txt').exists() else ''
    print('%s: %s, %d trials in %.0f s%s' % (name, 'finished' if 'END' in text else 'not finished, exit %s' % ended, text.count('\nE '), time.time() - begun,
                                             ', %d without a body' % text.count('\nX ') if '\nX ' in text else ''), flush=True)
    return text


def read(text):
    found, mode = {}, None
    for line in text.splitlines():
        kind, name, *rest = (line + ' ').rstrip('\n').split(' ')
        rest = [r for r in rest if r]
        if kind == 'RATE': mode = name
        elif kind == 'T': found[name, mode] = {'rows': [], 'end': ''}
        elif kind in 'SL' and (name, mode) in found: found[name, mode]['rows'].append([float(x) for x in rest])
        elif kind == 'E':
            found[name, mode]['end'] = rest[0]
            if len(rest) > 2: found[name, mode]['clocks'] = (float(rest[1]), float(rest[2]))
    return {k: v for k, v in found.items() if v['end'] and len(v['rows']) > 5}


def object_numbers(rows):
    x0, y0, z0 = rows[0][2:5]
    touch = next((i for i in range(2, len(rows)) if rows[i][6] - rows[i - 1][6] > 0.5), len(rows) - 1)
    across = lambda r: math.hypot(r[2] - x0, r[4] - z0)
    flying = rows[touch - 1]
    return {'flight s': flying[0], 'flight m': across(flying), 'top m': max(r[3] for r in rows) - y0, 'end m': across(rows[-1]),
            'drop m': y0 - rows[-1][3], 'moving s': rows[-1][0]}


def link_numbers(name, rows):
    if name in ('fall', 'glide'):
        top = max(range(len(rows)), key=lambda i: rows[i][3])
        rows = rows[top:]
        land = next((i for i in range(3, len(rows)) if rows[i][3] < rows[0][3] - 5 and abs(rows[i][3] - rows[i - 1][3]) < 0.1 * rows[i][1]), len(rows) - 1)
        t, high = rows[land][0] - rows[0][0], rows[0][3] - rows[land][3]
        return {'air s': t, 'high m': high, 'far m': math.hypot(rows[land][2] - rows[0][2], rows[land][4] - rows[0][4])}
    if name == 'jump':
        off = next(i for i in range(1, len(rows)) if rows[i][3] - rows[0][3] > 0.02)
        land = next(i for i in range(off + 3, len(rows)) if rows[i][3] - rows[0][3] < 0.02)
        return {'top m': max(r[3] for r in rows) - rows[0][3], 'air s': rows[land][0] - rows[off][0]}
    if name not in ('runjump', 'run', 'sprint'): return {'end m': math.dist(rows[-1][2:5], rows[0][2:5]), 'top m': max(r[3] for r in rows) - rows[0][3]}
    begun = next(i for i in range(1, len(rows)) if math.hypot(rows[i][2] - rows[0][2], rows[i][4] - rows[0][4]) > 0.05)
    x0, z0, t0 = rows[begun][2], rows[begun][4], rows[begun][0]
    after = [(r[0] - t0, math.hypot(r[2] - x0, r[4] - z0), r[3]) for r in rows[begun:]]
    at = lambda t: next((d0 + (d1 - d0) * (t - t0) / (t1 - t0) for (t0, d0, _), (t1, d1, _) in zip(after, after[1:]) if t1 >= t), after[-1][1])
    found = {'first 0.5 s m': at(0.5), 'first 2 s m': at(2)}
    if name == 'runjump':
        up = next((i for i in range(1, len(after)) if (after[i][2] - after[i - 1][2]) / max(after[i][0] - after[i - 1][0], 1e-4) > 2.5), 1) - 1
        found['jump m'] = max(a[2] for a in after) - after[up][2]
    if name == 'sprint': found['stamina used'] = rows[0][5] - min(r[5] for r in rows)
    return found


def table(found):
    numbers = {}
    for (trial, mode), one in found.items():
        name = trial.split('.')[0]
        numbers.setdefault(name, {}).setdefault(mode, {})[trial] = link_numbers(name, one['rows']) if name in LINK or len(one['rows'][0]) < 7 else object_numbers(one['rows'])
    return numbers


def gap(numbers, name, mode):
    base, other = numbers[name].get('30', {}), numbers[name].get(mode, {})
    same = [t for t in base if t in other]
    return {k: statistics.mean(abs(other[t][k] - base[t][k]) for t in same) for k in base[same[0]]} if same else {}


def paces(found):
    steps = {}
    for (_, mode), one in found.items(): steps.setdefault(mode, []).extend(r[1] for r in one['rows'])
    clocks = {}
    for (_, mode), one in found.items():
        if 'clocks' in one: clocks.setdefault(mode, []).append(one['clocks'])
    for mode in MODES:
        if mode not in steps: continue
        speed = ', game time %.1f%% of real time' % (100 * statistics.median(c[1] / c[0] for c in clocks[mode])) if mode in clocks else ''
        print('%-9s %4.0f FPS, frames of %.1f to %.1f ms%s' % (mode, 1 / statistics.mean(steps[mode]), 1e3 * min(steps[mode]), 1e3 * max(steps[mode]), speed))


def shift(numbers, name, mode, key):
    base = [t[key] for m in ('30', '30again') for t in numbers[name].get(m, {}).values()]
    other = [t[key] for t in numbers[name].get(mode, {}).values()]
    if len(base) < 3 or len(other) < 3: return 0, 0
    middle = lambda v: statistics.mean(sorted(v)[len(v) // 10:len(v) - len(v) // 10])
    return middle(other) - middle(base), math.sqrt(statistics.variance(base) / len(base) + statistics.variance(other) / len(other))


def verdict(numbers):
    print('\nDifferent from 30 FPS beyond chance (more than twice the uncertainty and more than 3%):')
    any_found = False
    for name, modes in numbers.items():
        for mode in modes:
            if mode in ('30', '30again'): continue
            for key in next(iter(modes[mode].values())):
                apart, unsure = shift(numbers, name, mode, key)
                size = statistics.mean(abs(t[key]) for t in modes['30'].values()) if '30' in modes else 0
                if unsure and abs(apart) > 2 * unsure and abs(apart) > 0.03 * size:
                    any_found = True
                    print('  %-9s %-9s %-10s %+.3f +- %.3f of %.3f' % (name, mode, key, apart, unsure, size))
    if not any_found: print('  nothing')


def show(numbers):
    verdict(numbers)
    for name, modes in numbers.items():
        print('\n' + name)
        keys = list(next(iter(next(iter(modes.values())).values())))
        print('  %-9s' % 'mode' + ''.join('%20s' % k for k in keys) + '   (mean, and mean gap to 30 FPS)')
        for mode in MODES:
            if mode not in modes: continue
            apart = gap(numbers, name, mode)
            print('  %-9s' % mode + ''.join('%12.3f %7s' % (statistics.mean(t[k] for t in modes[mode].values()), '%.3f' % apart[k] if apart else '-') for k in keys) + '   n=%d' % len(modes[mode]))


def games(o, root, jobs):
    texts = [''] * len(jobs)
    slots = threading.Semaphore(o.games)

    def one(i, name, modes):
        with slots:
            texts[i] = play(o, root, name, modes, 0 if i >= o.games else i * 6)
    running = [threading.Thread(target=one, args=(i, *job)) for i, job in enumerate(jobs)]
    for t in running: t.start()
    for t in running: t.join()
    return texts


def run(o):
    root = Path(o.root).resolve()
    modes = o.modes.split(',')
    parts = [modes[i::o.games] for i in range(o.games) if modes[i::o.games]]
    found = {}
    for text in games(o, root, [('game%d' % i, part) for i, part in enumerate(parts)]): found.update(read(text))
    paces(found)
    show(table(found))


def report(o):
    found = {}
    for file in sorted((Path(o.root) / 'physics').glob('game*/trials.txt')): found.update(read(file.read_text()))
    paces(found)
    show(table(found))


def read_census(files):
    found = {}
    for file in files:
        waiting = []
        for line in file.read_text(errors='replace').splitlines():
            w = line.split()
            if not w: continue
            if w[0] == 'Z': waiting.append(w)
            elif w[0] == 'E' and w[1].startswith('census.'):
                place, turn = w[1][7:].rsplit('@', 1)
                for z in waiting:
                    seconds = float(z[5])
                    found.setdefault(place, {}).setdefault((z[1], z[2], z[3], z[4]), {})[int(turn)] = {
                        'path': float(z[7]) / seconds, 'reach': float(z[8]), 'turned': float(z[10]) / seconds, 'reversals': int(z[11]) / seconds, 'at': tuple(map(float, z[12:15])), 'seconds': seconds}
                waiting = []
    return found


def differences(found, least=0.05):
    out = []
    for place, things in found.items():
        for thing, v in things.items():
            if 0 not in v or 2 not in v: continue
            for key, small in (('path', 0.03), ('turned', 0.02), ('reach', 0.1)):
                a, b, c = v[0][key], v.get(1, {}).get(key, 0.0), v[2][key]
                size, chance = max(a, c), abs(a - c)
                apart = min(abs(b - a), abs(b - c))
                if size < small and b < small: continue
                if apart > 3 * chance + least * max(size, small): out.append((apart / max(size, small), place, thing, key, a, b, c, v[0]['at']))
    return sorted(out, reverse=True, key=lambda x: x[0])


def tour(o):
    root = Path(o.root).resolve()
    places = o.places.split(';') if o.places else ['Dungeon%03d' % i for i in range(137)] + ['RemainsWater', 'RemainsFire', 'RemainsWind', 'RemainsElectric', 'FinalTrial']
    parts = [places[i::o.games] for i in range(o.games) if places[i::o.games]]
    modes = o.modes.split(',')
    running = [threading.Thread(target=play, args=(o, root, 'tour%d' % i, None, i * 6, tour_script(part, modes))) for i, part in enumerate(parts)]
    for t in running: t.start()
    for t in running: t.join()
    show_tour(o)


def show_tour(o):
    found = read_census(sorted((Path(o.root) / 'physics').glob('tour*/trials.txt')))
    print('%d places, %d moving things' % (len(found), sum(len(v) for v in found.values())))
    for apart, place, thing, key, a, b, c, at in differences(found)[:o.launches]:
        print('%5.0f%%  %-14s %-5s %-28s kind %s %-6s %8.3f -> %8.3f (%8.3f)  at %.1f %.1f %.1f' % (100 * apart, place, thing[0], thing[1], thing[3], key, a, b, c, *at))


def options():
    top = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    parts = top.add_subparsers(required=True)
    for action in (build, run, report, tour, show_tour):
        one = parts.add_parser(action.__name__)
        one.set_defaults(action=action)
        one.add_argument('--build', default='build')
        if action is build: continue
        one.add_argument('--root', required=True)
        if action in (tour, show_tour): one.add_argument('--places', default='')
        one.add_argument('--modes', default=','.join(MODES))
        one.add_argument('--objects', default=','.join(OBJECTS))
        one.add_argument('--link', default=','.join(LINK))
        one.add_argument('--launches', type=int, default=len(LAUNCHES))
        one.add_argument('--repeats', type=int, default=1)
        one.add_argument('--start', type=float, nargs=3, default=(-8, 3, -20))
        one.add_argument('--lane', type=float, nargs=3, default=(0, 0, 4))
        one.add_argument('--seconds', type=float, default=8)
        one.add_argument('--place', default='-3784 149.1 3002')
        one.add_argument('--games', type=int, default=3)
        one.add_argument('--limit', type=int, default=900)
        one.add_argument('--pack', default='', help='folder of the FPS++ pack, copied into the test games only')
        one.add_argument('--set', default='', help='settings to change, such as "window_w=1440 window_h=900"')
        one.add_argument('--say', default='', help='console commands before the first trial, split by ;')
    return top.parse_args()


if __name__ == '__main__':
    chosen = options()
    chosen.action(chosen)
