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
Stop: touch $CRUCCI_HOME/STOP (or SIGTERM). It also stops at max_runtime_s after start and at cutoff_epoch.
"""
import asyncio
import hashlib
import hmac
import json
import os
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
ALLOWED_HOSTS = ('tinker.wc8mi.net', 'github.com', 'radiofoundry.org')
MAX_REPLY = 1900
INVISIBLE = re.compile('[\u0000-\u0008\u000B\u000C\u000E-\u001F\u007F-\u009F­​-‏‪-‮'
	'⁠-⁤⁦-⁩﻿￹-￻]')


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

	def file(self, name):
		return os.path.join(self.path, name)

	def log(self, event, **kw):
		# metadata only: never message text, never the token
		line = json.dumps({'t': round(time.time(), 3), 'event': event, **kw}, ensure_ascii=True)
		fd = os.open(self.log_path, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
		with os.fdopen(fd, 'a') as f:
			f.write(line + '\n')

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


def token_from_keychain(cfg):
	r = subprocess.run(['security', 'find-generic-password', '-s', cfg['keychain_service'], '-a',
		cfg['keychain_account'], '-w'], capture_output=True, text=True)
	tok = r.stdout.strip() if r.returncode == 0 else ''
	return tok or None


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

	CASE_KEYS = ('case_id', 'kind', 'reasons', 'radio', 'firmware', 'hw_rev', 'symptom', 'mode', 'excerpt', 'user_ref')

	def __init__(self, path):
		self.path = path
		self.lock = threading.Lock()
		try:
			with open(path, encoding='utf-8') as f:
				self.data = json.load(f)
		except FileNotFoundError:
			self.data = {}
		# every case of a live test is synthetic: the test prompts of a supervised run, never real support traffic
		self.data.update(schema='crucci-triage/1', synthetic=True, source='live-test',
			note='Test data from a supervised live test. Never feed it into a real briefing, digest or statistics.')
		self.data.setdefault('cases', {})

	def add(self, case, action, faq_version):
		if not isinstance(case, dict) or not re.fullmatch(r'c-[0-9a-f]{12}', str(case.get('case_id', ''))):
			return None
		with self.lock:
			now = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())
			cases = self.data['cases']
			key = None
			for cid, c in cases.items():
				if c.get('user_ref') == case.get('user_ref') and c.get('sig') == case.get('sig') and case.get('sig'):
					key = cid
					break
			if key is None and case['case_id'] in cases:
				key = case['case_id']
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
			tmp = self.path + '.tmp'
			fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
			with os.fdopen(fd, 'w', encoding='utf-8') as f:
				json.dump(self.data, f, indent=1, ensure_ascii=True)
			os.replace(tmp, self.path)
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
		self.triage = Triage(home.triage_path)

	def decide(self, d):
		"""Return (reply text or None, log fields)."""
		text, why = self.gate.check(d)
		if text is None:
			return None, {'reason': why}
		mid = d.get('id')
		cmd = command(text)
		if cmd == 'ping':
			return 'pong', {'reason': 'cmd_ping', 'action': 'reply'}
		if cmd == 'help':
			r = self.bridge.ask({'op': 'help'})
		else:
			atts = [{'ext': os.path.splitext(str(a.get('filename', '')))[1][1:9], 'size': a.get('size', 0)}
				for a in d.get('attachments') or [] if isinstance(a, dict)]
			r = self.bridge.ask({'op': 'msg', 'id': str(mid), 'user': user_ref(self.key, d['author']['id']), 'text': text,
				'now_ms': self.now_ms(), 'attachments': atts, 'sticker': bool(d.get('sticker_items'))})
		info = {'reason': r.get('reason'), 'action': r.get('action'), 'entry': r.get('entry'),
			'faq': self.bridge.info.get('faq_version') if self.bridge.info else None}
		if r.get('case'):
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


def preflight(dc, home):
	c = home.cfg
	st, me = dc.req('GET', '/users/@me')
	if st != 200 or not isinstance(me, dict) or me.get('id') != c['bot_id'] or not me.get('bot'):
		home.log('preflight_fail', step='identity', status=st)
		return False
	st, ch = dc.req('GET', '/channels/%s' % c['channel_id'])
	if st != 200 or not isinstance(ch, dict) or ch.get('guild_id') != c['guild_id'] or ch.get('type') != 0:
		home.log('preflight_fail', step='channel', status=st)
		return False
	home.log('preflight_ok')
	return True


async def gateway(dc, home, crucci, deadline, monitor=None):
	import websockets
	c = home.cfg
	gch = monitor.g['channel_id'] if monitor else None
	async with websockets.connect(GATEWAY, max_size=2 ** 22) as ws:
		hello = json.loads(await ws.recv())
		interval = hello['d']['heartbeat_interval'] / 1000.0
		seq = {'s': None}
		acked = {'v': True}

		async def beat():
			while True:
				await asyncio.sleep(interval)
				if not acked['v']:
					await ws.close(4000)
					return
				acked['v'] = False
				await ws.send(json.dumps({'op': 1, 'd': seq['s']}))

		hb = asyncio.create_task(beat())
		intents = INTENTS | (monitor.intents if monitor else 0)
		await ws.send(json.dumps({'op': 2, 'd': {'token': dc._token, 'intents': intents,
			'properties': {'os': 'darwin', 'browser': 'crucci-live-test', 'device': 'crucci-live-test'}}}))
		ready = False
		try:
			while time.time() < deadline and not home.stopped():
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
					return 'reconnect'
				elif t == 'READY':
					uid = (d.get('user') or {}).get('id')
					gids = [g.get('id') for g in d.get('guilds') or []]
					if uid != c['bot_id'] or c['guild_id'] not in gids:
						home.log('ready_mismatch', user_ok=uid == c['bot_id'], guild_ok=c['guild_id'] in gids)
						return 'fatal'
					ready = True
					home.log('ready', guilds=len(gids), faq=crucci.bridge.info.get('faq_version'),
						knowledge=crucci.bridge.info.get('knowledge_version'), engine=crucci.bridge.info.get('engine_rev', '')[:9])
				elif monitor and ready and t == 'GUILD_CREATE' and (d or {}).get('id') == c['guild_id']:
					monitor.verify_owner((d or {}).get('owner_id'))
				elif monitor and ready and isinstance(d, dict) and d.get('channel_id') == gch and t in GENERAL_EVENTS:
					# the #general monitor: silent intake, and a reply only on the owner's fresh pushpin
					if t == 'MESSAGE_CREATE':
						await asyncio.to_thread(monitor.intake, d)
					elif t == 'MESSAGE_UPDATE':
						await asyncio.to_thread(monitor.on_update, d)
					elif t == 'MESSAGE_DELETE':
						await asyncio.to_thread(monitor.on_delete, d)
					elif t == 'MESSAGE_REACTION_ADD':
						await asyncio.to_thread(monitor.handle_pin, d, monitor.api)
					elif t == 'MESSAGE_REACTION_REMOVE':
						await asyncio.to_thread(monitor.on_reaction_remove, d)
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


def main():
	home = Home(os.environ.get('CRUCCI_HOME') or sys.exit('crucci: set CRUCCI_HOME to the local data directory'))
	lock = os.open(home.file('crucci.lock'), os.O_WRONLY | os.O_CREAT, 0o600)
	import fcntl
	try:
		fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
	except OSError:
		print('crucci: already running')
		return 1
	if home.stopped():
		print('crucci: STOP file present; remove it to start')
		return 1
	tok = token_from_keychain(home.cfg)
	if not tok:
		print('crucci: no token in the Keychain item; nothing started')
		home.log('no_token')
		return 2
	dc = Discord(tok, home.cfg)
	del tok
	if not preflight(dc, home):
		print('crucci: preflight failed (identity, guild or channel mismatch); see the log')
		return 3
	import general_monitor	# here: it imports this module
	try:
		monitor = general_monitor.setup(home, dc)
	except general_monitor.Refused as e:
		print('crucci: the #general monitor refused to start (%s); nothing started' % e)
		home.log('general_refused', why=str(e))
		return 3
	bridge = Bridge(node=home.cfg.get('node', 'node'))
	crucci = Crucci(home, bridge)
	with open(home.file('crucci.pid'), 'w') as f:
		f.write(str(os.getpid()))
	deadline = time.time() + float(home.cfg.get('max_runtime_s', 14400))
	if home.cfg.get('cutoff_epoch'):
		deadline = min(deadline, float(home.cfg['cutoff_epoch']))
	home.log('start', deadline=round(deadline), faq=bridge.info.get('faq_version'),
		knowledge=bridge.info.get('knowledge_version'), engine=bridge.info.get('engine_rev', '')[:9])
	signal.signal(signal.SIGTERM, lambda *a: open(home.stop_path, 'a').close())
	backoff = 5
	try:
		while time.time() < deadline and not home.stopped():
			try:
				res = asyncio.run(gateway(dc, home, crucci, deadline, monitor))
			except Exception as e:
				res = 'error'
				home.log('gateway_error', kind=type(e).__name__)
			if res == 'fatal':
				return 4
			if res == 'stop':
				break
			time.sleep(backoff)
			backoff = min(backoff * 2, 300)
	finally:
		bridge.close()
		if monitor:
			monitor.bridge.close()
		home.log('stopped', why='stop_file' if home.stopped() else 'cutoff' if time.time() >= deadline else 'exit')
	return 0


if __name__ == '__main__':
	sys.exit(main())
