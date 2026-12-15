#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Render the per-user LaunchAgent of Crucci's persistent mode from launchd/crucci-test.plist.in.

It only writes a plist (to stdout, or --out). It never runs launchctl, never reads the Keychain and never connects
to anything: installing the agent is a person's step (persistent.md).

  launchagent.py --python <venv>/bin/python3 --home <CRUCCI_HOME> [--node <path to node>] [--out <file>]
"""
import argparse
import os
import plistlib
import re
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TEMPLATE = os.path.join(HERE, 'launchd', 'crucci-test.plist.in')
SCRIPT = os.path.join(HERE, 'crucci_live.py')
LABEL = 'local.crucci-test'
SYSTEM_PATH = ('/usr/bin', '/bin', '/usr/sbin', '/sbin')	# security(1) is in /usr/bin


def _repo_root(path):
	p = os.path.abspath(path)
	while p != os.path.dirname(p):
		if os.path.exists(os.path.join(p, '.git')):
			return p
		p = os.path.dirname(p)
	return None


def render(python, home, node=None, label=LABEL, script=SCRIPT):
	"""Return the plist bytes. Raises ValueError for anything that would make a broken or unsafe agent."""
	for name, v in (('python', python), ('home', home), ('script', script)):
		if not isinstance(v, str) or not os.path.isabs(v):
			raise ValueError('%s must be an absolute path' % name)
		if v != os.path.normpath(v) or any(c in v for c in '\0\n\r'):
			raise ValueError('%s must be a plain normalized path' % name)
	if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9.-]{0,63}', label):
		raise ValueError('label must be a reverse-DNS style name')
	root = _repo_root(script)
	if root and os.path.commonpath([os.path.realpath(home), os.path.realpath(root)]) == os.path.realpath(root):
		raise ValueError('CRUCCI_HOME must be outside the repository: it holds the config, the key and the log')
	dirs = []
	if node:
		if not os.path.isabs(node):
			raise ValueError('node must be an absolute path')
		dirs.append(os.path.dirname(node))
	dirs += [d for d in SYSTEM_PATH if d not in dirs]
	with open(TEMPLATE, 'rb') as f:
		pl = plistlib.load(f)
	fill = {'@LABEL@': label, '@PYTHON@': python, '@SCRIPT@': script, '@CRUCCI_HOME@': home, '@PATH@': ':'.join(dirs)}

	def sub(v):
		if isinstance(v, str):
			return fill.get(v, v)
		if isinstance(v, list):
			return [sub(x) for x in v]
		if isinstance(v, dict):
			return {k: sub(x) for k, x in v.items()}
		return v
	pl = sub(pl)
	left = re.findall(r'@[A-Z_]+@', repr(pl))
	if left:
		raise ValueError('template values not filled: %s' % ', '.join(sorted(set(left))))
	return plistlib.dumps(pl, sort_keys=False)


def main(argv=None):
	ap = argparse.ArgumentParser(description='Render the Crucci persistent-mode LaunchAgent (writes a file only).')
	ap.add_argument('--python', required=True, help='absolute path of the Python that has websockets (a venv)')
	ap.add_argument('--home', required=True, help='absolute path of CRUCCI_HOME, outside the repository')
	ap.add_argument('--node', default=shutil.which('node'), help='absolute path of node (default: the one on PATH)')
	ap.add_argument('--label', default=LABEL)
	ap.add_argument('--out', help='write here (mode 0600) instead of stdout')
	a = ap.parse_args(argv)
	try:
		data = render(a.python, a.home, a.node, a.label)
	except ValueError as e:
		print('launchagent: %s' % e, file=sys.stderr)
		return 2
	if a.out:
		fd = os.open(a.out, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
		with os.fdopen(fd, 'wb') as f:
			f.write(data)
	else:
		sys.stdout.write(data.decode())
	return 0


if __name__ == '__main__':
	sys.exit(main())
