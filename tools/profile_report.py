#!/usr/bin/env python3
"""Shows where the time went after a run with SHEIKAH_PROFILE.

  python tools/profile_report.py <exe> <folder with profile.txt> [--thread LatteThread] [--top 40] [--incl]

nm from the MSYS2 toolchain must be on PATH. Its list of functions is kept beside the exe as <exe>.sym.
"""
import argparse
import subprocess
from bisect import bisect
from collections import Counter
from pathlib import Path

LOAD_ADDRESS = 0x140000000


class Functions:
    def __init__(self, exe):
        listing = exe.with_name(exe.name + '.sym')
        if not listing.exists() or listing.stat().st_mtime < exe.stat().st_mtime:
            with open(listing, 'w', encoding='utf-8') as f:
                nm = subprocess.Popen(['nm', '--defined-only', '-nC', str(exe)], stdout=subprocess.PIPE, encoding='utf-8', errors='replace')
                f.writelines(line for line in nm.stdout if line[17:18] in ('t', 'T'))
        self.starts, self.names = [], []
        with open(listing, encoding='utf-8') as f:
            for line in f:
                address, _, name = line.rstrip('\n').split(' ', 2)
                self.starts.append(int(address, 16) - LOAD_ADDRESS)
                self.names.append(name)

    def __getitem__(self, offset):
        at = bisect(self.starts, offset)
        return self.names[at - 1] if at else '?'


class Thread:
    def __init__(self, name, samples):
        self.name, self.samples = name, samples
        self.busy = None
        self.here, self.under, self.modules = Counter(), Counter(), Counter()


def read(path, functions):
    threads, thread = {}, None
    for line in path.open(encoding='utf-8', errors='replace'):
        mark, *rest = line.rstrip('\n').split(' ', 3)
        if mark == 'T':
            name = rest[2] if len(rest) > 2 else ''
            thread = threads.setdefault(name, Thread(name, int(rest[1])))
        elif mark == 'C' and rest[2] in threads:
            threads[rest[2]].busy = int(rest[1]) / 10
        elif mark == 'S':
            thread.here[functions[int(rest[0], 16)]] += int(rest[1])
        elif mark == 'I':
            thread.under[functions[int(rest[0], 16)]] += int(rest[1])
        elif mark == 'X':
            thread.here['[%s] called by %s' % (rest[2], functions[int(rest[0], 16)])] += int(rest[1])
            thread.modules[rest[2]] += int(rest[1])
    return threads.values()


def show(thread, o):
    def lines(counter, count):
        return ['  %5.1f%%  %s' % (min(100, 100 * n / thread.samples), name[:o.width]) for name, n in counter.most_common(count)]
    busy = '' if thread.busy is None else ', busy %.1f%% of the time' % thread.busy
    print('\n%s (%d samples%s)' % (thread.name or 'unnamed', thread.samples, busy))
    print('\n'.join(lines(thread.here, o.top)))
    if thread.modules:
        print(' in other libraries:\n' + '\n'.join(lines(thread.modules, 8)))
    if o.incl:
        print(' with everything called from it:\n' + '\n'.join(lines(thread.under, o.top)))


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument('exe', type=Path)
    p.add_argument('folder', type=Path)
    p.add_argument('--thread', action='append', default=[], help='only this thread')
    p.add_argument('--top', type=int, default=40, help='lines per thread')
    p.add_argument('--width', type=int, default=110)
    p.add_argument('--incl', action='store_true', help='also count the time of called functions')
    o = p.parse_args()
    functions = Functions(o.exe)
    for path in (o.folder / 'profile.txt', o.folder / 'profile_host.txt'):
        found = read(path, functions) if path.exists() else []
        for thread in sorted(found, key=lambda t: t.samples, reverse=True):
            if thread.name in o.thread if o.thread else thread.samples >= 50:
                show(thread, o)
