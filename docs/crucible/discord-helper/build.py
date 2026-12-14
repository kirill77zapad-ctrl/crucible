#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Build the Crucci simulator into one self-contained HTML file.

Inlines src/sim.css and the four scripts (data, engine, scenarios, ui) into src/shell.html and writes
crucci-simulator.html beside this script. The page's Content Security Policy allows only those two inline blocks, by
their SHA-256 hashes, and nothing else: no network, no fonts, no images, no forms. Open the result straight from disk.

    python3 docs/crucible/discord-helper/build.py            write crucci-simulator.html
    python3 docs/crucible/discord-helper/build.py --check    fail if crucci-simulator.html is not what src/ builds
    python3 docs/crucible/discord-helper/build.py --out F    write F instead (a copy to share)
"""
import base64
import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, 'src')
OUT = os.path.join(HERE, 'crucci-simulator.html')
SCRIPTS = ('data.js', 'engine.js', 'scenarios.js', 'ui.js')


def read(name):
    with open(os.path.join(SRC, name), encoding='utf-8') as f:
        return f.read()


def csp_hash(text):
    return "'sha256-" + base64.b64encode(hashlib.sha256(text.encode('utf-8')).digest()).decode() + "'"


def build():
    css = read('sim.css')
    js = '\n'.join(read(n) for n in SCRIPTS)
    for name, text in (('sim.css', css), ('scripts', js)):
        if '</style' in text.lower() or '</script' in text.lower():
            raise SystemExit('build: %s contains a closing tag that would end its inline block' % name)
    csp = '; '.join((
        "default-src 'none'",
        'script-src ' + csp_hash(js),
        'style-src ' + csp_hash(css),
        "img-src 'none'", "font-src 'none'", "connect-src 'none'", "media-src 'none'", "object-src 'none'",
        "frame-src 'none'", "worker-src 'none'", "manifest-src 'none'", "form-action 'none'", "base-uri 'none'"))
    shell = read('shell.html')
    for key in ('{{CSP}}', '{{CSS}}', '{{JS}}'):
        if shell.count(key) != 1:
            raise SystemExit('build: shell.html must hold %s once' % key)
    # placeholders are replaced in a fixed order and the inserted text is never scanned again
    head, rest = shell.split('{{CSP}}')
    mid, tail = rest.split('{{CSS}}')
    mid2, end = tail.split('{{JS}}')
    return head + csp + mid + css + mid2 + js + end


def main(argv):
    out = OUT
    if '--out' in argv:
        out = os.path.abspath(argv[argv.index('--out') + 1])
    html = build()
    if '--check' in argv:
        try:
            with open(OUT, encoding='utf-8') as f:
                current = f.read()
        except FileNotFoundError:
            current = None
        if current != html:
            print('build: crucci-simulator.html is stale; run python3 docs/crucible/discord-helper/build.py', file=sys.stderr)
            return 1
        print('build: crucci-simulator.html is current (%d bytes)' % len(html.encode('utf-8')))
        return 0
    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        f.write(html)
    print('build: wrote %s (%d bytes)' % (os.path.relpath(out), len(html.encode('utf-8'))))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
