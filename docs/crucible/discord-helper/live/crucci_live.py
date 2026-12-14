#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Crucci live test adapter: one Discord channel, direct mentions only, for a limited time.

Fail-closed. Before it reads or sends anything it checks the bot's identity, the guild and the channel against the
local config. It answers only messages in that one channel (never a thread, a DM or another channel) by a person
(never a bot, a webhook or itself) whose text holds the bot's own mention token. The answer comes from the simulator
engine and the source-linked knowledge (bridge.js, a Node child process, no AI). It sends nothing unprompted.

Privacy: the Discord token comes from the macOS Keychain inside this process only. The log holds metadata (event,
reason, action, ids), never message text or the token. Triage keeps the engine's redacted excerpt (suspicious input:
a defanged 80-character form), keyed user references and reason codes, deduplicated, in a 0600 file.

Everything server-specific lives in $CRUCCI_HOME/config.json (see config.example.json), outside the repository.

Two modes. Smoke (the default): a supervised run that stops on its own at max_runtime_s after start or at
cutoff_epoch. Persistent (--persistent, and "persistent": {"enabled": true} in config.json): a per-user LaunchAgent
(persistent.md) with no time limit, which waits out a locked login Keychain or a missing network, and stops for good
only on purpose (the STOP file) or when something it checks is wrong (the HALT file, a fail-closed stop). SIGTERM ends
either mode for now: logout or reboot never writes STOP. Exit codes are in EXIT below.
"""
import asyncio
import calendar
import hashlib
import hmac
import json
import os
import random
import re
import secrets
import signal
import subprocess
import sys
import threading
import time
import unicodedata
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
API = 'https://discord.com/api/v10'
GATEWAY = 'wss://gateway.discord.gg/?v=10&encoding=json'
INTENTS = (1 << 0) | (1 << 9)	# GUILDS, GUILD_MESSAGES; no privileged intent (a mention carries its content)
GENERAL_EVENTS = ('MESSAGE_CREATE', 'MESSAGE_UPDATE', 'MESSAGE_DELETE', 'MESSAGE_REACTION_ADD', 'MESSAGE_REACTION_REMOVE')
# One list of the hosts a reply may link to and one reply limit: the knowledge's, read from the simulator's data.js
with open(os.path.join(HERE, 'knowledge.json'), encoding='utf-8') as _f:
	_k = json.load(_f)
	ALLOWED_HOSTS, MAX_REPLY = tuple(_k['allowed_hosts']), int(_k['reply_max'])
	del _k
# Exit codes. A LaunchAgent restarts on a nonzero code (KeepAlive SuccessfulExit false): 0 is every stop that must
# stay stopped (STOP, HALT, a signal). A fail-closed stop writes HALT first, so its restart exits 0 at once.
EXIT = {'ok': 0, 'busy': 1, 'no_token': 2, 'preflight': 3, 'fatal': 4, 'usage': 64, 'crash': 70, 'config': 78}
# Gateway close codes that never get better by reconnecting: authentication failed, a bad shard or intents
FATAL_CLOSE = (4004, 4010, 4011, 4012, 4013, 4014)
INVISIBLE = re.compile('[\u0000-\u0008\u000B\u000C\u000E-\u001F\u007F-\u009F­​-‏‪-‮'
	'⁠-⁤⁦-⁩﻿￹-￻]')


def clamp(v, default, lo, hi):
	if isinstance(v, bool) or not isinstance(v, (int, float)):
		return default
	return max(lo, min(hi, v))


# Local data bounds: config.json "retention" may change each within its range. (default, lowest, highest)
RETENTION = {
	'log_max_bytes': (1 << 20, 64 << 10, 16 << 20),	# one log file
	'log_keep': (3, 0, 10),				# rotated files kept
	'log_days': (30, 1, 365),			# a rotated file older than this is deleted
	'triage_days': (30, 1, 90),			# a case not seen for this long is deleted
	'triage_max_cases': (500, 10, 5000),		# past this, the cases seen longest ago go
	'suspicious_excerpt_days': (14, 1, 30),		# a suspicious case's defanged excerpt is cleared after this
}


class Home:
	"""The local data directory: config, log, triage, key, stop file. Nothing here goes into the repository."""

	def __init__(self, path):
		self.path = path
		with open(os.path.join(path, 'config.json'), encoding='utf-8') as f:
			self.cfg = json.load(f)
		for k in ('bot_id', 'guild_id', 'channel_id', 'keychain_service', 'keychain_account'):
			if not re.fullmatch(r'[\w.-]+', str(self.cfg.get(k, ''))):
				raise SystemExit('crucci: config.json lacks a valid %s' % k)
		self.log_path = os.path.join(path, 'crucci.log')
		self.triage_path = os.path.join(path, 'triage.json')
		self.stop_path = os.path.join(path, 'STOP')
		self.halt_path = os.path.join(path, 'HALT')
		r = self.cfg.get('retention') if isinstance(self.cfg.get('retention'), dict) else {}
		self.retention = {k: clamp(r.get(k), d, lo, hi) for k, (d, lo, hi) in RETENTION.items()}
		p = self.cfg.get('persistent') if isinstance(self.cfg.get('persistent'), dict) else {}
		self.persistent_enabled = p.get('enabled') is True
		self.bridge_recycle_s = 3600.0 * clamp(p.get('bridge_recycle_h'), 24, 1, 168)

	def file(self, name):
		return os.path.join(self.path, name)

	def log(self, event, **kw):
		# metadata only: never message text, never the token
		line = json.dumps({'t': round(time.time(), 3), 'event': event, **kw}, ensure_ascii=True)
		try:
			if os.path.getsize(self.log_path) + len(line) + 1 > self.retention['log_max_bytes']:
				self.rotate_log()
		except FileNotFoundError:
			pass
		fd = os.open(self.log_path, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
		with os.fdopen(fd, 'a') as f:
			f.write(line + '\n')

	def rotate_log(self):
		"""crucci.log -> crucci.log.1 -> ... -> crucci.log.<log_keep>; older ones and any past log_days are deleted."""
		keep = self.retention['log_keep']
		old = [self.log_path + '.%d' % i for i in range(1, 11)]
		for p in old[keep:]:
			if os.path.exists(p):
				os.remove(p)
		for i in range(keep, 0, -1):
			src = self.log_path if i == 1 else self.log_path + '.%d' % (i - 1)
			if os.path.exists(src):
				os.replace(src, self.log_path + '.%d' % i)
		if os.path.exists(self.log_path):
			os.remove(self.log_path)	# log_keep 0
		cutoff = time.time() - 86400 * self.retention['log_days']
		for p in old:
			if os.path.exists(p) and os.path.getmtime(p) < cutoff:
				os.remove(p)

	def user_key(self):
		p = self.file('user.key')
		if not os.path.exists(p):
			fd = os.open(p, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
			with os.fdopen(fd, 'w') as f:
				f.write(secrets.token_hex(32))
		with open(p) as f:
			return bytes.fromhex(f.read().strip())

	def stopped(self):
		return os.path.exists(self.stop_path)

	def halted(self):
		return os.path.exists(self.halt_path)

	def halt_reason(self):
		try:
			with open(self.halt_path, encoding='utf-8') as f:
				return str(json.load(f).get('reason', 'unknown'))[:40]
		except (OSError, ValueError, AttributeError):
			return 'unknown'

	def halt(self, reason):
		"""A fail-closed stop: HALT holds a reason code and the time, nothing else. A person removes it."""
		tmp = self.halt_path + '.tmp'
		fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
		with os.fdopen(fd, 'w') as f:
			json.dump({'reason': reason, 't': round(time.time())}, f)
		os.replace(tmp, self.halt_path)
		self.log('halt', reason=reason)


def token_from_keychain(cfg):
	"""(token or None, the security tool's exit code). A locked login Keychain or a missing item is None: the caller
	decides whether to wait. Never prints or logs the token; only the exit code is for the log."""
	try:
		r = subprocess.run(['security', 'find-generic-password', '-s', cfg['keychain_service'], '-a',
			cfg['keychain_account'], '-w'], capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL)
	except FileNotFoundError:
		return None, 'no_security_tool'
	except subprocess.TimeoutExpired:
		return None, 'timeout'
	tok = r.stdout.strip() if r.returncode == 0 else ''
	return (tok or None), r.returncode


# ---- the gate: pure, unit-tested offline. Every check runs before the text is read. ----

class Gate:
	def __init__(self, bot_id, guild_id, channel_id, now=time.monotonic, user_cooldown=20.0, global_per_min=8,
			global_per_hour=60):
		self.bot_id, self.guild_id, self.channel_id = bot_id, guild_id, channel_id
		self.now = now
		self.seen = {}
		self.user_last = {}
		self.sends = []
		self.user_cooldown, self.global_per_min, self.global_per_hour = user_cooldown, global_per_min, global_per_hour
		self.mention_re = re.compile(r'<@!?%s>' % re.escape(bot_id))

	def check(self, d):
		"""Return (text or None, reason). text has the bot's own mention removed and is for the engine only."""
		if not isinstance(d, dict):
			return None, 'bad'
		if d.get('guild_id') != self.guild_id:
			return None, 'guild'	# also every DM: no guild_id
		if d.get('channel_id') != self.channel_id:
			return None, 'channel'	# a thread has its own channel id
		if d.get('webhook_id') or d.get('application_id'):
			return None, 'webhook'
		a = d.get('author') or {}
		if a.get('bot') or a.get('system') or not a.get('id') or a.get('id') == self.bot_id:
			return None, 'author'
		if d.get('type', 0) not in (0, 19):
			return None, 'type'
		content = d.get('content') or ''
		if not any((m or {}).get('id') == self.bot_id for m in d.get('mentions') or []) or not self.mention_re.search(content):
			return None, 'nomention'	# a role, @everyone or a reply ping is not a direct mention
		mid = d.get('id')
		if not mid or mid in self.seen:
			return None, 'dupe'
		t = self.now()
		self.seen[mid] = t
		if len(self.seen) > 4000:
			for k in sorted(self.seen, key=self.seen.get)[:2000]:
				del self.seen[k]
		uid = a['id']
		if t - self.user_last.get(uid, -1e9) < self.user_cooldown:
			return None, 'user_rate'
		self.sends = [s for s in self.sends if t - s < 3600]
		if len([s for s in self.sends if t - s < 60]) >= self.global_per_min or len(self.sends) >= self.global_per_hour:
			return None, 'global_rate'
		self.user_last[uid] = t
		if len(self.user_last) > 4096:
			self.user_last = {k: v for k, v in self.user_last.items() if t - v < self.user_cooldown}
		self.sends.append(t)
		return self.mention_re.sub(' ', content).strip(), 'ok'


def command(text):
	"""The two fixed commands that bypass the engine. Anything else goes to the engine."""
	m = re.fullmatch(r'\s*([A-Za-z]+)[\s.!?]*', text or '')
	c = m.group(1).lower() if m else None
	return c if c in ('ping', 'help') else None


def safe_reply(text):
	"""The last check before a send. Returns a reason code when the text must not go out."""
	if not isinstance(text, str) or not text.strip():
		return 'empty'
	if len(text) > MAX_REPLY:
		return 'length'
	if '@' in text:
		return 'mention'
	if INVISIBLE.search(text.replace('\n', '')):
		return 'control'
	if any(unicodedata.category(c) in ('Cf', 'Co', 'Cs') for c in text):
		return 'control'
	for host in re.findall(r'https?://([^/\s]+)', text, re.I):
		if host.lower() not in ALLOWED_HOSTS:
			return 'host'
	if re.search(r'\b(?:www\.|discord\.gg)', text, re.I):
		return 'host'
	return None


def user_ref(key, uid):
	return hmac.new(key, str(uid).encode(), hashlib.sha256).hexdigest()[:16]


class Triage:
	"""Private, local, redacted, deduplicated. One record per case; a repeat of the same question by the same person
	(same keyed user reference and signature) adds to the count instead of a new record."""

	SCHEMA = 'crucci-triage/2'
	REF_RE = re.compile(r'[0-9a-f]{16}')
	CASE_KEYS = ('case_id', 'kind', 'reasons', 'radio', 'firmware', 'hw_rev', 'symptom', 'mode', 'excerpt', 'user_ref')

	def __init__(self, path, retention=None, now=time.time):
		self.path = path
		self.lock = threading.Lock()
		self.now = now
		self.retention = retention or {k: v[0] for k, v in RETENTION.items()}
		try:
			with open(path, encoding='utf-8') as f:
				self.data = json.load(f)
		except FileNotFoundError:
			self.data = {}
		self.data.setdefault('cases', {})
		if self.data.get('schema') != self.SCHEMA:
			# Records from before crucci-triage/2 carry the engine's slot reference, which merged different people
			# across runs. Keep them, but move that reference aside so no new case ever matches one.
			for c in self.data['cases'].values():
				if isinstance(c, dict) and 'legacy_user_ref' not in c:
					c['legacy_user_ref'], c['user_ref'] = c.get('user_ref'), None
		# every case of a live test is synthetic: the test prompts of a supervised run, never real support traffic
		self.data.update(schema=self.SCHEMA, synthetic=True, source='live-test',
			note='Test data from a supervised live test. Never feed it into a real briefing, digest or statistics.')
		if os.path.exists(path):
			with self.lock:
				if self.prune():
					self.save()

	@staticmethod
	def _epoch(iso):
		try:
			return calendar.timegm(time.strptime(str(iso), '%Y-%m-%dT%H:%M:%SZ'))
		except ValueError:
			return 0	# unreadable: as old as can be, so it goes first

	def prune(self):
		"""Retention, under the lock: drop cases not seen for triage_days, keep the triage_max_cases seen most recently,
		clear a suspicious case's excerpt after suspicious_excerpt_days. Returns whether anything changed."""
		r, now, cases = self.retention, self.now(), self.data['cases']
		changed = False
		for cid in [k for k, c in cases.items() if not isinstance(c, dict) or
				now - self._epoch(c.get('last_seen')) > 86400 * r['triage_days']]:
			del cases[cid]
			changed = True
		if len(cases) > r['triage_max_cases']:
			for cid in sorted(cases, key=lambda k: self._epoch(cases[k].get('last_seen')))[:len(cases) - r['triage_max_cases']]:
				del cases[cid]
			changed = True
		for c in cases.values():
			if c.get('isolated') and c.get('excerpt') is not None and \
					now - self._epoch(c.get('first_seen')) > 86400 * r['suspicious_excerpt_days']:
				c['excerpt'], c['excerpt_purged'] = None, True
				changed = True
		return changed

	def housekeeping(self):
		with self.lock:
			if self.prune():
				self.save()

	def save(self):
		tmp = self.path + '.tmp'
		fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
		with os.fdopen(fd, 'w', encoding='utf-8') as f:
			json.dump(self.data, f, indent=1, ensure_ascii=True)
		os.replace(tmp, self.path)

	def add(self, case, action, faq_version):
		if not isinstance(case, dict) or not re.fullmatch(r'c-[0-9a-f]{12}', str(case.get('case_id', ''))):
			return None
		ref = case.get('user_ref')
		if not isinstance(ref, str) or not self.REF_RE.fullmatch(ref):
			return None	# only the adapter's keyed reference: never a raw id, never an engine slot reference
		with self.lock:
			now = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime(self.now()))
			cases = self.data['cases']
			key = None
			for cid, c in cases.items():
				if c.get('user_ref') == ref and c.get('sig') == case.get('sig') and case.get('sig'):
					key = cid
					break
			if key is None and case['case_id'] in cases:
				if cases[case['case_id']].get('user_ref') == ref:
					key = case['case_id']
				else:
					# the same id under another person (a legacy record): a case of its own, never a merge
					case = dict(case, case_id='c-' + hashlib.sha256((case['case_id'] + '|' + ref).encode()).hexdigest()[:12])
			if key is not None:
				c = cases[key]
				c['count'] += 1
				c['last_seen'] = now
				c['reasons'] = sorted(set(c['reasons']) | set(case.get('reasons') or []))
				if action == 'isolate':
					c['kind'], c['isolated'] = 'suspicious', True
					c['excerpt'] = case.get('excerpt')
			else:
				c = {k: case.get(k) for k in self.CASE_KEYS}
				c.update(synthetic=True, source='live-test', sig=case.get('sig'), action=action, isolated=action == 'isolate', count=1, first_seen=now,
					last_seen=now, faq_version=faq_version, status='open')
				cases[case['case_id']] = c
				key = case['case_id']
			self.prune()
			self.save()
			return key


class Bridge:
	"""bridge.js as a child process. One line in, one line out, under a lock. Restarted once if it dies."""

	def __init__(self, node='node', script=os.path.join(HERE, 'bridge.js'), args=()):
		self.cmd = [node, script, *args]
		self.lock = threading.Lock()
		self.proc = None
		self.info = None
		self.start()

	def start(self):
		self.proc = subprocess.Popen(self.cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
			text=True, bufsize=1, env={'PATH': os.environ.get('PATH', '/usr/bin:/bin'), 'NODE_OPTIONS': ''})
		first = self.proc.stdout.readline()
		info = json.loads(first) if first else {'ready': False, 'error': 'no output'}
		if not info.get('ready'):
			raise RuntimeError('bridge not ready: %s' % info.get('error'))
		self.info = info

	def ask(self, req):
		with self.lock:
			for attempt in (0, 1):
				try:
					if self.proc.poll() is not None:
						self.proc.stdout.close()
						self.start()
					self.proc.stdin.write(json.dumps(req, ensure_ascii=True) + '\n')
					self.proc.stdin.flush()
					line = self.proc.stdout.readline()
					if line:
						return json.loads(line)
				except (BrokenPipeError, OSError, ValueError):
					pass
				if attempt == 0:
					try:
						self.proc.kill()
					except OSError:
						pass
			return {'action': 'ignore', 'reason': 'BRIDGE_DOWN'}

	def recycle(self):
		"""A fresh engine: a persistent run does this daily, so the engine's in-memory state stays bounded."""
		with self.lock:
			self.close()
			self.start()

	def close(self):
		try:
			self.proc.stdin.close()
			self.proc.wait(timeout=5)
		except Exception:
			self.proc.kill()
		finally:
			self.proc.stdout.close()


class Crucci:
	"""Ties the gate, the bridge and triage together. decide() is what the gateway loop calls; no I/O to Discord."""

	def __init__(self, home, bridge, now_ms=lambda: int(time.time() * 1000), gate=None):
		c = home.cfg
		self.home, self.bridge, self.now_ms = home, bridge, now_ms
		self.gate = gate or Gate(c['bot_id'], c['guild_id'], c['channel_id'])
		self.key = home.user_key()
		self.triage = Triage(home.triage_path, home.retention)

	def decide(self, d):
		"""Return (reply text or None, log fields)."""
		text, why = self.gate.check(d)
		if text is None:
			return None, {'reason': why}
		mid = d.get('id')
		uref = user_ref(self.key, d['author']['id'])
		cmd = command(text)
		if cmd == 'ping':
			return 'pong', {'reason': 'cmd_ping', 'action': 'reply'}
		if cmd == 'help':
			r = self.bridge.ask({'op': 'help'})
		else:
			atts = [{'ext': os.path.splitext(str(a.get('filename', '')))[1][1:9], 'size': a.get('size', 0)}
				for a in d.get('attachments') or [] if isinstance(a, dict)]
			r = self.bridge.ask({'op': 'msg', 'id': str(mid), 'user': uref, 'text': text,
				'now_ms': self.now_ms(), 'attachments': atts, 'sticker': bool(d.get('sticker_items'))})
		info = {'reason': r.get('reason'), 'action': r.get('action'), 'entry': r.get('entry'),
			'faq': self.bridge.info.get('faq_version') if self.bridge.info else None}
		if r.get('case'):
			if r['case'].get('user_ref') != uref:
				info['case_dropped'] = 'user_ref'	# fail closed: a case is only ever filed under its asker
			else:
				info['case'] = self.triage.add(r['case'], r.get('action'), info['faq'])
		if r.get('action') in ('reply', 'clarify', 'defer') and r.get('text'):
			bad = safe_reply(r['text'])
			if bad:
				info['blocked'] = bad
				return None, info
			return r['text'], info
		return None, info


# ---- Discord I/O ----

class Discord:
	def __init__(self, token, cfg):
		self._token = token
		self.cfg = cfg

	def req(self, method, path, body=None):
		data = json.dumps(body).encode() if body is not None else None
		r = urllib.request.Request(API + path, data=data, method=method, headers={
			'Authorization': 'Bot ' + self._token,
			'Content-Type': 'application/json',
			'User-Agent': 'DiscordBot (local-test, 0.2)',
		})
		try:
			with urllib.request.urlopen(r, timeout=15) as resp:
				return resp.status, json.loads(resp.read() or b'null')
		except urllib.error.HTTPError as e:
			try:
				j = json.loads(e.read() or b'null')
			except Exception:
				j = None
			return e.code, j
		except (urllib.error.URLError, TimeoutError, OSError):
			return 0, None

	def reply(self, text, to):
		ch = self.cfg['channel_id']
		if safe_reply(text):
			return False, 0, None
		body = {'content': text, 'flags': 4, 'allowed_mentions': {'parse': [], 'replied_user': False},
			'message_reference': {'message_id': to, 'channel_id': ch, 'guild_id': self.cfg['guild_id'],
				'fail_if_not_exists': True}}
		st, j = self.req('POST', '/channels/%s/messages' % ch, body)
		if st == 429 and isinstance(j, dict):
			time.sleep(min(float(j.get('retry_after', 5)), 30))
			st, j = self.req('POST', '/channels/%s/messages' % ch, body)
		ok = st == 200 and isinstance(j, dict) and j.get('channel_id') == ch
		return ok, st, j.get('id') if isinstance(j, dict) else None


def _classify(st, matched):
	"""One preflight step: 'ok', 'transient' (no network, a Discord outage or a rate limit: try again later), 'auth'
	(the token is refused) or 'mismatch' (the identity, guild or channel is not the configured one)."""
	if st == 0 or st == 429 or st >= 500:
		return 'transient'
	if st == 401:
		return 'auth'
	return 'ok' if st == 200 and matched else 'mismatch'


def preflight(dc, home):
	"""Return 'ok', 'transient', 'auth' or 'mismatch'. Logs the step and the HTTP status only."""
	c = home.cfg
	st, me = dc.req('GET', '/users/@me')
	r = _classify(st, isinstance(me, dict) and me.get('id') == c['bot_id'] and me.get('bot') is True)
	if r != 'ok':
		home.log('preflight_fail', step='identity', status=st, result=r)
		return r
	st, ch = dc.req('GET', '/channels/%s' % c['channel_id'])
	r = _classify(st, isinstance(ch, dict) and ch.get('id') == c['channel_id'] and ch.get('guild_id') == c['guild_id']
		and ch.get('type') == 0)
	if r != 'ok':
		home.log('preflight_fail', step='channel', status=st, result=r)
		return r
	home.log('preflight_ok')
	return 'ok'


async def gateway(dc, home, crucci, should_stop, tick=lambda: None, monitor=None):
	"""One gateway session. Returns 'stop', 'reconnect', 'ready_reconnect' (after READY) or 'fatal'; raises on a
	network error or a closed socket (the caller reads the close code)."""
	import websockets
	c = home.cfg
	gch = monitor.g['channel_id'] if monitor else None
	async with websockets.connect(GATEWAY, max_size=2 ** 22) as ws:
		hello = json.loads(await ws.recv())
		interval = hello['d']['heartbeat_interval'] / 1000.0
		seq = {'s': None}
		acked = {'v': True}

		async def beat():
			await asyncio.sleep(interval * random.random())	# the first beat is jittered, as Discord asks
			while True:
				if not acked['v']:
					await ws.close(4000)
					return
				acked['v'] = False
				await ws.send(json.dumps({'op': 1, 'd': seq['s']}))
				await asyncio.sleep(interval)

		hb = asyncio.create_task(beat())
		intents = INTENTS | (monitor.intents if monitor else 0)
		await ws.send(json.dumps({'op': 2, 'd': {'token': dc._token, 'intents': intents,
			'properties': {'os': 'darwin', 'browser': 'crucci-live-test', 'device': 'crucci-live-test'}}}))
		ready = False
		try:
			while not should_stop():
				tick()
				try:
					raw = await asyncio.wait_for(ws.recv(), timeout=5)
				except asyncio.TimeoutError:
					continue
				p = json.loads(raw)
				if p.get('s') is not None:
					seq['s'] = p['s']
				op, t, d = p.get('op'), p.get('t'), p.get('d')
				if op == 11:
					acked['v'] = True
				elif op == 1:
					await ws.send(json.dumps({'op': 1, 'd': seq['s']}))
				elif op in (7, 9):
					home.log('gateway_reconnect', op=op)
					return 'ready_reconnect' if ready else 'reconnect'
				elif t == 'READY':
					uid = (d.get('user') or {}).get('id')
					gids = [g.get('id') for g in d.get('guilds') or []]
					if uid != c['bot_id'] or c['guild_id'] not in gids:
						home.log('ready_mismatch', user_ok=uid == c['bot_id'], guild_ok=c['guild_id'] in gids)
						return 'fatal'
					ready = True
					home.log('ready', guilds=len(gids), faq=crucci.bridge.info.get('faq_version'),
						knowledge=crucci.bridge.info.get('knowledge_version'), engine=crucci.bridge.info.get('engine_rev', '')[:9])
				elif monitor and t in ('GUILD_CREATE', 'GUILD_UPDATE'):
					monitor.dispatch(t, d)	# an owner_id that is not the configured owner turns the monitor off
				elif monitor and ready and isinstance(d, dict) and d.get('channel_id') == gch and t in GENERAL_EVENTS:
					# the #general monitor: silent intake, and a reply only on the owner's fresh pushpin. dispatch never
					# raises: an error turns the monitor off and the session goes on
					await asyncio.to_thread(monitor.dispatch, t, d)
				elif t == 'MESSAGE_CREATE' and ready:
					text, info = await asyncio.to_thread(crucci.decide, d)
					if text is None:
						if info.get('reason') not in ('guild', 'channel'):
							home.log('ignored', to=d.get('id') if info.get('action') else None, **info)
						continue
					ok, st, mid = await asyncio.to_thread(dc.reply, text, d.get('id'))
					home.log('replied', ok=ok, status=st, message_id=mid, to=d.get('id'), **info)
			return 'stop'
		finally:
			hb.cancel()


class Backoff:
	"""5 s doubling to a cap, with jitter, so a restart storm never lines up."""

	def __init__(self, first=5.0, cap=300.0, rand=random.random):
		self.first, self.cap, self.rand = first, cap, rand
		self.reset()

	def reset(self):
		self.cur = self.first

	def next(self):
		d = self.cur * (0.8 + 0.4 * self.rand())
		self.cur = min(self.cur * 2, self.cap)
		return d


def make_wait(home, term, now=time.monotonic):
	"""wait(seconds) -> True when the run must end instead: a signal, STOP or HALT. Checks once a second."""
	def wait(seconds):
		end = now() + seconds
		while True:
			if term.is_set() or home.stopped() or home.halted():
				return True
			left = end - now()
			if left <= 0:
				return False
			term.wait(min(1.0, left))
	return wait


def start_delay(home, now=time.time, rand=random.random):
	"""Record this start in state.json and return how long to wait before connecting. A LaunchAgent restarts a crashed
	run every ThrottleInterval; past three starts an hour the wait doubles, to 15 min, so a crash loop never spends
	Discord's daily IDENTIFY budget."""
	p = home.file('state.json')
	try:
		with open(p, encoding='utf-8') as f:
			starts = [float(x) for x in json.load(f).get('starts', []) if isinstance(x, (int, float))]
	except (OSError, ValueError, AttributeError):
		starts = []
	t = now()
	starts = [x for x in starts if 0 <= t - x < 86400][-49:]
	recent = sum(1 for x in starts if t - x < 3600)
	starts.append(t)
	tmp = p + '.tmp'
	fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
	with os.fdopen(fd, 'w') as f:
		json.dump({'starts': starts}, f)
	os.replace(tmp, p)
	if recent < 3:
		return 0.0
	return min(900.0, 30.0 * 2 ** (recent - 3)) * (0.8 + 0.4 * rand())


def acquire_lock(home):
	import fcntl
	fd = os.open(home.file('crucci.lock'), os.O_WRONLY | os.O_CREAT, 0o600)
	try:
		fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
	except OSError:
		os.close(fd)
		return None
	return fd


def close_code(e):
	rcvd = getattr(e, 'rcvd', None)
	return getattr(rcvd, 'code', None)


def run(home, persistent, term, token_fn=token_from_keychain, discord_cls=Discord, bridge_cls=Bridge, gateway_fn=None,
		wait=None, now=time.time):
	"""The whole run after the config is read. Every piece that touches the outside is a parameter, so the tests run
	restarts, a locked Keychain, a missing network and mismatches offline."""
	mode = 'persistent' if persistent else 'smoke'
	wait = wait or make_wait(home, term)
	lock = acquire_lock(home)
	if lock is None:
		print('crucci: already running')
		return EXIT['busy']
	try:
		# an intentional stop stays stopped: at every login the agent starts, sees STOP and exits 0 (not restarted)
		if home.stopped():
			print('crucci: STOP file present; remove it to start')
			home.log('stop_file_present', mode=mode)
			return EXIT['ok'] if persistent else EXIT['busy']
		if home.halted():
			reason = home.halt_reason()
			print('crucci: HALT file present (%s); fix the cause, then remove it to start' % reason)
			home.log('halt_present', mode=mode, reason=reason)
			return EXIT['ok'] if persistent else EXIT['busy']
		if persistent and not home.persistent_enabled:
			print('crucci: --persistent needs "persistent": {"enabled": true} in config.json')
			home.halt('persistent_not_enabled')
			return EXIT['config']
		if not persistent and home.persistent_enabled:
			home.log('persistent_config_in_smoke')	# a smoke run by hand keeps its time limit
		if persistent:
			d = start_delay(home, now)
			if d:
				home.log('start_backoff', seconds=round(d))
				if wait(d):
					return _stopped(home, term, mode)

		backoff = Backoff()
		while True:
			tok, rc = token_fn(home.cfg)
			if tok:
				break
			home.log('no_token', rc=rc, mode=mode)
			if not persistent:
				print('crucci: no token in the Keychain item; nothing started')
				return EXIT['no_token']
			if wait(backoff.next()):	# the login Keychain may still be locked
				return _stopped(home, term, mode)
		dc = discord_cls(tok, home.cfg)
		del tok

		backoff.reset()
		while True:
			r = preflight(dc, home)
			if r == 'ok':
				break
			if r in ('auth', 'mismatch'):
				print('crucci: preflight failed (%s); see the log' % r)
				if persistent:
					home.halt('preflight_' + r)
					return EXIT['fatal']
				return EXIT['preflight']
			if not persistent:
				print('crucci: preflight failed (no network or Discord unavailable); see the log')
				return EXIT['preflight']
			if wait(backoff.next()):	# the network may not be up yet
				return _stopped(home, term, mode)

		if gateway_fn is None:
			import importlib.util
			if importlib.util.find_spec('websockets') is None:
				print('crucci: the websockets package is missing')
				if persistent:
					home.halt('dependency')
				return EXIT['config']
			gateway_fn = lambda *a: asyncio.run(gateway(*a))	# noqa: E731
		# the #general monitor (general_monitor.py): None unless config.json enables it. A refusal starts nothing (a
		# persistent run writes HALT); Discord out of reach (no network, 429, 5xx) is retried with the same backoff
		import general_monitor	# here: it imports this module
		backoff.reset()
		while True:
			try:
				monitor = general_monitor.setup(home, dc, bridge_factory=lambda: bridge_cls(node=home.cfg.get('node', 'node'),
					args=('--monitor',)))
				break
			except general_monitor.Transient as e:
				home.log('general_unreachable', step=str(e), mode=mode)
				if not persistent:
					print('crucci: Discord did not answer the #general monitor checks; nothing started')
					return EXIT['preflight']
				if wait(backoff.next()):
					return _stopped(home, term, mode)
			except general_monitor.Refused as e:
				print('crucci: the #general monitor refused to start (%s); nothing started' % e)
				home.log('general_refused', why=str(e))
				if persistent:
					home.halt('general_' + str(e))
				return EXIT['fatal'] if persistent else EXIT['preflight']
			except (OSError, RuntimeError, ValueError) as e:
				home.log('bridge_fail', kind=type(e).__name__, part='general')
				if persistent:
					home.halt('bridge')
				return EXIT['fatal']
		try:
			bridge = bridge_cls(node=home.cfg.get('node', 'node'))
		except (OSError, RuntimeError, ValueError) as e:
			if monitor:
				monitor.bridge.close()
			home.log('bridge_fail', kind=type(e).__name__)
			print('crucci: the engine bridge did not start; see the log')
			if persistent:
				home.halt('bridge')
			return EXIT['fatal']
		crucci = Crucci(home, bridge)
		fd = os.open(home.file('crucci.pid'), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
		with os.fdopen(fd, 'w') as f:
			f.write(str(os.getpid()))
		if persistent:
			deadline = float('inf')	# no time limit; max_runtime_s and cutoff_epoch are for smoke runs
			if home.cfg.get('max_runtime_s') or home.cfg.get('cutoff_epoch'):
				home.log('timers_ignored', mode=mode)
		else:
			deadline = now() + float(home.cfg.get('max_runtime_s', 14400))
			if home.cfg.get('cutoff_epoch'):
				deadline = min(deadline, float(home.cfg['cutoff_epoch']))
		home.log('start', mode=mode, deadline=None if persistent else round(deadline), faq=bridge.info.get('faq_version'),
			knowledge=bridge.info.get('knowledge_version'), engine=bridge.info.get('engine_rev', '')[:9])

		def should_stop():
			return term.is_set() or home.stopped() or home.halted() or now() >= deadline

		house = {'triage': now(), 'bridge': now()}

		def tick():
			# between messages: triage retention hourly, a fresh engine daily in a persistent run
			t = now()
			if t - house['triage'] >= 3600:
				house['triage'] = t
				crucci.triage.housekeeping()
			if persistent and t - house['bridge'] >= home.bridge_recycle_s:
				house['bridge'] = t
				try:
					bridge.recycle()
					if monitor:
						monitor.bridge.recycle()
					home.log('bridge_recycled')
				except (OSError, RuntimeError, ValueError) as e:
					home.log('bridge_recycle_fail', kind=type(e).__name__)	# ask() restarts it, or says BRIDGE_DOWN

		backoff.reset()
		try:
			while not should_stop():
				try:
					res = gateway_fn(dc, home, crucci, should_stop, tick, *((monitor,) if monitor else ()))
				except Exception as e:
					code = close_code(e)
					res = 'fatal_close' if code in FATAL_CLOSE else 'error'
					home.log('gateway_error', kind=type(e).__name__, code=code)
				if res in ('fatal', 'fatal_close'):
					if persistent:
						home.halt('gateway_' + ('identity' if res == 'fatal' else 'close'))
					return EXIT['fatal']
				if res == 'stop':
					break
				if res == 'ready_reconnect':
					backoff.reset()	# a session that got READY: the network is fine, reconnect soon
				if wait(backoff.next()):
					break
		finally:
			bridge.close()
			if monitor:
				monitor.bridge.close()
			home.log('stopped', mode=mode, why=_why(home, term, now() >= deadline))
		return EXIT['ok']
	finally:
		os.close(lock)


def _why(home, term, cutoff):
	return 'signal' if term.is_set() else 'stop_file' if home.stopped() else 'halt' if home.halted() else \
		'cutoff' if cutoff else 'exit'


def _stopped(home, term, mode):
	home.log('stopped', mode=mode, why=_why(home, term, False))
	return EXIT['ok']


def main(argv=None):
	argv = sys.argv[1:] if argv is None else argv
	if any(a != '--persistent' for a in argv):
		print('usage: crucci_live.py [--persistent]')
		return EXIT['usage']
	persistent = '--persistent' in argv
	path = os.environ.get('CRUCCI_HOME')
	if not path or not os.path.isabs(path):
		print('crucci: set CRUCCI_HOME to the local data directory (an absolute path)')
		return EXIT['config']
	try:
		home = Home(path)
	except (OSError, ValueError) as e:
		print('crucci: cannot read config.json in CRUCCI_HOME (%s)' % type(e).__name__)
		return EXIT['config']
	# a signal ends the run and writes nothing: logout, shutdown and launchctl never turn into an intentional stop
	term = threading.Event()
	for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
		signal.signal(sig, lambda *a: term.set())
	try:
		return run(home, persistent, term)
	except Exception as e:
		if not persistent:
			raise
		# no traceback (it could hold data): the kind only; the LaunchAgent restarts on this code
		home.log('crash', kind=type(e).__name__)
		return EXIT['crash']


if __name__ == '__main__':
	sys.exit(main())
