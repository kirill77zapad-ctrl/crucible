#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Crucible's test links: one URL that offers a tester one exact firmware image (CRUCIBLE.md, "Test links").

  python3 tools/crucible_testlinks.py add --package ZIP --board dm32 --title "..." --test "..." [--test ...]
                                          [--variant hotspot] [--option NAME=value] [--feedback URL] [--unlisted]
  python3 tools/crucible_testlinks.py list
  python3 tools/crucible_testlinks.py url <tag>/<slug>          # the link and a message to send with it
  python3 tools/crucible_testlinks.py withdraw <tag>/<slug> [--note "..."]
  python3 tools/crucible_testlinks.py --self-test

The catalog (site/crucible/test-links.toml) is the trusted source: each link pins a release tag, a board, its build
options and image (variant) and the SHA-256 of the image and of its manifest, read from the verified release package
when the link was added. tools/crucible_site.py builds a page for each link at test/<tag>/<slug>/ with link.json
beside it; the update page opened as update.html?test=<tag>/<slug> offers that image and no other
(site/static/js/flasher/testlink.js). A link whose image is missing, ambiguous or changed is refused, never replaced.

A release can be link-only ([[release]] unlisted = true): its package goes on the site only through its open links,
never into releases/index.json, so no list, feed, default choice or documentation page shows it. That is all it
hides: anyone who has the link can open it, this catalog is in the public source, and the site build never serves the
catalog itself. A test link is not a secret.
"""
import argparse
import datetime
import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
import tomllib
import zipfile

ROOT = Path(__file__).resolve().parents[1]
CATALOG = ROOT / 'site' / 'crucible' / 'test-links.toml'
FORMAT = 'crucible-test-link/1'
TEST_DIR = 'test'
SAFE = re.compile(r'^[A-Za-z0-9._-]+$')
SLUG = re.compile(r'^[a-z0-9][a-z0-9-]*$')
HEX = re.compile(r'^[0-9a-f]{64}$')
STATES = ('open', 'withdrawn')
MAX_TESTS = 8

HEADER = """\
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# Test links (CRUCIBLE.md "Test links"): each [[link]] offers one exact image of one release to a tester, at
# <flasher>test/<release>/<slug>/. tools/crucible_testlinks.py writes this file (add, withdraw); read its --help
# before an edit by hand. The SHA-256 values pin the image and its manifest: the site build refuses a package whose
# files differ. A [[release]] with unlisted = true is offered only through its open links.
"""


class LinkError(Exception):
    pass


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def slug(board, variant='full', options=None):
    """The link's folder under test/<tag>/: the board, then the image when it is not the normal one, then each option
    value in the order of its name (dm32, dm32-hotspot, mduv380-10w)."""
    parts = [board] + ([variant] if variant and variant != 'full' else [])
    parts += [str(v).lower() for _, v in sorted((options or {}).items())]
    return '-'.join(parts)


def link_id(entry):
    return f'{entry["release"]}/{entry["slug"]}'


def url(flasher, entry):
    return f'{flasher.rstrip("/")}/{TEST_DIR}/{link_id(entry)}/'


def feedback_ok(link, project):
    """A feedback link goes to the project's own issues, pull requests or discussions, or to its community."""
    prefixes = [project['repo'].rstrip('/') + '/'] + ([project['community']] if project.get('community') else [])
    return any(link == p or link.startswith(p) for p in prefixes) and link.startswith('https://')


def read_catalog(path=CATALOG, boards=None, variants=(), project=None):
    """The catalog, checked: {'releases': {tag: {unlisted}}, 'links': [entry]}. boards: the board ids the site offers;
    variants: crucible.toml [[variants]] ({board, id}); project: crucible.toml [project], for the feedback links. A
    missing file is an empty catalog."""
    path = Path(path)
    if not path.is_file():
        return {'releases': {}, 'links': []}
    try:
        raw = tomllib.loads(path.read_text())
    except tomllib.TOMLDecodeError as e:
        raise LinkError(f'{path.name}: {e}') from None
    where = path.name
    releases = {}
    for r in raw.get('release', []):
        tag = r.get('tag', '')
        if not SAFE.match(tag) or tag in releases:
            raise LinkError(f'{where}: [[release]] {tag!r}: a safe tag, once')
        if set(r) - {'tag', 'unlisted'} or not isinstance(r.get('unlisted', False), bool):
            raise LinkError(f'{where}: [[release]] {tag}: only tag and unlisted (true or false)')
        releases[tag] = {'unlisted': r.get('unlisted', False)}
    known = {(v['board'], v['id']) for v in variants}
    links, seen = [], set()
    for e in raw.get('link', []):
        name = f'{where}: [[link]] {e.get("release", "?")}/{e.get("board", "?")}'
        extra = set(e) - {'release', 'board', 'variant', 'options', 'image_sha256', 'manifest_sha256', 'git', 'title',
                          'test', 'feedback', 'status', 'note', 'created'}
        if extra:
            raise LinkError(f'{name}: unknown keys {sorted(extra)}')
        entry = {'release': e.get('release', ''), 'board': e.get('board', ''), 'variant': e.get('variant', 'full'),
                 'options': e.get('options', {}), 'image_sha256': e.get('image_sha256', ''),
                 'manifest_sha256': e.get('manifest_sha256', ''), 'git': e.get('git', ''), 'title': e.get('title', ''),
                 'test': e.get('test', []), 'feedback': e.get('feedback', ''), 'status': e.get('status', 'open'),
                 'note': e.get('note', ''), 'created': str(e.get('created', ''))}
        if not SAFE.match(entry['release']):
            raise LinkError(f'{name}: release must be a safe tag')
        if boards is not None and entry['board'] not in boards:
            raise LinkError(f'{name}: board {entry["board"]!r} is not a radio the site offers')
        if entry['variant'] != 'full' and (entry['board'], entry['variant']) not in known:
            raise LinkError(f'{name}: variant {entry["variant"]!r} is not in crucible.toml [[variants]] for {entry["board"]}')
        if not isinstance(entry['options'], dict) or not all(isinstance(k, str) and isinstance(v, str) and SAFE.match(v)
                                                             for k, v in entry['options'].items()):
            raise LinkError(f'{name}: options are NAME = "value" pairs')
        for k in ('image_sha256', 'manifest_sha256'):
            if not HEX.match(entry[k]):
                raise LinkError(f'{name}: {k} is 64 lowercase hex digits')
        if not re.fullmatch(r'[0-9a-f]{7,40}', entry['git']):
            raise LinkError(f'{name}: git is the image\'s commit (7 to 40 hex digits)')
        if not entry['title'] or len(entry['title']) > 80 or '\n' in entry['title']:
            raise LinkError(f'{name}: title is one line of at most 80 characters')
        if (not isinstance(entry['test'], list) or not 1 <= len(entry['test']) <= MAX_TESTS
                or not all(isinstance(x, str) and x.strip() for x in entry['test'])):
            raise LinkError(f'{name}: test is a list of 1 to {MAX_TESTS} steps')
        if project is not None and entry['feedback'] and not feedback_ok(entry['feedback'], project):
            raise LinkError(f'{name}: feedback must be an https link to {project["repo"]} or the community')
        if entry['status'] not in STATES:
            raise LinkError(f'{name}: status is one of {", ".join(STATES)}')
        entry['slug'] = slug(entry['board'], entry['variant'], entry['options'])
        if not SLUG.match(entry['slug']):
            raise LinkError(f'{name}: the folder name {entry["slug"]!r} is not safe')
        if link_id(entry) in seen:
            raise LinkError(f'{name}: two links for {link_id(entry)}')
        seen.add(link_id(entry))
        links.append(entry)
    return {'releases': releases, 'links': links}


def unlisted(catalog):
    return {t for t, r in catalog['releases'].items() if r['unlisted']}


def toml_str(s):
    return json.dumps(s, ensure_ascii=False)


def write_catalog(catalog, path=CATALOG):
    """The catalog in its one written form (HEADER, then the releases, then the links in their order)."""
    out = [HEADER]
    for tag, r in sorted(catalog['releases'].items()):
        out.append(f'\n[[release]]\ntag = {toml_str(tag)}\nunlisted = {"true" if r["unlisted"] else "false"}\n')
    for e in catalog['links']:
        opts = ', '.join(f'{k} = {toml_str(v)}' for k, v in sorted(e['options'].items()))
        lines = [f'\n[[link]]', f'release = {toml_str(e["release"])}', f'board = {toml_str(e["board"])}',
                 f'variant = {toml_str(e["variant"])}', f'options = {{{(" " + opts + " ") if opts else ""}}}',
                 f'image_sha256 = {toml_str(e["image_sha256"])}', f'manifest_sha256 = {toml_str(e["manifest_sha256"])}',
                 f'git = {toml_str(e["git"])}', f'title = {toml_str(e["title"])}',
                 'test = [\n' + ''.join(f'\t{toml_str(x)},\n' for x in e['test']) + ']',
                 f'feedback = {toml_str(e["feedback"])}', f'status = {toml_str(e["status"])}',
                 f'note = {toml_str(e["note"])}', f'created = {toml_str(e["created"])}']
        out.append('\n'.join(lines) + '\n')
    Path(path).write_text(''.join(out))


def save_catalog(catalog, path=CATALOG, boards=None, variants=(), project=None):
    """Replace the catalog only with one that reads back valid: the new text goes to a hidden file beside it, is
    checked as the site build checks it, then takes the catalog's place in one rename. A refused catalog leaves the
    old file byte for byte (and no file of its own behind)."""
    path = Path(path)
    fd, tmp = tempfile.mkstemp(prefix=f'.{path.name}.', suffix='.tmp', dir=path.parent)
    os.close(fd)
    try:
        write_catalog(catalog, tmp)
        read_catalog(tmp, boards, variants, project)
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)


def matching(images, entry):
    """The package's images for the link's board, exact options and image."""
    want = None if entry['variant'] == 'full' else entry['variant']
    return [i for i in images if i['board'] == entry['board'] and i['options'] == entry['options']
            and i.get('variant') == want]


def pick(images, entry, tag):
    """The one image of the package the link names, with its pins checked: none, two, or changed bytes stop."""
    found = matching(images, entry)
    what = f'test link {link_id(entry)}'
    if not found:
        raise LinkError(f'{what}: release {tag} has no image for {entry["board"]} {entry["options"] or ""} '
                        f'({entry["variant"]} image)')
    if len(found) > 1:
        raise LinkError(f'{what}: release {tag} has {len(found)} images for that board, options and image: ambiguous')
    img = found[0]
    if sha256(img['files']['image'][1]) != entry['image_sha256']:
        raise LinkError(f'{what}: {img["files"]["image"][0]} changed since the link was made (SHA-256 differs). '
                        'Make a new link for the new build, or build the site with the package the link names')
    if sha256(img['files']['manifest'][1]) != entry['manifest_sha256']:
        raise LinkError(f'{what}: {img["files"]["manifest"][0]} changed since the link was made (SHA-256 differs)')
    if not img['manifest'].get('git', '').startswith(entry['git']) and not entry['git'].startswith(img['manifest'].get('git', '-')):
        raise LinkError(f'{what}: the manifest is commit {img["manifest"].get("git")}, the link says {entry["git"]}')
    return img


def stable_for(index, entry):
    """The newest full release on the site with an image for the same board, options and image: the way back."""
    want = None if entry['variant'] == 'full' else entry['variant']
    best = None
    for r in index['releases']:
        if r['prerelease'] or r['tag'] == entry['release']:
            continue
        if not any(i['board'] == entry['board'] and i['options'] == entry['options'] and i.get('variant') == want
                   for i in r['images']):
            continue
        key = parse_version(r.get('version') or r['tag'])
        if key is not None and (best is None or key > best[0]):
            best = (key, r)
    return {'tag': best[1]['tag'], 'name': best[1]['name']} if best else None


def parse_version(v):
    m = re.fullmatch(r'v?(\d+)\.(\d+)\.(\d+)', v or '')
    return tuple(int(x) for x in m.groups()) if m else None


def resolve(catalog, packages, index):
    """Each link's state and files: packages is {tag: {'rel', 'images'}} as the site build read them (write_releases
    keep=). open with its image, withdrawn, or missing (the package is not in this build). A changed or ambiguous
    image stops the build (LinkError)."""
    listed = {r['tag'] for r in index['releases']}
    hidden = unlisted(catalog)
    out = []
    for e in catalog['links']:
        tag = e['release']
        pkg = packages.get(tag)
        item = {'entry': e, 'state': e['status'], 'image': None, 'release': None, 'unlisted': tag in hidden,
                'stable': stable_for(index, e)}
        if pkg is not None:
            item['release'] = pkg['rel']
            if pkg['rel'].get('url') and tag in hidden:
                raise LinkError(f'test link {link_id(e)}: release {tag} is on GitHub, which lists it; it cannot be unlisted')
            if e['status'] == 'open':
                item['image'] = pick(pkg['images'], e, tag)
                if tag not in hidden and tag not in listed:
                    raise LinkError(f'test link {link_id(e)}: release {tag} is not in releases/index.json')
        elif e['status'] == 'open':
            item['state'] = 'missing'
        out.append(item)
    return out


def feedback_link(entry, project):
    return entry['feedback'] or project['issues'].rstrip('/') + '/new/choose'


def link_json(item, names, project):
    """test/<tag>/<slug>/link.json: what the update page reads (testlink.js). Paths are relative to the site root."""
    e, img = item['entry'], item['image']
    rel = item['release'] or {}
    doc = {'format': FORMAT, 'id': link_id(e), 'state': item['state'], 'tag': e['release'],
           'name': rel.get('name') or e['release'], 'title': e['title'], 'board': e['board'],
           'radio': names.get(e['board'], e['board']), 'options': e['options'], 'variant': e['variant'],
           'git': e['git'], 'test': e['test'], 'feedback': feedback_link(e, project), 'note': e['note'],
           'unlisted': item['unlisted'], 'stable': item['stable']}
    if img is not None:
        base = (f'{TEST_DIR}/{link_id(e)}' if item['unlisted'] else f'releases/{e["release"]}')
        m = img['manifest']
        doc |= {'image': {'path': f'{base}/{img["files"]["image"][0]}', 'sha256': e['image_sha256'],
                          'size': len(img['files']['image'][1])},
                'manifest': {'path': f'{base}/{img["files"]["manifest"][0]}', 'sha256': e['manifest_sha256']},
                'git_time': m.get('git_time', 0)}
    return doc


def words_html(text):
    out = html.escape(text, quote=False)
    out = re.sub(r'\*\*(.+?)\*\*', r'<b>\1</b>', out)
    return re.sub(r'`(.+?)`', r'<code>\1</code>', out)


def page_main(item, names, project, images=None, own=False, labels=None):
    """The link's page (<main>): what the tester installs, what to test, where to report, the way back and the action.
    own: only this page's fixed words, for the STE lint (the title, steps and note are the maintainer's)."""
    e, state = item['entry'], item['state']
    x = html.escape
    radio = x(names.get(e['board'], e['board']))
    name = x((item['release'] or {}).get('name') or e['release'])
    root = '../../../'
    lid = x(link_id(e))
    image = x(((images or {}).get((e['board'], e['variant'])) or ('Normal' if e['variant'] == 'full' else e['variant'])) + ' image')
    opts = ', '.join(x(option_label(e['board'], k, v, labels)) for k, v in sorted(e['options'].items()))
    title = '' if own else words_html(e['title'])
    steps = [] if own else [words_html(s) for s in e['test']]
    stable = item['stable']
    go = f'{root}update.html?test={lid}'
    out = ['<main id="main" class="tl hx">',
           '<section class="wrap section page-head tl-head">',
           f'\t<p class="tl-kicker"><span class="radio-flag">Test release</span> <span class="tl-for">{radio}</span></p>',
           f'\t<h1><span class="tl-ver">{name}</span> for the {radio}</h1>',
           f'\t<p class="lead">{title}</p>' if title else '',
           '</section>']
    if state == 'open':
        out += ['<section class="wrap section tl-status" aria-label="Status">',
                '\t<div class="notice warn" role="note"><p><b>CAUTION: This is a test release.</b> We tested it less than '
                'a full release. Install it only if you agree to test it and to tell us the result.</p></div>',
                '</section>']
    elif state == 'withdrawn':
        note = '' if own or not e['note'] else f'<p>{words_html(e["note"])}</p>'
        out += ['<section class="wrap section tl-status" aria-label="Status">',
                '\t<div class="notice bad" role="alert"><p><b>STOP: This test link is closed.</b> Do not install this '
                f'firmware. The site does not offer it from this link.</p>{note}</div>',
                '</section>']
    else:
        out += ['<section class="wrap section tl-status" aria-label="Status">',
                '\t<div class="notice bad" role="alert"><p><b>STOP: This firmware is not on the site now.</b> The update '
                'page does not offer a different version in its place. Ask the person who sent the link for a new '
                'link.</p></div>',
                '</section>']
    if state == 'open':
        out += ['<section class="wrap section tl-go" aria-labelledby="tl-go-title">',
                '\t<h2 id="tl-go-title">Install the test release</h2>',
                '\t<ol class="hx-do">',
                '\t\t<li>Use a computer with Chrome or Edge. A phone cannot do the update.</li>',
                '\t\t<li>Click <b>Update</b>. The installer reads the radio. It offers only this firmware.</li>',
                '\t\t<li>Make a backup when the installer asks. Then confirm the update.</li>',
                '\t</ol>',
                f'\t<p class="hx-go tl-action"><a class="btn btn-primary tl-update" href="{go}" data-flow>Update to {name}</a>'
                f' <a class="tl-install" href="{go}#install&amp;radio={x(e["board"])}" data-flow>Radio with the '
                'manufacturer’s firmware? Install</a></p>',
                '\t<p class="small muted tl-device" data-device hidden>This browser cannot do the update. Open this '
                'page on a computer with Chrome or Edge. <button class="btn quiet tl-copy" type="button" data-copy>'
                'Copy the link</button></p>',
                '</section>']
    facts = [('Version', f'{name}'), ('Radio', radio), ('Image', image)]
    if opts:
        facts.append(('Options', opts))
    facts.append(('Build', f'<code>{x(e["git"][:12])}</code>'))
    if state == 'open':
        facts.append(('Firmware SHA-256', f'<code>{x(e["image_sha256"])}</code>'))
    out += ['<section class="wrap section tl-facts" aria-labelledby="tl-what">',
            '\t<h2 id="tl-what">What you install</h2>',
            '\t<dl class="hx-facts">' + ''.join(f'<div><dt>{k}</dt><dd>{v}</dd></div>' for k, v in facts) + '</dl>',
            '</section>']
    if steps:
        out += ['<section class="wrap section tl-test" aria-labelledby="tl-test-title">',
                '\t<h2 id="tl-test-title">What to test</h2>',
                '\t<ol class="hx-do">' + ''.join(f'<li>{s}</li>' for s in steps) + '</ol>',
                '</section>']
    back = (f'Open <b>Update</b> without this link and select {x(stable["name"])}. The installer tells you that '
            'this version is older. Make a backup, then confirm.') if stable else (
        'The site has no full release for this radio and image. Ask in the community before you install.')
    feedback = feedback_link(e, project)
    out += ['<section class="wrap section tl-back" aria-labelledby="tl-back-title">',
            '\t<h2 id="tl-back-title">Tell us the result</h2>',
            f'\t<p>Tell us what operates and what does not. Give the version ({name}) and your radio. '
            f'<a href="{x(feedback)}">Send the result</a>. You can also ask in the '
            f'<a href="{x(project["community"])}">Crucible Community on Discord</a>.</p>',
            '\t<h2>Return to a full release</h2>',
            f'\t<p>{back}</p>',
            f'\t<p><a href="{root}update.html" data-flow>Open Update without this link</a> · '
            f'<a href="{root}help/index.html">Recovery and support</a></p>',
            '\t<h2>Who can see this page</h2>',
            '\t<p class="small muted">Each person with this link can open this page. The site does not show the link in '
            'its lists, but the public source of the project contains it. Do not send the link to persons who must not '
            'test.</p>',
            '</section>',
            '</main>']
    return '\n'.join(x for x in out if x)


def option_label(board, name, value, labels=None):
    """A build option as the installer names it ("Power: 10 W"), from radios.json's build_options (labels:
    {board: [{name, title, values: [{id, title}]}]}); the bare NAME value when the radio does not say."""
    opt = next((o for o in (labels or {}).get(board, []) if o.get('name') == name), None)
    val = next((v for v in (opt or {}).get('values', []) if v.get('id') == value), None)
    return f'{opt.get("title") or name}: {val["title"]}' if opt and val and val.get('title') else f'{name} {value}'


def write_site(out, items, names, project, page, images=None, labels=None):
    """Each link's page and link.json under out/test/, and the image of each open link-only release beside them."""
    root = Path(out) / TEST_DIR
    if root.exists():
        shutil.rmtree(root)
    for item in items:
        e = item['entry']
        folder = root / e['release'] / e['slug']
        folder.mkdir(parents=True)
        if item['image'] is not None and item['unlisted']:
            for key in ('image', 'manifest'):
                fname, blob = item['image']['files'][key]
                (folder / fname).write_bytes(blob)
        (folder / 'link.json').write_text(json.dumps(link_json(item, names, project), indent=1) + '\n')
        title = f'{project["name"]} · Test {(item["release"] or {}).get("name") or e["release"]}'
        (folder / 'index.html').write_text(page(page_main(item, names, project, images, labels=labels), title))


def share_text(entry, names, flasher, name=None):
    radio = names.get(entry['board'], entry['board'])
    image = '' if entry['variant'] == 'full' else f' ({entry["variant"]} image)'
    return (f'Crucible test release {name or entry["release"]} for the {radio}{image}: {entry["title"]}\n'
            f'Open this link on a computer with Chrome or Edge. It offers only this firmware, and it tells you how to '
            f'go back:\n{url(flasher, entry)}\n')


def entry_from_package(zip_path, board, variant, options, title, tests, feedback, created=None):
    """A new link from a release package: the package is checked (its sidecar and SHA256SUMS) and the image pinned."""
    import crucible_site
    zip_path = Path(zip_path)
    side = Path(str(zip_path) + '.sha256')
    if not side.is_file():
        raise LinkError(f'{side.name}: missing (the package and its sidecar travel together)')
    digest = crucible_site.sidecar_digest(side.read_text(), zip_path.name)
    build, images, _ = crucible_site.read_package(zip_path, digest, {board})
    tag = crucible_site.local_release(zip_path)['tag']
    entry = {'release': tag, 'board': board, 'variant': variant, 'options': options, 'title': title, 'test': tests,
             'feedback': feedback, 'status': 'open', 'note': '', 'created': created or datetime.date.today().isoformat(),
             'image_sha256': '', 'manifest_sha256': '', 'git': ''}
    found = matching(images, entry)
    if len(found) != 1:
        raise LinkError(f'{zip_path.name}: {len(found)} images for {board} {options or ""} ({variant} image); need one')
    img = found[0]
    entry |= {'image_sha256': sha256(img['files']['image'][1]), 'manifest_sha256': sha256(img['files']['manifest'][1]),
              'git': img['manifest'].get('git', '')[:12], 'slug': slug(board, variant, options)}
    return entry, build


def context():
    sys.path.insert(0, str(ROOT / 'tools'))
    import crucible
    cfg = crucible.config(ROOT)
    return cfg['project'], crucible.listed_ids(ROOT), crucible.variants(ROOT)


def board_names(boards):
    """{board: 'Maker Model'} from boards/<id>/board.toml, as the site names the radio."""
    out = {}
    for b in boards:
        f = ROOT / 'boards' / b / 'board.toml'
        if f.is_file():
            out[b] = tomllib.loads(f.read_text()).get('name', b)
    return out


def cli(argv):
    ap = argparse.ArgumentParser(prog='crucible_testlinks.py', description=__doc__.splitlines()[0])
    ap.add_argument('--catalog', default=str(CATALOG))
    sub = ap.add_subparsers(dest='cmd', required=True)
    a = sub.add_parser('add', help='pin an image of a release package and add its link')
    a.add_argument('--package', required=True, help='crucible-<version>.zip, with its .zip.sha256 beside it')
    a.add_argument('--board', required=True)
    a.add_argument('--variant', default='full', help='the image: full (the normal one) or a [[variants]] id')
    a.add_argument('--option', action='append', default=[], help='NAME=value, each build option of the image')
    a.add_argument('--title', required=True, help='one line: what this build changes')
    a.add_argument('--test', action='append', required=True, help='one step the tester does (repeat, up to 8)')
    a.add_argument('--feedback', default='', help="where testers report: a link into the project's repo or community")
    a.add_argument('--unlisted', action='store_true', help='offer the release only through its links')
    sub.add_parser('list', help='every link, its state and its address')
    u = sub.add_parser('url', help='the address of a link and a message to send with it')
    u.add_argument('id')
    w = sub.add_parser('withdraw', help='close a link: its page says STOP and the site offers no image from it')
    w.add_argument('id')
    w.add_argument('--note', default='', help='why, shown on the page')
    args = ap.parse_args(argv)
    project, boards, variants = context()
    path = Path(args.catalog)
    cat = read_catalog(path, boards, variants, project)
    find = lambda lid: next((e for e in cat['links'] if link_id(e) == lid), None)  # noqa: E731
    if args.cmd == 'add':
        if any('=' not in o for o in args.option):
            raise LinkError('--option is NAME=value')
        options = dict(o.split('=', 1) for o in args.option)
        if args.feedback and not feedback_ok(args.feedback, project):
            raise LinkError(f'--feedback must be an https link to {project["repo"]} or the community')
        entry, build = entry_from_package(args.package, args.board, args.variant, options, args.title, args.test,
                                          args.feedback)
        if find(link_id(entry)):
            raise LinkError(f'{link_id(entry)} is in the catalog already (withdraw it, or remove it by hand)')
        if args.unlisted:
            cat['releases'][entry['release']] = {'unlisted': True}
        cat['links'].append(entry)
        save_catalog(cat, path, boards, variants, project)
        print(f'added {link_id(entry)} (image {entry["image_sha256"][:16]}…)\n')
        print(share_text(entry, board_names(boards), project['flasher'], build.get('version')))
        print('Build the site with --package for this ZIP, read the page, then deploy (CRUCIBLE.md "Test links").')
    elif args.cmd == 'list':
        for e in cat['links']:
            hide = ' unlisted' if e['release'] in unlisted(cat) else ''
            print(f'{link_id(e):32} {e["status"]:9}{hide:9} {url(project["flasher"], e)}')
    elif args.cmd == 'url':
        e = find(args.id)
        if not e:
            raise LinkError(f'{args.id}: no such link')
        if e['status'] != 'open':
            raise LinkError(f'{args.id}: the link is {e["status"]}; do not send it')
        print(share_text(e, board_names(boards), project['flasher']))
    elif args.cmd == 'withdraw':
        e = find(args.id)
        if not e:
            raise LinkError(f'{args.id}: no such link')
        e['status'], e['note'] = 'withdrawn', args.note
        save_catalog(cat, path, boards, variants, project)
        print(f'withdrew {args.id}. Build and deploy the site: the page then says STOP and offers no image.')


def self_test():
    project = {'name': 'Crucible', 'repo': 'https://github.com/o/r', 'issues': 'https://github.com/o/r/issues',
               'community': 'https://discord.gg/x', 'flasher': 'https://example.org/crucible/'}
    assert slug('dm32') == 'dm32' and slug('dm32', 'hotspot') == 'dm32-hotspot'
    assert slug('mduv380', 'full', {'POWER': '10W'}) == 'mduv380-10w'
    assert feedback_ok('https://github.com/o/r/pull/5', project) and not feedback_ok('https://evil.example/o/r', project)
    assert not feedback_ok('https://github.com/o/r-other/issues', project)
    blob, man = b'\x01\x02\x03', {'board': 'b1', 'git': 'abc1234def', 'git_time': 5, 'image': {'size': 3}}
    mblob = json.dumps(man).encode()
    img = {'board': 'b1', 'options': {}, 'files': {'image': ('i.bin', blob), 'manifest': ('i.json', mblob)},
           'manifest': man}
    hot = dict(img, variant='hotspot')
    base = {'release': 'v1.2.3', 'board': 'b1', 'variant': 'full', 'options': {}, 'image_sha256': sha256(blob),
            'manifest_sha256': sha256(mblob), 'git': 'abc1234', 'title': 'T', 'test': ['Do a call.'],
            'feedback': '', 'status': 'open', 'note': '', 'created': '2026-12-14', 'slug': 'b1'}
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        p = d / 'c.toml'
        # written and read back the same; a missing file is an empty catalog
        assert read_catalog(d / 'none.toml') == {'releases': {}, 'links': []}
        write_catalog({'releases': {'v1.2.3': {'unlisted': True}}, 'links': [base, dict(base, variant='hotspot', slug='b1-hotspot')]}, p)
        back = read_catalog(p, {'b1'}, [{'board': 'b1', 'id': 'hotspot'}], project)
        assert [link_id(e) for e in back['links']] == ['v1.2.3/b1', 'v1.2.3/b1-hotspot'], back
        assert unlisted(back) == {'v1.2.3'}
        # refused: an unknown board, an unknown image, a bad pin, a foreign feedback link, two links for one folder
        for bad, why in ((dict(base, board='zz'), 'board'), (dict(base, variant='repeater'), 'variant'),
                         (dict(base, image_sha256='0' * 63), 'image_sha256'),
                         (dict(base, feedback='https://example.com/x'), 'feedback'),
                         (dict(base, status='paused'), 'status'), (dict(base, test=[]), 'test')):
            write_catalog({'releases': {}, 'links': [bad]}, p)
            try:
                read_catalog(p, {'b1'}, [{'board': 'b1', 'id': 'hotspot'}], project)
            except LinkError as err:
                assert why in str(err), (why, err)
            else:
                raise AssertionError(f'{why} accepted')
        # save_catalog: a catalog that does not read back valid never replaces the file
        save_catalog({'releases': {}, 'links': [base]}, p, {'b1'}, [], project)
        good = p.read_bytes()
        for bad in (dict(base, feedback='https://evil.example/x'), dict(base, board='zz'), dict(base, test=[])):
            try:
                save_catalog({'releases': {}, 'links': [base, dict(bad, release='v1.2.4')]}, p, {'b1'}, [], project)
            except LinkError:
                pass
            else:
                raise AssertionError(f'save_catalog accepted {bad}')
            assert p.read_bytes() == good and sorted(x.name for x in d.iterdir()) == ['c.toml'], 'a refused save changed files'
        assert [link_id(e) for e in read_catalog(p, {'b1'}, [], project)['links']] == ['v1.2.3/b1']
        write_catalog({'releases': {}, 'links': [base, base]}, p)
        try:
            read_catalog(p, {'b1'}, [], project)
        except LinkError as err:
            assert 'two links' in str(err)
        else:
            raise AssertionError('duplicate link accepted')
    # the pinned image, and every way it can fail
    assert pick([img, hot], base, 'v1.2.3') is img
    assert pick([img, hot], dict(base, variant='hotspot'), 'v1.2.3') is hot
    for images, entry, why in (([hot], base, 'has no image'), ([img, dict(img)], base, 'ambiguous'),
                               ([img], dict(base, options={'POWER': '5w'}), 'has no image'),
                               ([dict(img, files={'image': ('i.bin', b'\x09'), 'manifest': ('i.json', mblob)})], base, 'changed'),
                               ([dict(img, files={'image': ('i.bin', blob), 'manifest': ('i.json', b'{}')})], base, 'changed'),
                               ([img], dict(base, git='fff0000'), 'commit')):
        try:
            pick(images, entry, 'v1.2.3')
        except LinkError as err:
            assert why in str(err), (why, err)
        else:
            raise AssertionError(f'{why}: accepted')
    # states: open (listed and link-only), withdrawn, missing; the way back is the newest full release
    index = {'releases': [
        {'tag': 'v1.2.3', 'name': 'v1.2.3', 'prerelease': True, 'version': 'v1.2.3', 'images': [{'board': 'b1', 'options': {}}]},
        {'tag': 'v1.1.0', 'name': 'v1.1.0', 'prerelease': False, 'version': 'v1.1.0', 'images': [{'board': 'b1', 'options': {}}]},
        {'tag': 'v1.0.0', 'name': 'v1.0.0', 'prerelease': False, 'version': 'v1.0.0', 'images': [{'board': 'b1', 'options': {}}]},
        {'tag': 'v1.1.5', 'name': 'v1.1.5', 'prerelease': False, 'version': 'v1.1.5', 'images': [{'board': 'b2', 'options': {}}]}]}
    rel = {'tag': 'v1.2.3', 'name': 'v1.2.3', 'url': ''}
    pk = {'v1.2.3': {'rel': rel, 'images': [img, hot]}}
    cat = {'releases': {}, 'links': [base]}
    [it] = resolve(cat, pk, index)
    assert it['state'] == 'open' and it['image'] is img and it['stable'] == {'tag': 'v1.1.0', 'name': 'v1.1.0'}
    assert not it['unlisted']
    j = link_json(it, {'b1': 'Maker One'}, project)
    assert j['image']['path'] == 'releases/v1.2.3/i.bin' and j['manifest']['sha256'] == sha256(mblob), j
    assert j['radio'] == 'Maker One' and j['format'] == FORMAT and j['feedback'] == 'https://github.com/o/r/issues/new/choose'
    [it] = resolve({'releases': {'v1.2.3': {'unlisted': True}}, 'links': [base]}, pk, {'releases': index['releases'][1:]})
    assert it['unlisted'] and link_json(it, {}, project)['image']['path'] == 'test/v1.2.3/b1/i.bin'
    try:		# a listed release that the index left out (not offered) is no source for a link
        resolve(cat, pk, {'releases': []})
    except LinkError as err:
        assert 'not in releases/index.json' in str(err)
    else:
        raise AssertionError('link to an unindexed release accepted')
    try:		# GitHub lists every release it has: such a release cannot be link-only
        resolve({'releases': {'v1.2.3': {'unlisted': True}}, 'links': [base]},
                {'v1.2.3': {'rel': dict(rel, url='https://github.com/o/r/releases/tag/v1.2.3'), 'images': [img]}}, index)
    except LinkError as err:
        assert 'GitHub' in str(err)
    else:
        raise AssertionError('unlisted GitHub release accepted')
    [it] = resolve({'releases': {}, 'links': [dict(base, status='withdrawn', note='Bad audio.')]}, pk, index)
    assert it['state'] == 'withdrawn' and it['image'] is None and 'image' not in link_json(it, {}, project)
    [it] = resolve(cat, {}, index)
    assert it['state'] == 'missing' and 'image' not in link_json(it, {}, project)
    # the pages: each state says so, the action only while open, and the words pass the STE lint
    import ste_lint
    for state, entry, have in (('open', base, 'CAUTION'), ('withdrawn', dict(base, status='withdrawn'), 'closed'),
                               ('missing', base, 'not on the site')):
        item = {'entry': entry, 'state': state, 'image': img if state == 'open' else None, 'release': rel,
                'unlisted': False, 'stable': {'tag': 'v1.1.0', 'name': 'v1.1.0'}}
        main = page_main(item, {'b1': 'Maker One'}, project)
        assert have in main, state
        assert ('update.html?test=v1.2.3/b1' in main) == (state == 'open'), state
        assert 'update.html" data-flow' in main and 'Return to a full release' in main
        import crucible_site
        try:
            problems = ste_lint.lint(crucible_site.page_text(page_main(item, {'b1': 'Maker One'}, project, own=True)))
        except ImportError:
            continue		# the lint runs where site/requirements.txt is installed (and in every site build)
        assert not problems, (state, problems)
    with tempfile.TemporaryDirectory() as d:
        items = resolve({'releases': {'v1.2.3': {'unlisted': True}}, 'links': [base, dict(base, variant='hotspot', slug='b1-hotspot', status='withdrawn')]},
                        pk, {'releases': index['releases'][1:]})
        write_site(d, items, {'b1': 'Maker One'}, project, lambda main, title: f'<title>{title}</title>{main}')
        t = Path(d) / TEST_DIR / 'v1.2.3'
        assert (t / 'b1' / 'i.bin').read_bytes() == blob and (t / 'b1' / 'link.json').is_file()
        assert not (t / 'b1-hotspot' / 'i.bin').exists(), 'a withdrawn link-only image stays off the site'
        assert json.loads((t / 'b1-hotspot' / 'link.json').read_text())['state'] == 'withdrawn'
    # option labels as the installer names them
    labels = {'b1': [{'name': 'POWER', 'title': 'Power', 'values': [{'id': '10w', 'title': '10 W'}]}]}
    assert option_label('b1', 'POWER', '10w', labels) == 'Power: 10 W'
    assert option_label('b1', 'POWER', '5w', labels) == 'POWER 5w' and option_label('b2', 'X', 'y') == 'X y'
    item = {'entry': dict(base, options={'POWER': '10w'}), 'state': 'open', 'image': img, 'release': rel,
            'unlisted': False, 'stable': None}
    assert 'Power: 10 W' in page_main(item, {}, project, labels=labels)
    cli_test()
    assert 'https://example.org/crucible/test/v1.2.3/b1/' in share_text(base, {'b1': 'Maker One'}, project['flasher'])
    print('crucible_testlinks self-test: ok')


def cli_test():
    """The tool's commands on a copy of a catalog and a made-up package of a real board: a refused add (a foreign
    feedback link, an unknown option) leaves the catalog byte for byte and no file beside it, and list, url, a good
    add, withdraw and a build of the result still work."""
    import contextlib
    import io
    import crucible_site
    project, boards, variants = context()
    board = sorted(boards)[0]
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        blob = bytes(range(64))
        man = json.dumps({'board': board, 'git': 'abc1234def', 'git_time': 5, 'image': {'size': len(blob)}}).encode()
        files = {'i.bin': blob, 'i.json': man,
                 'build.json': json.dumps({'version': 'v9.9.9', 'prerelease': True, 'images': [
                     {'board': board, 'options': {}, 'image': 'i.bin', 'manifest': 'i.json'}]}).encode()}
        files['SHA256SUMS'] = ''.join(f'{sha256(files[n])}  {n}\n' for n in ('i.bin', 'i.json')).encode()
        z = d / 'crucible-v9.9.9.zip'
        with zipfile.ZipFile(z, 'w') as zf:
            for n, b in files.items():
                zf.writestr(n, b)
        Path(str(z) + '.sha256').write_text(f'{sha256(z.read_bytes())}  {z.name}\n')
        cat = d / 'links.toml'
        write_catalog({'releases': {}, 'links': []}, cat)
        run = lambda *a: cli(['--catalog', str(cat), *a])  # noqa: E731
        add = ['add', '--package', str(z), '--board', board, '--title', 'T', '--test', 'Make a call.']
        with contextlib.redirect_stdout(io.StringIO()):
            run(*add)
        before = cat.read_bytes()
        for bad in (['--feedback', 'https://evil.example/x'], ['--feedback', project['repo'] + '-fork/issues/1'],
                    ['--option', 'POWER'], ['--variant', 'nope']):
            try:
                with contextlib.redirect_stdout(io.StringIO()):
                    run(*add[:3], '--board', board, '--title', 'T2', '--test', 'x', *bad)
            except (LinkError, crucible_site.SiteError):
                pass
            else:
                raise AssertionError(f'add {bad} accepted')
            assert cat.read_bytes() == before, f'add {bad} changed the catalog'
            assert sorted(p.name for p in d.iterdir()) == sorted([z.name, z.name + '.sha256', cat.name]), \
                f'add {bad} left a file: {sorted(p.name for p in d.iterdir())}'
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            run('list')
            run('url', f'v9.9.9/{board}')
            run('withdraw', f'v9.9.9/{board}', '--note', 'Done.')
        assert f'v9.9.9/{board}' in out.getvalue() and 'withdrew' in out.getvalue()
        c = read_catalog(cat, boards, variants, project)
        assert c['links'][0]['status'] == 'withdrawn'
        # the catalog still builds: open again, resolved against the package and written as pages
        c['links'][0]['status'] = 'open'
        rel = crucible_site.local_release(z)
        _, images, _ = crucible_site.read_package(z, sha256(z.read_bytes()), {board})
        items = resolve(c, {'v9.9.9': {'rel': rel, 'images': images}},
                        {'releases': [{'tag': 'v9.9.9', 'name': 'v9.9.9', 'prerelease': True, 'version': 'v9.9.9',
                                       'images': [{'board': board, 'options': {}}]}]})
        site = d / 'site'
        write_site(site, items, {}, project, lambda main, title: main)
        assert json.loads((site / 'test' / 'v9.9.9' / board / 'link.json').read_text())['state'] == 'open'


def main():
    if sys.argv[1:] == ["--self-test"]:
        sys.path.insert(0, str(ROOT / 'tools'))
        self_test()
        return
    cli(sys.argv[1:])


if __name__ == '__main__':
    try:
        main()
    except LinkError as e:
        raise SystemExit(f'crucible test links: {e}')
