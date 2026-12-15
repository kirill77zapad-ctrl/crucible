#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Build the web emulator: the UI host simulator as WebAssembly, one module per radio, and its page.

    python3 tools/crucible_emulator.py [--out build/emulator] [--serve PORT]

A radio is in the emulator when site/crucible/radios/<id>/emulator.toml exists. Its feature switches come from
`make print-config BOARD=<id>`, its display from board.toml, its key map and power levels from its board source. The compiler
is Zig's C compiler (`zig cc`, the wasm32-wasi target), found on PATH, or the ziglang package of the Python that runs this.
tools/crucible_site.py puts the result in the site, at try/.
"""
import argparse
import functools
import importlib.util
import http.server
import json
import re
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HOST = ROOT / 'tests' / 'host'
SRC = ROOT / 'site' / 'crucible' / 'emulator'
RADIOS = ROOT / 'site' / 'crucible' / 'radios'
PHOTOS = SRC / 'photos'
PAGE = ('index.html', 'emulator.mjs', 'core.mjs', 'emulator.css', 'standalone.css')
# As the simulator's own build (tests/host/Makefile UIFLAGS): a frame buffer for any display, every font
FLAGS = ['-std=gnu99', '-O2', '-w', '-DGFX_FB_BYTES=(320u*320u*2u)', '-DGFX_MAX_ROWS=320', '-DFONT_BOTH',
         '-DGFX_INDEXED=1', '-DGFX_FIT_TRACE']
# Switches the simulator can't follow: it picks between the plain and smooth fonts itself (FONT_BOTH)
SIM_OWN = {'FONT_AA': None, 'FONT_BIG': None}


class EmulatorError(Exception):
    pass


def compiler():
    if shutil.which('zig'):
        return ['zig']
    if importlib.util.find_spec('ziglang'):
        return [sys.executable, '-m', 'ziglang']
    raise EmulatorError('the emulator needs Zig: install zig, or add --with ziglang to uv run')


def sources():
    """The simulator's C files, as tests/host/Makefile lists them, its generated headers made first."""
    mk = 'include Makefile\nemu-sources: $(LANG_H) $(ABOUT_H)\n\t@echo EMU $(UIAPP) $(CJK)\n'
    r = subprocess.run(['make', '-s', '-C', str(HOST), '-f', '-', 'emu-sources'], input=mk, text=True,
                       capture_output=True)
    for line in r.stdout.splitlines():
        if line.startswith('EMU '):
            return [f for f in dict.fromkeys(line.split()[1:]) if not f.endswith('ui_png.c')]
    raise EmulatorError(f'tests/host/Makefile gave no source list:\n{r.stderr}')


def switches(board):
    out = subprocess.run(['make', '-s', '-C', str(ROOT), 'print-config', f'BOARD={board}'], text=True,
                         capture_output=True, check=True).stdout
    flags = []
    for name, v in re.findall(r'^([A-Z0-9_]+)=([yn])$', out, re.M):
        v = SIM_OWN.get(name, int(v == 'y'))
        if v is not None:
            flags.append(f'-DCONFIG_{name}={v}')
    if not flags:
        raise EmulatorError(f'{board}: make print-config printed no switches')
    return flags


def board_source(board):
    return '\n'.join(f.read_text() for f in sorted((ROOT / 'boards' / board).glob('board*.[ch]')))


def board_header(board, model, start, sim_map, geom):
    """What the board's source says about its keys and power levels, as a header for emu.c: the tables themselves,
    with the key numbers renumbered (the pins behind them mean nothing here)."""
    src = board_source(board)

    def table(name, need=True):
        # the last: a build option's other values come first (POWER=10w before the default)
        m = None
        for m in re.finditer(r'static const [^;=]*\b' + name + r'\[\]\s*=\s*\{.*?\n?\};', src, re.S):
            pass
        if not m and need:
            raise EmulatorError(f'{board}: no {name}[] in its board source')
        return m.group(0) if m else ''

    keymap, power = table('keymap'), table('power_names')
    side, side_n = table('side_keys', False), table('side_key_names', False)
    home, home_n = table('home_keys', False), table('home_key_names', False)
    caps = re.search(r'\.caps\s*=\s*(.*?),\s*\n\s*\.', src, re.S)
    if not caps:
        raise EmulatorError(f'{board}: no .caps in its board source')
    caps = re.sub(r'//[^\n]*', '', caps.group(1)).rstrip().rstrip(',')
    keys = dict.fromkeys(re.findall(r'\bKEY_\w+', keymap + side + home))
    label = {k: (m.group(1) if (m := re.search(rf'\.{k}\s*=\s*("[^"]*")', src)) else 'NULL')
             for k in ('quick_label', 'context_label')}
    out = ['// Written by tools/crucible_emulator.py from the board source', 'enum { ' + ', '.join(keys) + ' };',
           keymap, power, side, side_n, home, home_n,
           f'#define EMU_NAME {cstr(model)}', f'#define EMU_GEOM {cstr(geom)}', f'#define EMU_MAP {sim_map}',
           f'#define EMU_START {cstr(start)}', f'#define EMU_CAPS ({" ".join(caps.split())})',
           f'#define EMU_QUICK {label["quick_label"]}', f'#define EMU_CONTEXT {label["context_label"]}',
           f'#define EMU_SIDE {int(bool(side))}', f'#define EMU_HOME {int(bool(home))}']
    return '\n'.join(out) + '\n'


def cstr(s):
    return json.dumps(s)


def photo_view(board, conf, photos, out):
    """The radio's photo view: None without its photo. The places become percent of the photo."""
    p, src = conf.get('photo'), photos and photos / f'{board}.webp'
    if not p or not src or not src.exists():
        (out / f'{board}.webp').unlink(missing_ok=True)  # an earlier build's: not to be published by accident
        return None
    shutil.copy(src, out / f'{board}.webp')
    x0, y0, w, h = p['crop']

    def place(r):
        return [round(100 * v, 3) for v in ((r[0] - x0) / w, (r[1] - y0) / h, r[2] / w, r[3] / h)]
    return {'image': f'{board}.webp', 'size': [w, h], 'width': p['width'], 'screen': place(p['screen']),
            'tabs': p.get('tabs', []), 'keys': {k: place(r) for k, r in p['keys'].items()}}


def build(board, srcs, out, debug, photos):
    info = tomllib.loads((ROOT / 'boards' / board / 'board.toml').read_text())
    conf = tomllib.loads((RADIOS / board / 'emulator.toml').read_text())
    wasm = out / f'{board}.wasm'
    gen = out / 'gen' / board
    gen.mkdir(parents=True, exist_ok=True)
    (gen / 'emu_board.h').write_text(board_header(board, info['model'], conf.get('start', ''), conf['map'],
                                                  info['hardware']['gallery']))
    cmd = [*compiler(), 'cc', '-target', 'wasm32-wasi', '-mexec-model=reactor', *FLAGS, *switches(board), f'-I{gen}',
           f'-I{ROOT}/core', f'-I{ROOT}/hal', '-I.', '-Isim', '-Iout/gen', *(['-g'] if debug else ['-s']), '-o', str(wasm), str(SRC / 'emu.c'), *srcs]
    r = subprocess.run(cmd, cwd=HOST, text=True, capture_output=True)
    if r.returncode:
        raise EmulatorError(f'{board}: the emulator did not build\n{r.stderr[-6000:]}')
    print(f'{board}: {wasm.stat().st_size // 1024} KB')
    return {'id': board, 'name': info['name'], 'wasm': wasm.name, 'mono': info['hardware']['gallery'] == '128x64',
            'layout': conf['layout'], 'keys': conf['keys'], 'photo': photo_view(board, conf, photos, out)}


def build_all(out, photos=PHOTOS, debug=False):
    """Every radio's module, its photo and radios.json in out. The radios, as radios.json lists them."""
    out.mkdir(parents=True, exist_ok=True)
    srcs = sources()
    radios = [build(f.parent.name, srcs, out, debug, photos) for f in sorted(RADIOS.glob('*/emulator.toml'))]
    (out / 'radios.json').write_text(json.dumps(radios, indent=1) + '\n')
    return radios


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'emulator')
    ap.add_argument('--photos', type=Path, default=PHOTOS,
                    help='photos of the radios (tools/emulator_photo.py), for the photo view')
    ap.add_argument('--debug', action='store_true', help='keep the function names, for a fault in fuzz.mjs')
    ap.add_argument('--serve', type=int, metavar='PORT', help='serve the result on this computer')
    a = ap.parse_args()
    a.out = a.out.resolve()
    build_all(a.out, a.photos, a.debug)
    for f in PAGE:
        shutil.copy(SRC / f, a.out / f)
    (a.out / 'fonts').mkdir(exist_ok=True)
    shutil.copy(SRC.parent / 'fonts' / 'barlow-condensed-700-latin.woff2', a.out / 'fonts')
    if a.serve:
        print(f'http://localhost:{a.serve}/')
        h = functools.partial(http.server.SimpleHTTPRequestHandler, directory=str(a.out))
        http.server.ThreadingHTTPServer(('127.0.0.1', a.serve), h).serve_forever()


if __name__ == '__main__':
    try:
        main()
    except EmulatorError as e:
        sys.exit(str(e))
