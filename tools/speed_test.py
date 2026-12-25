#!/usr/bin/env python3
"""Measures the game's speed at fixed places.

  python tools/speed_test.py setup --root bench            take a save, the settings and the caches from the player's folder
  python tools/speed_test.py run --root bench --exe build/SheikahRecomp.exe --places hateno,castle
  python tools/speed_test.py table --root bench            compare everything measured so far

Every measurement starts the game once with a copy of the save that puts Link at the place. The player's own folder is
only read. Give --exe and --label more than once to compare builds; they take turns, so a warmer PC does not favour one.
"""
import argparse
import json
import os
import re
import shutil
import statistics
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]
SAVE = Path('save', '80000001')
BACK = '-1,1,0,0'
PLACES = {
    'hateno': (3437.5, 235.9, 2101.5, ''),
    'kakariko': (1837.1, 218.5, 996.9, BACK),
    'zora': (3315.6, 255.6, -501.0, BACK),
    'goron': (1719.0, 498.9, -2456.2, BACK),
    'gerudo': (-3784.7, 149.1, 2864.5, BACK),
    'rito': (-3607.2, 286.3, -1805.5, BACK),
    'korok': (418.1, 258.5, -2177.6, ''),
    'castle': (-254.0, 169.8, -611.4, BACK),
    'lurelin': (2920.2, 106.2, 3444.9, BACK),
    'start': (-1102.2, 235.5, 1880.0, ''),
}
PLAIN = """loading_screen=0 fullscreen=0 window_w=1280 window_h=720 vsync=0 async_shaders=1 show_fps=1 perf_overlay_full=0
master_volume=0 mouse_look=0 background_input=0 motion_from=3 gfx.scale=100 gfx.frame_rate=0 gfx.shadow_size=1
gfx.anisotropy=0 gfx.draw_distance=1 gfx.texture_sharpness=0 gfx.haze=100 gfx.aa=0 gfx.depth_of_field=1 gfx.wide_view=0
gfx.grass_distance=1 gfx.upscaler=0 gfx.sharpening=0 gfx.fov=100 gfx.bloom=100 gfx.frame_gen=0"""


def pairs(items):
    return dict(item.split('=', 1) for item in items)


def patched(data, changes):
    """The save is a 12-byte head and then 8-byte cells: the checksum of a flag's name and its value."""
    data = bytearray(data)
    cells = {}
    for at in range(12, len(data) - 7, 8):
        cells.setdefault(bytes(data[at:at + 4]), []).append(at + 4)
    for name, value in changes.items():
        spots = cells.get(struct.pack('>I', zlib.crc32(name.encode())), [])
        if isinstance(value, str):
            raw = value.encode().ljust(4 * len(spots), b'\0')
        elif isinstance(value, tuple):
            raw = struct.pack('>%df' % len(value), *value)
        else:
            raw = struct.pack('>I', value) * len(spots)
        for i, at in enumerate(spots[:len(raw) // 4]):
            data[at:at + 4] = raw[4 * i:4 * i + 4]
    return bytes(data)


def put_link_at(root, x, y, z):
    kept, target = root / 'template', root / SAVE
    shutil.rmtree(target, ignore_errors=True)
    shutil.copytree(kept / 'slot', target / '0')
    normal = {'AoC_HardMode_Enabled': 0, 'IsLastPlayHardMode': 0}
    column = 'ABCDEFGHIJ'[min(max(int(x // 1000) + 5, 0), 9)]
    line = min(max(int(z // 1000) + 5, 1), 8)
    here = {'PlayerSavePos': (x, y, z), 'PlayerSavePosMapType': 'MainField', 'PlayerSavePosMapName': '%s-%d' % (column, line),
            'IsGet_PlayerStole2': 1, 'WM_Time': (150.0,), 'climateWeather': 0, 'climateWeather2': 0, 'climateWeather3': 0}
    for source, to, changes in ((kept / 'option.sav', target / 'option.sav', normal),
                                (target / '0' / 'caption.sav', target / '0' / 'caption.sav', normal),
                                (target / '0' / 'game_data.sav', target / '0' / 'game_data.sav', {**normal, **here})):
        to.write_bytes(patched(source.read_bytes(), changes))


def setup(o):
    player = Path(o.source or os.path.join(os.environ['APPDATA'], 'SheikahRecomp'))
    kept = Path(o.root) / 'template'
    newest = max((player / SAVE).glob('*/game_data.sav'), key=os.path.getmtime, default=None)
    if newest is None:
        sys.exit('No save was found in %s' % player)
    (kept / 'slot').mkdir(parents=True, exist_ok=True)
    for name in ('game_data.sav', 'caption.sav', 'caption.jpg'):
        shutil.copyfile(newest.with_name(name), kept / 'slot' / name)
    shutil.copyfile(player / SAVE / 'option.sav', kept / 'option.sav')
    shutil.copyfile(player / 'settings.ini', kept / 'settings.ini')
    if not (kept.parent / 'cache').exists():
        shutil.copytree(player / 'cache', kept.parent / 'cache')
    print('Ready. Measure with: run --root %s' % o.root)


def measure(o, root, build, place, turn):
    x, y, z, stick = PLACES[place]
    put_link_at(root, x, y, z)
    mine = pairs(l for l in (root / 'template' / 'settings.ini').read_text(encoding='utf-8', errors='replace').splitlines() if '=' in l)
    values = {**{k: mine[k] for k in ('base', 'update', 'dlc') if k in mine}, **pairs(PLAIN.split()), **pairs(o.set)}
    (root / 'settings.ini').write_text('\n'.join(k + '=' + v for k, v in values.items()) + '\n', encoding='utf-8')

    env = {name: value for name, value in os.environ.items() if not name.upper().startswith('SHEIKAH_')}
    env.update(PATH='C:\\Windows\\System32;C:\\Windows', SHEIKAH_USER_ROOT=str(root), SHEIKAH_BENCH_TURN=stick if o.turn is None else o.turn,
               SHEIKAH_BENCH='%g,%g,%d' % (o.settle, o.seconds, o.min_draws))
    env.update({} if o.visible else {'SHEIKAH_HIDDEN': '1'})
    env.update({'SHEIKAH_PROFILE': 'bench'} if o.profile else {})
    env.update(pairs(o.env))
    env.update(pairs(build['env']))

    folder = root / 'runs' / build['label'] / ('%s_%d' % (place, turn))
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    begun = time.time()
    try:
        ended = subprocess.run([build['exe'], '--seconds', '170'], cwd=folder, env=env, capture_output=True, timeout=200).returncode
    except subprocess.TimeoutExpired:
        ended = 'no end'
    for name in ('runtime.log', 'profile.txt', 'profile_host.txt'):
        if (root / name).exists() and (root / name).stat().st_mtime >= begun:
            shutil.copyfile(root / name, folder / name)

    log = (folder / 'runtime.log').read_text(encoding='utf-8', errors='replace') if (folder / 'runtime.log').exists() else ''
    found = {'label': build['label'], 'place': place, 'exit': ended, 'when': time.strftime('%F %T')}
    for line in re.findall(r'bench: (fps .*)', log):
        found.update((k, float(v)) for k, v in re.findall(r'(\w+) ([\d.]+)', line))
    threads = re.findall(r'bench: cpu ms per frame: (.*)', log)
    found['threads'] = threads[-1] if threads else ''
    with open(root / 'results.jsonl', 'a', encoding='utf-8') as f:
        f.write(json.dumps(found) + '\n')
    print('%s at %s: %s' % (build['label'], place, '%(fps).1f fps, 99%% of frames under %(p99).1f ms, longest %(max).1f ms' % found
                            if 'fps' in found else 'no result, exit %s' % ended), flush=True)
    print('    ' + found['threads'][:200], flush=True)
    return found


def run(o):
    root = Path(o.root).resolve()
    exes = [str(Path(e).resolve()) for e in o.exe or [PROJECT / 'build' / 'SheikahRecomp.exe']]
    builds = []
    for i in range(max(len(exes), len(o.label), len(o.variant_env))):
        exe = exes[min(i, len(exes) - 1)]
        builds.append({'exe': exe, 'label': o.label[i] if i < len(o.label) else Path(exe).parent.name + (str(i) if i else ''),
                       'env': [e for e in o.variant_env[i].split(';') if e] if i < len(o.variant_env) else []})
    done = []
    for turn in range(o.first, o.first + o.runs):
        for place in o.places.split(','):
            for build in builds[::1 if turn % 2 else -1]:
                done.append(measure(o, root, build, place, turn))
    compare(done)


def compare(found):
    groups = {}
    for one in found:
        if one.get('fps'):
            groups.setdefault(one['place'], {}).setdefault(one['label'], []).append(one['fps'])
    for place, builds in groups.items():
        print('\n' + place)
        first = None
        for label, fps in builds.items():
            middle = statistics.median(fps)
            first = first or middle
            print('  %-20s %7.1f fps  %+5.1f%%   from %.1f to %.1f in %d runs' % (label, middle, 100 * (middle / first - 1), min(fps), max(fps), len(fps)))


def table(o):
    lines = (Path(o.root) / 'results.jsonl').read_text(encoding='utf-8').splitlines()
    compare([one for one in map(json.loads, lines) if not o.labels or one['label'] in o.labels])


def options():
    top = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    commands = top.add_subparsers(required=True)
    many = {'action': 'append', 'default': []}
    wanted = {
        setup: {'--from': {'dest': 'source'}},
        table: {'labels': {'nargs': '*'}},
        run: {'--exe': many, '--label': many, '--variant-env': many, '--set': many, '--env': many, '--turn': {},
              '--places': {'default': 'hateno,kakariko,zora,goron,gerudo,rito,korok'},
              '--runs': {'type': int, 'default': 1}, '--first': {'type': int, 'default': 1}, '--min-draws': {'type': int, 'default': 600},
              '--settle': {'type': float, 'default': 8}, '--seconds': {'type': float, 'default': 12},
              '--profile': {'action': 'store_true'}, '--visible': {'action': 'store_true'}},
    }
    for action, extra in wanted.items():
        command = commands.add_parser(action.__name__)
        command.set_defaults(action=action)
        command.add_argument('--root', required=True)
        for name, how in extra.items():
            command.add_argument(name, **how)
    return top.parse_args()


if __name__ == '__main__':
    chosen = options()
    chosen.action(chosen)
