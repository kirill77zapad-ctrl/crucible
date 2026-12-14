# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Crucible's documentation site (/docs/ of the Crucible site): Crucible's own pages, built from the features its
radios ship.

The sources are site/crucible/docs/*.md, one page each, in Simplified Technical English (ste.toml, tools/ste_lint.py).
A page starts with its SPDX lines and a front matter:

    ---
    title: M17
    group: Modes
    order: 60
    requires: M17
    summary: Voice calls in M17 with Codec 2.
    ---

requires names the build switches (CONFIG_<name>, config/features.mk) the page describes, or "none" for a page about
the site, releases or help. A section can declare its own on the line after its heading: <!-- requires: DTMF -->. The
build reads each Crucible radio's switches from make (print-config, as the release build does) and:

- fails a page or section whose switch is off on every Crucible radio (Crucible does not describe what it turns off);
- adds "Only these radios have this" with the radios under a page or section whose switches only some radios have;
- fails a switch that is on in a Crucible radio with no page or section, unless docs.toml [internal] lists it.

Placeholders, filled at build time so that no radio, version or on/off state is typed: {{boards/<id>}} (a radio's
name), {{radios}} (every Crucible radio), {{latest}} (the newest release), {{project.<key>}} (crucible.toml
[project]); and, alone in a paragraph, {{features}}, {{radio-table}}, {{switch-changes}} and {{contents}}.

<!-- unsure: <the question> --> marks a statement that nobody has confirmed on the radio yet: the build lists each
one (crucible_docs.py --unsure prints them) and does not fail, so it shows until a person confirms or corrects it.

<!-- spec: docs/spec/<file>.md#<heading> --> after a statement names the spec it relies on; the audit checks that the
file and heading exist. The audit also fails broken links and anchors, typed radio names and versions, names of
features Crucible turns off (docs.toml [off_names]) and STE problems.
"""

import html
import json
import re
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'site' / 'crucible' / 'docs'
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT / 'site'))

import ste_lint  # noqa: E402

FRONT = re.compile(r'\A(?:\s*<!--.*?-->)*\s*---\n(.*?)\n---\n', re.S)
KEYS = ('title', 'group', 'order', 'requires', 'summary')
SECTION_REQUIRES = re.compile(r'^(#{2,3}) (.+)\n<!--\s*requires:\s*([A-Z0-9_ ]+?)\s*-->', re.M)
UNSURE = re.compile(r'<!--\s*unsure:\s*(.*?)\s*-->', re.S)
SPEC = re.compile(r'<!--\s*spec:\s*(\S+?)(?:#(\S+))?\s*-->')
INLINE = re.compile(r'\{\{(boards/[a-z0-9_]+|radios|latest|project\.[a-z_]+)\}\}')
BLOCKS = ('features', 'radio-table', 'switch-changes', 'contents')
# the Crucible site's own pages a docs page may link to (../<page>); local_links checks they exist in a full build
SITE_PAGES = ('index.html', 'update.html', 'channels/index.html', 'tools/satellite/index.html', 'tools/voice/index.html',
              'try/index.html', 'tools/index.html', 'help/index.html', 'compatibility/index.html', 'news.xml')


class DocsError(Exception):
    pass


def slug(text):
    from rfoundrysite.docs import slug as github_slug		# GitHub's heading ids, as the shared site gives them
    return github_slug(text)


def plain(text):
    from rfoundrysite.docs import plain as md_plain
    return md_plain(text)


def effective_switches(boards, root=ROOT, variants=()):
    """{board: set of switches on}: make print-config, the configuration the release build checks its images
    against (tools/kf8s_build.py configured_features). Each variant (crucible.toml [[variants]]) of a board in boards
    adds its own entry, under image_key(variant)."""
    env = {k: v for k, v in __import__('os').environ.items()
           if k not in ('MAKEFLAGS', 'VARIANT', 'RFOUNDRY_PRESET') and not k.startswith('CONFIG_')}
    out = {}
    for key, args in [(b, []) for b in boards] + [(image_key(v), ['VARIANT=' + v['id']]) for v in variants
                                                   if v['board'] in boards]:
        b = key if not args else next(v['board'] for v in variants if image_key(v) == key)
        r = subprocess.run(['make', '-s', '--no-print-directory', 'BOARD=' + b, *args, 'print-config'], cwd=root,
                           capture_output=True, text=True, env=env)
        if r.returncode:
            raise DocsError(f'make BOARD={b} {" ".join(args)} print-config: {r.stderr.strip()[-300:]}')
        out[key] = {e[:-2] for e in r.stdout.split() if e.endswith('=y')}
    return out


def image_key(variant):
    """A variant image's key among the radios' (switches, names): <board>-<variant id>, as its image file is named."""
    return f'{variant["board"]}-{variant["id"]}'


def feature_info():
    """{switch: {title, group, help}} from config/features.mk and docs/feature-matrix.md (the shared site's reader)."""
    from rfoundrysite import repo
    return {f['name']: {'title': f.get('title') or f['name'], 'group': f.get('group') or 'Other',
                        'help': f.get('help', '')} for f in repo.features()}


def load_config(path=None):
    return tomllib.loads(Path(path or SOURCE / 'docs.toml').read_text())


# --- pages

def parse_page(name, text):
    """One source file: {slug, title, group, order, requires, summary, body, line} (line: the body's first line)."""
    m = FRONT.match(text)
    if not m:
        raise DocsError(f'{name}: no front matter between --- lines after the SPDX comments')
    meta = {}
    for line in m.group(1).splitlines():
        if line.strip():
            k, sep, v = line.partition(':')
            if not sep or k.strip() not in KEYS:
                raise DocsError(f'{name}: front matter line {line!r} ({", ".join(KEYS)})')
            meta[k.strip()] = v.strip()
    for k in ('title', 'requires', 'summary'):
        if not meta.get(k):
            raise DocsError(f'{name}: front matter needs {k}')
    page_slug = name.removesuffix('.md')
    if not re.fullmatch(r'[a-z0-9]+(?:-[a-z0-9]+)*', page_slug):
        raise DocsError(f'{name}: name a page with lowercase letters, digits and hyphens')
    req = [] if meta['requires'] == 'none' else meta['requires'].split()
    if page_slug != 'index' and not meta.get('group'):
        raise DocsError(f'{name}: front matter needs group')
    return {'slug': page_slug, 'title': meta['title'], 'group': meta.get('group', ''),
            'order': int(meta.get('order') or 0), 'requires': req, 'summary': meta['summary'],
            'body': text[m.end():], 'line': text[:m.end()].count('\n') + 1}


def unsure(pages):
    """Every statement still to confirm: ['<page>.md:<line>: <question>'], in page order."""
    return [f'{p["slug"]}.md:{p["line"] + p["body"][:m.start()].count(chr(10))}: {" ".join(m.group(1).split())}'
            for p in pages for m in UNSURE.finditer(p['body'])]


def read_pages(folder=SOURCE):
    return [parse_page(f.name, f.read_text()) for f in sorted(Path(folder).glob('*.md'))]


def sections(page):
    """[(level, heading, anchor, [switches])] of a page's h2 and h3 lines, with the switches each declares."""
    out, seen = [], {}
    for m in re.finditer(r'^(#{2,3}) (.+)$', page['body'], re.M):
        base = slug(plain(m.group(2)))
        k = seen.get(base, 0)
        seen[base] = k + 1
        req = SECTION_REQUIRES.match(page['body'], m.start())
        out.append((len(m.group(1)), m.group(2), base if k == 0 else f'{base}-{k}',
                    req.group(3).split() if req else []))
    return out


# --- the generated parts

def units(ctx):
    """The radios, then each variant image (ADR 013 D8): what a feature's radios are counted among. A page about
    a variant's switch says it is in that image only; {{radios}} and the release rows stay the radios."""
    return ctx['boards'] + [k for k in ctx.get('images', []) if k in ctx['switches']]


def having(ctx, switches):
    """The Crucible radios and variant images that have every switch in switches, in crucible.toml order."""
    return [b for b in units(ctx) if all(s in ctx['switches'][b] for s in switches)]


def names_list(names):
    names = list(names)
    return names[0] if len(names) == 1 else ', '.join(names[:-1]) + ' and ' + names[-1]


def only_note(ctx, switches):
    have = having(ctx, switches)
    if not switches or len(have) == len(units(ctx)):
        return ''
    return ('<p class="dx-only"><strong>Only these radios have this:</strong> '
            + html.escape(names_list(ctx['names'][b] for b in have)) + '.</p>\n')


def radio_id(ctx, b):
    """The radio a board builds for: its own id, or the radio whose variant it runs (radios.json variants)."""
    return ctx['radios'].get(b, {}).get('id', b) if b in ctx.get('builds', {}) else b


def radio_list(ctx):
    """Each Crucible radio's name once, in crucible.toml order: a radio with a build for each of its MCUs is one
    radio here, and {{boards/<its id>}} names it too; its builds keep their own names in the tables."""
    seen = {}
    for b in ctx['boards']:
        seen.setdefault(radio_id(ctx, b), ctx.get('radio_names', {}).get(b) or ctx['names'][b])
    return list(seen.values())


def fill_inline(text, ctx, where):
    def one(m):
        key = m.group(1)
        if key.startswith('boards/'):
            bid = key[len('boards/'):]
            if bid not in ctx['names']:
                raise DocsError(f'{where}: {m.group(0)} is not a Crucible radio')
            if radio_id(ctx, bid) == bid:		# a radio's own id names the radio, without its build's chip
                return ctx.get('radio_names', {}).get(bid) or ctx['names'][bid]
            return ctx['names'][bid]
        if key == 'radios':
            return names_list(radio_list(ctx))
        if key == 'latest':
            return ctx.get('latest') or 'the newest release on the releases page'
        value = ctx['project'].get(key[len('project.'):])
        if not isinstance(value, str):
            raise DocsError(f'{where}: {m.group(0)} is not in crucible.toml [project]')
        return value
    return INLINE.sub(one, text)


def features_html(ctx, covered):
    """The features page's table: each switch on in a Crucible radio and not internal, by group, with its radios
    and the page that describes it."""
    by_group = {}
    for s, info in ctx['features'].items():
        if s in ctx['internal'] or not having_any(ctx, s):
            continue
        by_group.setdefault(info['group'], []).append(s)
    out = []
    for group, items in by_group.items():
        out.append(f'<h2 id="{slug(group)}">{html.escape(group)}</h2>\n<div class="table-wrap"><table>\n'
                   '<thead><tr><th>Feature</th><th>Radios</th><th>Page</th></tr></thead>\n<tbody>\n')
        for s in items:
            have = having(ctx, [s])
            radios = ('All' if len(have) == len(units(ctx))
                      else html.escape(names_list(ctx['names'][b] for b in have)))
            page, anchor, title = covered.get(s, ('', '', ''))
            link = f'<a href="{page}.html{"#" + anchor if anchor else ""}">{html.escape(title)}</a>' if page else ''
            out.append(f'<tr><td>{html.escape(short_title(ctx, s))} <code>{s}</code></td>'
                       f'<td>{radios}</td><td>{link}</td></tr>\n')
        out.append('</tbody></table></div>\n')
    return ''.join(out)


def short_title(ctx, s):
    return ctx['config'].get('titles', {}).get(s) or ctx['features'][s]['title'].split(':')[0]


def having_any(ctx, s):
    return any(s in ctx['switches'][b] for b in units(ctx))


def radio_table_html(ctx, covered):
    """One section a radio: its other names, the steps of its update mode, and the pages or sections whose features
    only some Crucible radios have, split into the ones it has and the ones it lacks."""
    partial = [s for s in ctx['features'] if s not in ctx['internal'] and having_any(ctx, s)
               and len(having(ctx, [s])) < len(units(ctx))]
    out = []
    for b in units(ctx):
        r = ctx['radios'].get(b, {})
        out.append(f'<h2 id="{b}">{html.escape(ctx["names"][b])}</h2>\n')
        if b in ctx.get('images', {}):
            out.append(f'<p>{html.escape(ctx["images"][b])}</p>\n')
        v = ctx.get('builds', {}).get(b)
        if v:		# one build of a radio with two MCUs: which radios it is for, and how to tell them apart
            m = re.fullmatch(r'(\S+) \((.+)\)', v.get('name', ''))		# "GD32F303 (built until mid-2022)"
            what = (f'the {m.group(1)} chip, {m.group(2)}' if m and not v.get('identify')
                    else f'the {m.group(1) if m else v.get("name") or v["chip"]} chip')
            out.append(f'<p>This build is for radios with {html.escape(what)}.'
                       + (f' {html.escape(v["identify"])}' if v.get('identify') else '') + '</p>\n')
        also = r.get('also') or []
        if also:
            out.append(f'<p>Also sold as {html.escape(names_list(also))}.</p>\n')
        steps = ctx.get('update_mode', {}).get(b) or r.get('flash', {}).get('bootloader') or []
        if steps:
            out.append(f'<h3 id="update-mode-{b}">Update mode</h3>\n<ol>'
                       + ''.join(f'<li>{html.escape(x)}</li>' for x in steps) + '</ol>\n')
        for label, keep in (('Has', True), ('Does not have', False)):
            links = {}
            for s in partial:
                if (s in ctx['switches'][b]) == keep and s in covered:
                    page, anchor, title = covered[s]
                    links.setdefault(f'{page}.html' + (f'#{anchor}' if anchor else ''), title)
            if links:
                out.append(f'<p><strong>{label}:</strong> ' + ', '.join(
                    f'<a href="{href}">{html.escape(title)}</a>' for href, title in links.items()) + '.</p>\n')
    return ''.join(out)


def release_switches(index, boards):
    """[(release name, {board: set of switches})] of a release index (releases/index.json), newest first: the
    features each release's manifests record, all its images of a board together. A variant image (crucible.toml
    [[variants]]) is left out: its switches are the variant's, not the radio's."""
    out = []
    for rel in index.get('releases', []):
        per = {}
        for img in rel.get('images', []):
            if img.get('board') in boards and img.get('features') is not None and not img.get('variant'):
                per.setdefault(img['board'], set()).update(filter(None, img['features'].split(',')))
        if per:
            out.append((rel.get('name') or rel.get('tag'), per))
    return out


def switch_changes(old, new, boards):
    """{board: (turned on, turned off)} from old to new, for the boards in both."""
    out = {}
    for b in boards:
        if b in old and b in new and old[b] != new[b]:
            out[b] = (sorted(new[b] - old[b]), sorted(old[b] - new[b]))
    return out


def changes_html(ctx):
    rels = ctx.get('releases') or []
    rows = []
    if rels:
        rows.append((f'Not released yet (since {rels[0][0]})', switch_changes(rels[0][1], ctx['switches'],
                                                                              ctx['boards'])))
    if len(rels) > 1:
        rows.append((f'{rels[0][0]} (since {rels[1][0]})', switch_changes(rels[1][1], rels[0][1], ctx['boards'])))
    if not rows:
        return '<p>No release records the features of its images yet.</p>\n'
    out = []
    for label, changes in rows:
        out.append(f'<h3>{html.escape(label)}</h3>\n')
        if not changes:
            out.append('<p>No feature turned on or off.</p>\n')
            continue
        out.append('<ul>')
        for b, (on, off) in changes.items():
            parts = ([f'on: {", ".join(on)}'] if on else []) + ([f'off: {", ".join(off)}'] if off else [])
            out.append(f'<li>{html.escape(ctx["names"][b])}: {html.escape("; ".join(parts))}</li>')
        out.append('</ul>\n')
    return ''.join(out)


def contents_html(pages, groups):
    out = []
    for group in groups:
        items = [p for p in pages if p['group'] == group]
        if items:
            out.append(f'<h2 id="{slug(group)}">{html.escape(group)}</h2>\n<ul class="dx-contents">'
                       + ''.join(f'<li><a href="{p["slug"]}.html">{html.escape(p["title"])}</a> '
                                 f'<span>{html.escape(p["summary"])}</span></li>' for p in items) + '</ul>\n')
    return ''.join(out)


# --- rendering

def render_page(page, ctx, md):
    """The page's article HTML (without its title) and its spec references."""
    body = page['body']
    specs = [(m.group(1), m.group(2)) for m in SPEC.finditer(body)]
    body = re.sub(r'<!--.*?-->', '', body, flags=re.S)
    body = fill_inline(body, ctx, page['slug'] + '.md')
    out = md.render(body)
    seen = {}

    def heading(m):
        level, inner = m.group(1), m.group(2)
        base = slug(html.unescape(re.sub(r'<[^>]+>', '', inner)))
        k = seen.get(base, 0)
        seen[base] = k + 1
        return f'<h{level} id="{base if k == 0 else f"{base}-{k}"}">{inner}</h{level}>'
    out = re.sub(r'<h([23])>(.*?)</h\1>', heading, out)
    for level, _, anchor, req in sections(page):		# the radios a section's switches leave out
        note = only_note(ctx, req)
        if note:
            out = re.sub(rf'(<h{level} id="{re.escape(anchor)}">.*?</h{level}>\n)', lambda m: m.group(1) + note,
                         out, count=1)
    out = out.replace('<table>', '<div class="table-wrap"><table>').replace('</table>', '</table></div>')

    def link(m):
        href = html.unescape(m.group(1))
        if re.match(r'^[a-z][a-z0-9+.-]*:|^#', href, re.I):
            return m.group(0)
        path, _, frag = href.partition('#')
        tail = '#' + frag if frag else ''
        if path.endswith('.md') and '/' not in path:
            href = path[:-3] + '.html' + tail
        elif path.startswith('../../../'):		# a file of the repository: its page on the repository web site
            href = f'{ctx["project"]["repo"]}/blob/main/{path[len("../../../"):]}{tail}'
        return f'<a href="{html.escape(href)}"'
    out = re.sub(r'<a href="([^"]+)"', link, out)
    return out, specs


def ids(article):
    return set(re.findall(r'\bid="([^"]+)"', article))


def toc_html(article):
    items = re.findall(r'<h([23]) id="([^"]+)">(.*?)</h\1>', article)
    if len(items) < 2:
        return ''
    return ('<aside class="dx-toc" aria-label="On this page">\n<p class="dx-label">On this page</p>\n<ul>'
            + ''.join(f'<li class="l{lv}"><a href="#{a}">{re.sub(r"<[^>]+>", "", t)}</a></li>' for lv, a, t in items)
            + '</ul>\n</aside>\n')


def search_entries(page, article):
    """The page's search records: its lead and each h2 or h3 section, as plain text."""
    def text(h):
        t = re.sub(r'<(script|style)\b.*?</\1>', ' ', h, flags=re.S)
        t = re.sub(r'</?(?:a|code|strong|em|span|kbd)\b[^>]*>', '', t)		# inline: no space in its place
        return re.sub(r'\s+', ' ', html.unescape(re.sub(r'<[^>]+>', ' ', t))).strip()
    parts = re.split(r'(<h[23] id="[^"]+">.*?</h[23]>)', article)
    out = [{'u': f'{page["slug"]}.html', 'p': page['title'], 'h': '', 't': text(parts[0])[:600] or page['summary']}]
    for i in range(1, len(parts) - 1, 2):
        m = re.match(r'<h[23] id="([^"]+)">(.*?)</h[23]>', parts[i])
        out.append({'u': f'{page["slug"]}.html#{m.group(1)}', 'p': page['title'], 'h': text(m.group(2)),
                    't': text(parts[i + 1])[:600]})
    return out


SEARCH_UI = ('<div class="dx-search" role="search" hidden>\n'
             '\t<label for="dx-q">Search the documentation</label>\n'
             '\t<div class="dx-field"><input id="dx-q" type="search" autocomplete="off" spellcheck="false" '
             'placeholder="Search" aria-describedby="dx-count" aria-controls="dx-results"><kbd>/</kbd></div>\n'
             '\t<p id="dx-count" class="dx-count" aria-live="polite"></p>\n'
             '\t<ol id="dx-results" class="dx-results" hidden></ol>\n</div>\n'
             '<noscript><p class="dx-noscript">Search uses JavaScript. The list of pages operates without it.</p>'
             '</noscript>\n')


def nav_html(pages, groups, current):
    here = ' aria-current="page"' if current == 'index' else ''
    out = ['<nav class="dx-nav" id="pages" aria-label="Documentation pages">\n'
           f'<p class="dx-home"><a href="index.html"{here}>Documentation</a></p>\n']
    for group in groups:
        items = [p for p in pages if p['group'] == group]
        if items:
            out.append(f'<p class="dx-label">{html.escape(group)}</p>\n<ul>'
                       + ''.join(f'<li><a href="{p["slug"]}.html"'
                                 + (' aria-current="page"' if p['slug'] == current else '')
                                 + f'>{html.escape(p["title"])}</a></li>' for p in items) + '</ul>\n')
    out.append('</nav>\n')
    return ''.join(out)


PAGE = '''<!doctype html>
<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<html lang="en">
<head></head>
<body class="cx-docs" data-search="search.json">
<a class="skip" href="#main">Skip to content</a>
<header class="site-header"></header>
<main id="main">
<div class="wrap dx-layout">
<p class="dx-jump"><a href="#pages">All pages</a></p>
{search}<article class="dx-body prose">
<h1>{title}</h1>
{only}{article}{pager}<p class="dx-source"><a href="{source}">Source of this page</a></p>
</article>
{toc}{nav}</div>
</main>
<footer class="site-footer"></footer>
<script type="module" src="../crucible/docs.js?v={assets}"></script>
</body>
</html>
'''


def ordered(pages, groups):
    """The pages in reading order: the home page, then each group in docs.toml order."""
    rank = {g: i for i, g in enumerate(groups)}
    for p in pages:
        if p['slug'] != 'index' and p['group'] not in rank:
            raise DocsError(f'{p["slug"]}.md: group {p["group"]!r} is not in docs.toml [nav] groups')
    return sorted(pages, key=lambda p: (-1, 0, '') if p['slug'] == 'index' else (rank[p['group']], p['order'],
                                                                                     p['slug']))


def build(out, ctx, shell, pages=None):
    """Write out/<slug>.html for each page and out/search.json. shell(page, title, body tag) puts a page in the
    Crucible shell. Returns the audit's problems (empty when the pages pass); writes nothing when the pages fail."""
    from markdown_it import MarkdownIt		# site/requirements.txt
    md = MarkdownIt('commonmark', {'html': False}).enable('table')
    pages = ordered(pages if pages is not None else read_pages(), ctx['config']['nav']['groups'])
    covered = coverage(pages, ctx)
    built, problems = {}, audit_sources(pages, ctx)
    for p in pages:
        try:
            article, specs = render_page(p, ctx, md)
        except DocsError:		# audit_sources reported it
            continue
        for block in BLOCKS:
            marker = f'<p>{{{{{block}}}}}</p>\n'
            if marker in article:
                gen = {'features': lambda: features_html(ctx, covered),
                       'radio-table': lambda: radio_table_html(ctx, covered),
                       'switch-changes': lambda: changes_html(ctx),
                       'contents': lambda: contents_html(pages, ctx['config']['nav']['groups'])}[block]()
                article = article.replace(marker, gen)
        if '{{' in article:
            problems.append(f'{p["slug"]}.md: a placeholder is not filled: '
                            f'{re.search(r"{{[^}]*}}", article).group(0)}')
        problems += audit_specs(p, specs)
        built[p['slug']] = (p, article)
    problems += audit_links(built)
    if problems:
        return problems
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    index = []
    for i, p in enumerate(pages):
        article = built[p['slug']][1]
        prev, nxt = (pages[i - 1] if i else None), (pages[i + 1] if i + 1 < len(pages) else None)
        pager = ''.join(f'<a class="{c}" href="{x["slug"]}.html"><span>{lab}</span> {html.escape(x["title"])}</a>'
                        for c, lab, x in (('prev', 'Previous', prev), ('next', 'Next', nxt)) if x)
        source = f'{ctx["project"]["repo"]}/blob/main/site/crucible/docs/{p["slug"]}.md'
        doc = PAGE.format(search=SEARCH_UI, title=html.escape(p['title']), only=only_note(ctx, p['requires']),
                          article=article, pager=f'<nav class="dx-pager" aria-label="Pages">{pager}</nav>\n',
                          source=source, toc=toc_html(article), nav=nav_html(pages, ctx['config']['nav']['groups'],
                                                                             p['slug']),
                          assets=ctx.get('assets', ''))
        title = f'{html.escape(p["title"])} · {html.escape(ctx["project"]["name"])} documentation'
        (out / f'{p["slug"]}.html').write_text(shell(doc, title, '<body class="cx-docs" data-search="search.json">'))
        index += search_entries(p, article)
    (out / 'search.json').write_text(json.dumps({'format': 'crucible-docs-search/1', 'entries': index},
                                                ensure_ascii=False, separators=(',', ':')) + '\n')
    missing = [p['slug'] for p in pages if not (out / f'{p["slug"]}.html').exists()]
    if missing:
        return [f'{s}.md: no page was written' for s in missing]
    return []


# --- the audit

def coverage(pages, ctx):
    """{switch: (page slug, anchor, title)}: the first page or section that declares each switch."""
    out = {}
    for p in pages:
        for s in p['requires']:
            out.setdefault(s, (p['slug'], '', p['title']))
        for _, heading, anchor, req in sections(p):
            for s in req:
                out.setdefault(s, (p['slug'], anchor, f'{p["title"]}: {plain(heading)}'))
    return out


def audit_sources(pages, ctx):
    """The audit of the Markdown sources: switches, coverage, typed names and versions, STE."""
    problems = []
    feats, internal = ctx['features'], ctx['internal']
    on = {s for s in feats if having_any(ctx, s)}
    declared = {}
    for p in pages:
        where = f'{p["slug"]}.md'
        for s in p['requires']:
            declared.setdefault(s, where)
        for _, heading, _, req in sections(p):
            for s in req:
                declared.setdefault(s, f'{where} "{heading}"')
    for s, where in declared.items():
        if s not in feats:
            problems.append(f'{where}: requires {s}, which is not a switch in config/features.mk')
        elif s not in on:
            problems.append(f'{where}: describes {s}, which is off on every Crucible radio')
    for s in sorted(on - set(declared) - set(internal)):
        problems.append(f'CONFIG_{s} ({feats[s]["title"]}) is on in a Crucible radio and no page or section '
                        'declares it (site/crucible/docs: requires, or docs.toml [internal] with a reason)')
    for s, why in internal.items():
        if s not in feats:
            problems.append(f'docs.toml [internal] {s}: not a switch in config/features.mk')
        elif s not in on:
            problems.append(f'docs.toml [internal] {s}: off on every Crucible radio; remove it')
        elif s in declared:
            problems.append(f'docs.toml [internal] {s}: a page declares it ({declared[s]}); remove it')
        elif not str(why).strip():
            problems.append(f'docs.toml [internal] {s}: give the reason')
    off_names = {}
    for s, words in ctx['config'].get('off_names', {}).items():
        if s in feats and s not in on:
            for w in words:
                off_names[w] = f'names {s}, which Crucible turns off'
    stale = [re.compile(x, re.I) for x in ctx['config'].get('stale', {}).get('patterns', [])]
    for p in pages:
        where = f'{p["slug"]}.md'
        raw = re.sub(r'<!--.*?-->', '', p['body'], flags=re.S)
        for bid, pattern in ctx.get('radio_patterns', {}).items():
            for m in pattern.finditer(re.sub(r'\{\{[^}]*\}\}|\]\([^)]*\)', ' ', raw)):
                problems.append(f'{where}: "{m.group(0)}" names a radio; write {{{{boards/{bid}}}}} '
                                f'(and only a Crucible radio)')
        for pattern in stale:
            for m in pattern.finditer(re.sub(r'\]\([^)]*\)|`[^`]*`', ' ', raw)):
                problems.append(f'{where}: "{m.group(0)}" can go stale; use a placeholder ({{{{latest}}}}, '
                                '{{radios}}) or a generated table')
        for bad in INLINE.finditer(p['body']):
            try:
                fill_inline(bad.group(0), ctx, where)
            except DocsError as e:
                problems.append(str(e))
        texts = [(p['line'] - 1, p['title'] + '\n\n' + p['summary'] + '\n'), (p['line'], p['body'])]
        for offset, text in texts:
            for line, rule, msg in ste_lint.lint(text, ctx['ste'], off_names, start_line=offset):
                problems.append(f'{where}:{line}: {rule}: {msg}')
    return problems


def audit_specs(page, specs):
    problems = []
    for path, anchor in specs:
        f = ROOT / path
        if not f.is_file():
            problems.append(f'{page["slug"]}.md: spec {path} does not exist')
            continue
        if anchor:
            from markdown_it import MarkdownIt
            from rfoundrysite.docs import heading_ids
            if anchor not in heading_ids(MarkdownIt('commonmark').enable('table').parse(f.read_text())):
                problems.append(f'{page["slug"]}.md: spec {path} has no heading #{anchor}')
    return problems


def audit_links(built):
    """Every link between the pages goes to a page that exists and an id on it; links to the site's own pages
    go to one of SITE_PAGES."""
    problems, all_ids = [], {s: ids(a) for s, (_, a) in built.items()}
    for s, (_, article) in built.items():
        for href in re.findall(r'<a href="([^"]+)"', article):
            href = html.unescape(href)
            if re.match(r'^[a-z][a-z0-9+.-]*:', href, re.I):
                continue
            path, _, frag = href.partition('#')
            if path.startswith('../'):
                if path[3:] not in SITE_PAGES:
                    problems.append(f'{s}.md: link {href} leaves the documentation for a page the site does not have')
                continue
            target = s if not path else path.removesuffix('.html')
            if not path.endswith('.html') and path:
                problems.append(f'{s}.md: link {href} is not a documentation page')
            elif target not in built:
                problems.append(f'{s}.md: link {href} goes to a page that does not exist')
            elif frag and frag not in all_ids[target]:
                problems.append(f'{s}.md: link {href}: {target}.html has no #{frag}')
    return problems


# --- the context

def context(project, boards, radios, assets='', latest=None, index=None, switches=None, update_mode=None, variants=()):
    """What build() needs: radios are the boards' registry entries (tools/boards.py json --for site, or the site's
    radios.json); index is the release index (releases/index.json) or None; variants crucible.toml [[variants]]."""
    from check_generic import patterns, registry_radios		# the names check_generic knows each board by
    by_id, builds = {}, {}
    for r in radios:
        by_id.setdefault(r.get('flash', {}).get('board') or r['id'], r)
    for r in radios:
        # one radio built for more than one board (radios.json variants[].runs.board, as a radio made with two MCUs):
        # each board is that radio's build for one variant, named by its chip
        runs = {v.get('runs', {}).get('board') for v in r.get('variants', [])} - {None}
        if len(runs) > 1:
            for v in r['variants']:
                b = v['runs']['board']
                by_id.setdefault(b, r)
                chip = re.match(r'[A-Z]+\d+', v.get('name', ''))
                builds[b] = dict(v, chip=chip.group(0) if chip else v['code'])
    names, radio_names = {}, {}
    for b in boards:
        r = by_id.get(b, {})
        maker = r.get('maker', '')
        model = r.get('model') or r.get('name', b).removeprefix(maker + ' ')
        radio_names[b] = f'{maker} {model}'.strip()
        names[b] = radio_names[b] + (f' ({builds[b]["chip"]})' if b in builds else '')
    variants = [v for v in variants if v['board'] in boards]
    images = {}		# image_key: its note, under its heading on the Radios page
    for v in variants:
        names[image_key(v)] = f'{names[v["board"]]} ({v["title"]} image)'
        images[image_key(v)] = v['note']
    switches = switches or effective_switches(boards, variants=variants)
    config = load_config()
    return {'project': project, 'boards': list(boards), 'names': names, 'radios': by_id, 'switches': switches,
            'images': images, 'builds': builds, 'radio_names': radio_names,
            'features': feature_info(), 'config': config, 'internal': config.get('internal', {}),
            'ste': ste_lint.load_rules(), 'assets': assets, 'latest': latest, 'update_mode': update_mode or {},
            'releases': release_switches(index or {}, set(boards)),
            'radio_patterns': patterns(registry_radios()[0])}


def self_test():
    """The parser, the generated parts and the audit, on made-up pages, radios and switches."""
    import tempfile
    cfg = {'nav': {'groups': ['Modes', 'Help']}, 'off_names': {'TRUNK': ['trunking']},
           'stale': {'patterns': [r'\bv?\d+\.\d+\.\d+\b']}}
    ctx = {'project': {'name': 'Crucible', 'repo': 'https://example.org/r', 'flasher': 'https://example.org/f'},
           'boards': ['ra', 'rb'], 'names': {'ra': 'Maker A1', 'rb': 'Maker B2'}, 'radios': {},
           'switches': {'ra': {'VOICE', 'BEEP', 'ECHO'}, 'rb': {'VOICE', 'BEEP'}},
           'features': {s: {'title': s.title(), 'group': 'Radio', 'help': ''} for s in
                        ('VOICE', 'BEEP', 'ECHO', 'TRUNK', 'STACKS')},
           'config': cfg, 'internal': {'BEEP': 'a test probe'}, 'ste': ste_lint.load_rules(), 'latest': 'v9',
           'update_mode': {}, 'releases': [], 'radio_patterns': {'ra': re.compile(r'\bA1\b')}}

    def page(name, front, body):
        # REUSE-IgnoreStart: a test page's header, not this file's
        return parse_page(name, f'<!-- SPDX-License-Identifier: GPL-3.0-or-later -->\n---\n{front}\n---\n{body}')
        # REUSE-IgnoreEnd
    home = page('index.md', 'title: Documentation\nrequires: none\nsummary: Read about the radio.',
                'Read the pages.\n\n{{contents}}\n')
    voice = page('voice.md', 'title: Voice\ngroup: Modes\norder: 1\nrequires: VOICE\nsummary: Talk on the radio.',
                 'Push **PTT** to talk on {{boards/ra}}.\n\n## Echo\n<!-- requires: ECHO -->\n\nThe radio sends '
                 'your voice back.\n<!-- spec: docs/spec/ui.md -->\n\nSee [the echo](voice.md#echo) and '
                 '[help](help.md).\n')
    helpp = page('help.md', 'title: Help\ngroup: Help\nrequires: none\nsummary: Get help.',
                 'Write to the maintainer. The newest release is {{latest}}.\n\n{{features}}\n')
    pages = [home, voice, helpp]
    assert [s[2:] for s in sections(voice)] == [('echo', ['ECHO'])]
    with tempfile.TemporaryDirectory() as tmp:
        shell = lambda doc, title, body: doc
        problems = build(tmp, ctx, shell, pages)
        assert problems == [], problems
        voice_html = (Path(tmp) / 'voice.html').read_text()
        assert 'Maker A1' in voice_html and 'Only these radios have this:</strong> Maker A1.' in voice_html
        assert 'href="help.html"' in voice_html and 'aria-current="page">Voice' in voice_html
        assert 'Voice: Echo' in (Path(tmp) / 'help.html').read_text()		# the features table links the section
        search = json.loads((Path(tmp) / 'search.json').read_text())['entries']
        assert {'u': 'voice.html#echo', 'p': 'Voice', 'h': 'Echo', 't': 'Only these radios have this: Maker A1. '
                'The radio sends your voice back. See the echo and help.'} in search, search

        def fails(pages_, needle, **change):
            c = dict(ctx, **change)
            got = build(tmp, c, shell, pages_)
            assert any(needle in x for x in got), (needle, got)
        fails([home, helpp], 'CONFIG_VOICE')					# on, and no page declares it
        fails(pages + [page('t.md', 'title: T\ngroup: Help\nrequires: TRUNK\nsummary: The trunk.', 'Talk.\n')],
              'off on every Crucible radio')
        fails(pages + [page('t.md', 'title: T\ngroup: Help\nrequires: none\nsummary: Use it.', 'Use trunking.\n')],
              'names TRUNK')
        fails(pages + [page('t.md', 'title: T\ngroup: Help\nrequires: none\nsummary: Use it.', 'Use A1.\n')],
              'names a radio')
        fails(pages + [page('t.md', 'title: T\ngroup: Help\nrequires: none\nsummary: Use it.', 'Get 1.2.3.\n')],
              'can go stale')
        fails(pages + [page('t.md', 'title: T\ngroup: Help\nrequires: none\nsummary: Use it.',
                            'See [x](voice.md#no).\n')],
              'has no #no')
        fails(pages + [page('t.md', 'title: T\ngroup: Help\nrequires: none\nsummary: Use it.', 'See [x](gone.md).\n')],
              'does not exist')
        fails(pages + [page('t.md', 'title: T\ngroup: Help\nrequires: none\nsummary: Use it.',
                            'It is done.\n<!-- spec: docs/spec/none.md -->\n')], 'passive')
        fails(pages + [page('t.md', 'title: T\ngroup: Help\nrequires: none\nsummary: Use it.',
                            'Talk.\n<!-- spec: docs/spec/ui.md#no-such-heading -->\n')], 'has no heading')
        fails(pages + [page('t.md', 'title: T\ngroup: Help\nrequires: none\nsummary: Use it.', '{{boards/rz}}\n')],
              'not a Crucible radio')
        fails(pages, 'off on every Crucible radio; remove it', internal={'TRUNK': 'x'})
        fails(pages, 'a page declares it', internal={'BEEP': 'x', 'ECHO': 'y'})
    old, new = {'ra': {'A', 'B'}, 'rb': {'A'}}, {'ra': {'A', 'C'}, 'rb': {'A'}}
    assert switch_changes(old, new, ['ra', 'rb']) == {'ra': (['C'], ['B'])}
    idx = {'releases': [{'name': 'v2', 'images': [{'board': 'ra', 'features': 'A,C'},
                                                  {'board': 'ra', 'features': 'A,HOTSPOT', 'variant': 'repeater'}]},
                        {'name': 'v1', 'images': [{'board': 'ra', 'features': 'A,B'},
                                                  {'board': 'zz', 'features': 'Q'}]}]}
    assert release_switches(idx, {'ra'}) == [('v2', {'ra': {'A', 'C'}}), ('v1', {'ra': {'A', 'B'}})]
    try:
        parse_page('x.md', '---\ntitle: X\nrequires: none\nsummary: S\ncolor: red\n---\nText.\n')
        raise AssertionError('an unknown front matter key passed')
    except DocsError:
        pass
    marked = parse_page('u.md', '---\ntitle: U\ngroup: Help\nrequires: none\nsummary: S\n---\nText.\n\n'
                                '<!-- unsure: which\n  key? -->\n')
    assert unsure([marked]) == ['u.md:9: which key?'], unsure([marked])
    # A variant image (crucible.toml [[variants]]): counted with the radios for a feature only it has, named after
    # its radio, with its own section on the Radios page; {{radios}} stays the radios
    vctx = dict(ctx, images={'ra-rep': 'For a repeater.'}, names=dict(ctx['names'], **{'ra-rep': 'Maker A1 (Rep image)'}),
                switches=dict(ctx['switches'], **{'ra-rep': {'VOICE', 'TRUNK'}}))
    assert units(vctx) == ['ra', 'rb', 'ra-rep'] and having(vctx, ['TRUNK']) == ['ra-rep'] and having_any(vctx, 'TRUNK')
    assert 'Maker A1 (Rep image)' in only_note(vctx, ['TRUNK']) and only_note(vctx, ['VOICE']) == ''
    assert 'id="ra-rep"' in radio_table_html(vctx, {}) and 'For a repeater.' in radio_table_html(vctx, {})
    assert fill_inline('{{radios}}', vctx, 't') == 'Maker A1 and Maker B2'
    assert image_key({'board': 'ra', 'id': 'rep'}) == 'ra-rep'
    # One radio built for two MCUs (radios.json variants[].runs.board): each board keeps its id and anchor, its own
    # name with the chip, and which radios it is for; {{radios}} and {{boards/<radio id>}} name the radio once
    two = {'id': 'ra', 'maker': 'Maker', 'model': 'A1', 'flash': {'board': 'ra'},
           'variants': [{'code': 'G', 'name': 'GD32F303 (built until 2022)', 'identify': 'It shows G.', 'runs': {'board': 'ra'}},
                        {'code': 'A', 'name': 'AT32F43x (built from 2022)', 'runs': {'board': 'ra2'}}]}
    by = {'ra': two, 'ra2': two}
    bctx = dict(ctx, boards=['ra', 'ra2', 'rb'], radios=by, builds={'ra': dict(two['variants'][0], chip='GD32'),
                'ra2': dict(two['variants'][1], chip='AT32')},
                names={'ra': 'Maker A1 (GD32)', 'ra2': 'Maker A1 (AT32)', 'rb': 'Maker B2'},
                radio_names={'ra': 'Maker A1', 'ra2': 'Maker A1', 'rb': 'Maker B2'},
                switches=dict(ctx['switches'], ra2={'VOICE'}))
    assert fill_inline('{{radios}}', bctx, 't') == 'Maker A1 and Maker B2'
    assert fill_inline('{{boards/ra}} / {{boards/ra2}}', bctx, 't') == 'Maker A1 / Maker A1 (AT32)'
    table = radio_table_html(bctx, {})
    assert '<h2 id="ra2">Maker A1 (AT32)</h2>' in table and '<h2 id="ra">Maker A1 (GD32)</h2>' in table, table
    assert 'radios with the GD32F303 chip. It shows G.' in table and 'AT32F43x chip, built from 2022.' in table, table
    print('crucible docs: self-test passed')


if __name__ == '__main__':
    if sys.argv[1:] == ['--unsure']:
        print('\n'.join(unsure(read_pages())) or 'no statement to confirm')
    else:
        self_test()
