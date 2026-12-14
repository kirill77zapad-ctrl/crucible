#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Render knowledge.toml into knowledge.json for Crucci's live adapter.

Reads crucible.toml (the radios Crucible ships, the experimental notes), every boards/*/board.toml (names, aliases,
hardware versions, the radios only RadioFoundry's tree has) and the site/crucible/docs headings each answer cites.
Fails on a missing source heading, a link to a host the simulator does not allow, an @ in a reply or a placeholder
it cannot fill. Records the SHA-256 of every file it read: --check fails when a source changed since the last build,
so a docs or board change gets a person's review before the live answers move.

  python3 docs/crucible/discord-helper/live/build_knowledge.py           # write knowledge.json
  python3 docs/crucible/discord-helper/live/build_knowledge.py --check   # CI: fail when stale
"""
import hashlib
import json
import os
import re
import sys
import tomllib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
OUT = os.path.join(HERE, 'knowledge.json')
MAX_REPLY = 1700	# leaves room for the footer under the simulator's reply_max


def simulator_limits(src):
	"""The allowed hosts and the reply limit, read from the simulator's data.js: one list for the simulator, the
	knowledge and the adapter's last check before a send."""
	text = src.read('docs/crucible/discord-helper/src/data.js')
	hosts = re.search(r'\ballowed_hosts:\s*\[([^\]]*)\]', text)
	reply = re.search(r'\breply_max:\s*(\d+)', text)
	if not hosts or not reply:
		fail('src/data.js lacks allowed_hosts or reply_max')
	return tuple(re.findall(r"'([a-z0-9.-]+)'", hosts.group(1))), int(reply.group(1))


class Sources:
	def __init__(self):
		self.hashes = {}

	def read(self, rel):
		path = os.path.join(ROOT, rel)
		with open(path, 'rb') as f:
			data = f.read()
		self.hashes[rel] = hashlib.sha256(data).hexdigest()
		return data.decode('utf-8')

	def toml(self, rel):
		return tomllib.loads(self.read(rel))


def slug(heading):
	s = heading.strip().lower().replace('*', '').replace('`', '')
	s = re.sub(r'[^\w\s-]', '', s)
	return re.sub(r'\s+', '-', s).strip('-')


def anchors(src, rel):
	return {slug(m.group(1)) for m in re.finditer(r'^#{1,6}\s+(.+?)\s*$', src.read(rel), re.M)}


def compact(name):
	return re.sub(r'[^a-z0-9]', '', name.lower())


def fail(msg):
	print('build_knowledge: ' + msg, file=sys.stderr)
	sys.exit(1)


ALLOWED_HOSTS = ()


def build():
	global ALLOWED_HOSTS
	src = Sources()
	ALLOWED_HOSTS, reply_max = simulator_limits(src)
	kn = src.toml('docs/crucible/discord-helper/live/knowledge.toml')
	ct = src.toml('crucible.toml')
	shipped = list(ct['radios']['boards'])
	experimental = {e['id']: e['note'] for e in ct.get('experimental', [])}
	boards = {}
	for b in sorted(os.listdir(os.path.join(ROOT, 'boards'))):
		rel = 'boards/%s/board.toml' % b
		if os.path.exists(os.path.join(ROOT, rel)):
			boards[b] = src.toml(rel)

	radios, rf_only = [], []
	for b, t in boards.items():
		if t.get('variant_of'):
			continue	# a second build of a radio: its radio's entry covers it
		names = [t['name']] + list(t.get('also', [])) + [lk['name'] for lk in t.get('looks', []) if lk.get('name')]
		makers = set(kn['compat']['makers'])
		short = [n.split(None, 1)[1] for n in names if ' ' in n and n.split(None, 1)[0].lower() in makers]
		aliases = sorted({compact(n) for n in names + short} | {compact(t.get('model', ''))} - {''})
		# a maker-less model ("dm32uv") and the model without a suffix the docs never print alone stay the
		# simulator's job (src/data.js radios), which compat.js merges in
		entry = {'board': b, 'name': t['name'], 'aliases': aliases, 'source': 'boards/%s/board.toml' % b,
			'level': (t.get('status') or {}).get('level', 'unknown')}
		if b in shipped:
			if b in experimental:
				entry['experimental'] = experimental[b]
			radios.append(entry)
		else:
			rf_only.append(entry)
	missing = [b for b in shipped if b not in {r['board'] for r in radios} and not boards.get(b, {}).get('variant_of')]
	if missing:
		fail('crucible.toml radios without a board.toml: ' + ', '.join(missing))
	order = {b: i for i, b in enumerate(shipped)}
	radios.sort(key=lambda r: order[r['board']])
	names = {r['board']: r['name'] for r in radios}

	# hardware versions
	variants = {}
	for h in kn.get('variant_hint', []):
		b = h['board']
		if b not in names:
			fail('variant_hint for %s, not a Crucible radio' % b)
		t = boards[b]
		hw = t.get('hardware', {})
		if h.get('from_board'):
			vs = []
			for v in hw.get('variants', []):
				code = v['code']
				vs.append({'code': code, 'name': v['name'], 'level': v.get('level', 'unknown'),
					'notice': v.get('notice', ''), 'match': [m.lower() for m in (h.get('match') or {}).get(code, [code.lower()])]})
			if not vs:
				fail('%s: from_board but board.toml has no [[hardware.variants]]' % b)
			variants[b] = {'source': 'boards/%s/board.toml#hardware.variants' % b, 'check': hw.get('variant_check', ''),
				'pattern': hw.get('variant_pattern', ''), 'variants': vs}
		else:
			opt = next((o for o in t.get('build_options', []) if o.get('name') == 'POWER'), None)
			if not opt:
				fail('%s: variant_hint without from_board needs a POWER build option' % b)
			ids = {v['id'] for v in opt['values']}
			for v in h['variants']:
				if v['code'] not in ids:
					fail('%s: variant %s is not a POWER value in board.toml' % (b, v['code']))
			variants[b] = {'source': h['source'], 'check': opt.get('help', ''), 'pattern': '',
				'variants': [dict(v, notice=v.get('notice', '')) for v in h['variants']]}

	docs = kn['docs']
	radio_list = ', '.join(names[b] for b in names)

	def render(text, where, extra=None):
		text = text.replace('{{docs}}', docs).replace('{{radios}}', radio_list).replace('{{version}}', str(kn['version']))
		text = re.sub(r'\{\{boards/([a-z0-9]+)\}\}', lambda m: names.get(m.group(1)) or fail('%s: unknown board %s' % (where, m.group(1))), text)
		left = set(re.findall(r'\{\{(\w+)\}\}', text)) - set(extra or ())
		if left:
			fail('%s: unknown placeholder %s' % (where, ', '.join(sorted(left))))
		check_text(text, where)
		return text

	def check_text(text, where):
		if '@' in text:
			fail(where + ': an @ in a reply')
		if len(text) > MAX_REPLY:
			fail('%s: %d chars, over %d' % (where, len(text), MAX_REPLY))
		for host in re.findall(r'https?://([^/\s]+)', text):
			if host.lower() not in ALLOWED_HOSTS:
				fail('%s: link host %s not allowed' % (where, host))
		for page, anchor in re.findall(re.escape(docs) + r'([a-z0-9-]+)\.html(?:#([a-z0-9-]+))?', text):
			rel = 'site/crucible/docs/%s.md' % page
			if not os.path.exists(os.path.join(ROOT, rel)):
				fail('%s: links a missing page %s' % (where, page))
			if anchor and anchor not in anchors(src, rel):
				fail('%s: links a missing anchor %s#%s' % (where, page, anchor))

	faq = []
	for e in kn.get('faq', []):
		rel, _, anchor = e['source'].partition('#')
		if anchor and anchor not in anchors(src, rel):
			fail('faq %s: source %s has no heading #%s' % (e['id'], rel, anchor))
		faq.append(dict(e, answer=render(e['answer'], 'faq ' + e['id'])))
	templates = {k: render(v, 'template ' + k, ('case', 'name', 'check', 'variant', 'notice', 'experimental', 'level', 'entry', 'faq'))
		for k, v in kn['templates'].items()}
	for b, v in variants.items():
		for x in v['variants']:
			check_text(x['notice'], 'variant %s %s' % (b, x['code']))
		check_text(v['check'], 'variant check %s' % b)
	for r in radios:
		if r.get('experimental'):
			check_text(r['experimental'], 'experimental %s' % r['board'])

	answers = hashlib.sha256('\u0001'.join(e['id'] + '\u0000' + e['answer'] for e in faq).encode() +
		'\u0002'.encode() + json.dumps(templates, sort_keys=True).encode()).hexdigest()
	return {
		'schema': 'crucci-knowledge/1',
		'version': kn['version'],
		'reviewed': kn['reviewed'],
		'note': 'Generated by build_knowledge.py from knowledge.toml, crucible.toml, boards/*/board.toml and '
			'site/crucible/docs. Do not edit; rebuild.',
		'engine_pin': kn['engine_pin'],
		'docs': docs,
		'allowed_hosts': list(ALLOWED_HOSTS),
		'reply_max': reply_max,
		'radios': radios,
		'rf_only': rf_only,
		'variants': variants,
		'faq': faq,
		'templates': templates,
		'compat': kn['compat'],
		'answers_sha256': answers,
		'sources': dict(sorted(src.hashes.items())),
	}


def main():
	out = json.dumps(build(), indent='\t', ensure_ascii=False, sort_keys=False) + '\n'
	if '--check' in sys.argv[1:]:
		try:
			with open(OUT, encoding='utf-8') as f:
				cur = f.read()
		except FileNotFoundError:
			cur = ''
		if cur != out:
			fail('knowledge.json is stale: a source or knowledge.toml changed. Review the change, then run '
				'python3 docs/crucible/discord-helper/live/build_knowledge.py')
		print('knowledge.json current')
		return
	with open(OUT, 'w', encoding='utf-8') as f:
		f.write(out)
	print('wrote knowledge.json')


if __name__ == '__main__':
	main()
