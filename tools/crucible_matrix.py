#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""The radio compatibility page of Crucible's site (compatibility/index.html, data/compatibility.json).

One column a build of a radio (crucible.toml [radios]: a radio made with two MCUs has a build for each), one row a
feature a Crucible radio has. Every fact comes from a file of the project, never typed here:

  identification   boards/<id>/board.toml (names, also, hardware, [[hardware.variants]]) through tools/boards.py
  features         the standard image only (not a crucible.toml [[variants]] image such as the hotspot image):
                   make print-config after config/crucible.mk, what the release build checks its images against;
                   tools/bringup.py resolve for why a switch is out (BOARD_UNSUPPORTED, BOARD_NOT_WRITTEN, board.toml
                   [features]); titles and groups from config/features.mk
  status, limits   crucible.toml [[experimental]], board.toml [status] and the hardware versions' level and notice,
                   site/crucible/radios/<id>/recovery.toml limits, board.toml [features] "unsupported" reasons
  cable, driver    site/crucible/radios/<id>/install.toml need; the update mode's USB link (flash family)
  releases         releases/index.json, which the site build writes from the verified release packages; newest
                   first by version (crucible.parse_tag), never by publish date: a local package has none
  recovery         recovery.toml (the restore state as written: "unconfirmed" stays unconfirmed) and board.toml
                   flash.backup; links to help/index.html
  evidence         three kinds, never mixed: build (a release package holds the image: it was built, stack-checked
                   and warning-free), host (tests and simulators on a computer: their scope; the site keeps no
                   result) and radio (the bring-up records in docs/testing/results: date, commit, firmware, file)

A result counts only for the build, the feature and the firmware it names: a record of one build of a radio is never
shown for the other build, a record never for a release whose image it did not run, and a feature without a record
reads "No record". Of a record the page takes the date, the commits, the dirty flag and the file: never its options
(the run's settings, such as the public bench frequencies it used) or its skip reasons, which are run details, not
evidence. private() fails the build on what must never be published (a serial port, a host, an address, an e-mail)
and on an option key, the sign that a record's options got through.

  python3 tools/crucible_matrix.py --self-test
"""
import datetime
import html
import json
import os
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))

FORMAT = 'crucible-compatibility/1'
PAGE = 'compatibility/index.html'
DATA = 'data/compatibility.json'
WORDS = ROOT / 'site' / 'crucible' / 'radios'

# A feature's state on a build (tools/bringup.py resolve), as the page says it
STATES = {
    'required': ('yes', 'Yes'),
    'unsupported': ('broken', 'Does not operate yet'),
    'off': ('off', 'Off'),
    'not written': ('todo', 'Not written'),
    'n/a': ('na', 'No: hardware'),
}
# A radio test's status (tools/bringup.py feature_status), as the page says it
TESTS = {
    'pass': ('pass', 'Passed'),
    'fail': ('fail', 'Failed'),
    'partial': ('partial', 'Partly checked'),
    'needs re-run': ('stale', 'Code changed since'),
    'built, not yet recorded': ('none', 'No record'),
}
LEVELS = {'supported': 'Supported', 'testing': 'In tests', 'bring-up': 'Early tests', 'planned': 'Planned'}
NEWEST = 3          # releases of each kind shown before the More list


class MatrixError(Exception):
    pass


# ── gathering: the files, read once ──

def gather(project, boards, index, commit, built, words_dir=WORDS):
    """Everything the page needs, from the tree and the release index (releases/index.json as write_releases made
    it). boards: crucible.toml [radios] in its order."""
    import bringup
    import boards as registry
    import crucible
    import crucible_docs
    reg = registry.load(ROOT, only=list(boards))
    feats = bringup.load_features()
    records = bringup.load_records()
    info = crucible_docs.feature_info()
    cfg = crucible_docs.load_config()
    exp = {x['id']: x['note'] for x in crucible.experimental(ROOT)}
    variants = crucible.variants(ROOT)
    # the switches each build has: make print-config after config/crucible.mk, what the release build checks its
    # images against (crucible_docs.effective_switches); bringup's resolve gives the reason a switch is out
    on = crucible_docs.effective_switches(list(boards))
    units = []
    for b in sorted(boards, key=lambda b: (reg[b].data.get('order', 0), b)):
        bd = reg[b]
        states, tests = {}, {}
        for e in feats:
            state, reason = bringup.resolve(b, e)
            if state in ('required', 'off') and e['switch']:
                state, reason = ('required', '') if e['switch'] in on[b] else ('off', reason or 'the build leaves it off')
            states[e['id']] = (state, reason)
            if state == 'required':
                status, basis, _ = bringup.feature_status(b, e, records)
                tests[e['id']] = dict(status=status, basis=basis, **record_of(records.get(b), e['id'], basis))
        radio = bd.get('variant_of') or b
        units.append({'board': b, 'radio': radio, 'data': bd.data, 'cpu': bd.cpu, 'link': bd.link, 'family': bd.data['flash']['family'],
                      'states': states, 'tests': tests, 'experimental': exp.get(radio),
                      'variants': [v for v in variants if v['board'] == b],
                      'recovery': read_toml(words_dir / radio / 'recovery.toml'),
                      'install': read_toml(words_dir / radio / 'install.toml'),
                      'emulator': (words_dir / b / 'emulator.toml').is_file(),
                      'host_tests': sorted(p.name for p in (ROOT / 'boards' / b / 'tests').glob('*Test.c'))})
    rows = [{'id': e['id'], 'switch': e['switch'], 'title': title(e, info, cfg), 'group': info[e['switch']]['group']}
            for e in feats if e['switch'] and e['switch'] in info and e['switch'] not in cfg.get('internal', {})
            and any(u['states'][e['id']][0] == 'required' for u in units)]
    titles = {e['id']: title(e, info, cfg) for e in feats}
    return {'project': project, 'units': units, 'rows': rows, 'titles': titles, 'index': index or {'releases': []},
            'commit': commit, 'built': built}


def read_toml(path):
    import tomllib
    return tomllib.loads(path.read_text()) if path.is_file() else {}


def title(e, info, cfg):
    s = e['switch']
    if s and s in info:
        return cfg.get('titles', {}).get(s) or info[s]['title'].split(':')[0]
    return e['id'].replace('_', ' ').capitalize()


def record_of(recs, fid, basis):
    """The record that decided a feature's status: its file, date, commits and whether the tree was dirty. Options,
    reasons, ports and tools stay out."""
    recs = recs or {'runs': [], 'seed': None}
    if basis == 'run':
        r = next((r for r in recs['runs'] if fid in r.get('features', [])), None)
        if r:
            return {'file': r['_file'], 'date': r.get('date', '')[:10], 'commit': r.get('commit', '')[:8],
                    'firmware': (r.get('firmware') or {}).get('git', ''), 'dirty': bool(r.get('dirty'))}
    if basis == 'seed' and recs['seed']:
        s = recs['seed']
        row = s.get('features', {}).get(fid, {})
        return {'file': s['_file'], 'date': s.get('date', '')[:10], 'commit': (row.get('commit') or '')[:8],
                'firmware': '', 'dirty': False, 'source': row.get('source') or s.get('source', ''), 'note': row.get('note', '')}
    return {}


# ── the model: plain data, the page and data/compatibility.json ──

def hardware_of(u):
    """The hardware versions this build runs on: board.toml [[hardware.variants]] whose runs.board is this build."""
    hw = u['data'].get('hardware', {})
    return [v for v in hw.get('variants', []) if (v.get('runs') or {}).get('board', u['board']) == u['board']]


def release_order(rel, pos):
    """The sort key of a release, newest first: its version (crucible.parse_tag, as the release tools order tags),
    then its place in the index, which lists the newest first. Never the publish date: a local package (--package)
    has none, and it is often the newest release."""
    import crucible
    ver = crucible.parse_tag(rel.get('version') or '') or crucible.parse_tag(rel.get('tag') or '')
    return (ver is not None, ver or (), -pos)


def release_images(index, board):
    """[(release, [image])] of the releases that hold an image of this build, newest first. A release that holds
    images of some radios only (a fix release) counts for those radios only."""
    out = []
    for pos, rel in enumerate(index.get('releases', [])):
        imgs = [i for i in rel.get('images', []) if i.get('board') == board]
        if imgs:
            out.append((release_order(rel, pos), rel, imgs))
    return [(rel, imgs) for _, rel, imgs in sorted(out, key=lambda x: x[0], reverse=True)]


def same_build(a, b):
    """Two commit stamps name the same commit: one starts the other, at least 7 hex digits."""
    a, b = (a or '').split('-')[0].lower(), (b or '').split('-')[0].lower()
    return len(a) >= 7 and len(b) >= 7 and (a.startswith(b) or b.startswith(a))


def recovery_part(u):
    """The restore words for this build: recovery.toml's own, or the part of the hardware version this build runs."""
    rec = u['recovery']
    if rec.get('variant'):
        codes = {v.get('code') for v in hardware_of(u)}
        part = next((v for v in rec['variant'] if v.get('code') in codes), None)
        if part is None:
            return None, None
        return part, f'radio-{u["radio"]}-{part["code"].lower()}'
    return rec, f'radio-{u["radio"]}'


def model(g):
    """The page's facts as plain data (data/compatibility.json, crucible-compatibility/1)."""
    units = []
    for u in g['units']:
        d = u['data']
        hw = d.get('hardware', {})
        maker = d.get('maker', '')
        rels = release_images(g['index'], u['board'])
        newest = rels[0] if rels else None
        newest_full = next((r for r in rels if not r[0].get('prerelease')), None)
        part, anchor = recovery_part(u)
        limits = [x for x in (u['recovery'].get('limits') or [])] + [x for x in ((part or {}).get('limits') or []) if part is not u['recovery']]
        broken = [{'feature': g['titles'].get(fid, fid), 'reason': reason} for fid, (state, reason) in u['states'].items()
                  if state == 'unsupported']
        backup = (d.get('flash') or {}).get('backup') or {}
        cells = {}
        for row in g['rows']:
            state, reason = u['states'][row['id']]
            cell = {'state': state}
            if reason and state != 'required':
                cell['reason'] = reason
            if state == 'required':
                cell['test'] = u['tests'][row['id']]
            if newest:
                feats = set(filter(None, ','.join(i.get('features', '') or '' for i in newest[1]
                                                  if not i.get('variant')).split(',')))
                if any(i.get('features') is not None for i in newest[1]) and feats:
                    cell['in_newest'] = row['switch'] in feats
            cells[row['id']] = cell
        units.append({
            'board': u['board'], 'radio': u['radio'],
            'name': d.get('name', u['board']), 'maker': maker, 'model': d.get('model', ''),
            'also': list(d.get('also', [])), 'kind': d.get('kind', ''),
            'cpu': u['cpu'] or hw.get('cpu', ''), 'bands': hw.get('bands', ''), 'power': hw.get('power', ''),
            'display': hw.get('display', ''), 'variant_check': hw.get('variant_check', ''),
            'hardware': [{k: v.get(k) for k in ('code', 'name', 'level', 'identify', 'usb_ids', 'notice') if v.get(k)}
                         for v in hardware_of(u)],
            'shared_hardware': len(hardware_of(u)) > 1,
            'level': (d.get('status') or {}).get('level', ''), 'summary': (d.get('status') or {}).get('summary', ''),
            'experimental': u['experimental'],
            'limits': limits,
            'not_operating': broken,
            'needs': [{'text': x['text'], 'note': x.get('note', '')} for x in (u['install'].get('need') or [])],
            'driver': 'winusb' if u['family'] == 'usb-dfu' else None,
            'link': u['link'],
            'images': [{'id': v['id'], 'title': v['title'], 'note': v['note']} for v in u['variants']],
            'releases': [{'tag': r.get('tag'), 'version': r.get('version') or r.get('name'), 'prerelease': bool(r.get('prerelease')),
                          'published': (r.get('published') or '')[:10], 'url': r.get('url', ''),
                          'images': [{'file': i['image'].split('/')[-1], 'variant': i.get('variant'), 'options': i.get('options') or {},
                                      'git': i.get('git', ''), 'size': i.get('size')} for i in imgs]} for r, imgs in rels],
            'newest': newest[0].get('version') or newest[0].get('tag') if newest else None,
            'newest_full': newest_full[0].get('version') or newest_full[0].get('tag') if newest_full else None,
            'recovery': {'state': (part or {}).get('restore_state'), 'text': (part or {}).get('restore', ''),
                         'codec': u['recovery'].get('codec', ''), 'help': f'help/index.html#{anchor}' if anchor else 'help/index.html'},
            'backup': {'manufacturer': backup.get('stock'), 'crucible': backup.get('rfoundry')},
            'cells': cells,
            'tests': u['tests'],
            'host': {'board_tests': u['host_tests'], 'emulator': u['emulator']},
        })
    return {'format': FORMAT, 'source': {'commit': g['commit'], 'built': g['built']},
            'rows': g['rows'], 'titles': g['titles'], 'units': units}


# ── the page ──

def e(text):
    return html.escape(str(text), quote=True)


def words(text):
    """Words from a TOML file of this site: **a name** bold and `a file` code, as on the help page."""
    out = html.escape(text, quote=False)
    out = re.sub(r'\*\*(.+?)\*\*', r'<b>\1</b>', out)
    return re.sub(r'`(.+?)`', r'<code>\1</code>', out)


def quote(text, tag='span'):
    """Text quoted from a board file (RadioFoundry's English): shown as written, left out of the word check."""
    return f'<{tag} class="mx-q" data-quote>{e(text)}</{tag}>'


def short(u):
    """A build's short name for a column head: the model, and the chip when the radio has a build for each chip."""
    chip = re.match(r'[A-Z]+\d+', u['cpu'] or '')
    two = u['board'] != u['radio'] or u.get('_has_sibling')
    return u['model'] + (f' ({chip.group(0)})' if two and chip else '')


def test_line(t):
    """A radio test's status, short, for the table cell."""
    cls, label = TESTS.get(t['status'], ('none', t['status']))
    if t.get('basis') == 'seed':
        label += ' (notes)'
    date = f' <span class="mx-date">{e(t["date"])}</span>' if t.get('date') else ''
    return f'<span class="mx-t mx-t-{cls}">{label}{date}</span>'


def cell_html(u, row, cell):
    cls, label = STATES[cell['state']]
    out = f'<span class="mx-a">{label}</span>'
    if cell.get('test'):
        out += test_line(cell['test'])
    if cell['state'] == 'required' and cell.get('in_newest') is False:
        out += f'<span class="mx-r">Not in {e(u["newest"])}</span>'
    elif cell['state'] != 'required' and cell.get('in_newest') is True:
        out += f'<span class="mx-r">In {e(u["newest"])}</span>'
    if cell.get('reason'):		# a disclosure, not a tooltip: it opens by keyboard and touch, and is read aloud
        out += f'<details class="mx-why"><summary>Why</summary>{quote(cell["reason"])}</details>'
    key = cell['state'] + ':' + (cell.get('test') or {}).get('status', '')
    return f'<td class="mx-c mx-{cls}" data-col="{e(u["board"])}" data-v="{e(key)}">{out}</td>'


def finder_html(m):
    """Find your radio: one plate a radio, with every name it is sold under and a link to each build."""
    radios = {}
    for u in m['units']:
        radios.setdefault(u['radio'], []).append(u)
    out = []
    for rid, us in radios.items():
        first = us[0]
        names = [f'{first["maker"]} {first["model"]}'.strip()] + first['also']
        terms = ' '.join(names + [h.get(k) or '' for u in us for h in u['hardware'] for k in ('code', 'name', 'identify')]
                         + [u['cpu'] for u in us]).lower()
        links = []
        for u in us:
            if u['shared_hardware']:
                for h in u['hardware']:
                    links.append(f'<a href="#radio-{e(u["board"])}-{e(h["code"].lower())}">{quote(h["name"])}</a>')
            elif len(us) > 1:
                h = u['hardware'][0] if u['hardware'] else {}
                links.append(f'<a href="#radio-{e(u["board"])}">{quote(h.get("name") or u["cpu"])}</a>')
        also = (f'<span class="mx-also">Also sold as {", ".join(quote(a) for a in first["also"])}</span>'
                if first['also'] else '')
        flag = ' <span class="radio-flag">Experimental</span>' if first['experimental'] else ''
        if links:
            head = f'<b>{e(names[0])}</b>{flag}'
            pick = (f'<span class="mx-pick">Select your version: {"".join(links)}</span>'
                    + (f'<span class="mx-how">{quote(first["variant_check"])}</span>' if first['variant_check'] and len(us) > 1 else ''))
            out.append(f'<li data-terms="{e(terms)}"><div class="mx-radio-pick">{head}{also}{pick}</div></li>')
        else:
            out.append(f'<li data-terms="{e(terms)}"><a class="mx-radio-pick" href="#radio-{e(first["board"])}">'
                       f'<b>{e(names[0])}</b>{flag}{also}</a></li>')
    return '\n'.join('\t\t' + x for x in out)


def matrix_html(m):
    cols = m['units']
    head = ''.join(f'<th scope="col" data-col="{e(u["board"])}"><a href="#radio-{e(u["board"])}">{e(short(u))}</a>'
                   f'<span class="mx-maker">{e(u["maker"])}</span></th>' for u in cols)
    groups = {}
    for row in m['rows']:
        groups.setdefault(row['group'], []).append(row)
    body = []
    for group, rows in groups.items():
        gid = 'g-' + re.sub(r'[^a-z0-9]+', '-', group.lower()).strip('-')
        body.append(f'<tbody aria-labelledby="{gid}"><tr class="mx-group"><th scope="rowgroup" id="{gid}" colspan="{len(cols) + 1}">'
                    f'{e(group)}</th></tr>')
        for row in rows:
            cells = ''.join(cell_html(u, row, u['cells'][row['id']]) for u in cols)
            body.append(f'<tr data-row="{e(row["id"])}"><th scope="row">{quote(row["title"])} <code>{e(row["switch"])}</code></th>{cells}</tr>')
        body.append('</tbody>')
    return (f'<table class="mx-table">\n<caption class="visually-hidden">Features of each radio build, with the newest radio test of each</caption>\n'
            f'<thead><tr><th scope="col" class="mx-corner">Feature</th>{head}</tr></thead>\n' + '\n'.join(body) + '\n</table>')


def releases_html(u, repo):
    full = [r for r in u['releases'] if not r['prerelease']]
    test = [r for r in u['releases'] if r['prerelease']]

    def one(r):
        label = f'<a href="{e(r["url"])}">{e(r["version"])}</a>' if r['url'] else f'<span class="mx-m">{e(r["version"])}</span>'
        date = f' <span class="mx-date">{e(r["published"] or "no date")}</span>'
        imgs = [i for i in r['images']]
        extra = [i['variant'] for i in imgs if i.get('variant')]
        more = f' <span class="small muted">with the {e(", ".join(sorted(set(extra))))} image</span>' if extra else ''
        return f'<li>{label}{date}{more}</li>'

    def block(rels, none):
        if not rels:
            return f'<p class="mx-unknown">{none}</p>'
        out = '<ul class="mx-rels">' + ''.join(one(r) for r in rels[:NEWEST]) + '</ul>'
        if len(rels) > NEWEST:
            out += (f'<details class="mx-more"><summary>{len(rels) - NEWEST} older</summary><ul class="mx-rels">'
                    + ''.join(one(r) for r in rels[NEWEST:]) + '</ul></details>')
        return out
    return ('<div class="mx-relcols"><div><h5>Full releases</h5>' + block(full, 'No full release has an image for this build.')
            + '</div><div><h5>Test releases</h5>' + block(test, 'No test release has an image for this build.') + '</div></div>')


def evidence_html(m, u, repo):
    """The three kinds of evidence, each with its own scope."""
    src = m['source']['commit']
    blob = lambda path: f'{repo}/blob/{src}/{path}' if src else f'{repo}/blob/main/{path}'
    # build results: the release packages that hold this build's image
    builds = [(r, i) for r in u['releases'] for i in r['images'] if not i.get('variant')]
    if builds:
        rows = ''.join(
            f'<tr><td>{"<a href=" + chr(34) + e(r["url"]) + chr(34) + ">" + e(r["version"]) + "</a>" if r["url"] else e(r["version"])}'
            f'{" <span class=" + chr(34) + "small muted" + chr(34) + ">test</span>" if r["prerelease"] else ""}</td>'
            f'<td class="mx-m">{e(r["published"] or "unknown")}</td><td><code>{e(i["file"])}</code></td>'
            f'<td><code>{e(i["git"] or "unknown")}</code></td></tr>'
            for r, i in builds[:6])
        more = (f'<p class="small muted">{len(builds) - 6} older images are in the releases above.</p>' if len(builds) > 6 else '')
        build = ('<p>The release build made each standard image, checked its stack and refused each build warning. This shows that the image exists. It does not show that the radio operates.</p>'
                 '<div class="table-wrap"><table class="mx-ev"><thead><tr><th scope="col">Release</th><th scope="col">Date</th>'
                 f'<th scope="col">Image</th><th scope="col">Firmware commit</th></tr></thead><tbody>{rows}</tbody></table></div>{more}')
    else:
        build = '<p class="mx-unknown">No release holds an image of this build yet. This site has no build result for it.</p>'
    # host tests and simulations: what runs, not a result
    items = []
    if u['host']['board_tests']:
        items.append(f'<li>Tests of this build’s own code on a computer: '
                     + ', '.join(f'<code>{e(t)}</code>' for t in u['host']['board_tests'])
                     + f' (<a href="{e(blob("boards/" + u["board"] + "/tests"))}">source</a>).</li>')
    items.append('<li>The channel file check: the golden channel files of each mode, read by the channel code of this build on a computer.</li>')
    if u['host']['emulator']:
        items.append('<li>The emulator on <a href="../try/index.html">Try it</a> runs the firmware of this build in the browser. It has no radio part.</li>')
    host = ('<p>These checks run the firmware code on a computer. They do not show that the radio operates. '
            'The release gate runs them. This site does not have their results.</p>'
            f'<ul>{"".join(items)}</ul>')
    # radio tests: the bring-up records, each for this build only
    tests = u['tests']
    done = {f: t for f, t in tests.items() if t['status'] != 'built, not yet recorded'}
    none = sorted((f for f in tests if f not in done), key=lambda f: m['titles'].get(f, f).lower())
    counts = {}
    for t in done.values():
        counts[t['status']] = counts.get(t['status'], 0) + 1
    summary = ', '.join(f'{n} {TESTS[s][1].lower()}' for s, n in sorted(counts.items(), key=lambda x: list(TESTS).index(x[0])))
    summary = (summary + ', ' if summary else '') + f'{len(none)} with no record'
    rels = u['releases']
    rows = []
    for f in sorted(done, key=lambda f: (list(TESTS).index(done[f]['status']), m['titles'].get(f, f).lower())):
        t = done[f]
        cls, label = TESTS[t['status']]
        label += ' (notes)' if t.get('basis') == 'seed' else ''
        fw = t.get('firmware') or ''
        rel = next((r['version'] for r in rels for i in r['images'] if not i.get('variant') and fw and same_build(i['git'], fw)), None)
        if t.get('basis') == 'seed':
            what = 'Notes from before the first recorded run'
            what += f': <a href="{e(blob(t["source"]))}"><code>{e(t["source"])}</code></a>' if t.get('source') else ''
        else:
            what = (f'Firmware <code>{e(fw or "unknown")}</code>'
                    + (f', in release {e(rel)}' if rel else ', not a release image')
                    + (', with changes not in a commit' if t.get('dirty') else ''))
        file = f'<a href="{e(blob(t["file"]))}">record</a>' if t.get('file') else 'unknown'
        rows.append(f'<tr><th scope="row">{quote(m["titles"].get(f, f))}</th><td><span class="mx-t mx-t-{cls}">{label}</span></td>'
                    f'<td class="mx-m">{e(t.get("date") or "unknown")}</td><td>{what}</td><td>{file}</td></tr>')
    table = ('<div class="table-wrap"><table class="mx-ev"><thead><tr><th scope="col">Feature</th><th scope="col">Result</th>'
             '<th scope="col">Date</th><th scope="col">Firmware</th><th scope="col">Evidence</th></tr></thead>'
             f'<tbody>{"".join(rows)}</tbody></table></div>') if rows else '<p class="mx-unknown">No record shows a radio test of this build.</p>'
    unknown = (f'<details class="mx-more"><summary>{len(none)} features with no radio test record</summary><p>'
               + ', '.join(quote(m['titles'].get(f, f)) for f in none) + '.</p></details>') if none else ''
    shared = ('<p class="mx-warn">The records name the build, not the hardware version. A result does not apply to a hardware version that the record does not name.</p>'
              if u['shared_hardware'] else '')
    radio = (f'<p>A person ran these tests on a radio with this build. A result applies only to the feature, the build and the firmware that it names.</p>'
             f'<p><b>Code changed since</b> tells you that the code changed after the test. Do the test again.</p>{shared}{table}{unknown}')
    return (f'<section class="mx-evidence" aria-labelledby="ev-{e(u["board"])}"><h4 id="ev-{e(u["board"])}">Evidence</h4>'
            f'<details class="mx-kind"><summary><span>Build results</span><span class="mx-sum">{len(builds)} images in releases</span></summary>{build}</details>'
            f'<details class="mx-kind"><summary><span>Host tests and simulations</span><span class="mx-sum">No result on this site</span></summary>{host}</details>'
            f'<details class="mx-kind" open><summary><span>Radio tests</span><span class="mx-sum">{e(summary)}</span></summary>{radio}</details>'
            '</section>')


STATE_WORDS = {'site': 'Steps on this site', 'maker': 'Manufacturer’s tool', 'unconfirmed': 'Not confirmed'}
BACKUP = {'full': 'Yes', 'none': 'No'}


def radio_html(m, u, repo):
    b = u['board']
    out = [f'<article class="hx-radio mx-unit" id="radio-{e(b)}" aria-labelledby="radio-{e(b)}-title">',
           f'<h3 id="radio-{e(b)}-title">{e(u["maker"])} {e(short(u))}'
           + (' <span class="radio-flag">Experimental</span>' if u['experimental'] else '')
           + (f' <span class="mx-level">{e(LEVELS.get(u["level"], u["level"]))}</span>' if u['level'] else '') + '</h3>']
    if u['experimental']:
        out.append(f'<p class="hx-note">{quote(u["experimental"])}</p>')
    facts = []
    ident = [f'<li>{e(u["maker"])} {e(u["model"])}' + (f', also sold as {", ".join(quote(a) for a in u["also"])}' if u['also'] else '') + '</li>',
             f'<li>{e(u["kind"].capitalize())} · <code>{e(u["cpu"])}</code> · {quote(u["bands"])} · {quote(u["power"])}</li>']
    facts.append(('Identify', '<ul>' + ''.join(ident) + '</ul>'))
    if u['hardware']:
        hw = []
        for h in u['hardware']:
            hid = f' id="radio-{e(b)}-{e(h["code"].lower())}"' if u['shared_hardware'] else ''
            hw.append(f'<li{hid}><b>{quote(h["name"])}</b> <span class="mx-level">{e(LEVELS.get(h.get("level", ""), h.get("level", "")))}</span>'
                      + (f'<br>{quote(h["identify"])}' if h.get('identify') else '')
                      + (f'<br>{quote(h["notice"])}' if h.get('notice') else '') + '</li>')
        facts.append(('Hardware versions' if len(u['hardware']) > 1 else 'Hardware version', '<ul>' + ''.join(hw) + '</ul>'))
    if u['summary']:
        facts.append(('Status', quote(u['summary'], 'p')))
    lims = [f'<li>{words(x)}</li>' for x in u['limits']] + [
        f'<li>Does not operate yet: {quote(x["feature"])}' + (f' ({quote(x["reason"])})' if x['reason'] else '') + '</li>'
        for x in u['not_operating']]
    facts.append(('Known limits', '<ul>' + ''.join(lims) + '</ul>' if lims
                  else '<p class="mx-unknown">The files give no limit for this build. It can have limits that no one found yet.</p>'))
    need = ''.join(f'<li>{quote(n["text"])}' + (f'. <span class="muted">{quote(n["note"])}</span>' if n['note'] else '') + '</li>' for n in u['needs'])
    driver = ('<li>On Windows, update mode must have the WinUSB driver: <a href="../docs/update.html#windows-the-update-mode-driver">'
              'Windows: the update mode driver</a>.</li>' if u['driver'] == 'winusb'
              else '<li class="mx-unknown">The documentation gives no driver step for this radio.</li>')
    facts.append(('Cable and driver', f'<ul>{need}{driver}</ul>'))
    if u['images']:
        facts.append(('Other images', '<p>The table and the evidence are for the standard image only. This page does not compare the features of these images.</p><ul>'
                      + ''.join(f'<li><b>{e(i["title"])}</b>: {quote(i["note"])}</li>' for i in u['images']) + '</ul>'))
    facts.append(('Releases', releases_html(u, repo)))
    r = u['recovery']
    state = (f'<span class="hx-state hx-state-{e(r["state"])}">{e(STATE_WORDS[r["state"]])}</span> {words(r["text"])}'
             if r['state'] in STATE_WORDS else '<span class="hx-state hx-state-unconfirmed">Not confirmed</span> The files give no restore words for this build.')
    bk = u['backup']
    backup = (f'<li>Backup with the manufacturer’s firmware: {BACKUP.get(bk["manufacturer"], "unknown")}. '
              f'Backup with {e(m["_name"])}: {BACKUP.get(bk["crucible"], "unknown")}. '
              '<a href="../docs/update.html#make-a-backup">Make a backup</a>.</li>')
    facts.append(('Backup and recovery', f'<ul>{backup}<li>Return to the manufacturer’s firmware: {state}</li>'
                  f'<li>{words(r["codec"])}</li></ul>' if r['codec'] else f'<ul>{backup}<li>{state}</li></ul>'))
    out.append('<dl class="hx-facts">' + ''.join(f'<div><dt>{k}</dt><dd>{v}</dd></div>' for k, v in facts) + '</dl>')
    out.append(f'<p class="hx-links"><a href="../{e(r["help"])}">Recovery and support for this radio</a>'
               f'<a href="../docs/radios.html#{e(b)}">The Radios page</a><a href="#matrix">Back to the table</a></p>')
    out.append(evidence_html(m, u, repo))
    out.append('</article>')
    return '\n'.join('\t' + x for x in out)


def main_html(m, project):
    m['_name'] = project['name']
    repo = project['repo']
    sib = {}
    for u in m['units']:
        sib.setdefault(u['radio'], []).append(u)
    for u in m['units']:
        u['_has_sibling'] = len(sib[u['radio']]) > 1
    units = sorted(m['units'], key=lambda u: list(sib).index(u['radio']))
    m = dict(m, units=units)
    jump = ''.join(f'<li><a href="#radio-{e(u["board"])}">{e(u["maker"])} {e(short(u))}</a></li>' for u in units)
    checks = ''.join(f'<label><input type="checkbox" value="{e(u["board"])}" checked> {e(short(u))}</label>' for u in units)
    src = m['source']
    stamp = (f'Made from <a href="{e(repo)}/tree/{e(src["commit"])}"><code>{e(src["commit"][:8])}</code></a>'
             if src['commit'] else 'Made from a tree with no commit') + f' on {e(src["built"])}.'
    fill = {'name': e(project['name']), 'finder': finder_html(m), 'matrix': matrix_html(m), 'columns': checks,
            'radios': '\n'.join(radio_html(m, u, repo) for u in units), 'jump': jump, 'stamp': stamp, 'data': '../' + DATA}
    page = (ROOT / 'site' / 'crucible' / 'compatibility' / 'page.html').read_text()
    main = re.sub(r'\{\{(\w+)\}\}', lambda x: fill[x.group(1)], page)
    return re.search(r'<main id="main" class="hx mx">.*</main>', main, re.S).group(0)


def own_words(main):
    """The page without the text it quotes from board files, for the word check (ste_lint)."""
    return re.sub(r'<(span|p) class="mx-q" data-quote>.*?</\1>', '', main, flags=re.S)


def private(text):
    """What the page and its data must never hold: a serial port, a host name, an address or an e-mail, and a
    record's option keys (a sign that a record's run settings got through; the bench frequencies themselves are
    public, but they are not evidence)."""
    pat = r'/dev/|\bCOM\d+\b|\btty[A-Za-z]|\b\d{1,3}(?:\.\d{1,3}){3}\b|[\w.+-]+@[\w-]+\.[\w.]+|\b[A-Za-z0-9-]+\.local\b|dmr-freq|fm-mhz'
    return sorted(set(m.group(0) for m in re.finditer(pat, text)))


# ── self-test: made-up builds, records and releases; nothing read from the tree but the page template ──

def fixture():
    feat = lambda fid, sw, grp: {'id': fid, 'switch': sw, 'title': fid.upper(), 'group': grp}
    rows = [feat('fm', 'FM', 'Radio'), feat('dmr_voice', 'DMR', 'Digital'), feat('hotspot', 'HOTSPOT', 'Digital'),
            feat('vox', 'VOX', 'Radio')]
    hw2 = [{'code': 'GD', 'name': 'GD32 (old)', 'level': 'testing', 'identify': 'Shows GD_Ver.', 'runs': {'board': 'za'}},
           {'code': 'AT', 'name': 'AT32 (new)', 'level': 'bring-up', 'identify': 'Shows AT_Ver.', 'runs': {'board': 'zb'}}]

    def unit(b, radio, states, tests, hw=(), family='usb-dfu', rec=None, exp=None):
        return {'board': b, 'radio': radio, 'cpu': 'GD32F303' if b != 'zb' else 'AT32F435', 'link': 'usb', 'family': family,
                'data': {'name': f'Maker {radio.upper()}', 'maker': 'Maker', 'model': radio.upper(), 'also': ['Other Z'] if radio == 'za' else [],
                         'kind': 'mobile', 'hardware': {'bands': '136-174 MHz', 'power': '5 W', 'variants': list(hw),
                                                        'variant_check': 'Open the version screen.' if hw else ''},
                         'status': {'level': 'testing', 'summary': 'Works on the bench.'}, 'flash': {'backup': {'stock': 'none', 'rfoundry': 'full'}}},
                'states': states, 'tests': tests, 'experimental': exp, 'variants': [],
                'recovery': rec or {'restore_state': 'site', 'restore': 'Use **Troubleshooting**.', 'codec': 'The codec stays.'},
                'install': {'need': [{'text': 'The programming cable of the radio', 'note': 'A charging cable cannot send data.'}]},
                'emulator': b == 'zc', 'host_tests': ['zaTest.c'] if b == 'za' else []}
    run = {'status': 'pass', 'basis': 'run', 'file': 'docs/testing/results/za/1.json', 'date': '2026-11-14', 'commit': '0a04ae53',
           'firmware': '9f105ae6', 'dirty': False}
    none = {'status': 'built, not yet recorded', 'basis': None}
    rec2 = {'codec': 'The DMR chip has its own codec.', 'limits': ['Open the version screen first.'],
            'variant': [{'code': 'GD', 'title': 'GD', 'restore_state': 'unconfirmed', 'restore': 'No one has confirmed it.'},
                        {'code': 'AT', 'title': 'AT', 'restore_state': 'unconfirmed', 'restore': 'No one has confirmed it either.',
                         'limits': ['AT files only.']}]}
    ok = ('required', '')
    units = [
        unit('za', 'za', {'fm': ok, 'dmr_voice': ok, 'hotspot': ('not written', 'needs frames'), 'vox': ok},
             {'fm': run, 'dmr_voice': dict(run, status='fail', file='docs/testing/results/za/2.json'), 'vox': none},
             hw=hw2, family='anytone-update', rec=rec2, exp='Still in tests.'),
        unit('zb', 'za', {'fm': ok, 'dmr_voice': ok, 'hotspot': ('not written', 'needs frames'), 'vox': ('unsupported', 'VOX trips')},
             {'fm': none, 'dmr_voice': none}, hw=hw2, family='anytone-update', rec=rec2, exp='Still in tests.'),
        unit('zc', 'zc', {'fm': ok, 'dmr_voice': ok, 'hotspot': ('off', 'off by default'), 'vox': ok},
             {'fm': dict(run, basis='seed', source='docs/testing/zc.md', firmware='', file='docs/testing/results/zc/seed.json'),
              'dmr_voice': dict(run, status='needs re-run', file='docs/testing/results/zc/3.json'), 'vox': none}),
    ]
    index = {'releases': [
        {'tag': 'v0.2.0', 'version': 'v0.2.0', 'prerelease': True, 'published': '2026-12-02T00:00:00Z', 'url': 'https://example.org/r/v0.2.0',
         'images': [{'board': 'za', 'image': 'v0.2.0/rfoundry-za-v0.2.0.bin', 'git': '11111111', 'features': 'FM,DMR'},
                    {'board': 'zc', 'image': 'v0.2.0/rfoundry-zc-v0.2.0.bin', 'git': '11111111', 'features': 'FM,DMR,VOX'}]},
        {'tag': 'v0.1.0', 'version': 'v0.1.0', 'prerelease': False, 'published': '2026-12-01T00:00:00Z', 'url': 'https://example.org/r/v0.1.0',
         'images': [{'board': 'za', 'image': 'v0.1.0/rfoundry-za-v0.1.0.bin', 'git': '9f105ae6', 'features': 'FM,DMR,VOX'}]},
    ]}
    titles = {'fm': 'FM', 'dmr_voice': 'DMR', 'hotspot': 'HOTSPOT', 'vox': 'VOX'}
    return {'units': units, 'rows': rows, 'titles': titles, 'index': index, 'commit': 'abcdef0123456789', 'built': '2026-12-14'}


def test_release_order(project):
    """Releases newest first by version, as the live index lists them: a local package with no publish date and images
    of one radio only (a fix release) leads that radio's lists, its newest-release flags and its build evidence, and
    changes nothing for the other radios; the newest full release stays the full one."""
    g = fixture()
    fix = {'tag': 'v0.2.1', 'version': 'v0.2.1', 'prerelease': True, 'published': '', 'url': '',
           'images': [{'board': 'zc', 'image': 'v0.2.1/rfoundry-zc-v0.2.1.bin', 'git': '22222222', 'features': 'FM,DMR'},
                      {'board': 'zc', 'variant': 'hotspot', 'image': 'v0.2.1/rfoundry-zc-hotspot-v0.2.1.bin', 'git': '22222222',
                       'features': 'FM,DMR,VOX,HOTSPOT'}]}
    before = model(g)
    for order in ([fix] + g['index']['releases'], g['index']['releases'] + [fix], list(reversed(g['index']['releases'])) + [fix]):
        m = model(dict(g, index={'releases': order}))
        za, zb, zc = m['units']
        assert [r['version'] for r in zc['releases']] == ['v0.2.1', 'v0.2.0'], [r['version'] for r in zc['releases']]
        assert [r['version'] for r in za['releases']] == ['v0.2.0', 'v0.1.0'] and zb['releases'] == []
        assert za == before['units'][0] and zb == before['units'][1], 'a fix release of one radio changes no other radio'
        assert zc['newest'] == 'v0.2.1' and zc['newest_full'] is None and za['newest_full'] == 'v0.1.0'
        # the standard image decides the flags; the hotspot image's VOX does not count
        assert zc['cells']['vox']['in_newest'] is False and zc['cells']['fm']['in_newest'] is True
        main = main_html(m, project)
        card = main[main.index('id="radio-zc"'):]
        assert '<span class="mx-r">Not in v0.2.1</span>' in main
        tests = card[card.index('<h5>Test releases</h5>'):]
        assert tests.index('v0.2.1') < tests.index('v0.2.0'), 'the test list leads with the newest'
        build = card[card.index('Build results'):]
        assert build.index('rfoundry-zc-v0.2.1.bin') < build.index('rfoundry-zc-v0.2.0.bin'), 'the newest build first'
        assert 'rfoundry-zc-hotspot' not in build, 'build evidence is for the standard image'
    # a tag that is no version keeps its place in the index, after the versions
    odd = {'tag': 'crucible-1-2-261101-1', 'version': '', 'prerelease': True, 'published': '',
           'images': [{'board': 'za', 'image': 'x/a.bin', 'git': '33333333', 'features': 'FM'}]}
    m = model(dict(g, index={'releases': [odd] + g['index']['releases']}))
    assert [r['tag'] for r in m['units'][0]['releases']] == ['v0.2.0', 'v0.1.0', 'crucible-1-2-261101-1']


def self_test():
    project = {'name': 'Crucible', 'repo': 'https://example.org/r'}
    m = model(fixture())
    json.dumps(m)
    za, zb, zc = m['units']
    # no record crosses from one build of a radio to the other
    assert za['cells']['fm']['test']['status'] == 'pass' and zb['cells']['fm']['test']['status'] == 'built, not yet recorded'
    # each build gets its own hardware version and its own restore words, unconfirmed kept
    assert [h['code'] for h in za['hardware']] == ['GD'] and [h['code'] for h in zb['hardware']] == ['AT']
    assert za['recovery']['state'] == zb['recovery']['state'] == 'unconfirmed'
    assert za['recovery']['help'].endswith('#radio-za-gd') and zb['recovery']['help'].endswith('#radio-za-at')
    assert 'AT files only.' in zb['limits'] and 'AT files only.' not in za['limits']
    assert [x['reason'] for x in zb['not_operating']] == ['VOX trips'] and za['not_operating'] == []
    # releases: only those with an image of the build; the newest decides the "not in" flag
    assert [r['version'] for r in za['releases']] == ['v0.2.0', 'v0.1.0'] and zb['releases'] == []
    assert za['cells']['vox'].get('in_newest') is False and 'in_newest' not in zb['cells']['vox']
    assert za['newest_full'] == 'v0.1.0' and za['newest'] == 'v0.2.0'
    assert za['driver'] is None and zc['driver'] == 'winusb'
    main = main_html(m, project)
    # a record matches a release only by its firmware commit
    assert 'Firmware <code>9f105ae6</code>, in release v0.1.0' in main
    assert 'Firmware <code>9f105ae6</code>, not a release image' in main        # zc's stale record: not in a zc image
    assert 'Notes from before the first recorded run' in main
    assert 'No release holds an image of this build yet. This site has no build result for it.' in main
    assert 'No full release has an image for this build.' in main
    assert main.count('No result on this site') == 3
    assert 'mx-t-fail' in main and 'mx-t-stale' in main and 'mx-t-none' in main
    assert 'id="radio-za"' in main and 'id="radio-zb"' in main and 'href="#radio-zb"' in main
    assert 'hx-state-unconfirmed' in main and 'Not confirmed' in main
    assert 'Windows: the update mode driver' in main and 'The documentation gives no driver step for this radio.' in main
    assert 'Also sold as' in main and 'data-terms="maker za other z gd gd32 (old) shows gd_ver. at at32 (new) shows at_ver. gd32f303 at32f435"' in main
    assert not private(main), private(main)
    assert private('port /dev/ttyACM0 at 10.0.0.2 by a@b.org') == ['/dev/', '10.0.0.2', 'a@b.org', 'ttyA']
    assert 'data-quote' not in own_words(main) and 'Works on the bench.' not in own_words(main)
    test_release_order(project)
    print('crucible_matrix self-test: ok')


if __name__ == '__main__':
    if sys.argv[1:] == ['--self-test']:
        self_test()
    else:
        sys.exit(__doc__)
