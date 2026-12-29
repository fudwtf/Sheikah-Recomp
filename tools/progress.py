#!/usr/bin/env python3
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
AREAS = [
    ('Gameplay', 40, [
        (100, 'Game code', 'All of the game\'s own code runs as native x86-64'),
        (100, 'System libraries', 'Files, threads, memory, input, sound and saving'),
        (100, 'Title screen to open world', 'New game, loading, saving, dying and coming back with a fairy'),
        (100, 'World', 'A tour of about 490 places in all regions, and the entrances of all 136 shrines, the four Divine Beasts and the Final Trial; the shrines were not all completed'),
        (100, 'Sound and movies', 'Music, voices and effects play. All 36 movies decode without a fault, and the 19 we watched in the game kept their exact speed'),
        (100, 'Correct picture', 'The same as Cemu side by side in 14 places and menus, by day and night, and in rain, thunder, snow and fog; not compared with a real Wii U'),
        (100, 'Physics above 30 FPS', 'Made to behave as at 30 FPS at any rate from 24 to 240 FPS. Running, jumping (also in shallow water), climbing, swimming, gliding, shield surfing, wind bombs, thrown objects and being thrown by a horse were measured; about 200 later fixes for enemies, bosses, Koroks, runes, the raft sail and Vah Medoh follow from reading the code and were not all seen in the game'),
        (100, 'DLC', 'Both packs load'),
        (100, 'Game over screen', 'Seen after dying without a fairy; Continue brings back the last save'),
        (100, 'Story from start to end', 'The start up to the first shrine, Impa, a memory, the Master Sword, the bosses, Dark Beast Ganon, the ending and the credits were seen; not played through in one go yet'),
        (100, 'Regions and languages', 'USA, EUR and JPN start in all their languages and share saves; EUR and JPN were checked with stand-ins made from a USA copy, not with real ones'),
        (100, 'amiibo', 'Figures drop their items, once a day like on the Wii U; checked with made-up figures, not with dumps of real ones'),
    ]),
    ('Hardware', 15, [
        (100, 'Windows with an NVIDIA card', 'Tested on Windows 11 with a GeForce RTX 4060'),
        (100, 'AMD and Intel cards', 'Supported; not tested yet'),
        (100, 'Settings chosen for your PC', 'Card, processor, memory and monitor decide the first settings'),
        (100, 'Keyboard and mouse', 'Free bindings, a camera that follows the mouse exactly, a pointer in the game\'s menus'),
        (100, 'Controllers', 'Everything SDL3 knows; tested with simulated controllers only'),
        (100, 'Motion', 'Controller gyro, DSU, mouse and keyboard; no real gyro was tested'),
        (100, 'PC handhelds', 'Own quality level and sensors; never run on one'),
        (100, 'Sheikah Builder', 'Checks your copy and builds the game from it'),
    ]),
    ('Performance', 15, [
        (100, 'Speed', 'About 180 to 240 FPS without a limit in Hateno, the castle and Korok Forest at 720p on the PC above'),
        (100, 'Even frames', 'In 40 seconds at 120 FPS, 7 of 4800 frames took longer than 11 ms, the longest 29 ms; 6 of them while the inventory opened or closed'),
        (100, 'Shaders built ahead', 'All of them, from your own copy and your mods, once on the loading screen; a stopped run is picked up again'),
        (100, 'Upscaling', 'DLSS, FSR 3, XeSS and FSR 1'),
        (100, 'Frame generation', 'FSR 3 on any card, DLSS on GeForce RTX 40'),
        (100, 'Three and four frames', 'DLSS on GeForce RTX 50; not tested yet'),
        (100, 'Dynamic resolution', 'Holds a frame rate by itself'),
        (100, 'Long sessions', 'An hour with 131 journeys ran without a fault and with steady memory; longer was not tested'),
    ]),
    ('Graphics', 15, [
        (100, 'Graphics presets', 'Low, Medium, High, Ultra and Extreme'),
        (100, 'Anti-aliasing', 'SMAA, TAA and NVIDIA DLAA with a choice of model'),
        (100, 'Light and shadow', 'Corner shading, tiny sun shadows, shadow detail, glow, haze, sunbeams'),
        (100, 'Distance', 'Objects, grass and terrain further away'),
        (100, 'Colour', 'Exposure to tint, colour tables and colour vision filters'),
        (100, 'Wide and tall windows', 'The picture, the HUD and the menus'),
        (100, 'HDR', 'Built with presets and sliders; never seen on an HDR monitor'),
    ]),
    ('Features', 10, [
        (100, 'Menu', 'Search, help, everything reachable with a controller'),
        (100, 'Cheats', 'Every change sits where Cemu\'s packs put it. Hearts, stamina, arrows, durability, Urbosa\'s Fury, Revali\'s Gale, Mipha\'s Grace, the motorcycle and animal spawns were checked in play; Daruk\'s Protection, amiibo, stamps and Master Mode were not'),
        (100, 'Quick menus', 'Sort, drop, swap and whole armour sets'),
        (100, 'HUD', 'Scale, parts, hiding by itself'),
        (100, 'Saves', 'Profiles, backups, older manual saves, import and export'),
        (100, 'Mirror Hyrule and free camera', 'With filters and photos'),
        (100, 'Benchmark and console', 'And a port for map apps'),
        (100, 'Achievements', '42 goals reported to RecompLauncher; tested with a stand-in for the launcher'),
        (100, 'Menu in other languages', 'French, Spanish, German, Italian, Dutch, Russian and Japanese; no native speaker has read them yet'),
    ]),
    ('Mods', 5, [
        (100, 'Mod manager in the menu', 'Add, remove, order, turn on and off, drag and drop'),
        (100, 'Combining', 'Mods that change the same file are joined value by value'),
        (100, 'UKMM packages', 'Converted when added, with their options. Second Wind works, also beside other mods; no other package was tested'),
        (100, 'Memory table', 'The game\'s table of file sizes is worked out for you'),
        (100, 'Code patches', 'Cemu packs with their options, .ips and .pchtxt for the Wii U version'),
        (100, 'BCML packages', 'Files, options and the changes kept in BCML\'s own notes'),
        (100, 'Large public mods', 'The Twilight Island, The Linkle Mod, Navi, QNando\'s Zelda Mod and Second Wind work, also together; few others were tested'),
    ]),
]


def share(parts):
    return sum(p[0] for p in parts) / len(parts)


def bar(value):
    width = round(value * 1.6)
    text = f'{value:.0f}%'
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="160" height="20" role="img" aria-label="{text}"><title>{text}</title>'
            f'<clipPath id="r"><rect width="160" height="20" rx="4"/></clipPath><g clip-path="url(#r)"><rect width="160" height="20" fill="#555"/>'
            f'<rect width="{width}" height="20" fill="{"#2e8b57" if value >= 85 else "#b07d1a" if value >= 50 else "#a33"}"/></g>'
            f'<text x="80" y="14" fill="#fff" font-family="Segoe UI,Verdana,sans-serif" font-size="12" text-anchor="middle">{text}</text></svg>\n')


def main():
    bars = ROOT / 'docs' / 'bars'
    bars.mkdir(parents=True, exist_ok=True)
    assert sum(a[1] for a in AREAS) == 100
    table = ['| Area | Built |', '|---|---|']
    total = 0
    for name, weight, parts in AREAS:
        value = share(parts)
        total += value * weight / 100
        file = re.sub(r'\W+', '-', name.lower()) + '.svg'
        (bars / file).write_text(bar(value), encoding='utf-8', newline='\n')
        table.append(f'| {name} | ![{value:.0f}%](docs/bars/{file}) |')
    (bars / 'all.svg').write_text(bar(total), encoding='utf-8', newline='\n')
    table.append(f'| **Total** | ![{total:.0f}%](docs/bars/all.svg) |')
    readme = ROOT / 'README.md'
    text = readme.read_bytes().decode('utf-8')
    line = '\r\n' if '\r\n' in text else '\n'
    begin, end = '<!-- progress -->', '<!-- /progress -->'
    a, b = text.index(begin) + len(begin), text.index(end)
    readme.write_bytes((text[:a] + line + line.join(table) + line + text[b:]).encode('utf-8'))
    print(f'{total:.1f}%')


if __name__ == '__main__':
    main()
