#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Crucci's #general monitor: watch one channel silently, queue what needs a person, reply only on the owner's pushpin.

Off unless $CRUCCI_HOME/config.json has a "general" block with "enabled": true and the exact guild, channel, bot and
owner ids. "mode": "rehearsal" runs the same handler on the private test channel (its channel_id is the top-level
one) with synthetic records, takes only questions that do not mention the bot, and turns that channel's mention replies
off for the run. "mode": "general" (the default) refuses the test channel. Fail-closed at every step:

- Start: the guild's owner_id (REST, then the gateway's GUILD_CREATE) must be the configured owner, the channel must be
  a text channel of the guild, the bot must hold no moderation or admin permission, and the local files must carry the
  flags this monitor wrote. Any mismatch stops the start, or turns the monitor off while it runs.
- Intake: only a new message (created after this run enabled the monitor) by a person, in the channel itself (never a
  thread, a DM, a bot, a webhook or the bot itself). The engine classifies it (no AI); the monitor never replies at
  intake, even to a mention. It keeps a keyed MAC of the text, never the text.
- Queue (local, 0600, bounded): radio issues, duplicates, unanswered questions, would-be answers and suspicious input,
  with the engine's redacted excerpt only. Live and synthetic records live in separate files that refuse each other.
- Reply: only when the guild owner adds a fresh Unicode pushpin reaction (U+1F4CC) to that exact message while the
  monitor runs. A channel pin, another emoji, a custom emoji named like it, a super reaction, a reaction by anyone else
  or one seen before this run does nothing. Right before the send the monitor fetches the guild, the message and the
  pushpin reactors again and skips a message that was edited, removed or unpinned. It sends only a checked FAQ answer or
  a fixed clarification, with no mentions and no embeds, writes the send ahead to disk and never retries, so a restart or
  a replayed event cannot send twice. Everything else abstains and is flagged in the private queue.

The review triage (crucible-triage --watch) also acts on the owner's pushpin in #general and keeps human approvals in
its own SQLite state. In general mode that state is required ("triage_state": absolute paths), read only, and a
message it knows, a done or close mark by the bot, or unreadable state means the monitor stays out.

Human fields (a record's "human" object, written by a maintainer) are never overwritten. A "hold", "no_reply" or
"handled" decision blocks the reply; an unknown decision is a conflict and blocks it too.

    python3 general_monitor.py briefing [--synthetic]      counts, flags and record ids; no message text
    python3 general_monitor.py replay --synthetic FILE      synthetic messages (JSON lines) into the synthetic queue
"""
import hashlib
import hmac
import json
import os
import re
import sqlite3
import sys
import time
import urllib.parse

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import crucci_live as cl  # noqa: E402

PUSHPIN = '\U0001F4CC'
# GUILDS (owner_id in GUILD_CREATE), GUILD_MESSAGES, GUILD_MESSAGE_REACTIONS, MESSAGE_CONTENT (privileged: the
# monitor reads messages that do not mention it). No DIRECT_MESSAGES, no GUILD_MEMBERS, no presence.
INTENTS = (1 << 0) | (1 << 9) | (1 << 10) | (1 << 15)
DISCORD_EPOCH_MS = 1420070400000
# permissions the bot must not hold: it needs View Channel, Send Messages and Read Message History, nothing more
FORBIDDEN_PERMS = {
	'ADMINISTRATOR': 1 << 3, 'KICK_MEMBERS': 1 << 1, 'BAN_MEMBERS': 1 << 2, 'MANAGE_CHANNELS': 1 << 4,
	'MANAGE_GUILD': 1 << 5, 'MANAGE_MESSAGES': 1 << 13, 'MENTION_EVERYONE': 1 << 17, 'MANAGE_ROLES': 1 << 28,
	'MANAGE_WEBHOOKS': 1 << 29, 'MODERATE_MEMBERS': 1 << 40,
}
ID_RE = re.compile(r'[1-9]\d{16,19}')
SENDABLE = ('MATCH', 'CLARIFY_ONE', 'CLARIFY_REPORT', 'COMPAT_TWO_RADIOS')
HUMAN_BLOCK = ('hold', 'no_reply', 'handled')
HUMAN_KNOWN = HUMAN_BLOCK + ('approve',)
CASE_ID_RE = re.compile(r'\bc-[0-9a-f]{12}\b')
MENTION_TOKENS = re.compile(r'<(?:@[!&]?|#)\d+>')
SCHEMA = 'crucci-general/1'


class Refused(Exception):
	"""A start check failed. The message is a reason code, never data from Discord."""


class Transient(Exception):
	"""A start check could not ask Discord (no network, 429, 5xx). Not a refusal: the caller retries with backoff."""


def transient_status(st):
	return st == 0 or st == 429 or st >= 500


def snowflake_ms(sid):
	try:
		return (int(sid) >> 22) + DISCORD_EPOCH_MS
	except (TypeError, ValueError):
		return 0


def general_config(cfg):
	"""The "general" block, checked, or None when the monitor is not enabled. Exact ids only."""
	g = cfg.get('general')
	if g is None or g.get('enabled') is not True:
		return None
	for k in ('guild_id', 'channel_id', 'bot_id', 'owner_id'):
		if not ID_RE.fullmatch(str(g.get(k, ''))):
			raise Refused('config_%s' % k)
	if g['guild_id'] != cfg.get('guild_id') or g['bot_id'] != cfg.get('bot_id') or g['owner_id'] == g['bot_id']:
		raise Refused('config_mismatch')
	mode = g.get('mode', 'general')
	if mode not in ('general', 'rehearsal'):
		raise Refused('config_mode')
	# rehearsal: the same handler on the private test channel only, with synthetic records; general: never that channel
	if (g['channel_id'] == cfg.get('channel_id')) != (mode == 'rehearsal'):
		raise Refused('config_mismatch')
	ts = g.get('triage_state', [])
	if isinstance(ts, str):
		ts = [ts]
	if not isinstance(ts, list) or not all(isinstance(p, str) and os.path.isabs(p) for p in ts):
		raise Refused('config_triage_state')
	# #general is also watched by the review triage (crucible-triage --watch): the monitor must see its state there
	if mode == 'general' and not ts:
		raise Refused('config_triage_state')
	out = dict(g)
	out['mode'] = mode
	out['triage_state'] = ts
	out.setdefault('pin_window_s', 6 * 3600)
	out.setdefault('max_records', 500)
	out.setdefault('retention_s', 7 * 86400)
	out.setdefault('sends_per_hour', 6)
	out.setdefault('sends_per_day', 30)
	return out


def check_triage_flags(home):
	"""The live test's triage file holds synthetic test prompts. If it says otherwise, someone mixed data: stop."""
	try:
		with open(home.triage_path, encoding='utf-8') as f:
			t = json.load(f)
	except FileNotFoundError:
		return
	except ValueError:
		raise Refused('triage_unreadable')
	if t.get('synthetic') is not True or t.get('source') != 'live-test':
		raise Refused('triage_flags')
	for c in (t.get('cases') or {}).values():
		if c.get('synthetic') is not True or c.get('source') != 'live-test':
			raise Refused('triage_record_flags')


class TriageState:
	"""The review triage's state (crucible-triage, SQLite), read only. A message it knows in any state (flagged,
	previewed, started, published or closed) belongs to that flow and its human approvals: the monitor stays out.
	Unreadable state is a conflict too."""

	def __init__(self, paths):
		self.paths = list(paths)

	def conflict(self, message_id):
		for p in self.paths:
			if not os.path.exists(p):
				return 'triage_state_missing'
			try:
				con = sqlite3.connect('file:%s?mode=ro' % urllib.parse.quote(p), uri=True, timeout=2)
				try:
					row = con.execute('SELECT 1 FROM triage WHERE message_id=?', (str(message_id),)).fetchone()
				finally:
					con.close()
			except sqlite3.Error:
				return 'triage_state_unreadable'
			if row:
				return 'triage_conflict'
		return None


# what the monitor needs in its channel: View Channel, Send Messages, Read Message History
NEEDED_PERMS = (1 << 10) | (1 << 11) | (1 << 16)
ALL_PERMS = (1 << 53) - 1


def bot_permissions(guild, member, channel=None, bot_id=None):
	"""The bot's permissions as Discord computes them: the guild base from @everyone and its roles, then, for a channel,
	the overwrites in order (@everyone deny and allow, the roles' denies and allows, the member's own). An overwrite can
	grant MANAGE_MESSAGES or MENTION_EVERYONE in one channel, so the channel's value is the one that counts."""
	def num(x):
		try:
			return int(x or 0)
		except (TypeError, ValueError):
			return 0
	roles = {r.get('id'): num(r.get('permissions')) for r in guild.get('roles') or [] if isinstance(r, dict)}
	gid = guild.get('id')
	mine = [rid for rid in member.get('roles') or [] if rid != gid]
	p = roles.get(gid, 0)
	for rid in mine:
		p |= roles.get(rid, 0)
	if p & FORBIDDEN_PERMS['ADMINISTRATOR']:
		return ALL_PERMS
	if channel is None:
		return p
	ow = {}
	for o in channel.get('permission_overwrites') or []:
		if isinstance(o, dict):
			ow[(str(o.get('type')), o.get('id'))] = (num(o.get('allow')), num(o.get('deny')))
	# type 0 is a role (also @everyone, whose id is the guild's), type 1 a member
	a, d = ow.get(('0', gid), (0, 0))
	p = (p & ~d) | a
	ra = rd = 0
	for rid in mine:
		a, d = ow.get(('0', rid), (0, 0))
		ra |= a
		rd |= d
	p = (p & ~rd) | ra
	a, d = ow.get(('1', bot_id), (0, 0))
	return (p & ~d) | a


def permission_problem(guild, member, channel, bot_id):
	"""None, or a reason code: a forbidden right in the guild or in the channel, or a right the monitor needs missing."""
	g = bot_permissions(guild, member)
	c = bot_permissions(guild, member, channel, bot_id)
	if any((g | c) & b for b in FORBIDDEN_PERMS.values()):
		return 'bot_permissions'
	if c & NEEDED_PERMS != NEEDED_PERMS:
		return 'bot_missing_permissions'
	return None


class Queue:
	"""The private queue. One file per source: 'live' (real #general traffic) or 'synthetic' (offline runs). A file
	whose flags name the other source is refused, never merged."""

	def __init__(self, home, source, key, max_records=500, retention_s=7 * 86400, pin_window_s=6 * 3600,
			now=time.time):
		if source not in ('live', 'synthetic'):
			raise ValueError(source)
		self.source, self.key, self.now = source, key, now
		self.max_records, self.retention_s, self.pin_window_s = max_records, retention_s, pin_window_s
		d = os.path.join(home.path, 'general')
		os.makedirs(d, mode=0o700, exist_ok=True)
		self.path = os.path.join(d, '%s.json' % source)
		self.broken = None	# a reason code once a save found the file unreadable: the queue writes nothing more
		self.data = self._read() or {}
		if self.data:
			if self.data.get('schema') != SCHEMA or self.data.get('source') != source or \
					self.data.get('synthetic') is not (source == 'synthetic'):
				raise Refused('queue_flags')
			for r in self.data.get('records', {}).values():
				if r.get('source') != source or r.get('synthetic') is not (source == 'synthetic'):
					raise Refused('queue_record_flags')
		self.data.update(schema=SCHEMA, source=source, synthetic=source == 'synthetic',
			note='Private. Redacted excerpts and keyed references only. Never post, never commit.' +
			(' Synthetic test data: never feed it into a briefing of real traffic.' if source == 'synthetic' else ''))
		self.data.setdefault('records', {})
		self.data.setdefault('replied', {})
		self.data.setdefault('sends', [])
		self.data.setdefault('answered', {})	# one person's same question: answered once (keyed MAC of person and text)
		# a send written ahead but never confirmed: it may have gone out. Never retried.
		for r in self.data['records'].values():
			if r.get('status') == 'sending':
				r['status'] = 'uncertain'
				self.flag(r, 'send_unconfirmed')

	@property
	def records(self):
		return self.data['records']

	def _read(self):
		try:
			with open(self.path, encoding='utf-8') as f:
				return json.load(f)
		except FileNotFoundError:
			return None
		except ValueError:
			raise Refused('queue_unreadable')

	def mac(self, s):
		return hmac.new(self.key, s.encode('utf-8'), hashlib.sha256).hexdigest()[:24]

	def rec_id(self, message_id):
		return 'g-' + self.mac('message|' + str(message_id))[:12]

	@staticmethod
	def flag(r, f):
		if f not in r.setdefault('flags', []):
			r['flags'].append(f)

	def prune(self, room=0):
		t = self.now()
		recs = self.records
		for rid in [k for k, r in recs.items() if not r.get('human') and t - r['created_ms'] / 1000 > self.retention_s]:
			del recs[rid]
		# a record past the pin window can never be sent again, so its ledger line is no longer needed
		self.data['replied'] = {k: v for k, v in self.data['replied'].items() if t - v < self.pin_window_s + 86400}
		self.data['answered'] = {k: v for k, v in self.data['answered'].items() if t - v < self.retention_s}
		self.data['sends'] = [s for s in self.data['sends'] if t - s < 86400]
		over = len(recs) - (self.max_records - room)
		if over > 0:
			# only records that can never be sent again and carry no human field
			done = sorted((k for k, r in recs.items() if not r.get('human') and r['status'] not in ('queued', 'sending')),
				key=lambda k: recs[k]['created_ms'])
			for rid in done[:over]:
				del recs[rid]

	def full(self):
		return len(self.records) >= self.max_records

	def save(self):
		"""True when the queue is on disk. False, for good, when the file on disk became unreadable or names another
		source (someone edited it badly, or mixed files): the file and its human fields stay as they are."""
		if self.broken:
			return False
		# a maintainer may edit "human" while the monitor runs: the copy on disk wins for those fields
		try:
			disk = self._read() or {}
			if disk and (disk.get('source') != self.source or not isinstance(disk.get('records', {}), dict)):
				raise Refused('queue_flags')
		except Refused as e:
			self.broken = str(e)
			return False
		for rid, r in (disk.get('records') or {}).items():
			if rid in self.records and isinstance(r, dict) and 'human' in r:
				self.records[rid]['human'] = r['human']
		self.prune()
		tmp = self.path + '.tmp'
		try:
			fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
			with os.fdopen(fd, 'w', encoding='utf-8') as f:
				json.dump(self.data, f, indent=1, ensure_ascii=True, sort_keys=True)
				f.flush()
				os.fsync(f.fileno())
			os.replace(tmp, self.path)
		except OSError:
			self.broken = 'queue_write'
			return False
		return True


class Permit:
	"""Made only by Monitor.approve after every check passed. post() refuses anything else."""
	__slots__ = ('rec_id', 'message_id', 'text', 'nonce', '_ok')

	def __init__(self, rec_id, message_id, text, nonce):
		self.rec_id, self.message_id, self.text, self.nonce = rec_id, message_id, text, nonce
		self._ok = True


class Api:
	"""The REST calls the monitor makes: reads for the re-check and one reply. Nothing else."""

	def __init__(self, dc, gcfg):
		self.dc, self.g = dc, gcfg

	def guild(self):
		return self.dc.req('GET', '/guilds/%s' % self.g['guild_id'])

	def member(self, uid):
		return self.dc.req('GET', '/guilds/%s/members/%s' % (self.g['guild_id'], uid))

	def channel(self):
		return self.dc.req('GET', '/channels/%s' % self.g['channel_id'])

	def message(self, mid):
		return self.dc.req('GET', '/channels/%s/messages/%s' % (self.g['channel_id'], mid))

	def pin_reactors(self, mid):
		"""Ids of the users who reacted with the Unicode pushpin, all pages (at most 1,000)."""
		ids, after = [], None
		for _ in range(10):
			q = '?limit=100' + ('&after=%s' % after if after else '')
			st, j = self.dc.req('GET', '/channels/%s/messages/%s/reactions/%s%s' % (self.g['channel_id'], mid,
				urllib.parse.quote(PUSHPIN), q))
			if st != 200 or not isinstance(j, list):
				return None
			ids += [str(u.get('id')) for u in j if isinstance(u, dict)]
			if len(j) < 100:
				return ids
			after = j[-1].get('id')
		return ids

	LOCAL_REFUSAL = -1	# post() refused before any request: certainly not sent

	def post(self, permit):
		if not isinstance(permit, Permit) or not getattr(permit, '_ok', False) or cl.safe_reply(permit.text):
			return self.LOCAL_REFUSAL, None
		ch = self.g['channel_id']
		body = {'content': permit.text, 'flags': 4, 'nonce': permit.nonce, 'enforce_nonce': True,
			'allowed_mentions': {'parse': [], 'replied_user': False},
			'message_reference': {'message_id': permit.message_id, 'channel_id': ch, 'guild_id': self.g['guild_id'],
				'fail_if_not_exists': True}}
		permit._ok = False	# one permit, one try
		return self.dc.req('POST', '/channels/%s/messages' % ch, body)


def _read(call, what):
	st, j = call()
	if transient_status(st):
		raise Transient(what)
	if st != 200 or not isinstance(j, dict):
		raise Refused(what)
	return j


def start_checks(api, gcfg):
	"""Before the gateway connects: owner, channel, permissions (with the channel's overwrites). Raises Refused with a
	reason code, or Transient when Discord could not be asked."""
	guild = _read(api.guild, 'guild_read')
	if guild.get('id') != gcfg['guild_id']:
		raise Refused('guild_read')
	if str(guild.get('owner_id')) != gcfg['owner_id']:
		raise Refused('owner_mismatch')
	ch = _read(api.channel, 'channel')
	if ch.get('guild_id') != gcfg['guild_id'] or ch.get('type') != 0 or ch.get('id', gcfg['channel_id']) != gcfg['channel_id']:
		raise Refused('channel')
	me = _read(lambda: api.member(gcfg['bot_id']), 'bot_member')
	bad = permission_problem(guild, me, ch, gcfg['bot_id'])
	if bad:
		raise Refused(bad)
	return True


class Monitor:
	def __init__(self, home, gcfg, bridge, queue, knowledge=None, now=time.time):
		self.home, self.g, self.bridge, self.q, self.now = home, gcfg, bridge, queue, now
		self.active = True
		self.owner_ok = False
		self.intents = INTENTS
		self.api = None
		self.enabled_ms = int(now() * 1000)
		self.counts = {}
		if knowledge is None:
			with open(os.path.join(HERE, 'knowledge.json'), encoding='utf-8') as f:
				knowledge = json.load(f)
		k = knowledge
		t = k['templates']
		self.clarify = {t[n] + '\n\n' + t['footer'] for n in ('clarify_one', 'clarify_report')}
		self.bot_mention = re.compile(r'<@!?%s>' % re.escape(gcfg['bot_id']))
		self.triage = TriageState(gcfg.get('triage_state') or [])
		self.done_emoji = tuple(gcfg.get('triage_emoji', ('\u2705', '\U0001F3C1')))	# the review flow's done and close

	def log(self, event, **kw):
		self.home.log('general_' + event, **kw)

	def off(self, why):
		if self.active:
			self.log('off', why=why)
		self.active = False

	def verify_owner(self, owner_id):
		"""Every owner_id the monitor sees (REST at start, GUILD_CREATE, the re-check) must be the configured one."""
		ok = str(owner_id) == self.g['owner_id']
		if not ok:
			self.off('owner_mismatch')
		self.owner_ok = ok and self.active
		return ok

	def save(self):
		"""Every monitor write goes through here: a queue that cannot be saved turns the monitor off (fail closed, no
		exception into the gateway loop, so no reconnect loop). The mention replies of the test channel go on."""
		if self.q.save():
			return True
		self.off('queue_' + str(self.q.broken))
		return False

	def group(self, r):
		"""One person's same question: the key under which it is answered at most once."""
		return self.q.mac('group|%s|%s' % (r.get('user_ref'), r.get('sig'))) if r.get('sig') else None

	def _count(self, why):
		self.counts[why] = self.counts.get(why, 0) + 1
		return why

	# ---- intake ----

	def gate(self, d):
		if not self.active:
			return 'off'
		if not isinstance(d, dict):
			return 'bad'
		if d.get('guild_id') != self.g['guild_id']:
			return 'guild'
		if d.get('channel_id') != self.g['channel_id']:
			return 'channel'	# a thread has its own channel id
		if d.get('webhook_id') or d.get('application_id') or d.get('interaction') or d.get('interaction_metadata'):
			return 'webhook'
		a = d.get('author') or {}
		if a.get('bot') or a.get('system') or not ID_RE.fullmatch(str(a.get('id', ''))) or a.get('id') == self.g['bot_id']:
			return 'author'
		if d.get('type', 0) not in (0, 19):
			return 'type'	# a pin notice (6), a thread start (18) and every system message
		if d.get('message_snapshots') or (d.get('flags', 0) & (1 << 14)):
			return 'type'	# a forward or a voice message
		if self.g['mode'] == 'rehearsal' and (self.bot_mention.search(d.get('content') or '') or
				any((m or {}).get('id') == self.g['bot_id'] for m in d.get('mentions') or [])):
			return 'mention'	# the rehearsal takes only a question that does not mention the bot
		mid = str(d.get('id', ''))
		if not ID_RE.fullmatch(mid) or snowflake_ms(mid) < self.enabled_ms:
			return 'old'	# no backfill: only what was written after this run enabled the monitor
		if self.q.rec_id(mid) in self.q.records:
			return 'dupe'
		if self.q.full():
			self.q.prune(room=1)
			if self.q.full():
				return 'queue_full'
		return None

	def intake(self, d):
		"""Classify one message into the queue. Returns a reason code. Never a reply."""
		why = self.gate(d)
		if why:
			if why not in ('guild', 'channel'):
				self.log('skip', reason=self._count(why))
			return why
		mid, uid = str(d['id']), str(d['author']['id'])
		raw = d.get('content') or ''
		text = MENTION_TOKENS.sub(' ', raw).strip()
		atts = [{'ext': os.path.splitext(str(a.get('filename', '')))[1][1:9], 'size': a.get('size', 0)}
			for a in d.get('attachments') or [] if isinstance(a, dict)]
		user = cl.user_ref(self.q.key, uid)
		r = self.bridge.ask({'op': 'msg', 'id': mid, 'user': user, 'text': text, 'now_ms': snowflake_ms(mid),
			'attachments': atts, 'sticker': bool(d.get('sticker_items'))})
		action, reason = r.get('action'), r.get('reason')
		if action == 'ignore' or action not in ('reply', 'clarify', 'defer', 'isolate'):
			self.log('skip', reason=self._count('engine_ignore'), engine=reason)
			return 'engine_ignore'
		case = r.get('case') or {}
		fields = (r.get('engine') or {}).get('fields') or {}
		# the signature of the words only: a message with no words (an attachment, a sticker, a bare mention) has none,
		# so two of them are never taken for the same question
		words = ' '.join(re.findall(r'\w+', text.lower()))
		sig = self.q.mac('sig|' + words) if words else None
		now = self.now()
		rec = {
			'message_id': mid, 'created_ms': snowflake_ms(mid), 'user_ref': user, 'content_mac': self.q.mac('text|' + raw),
			'action': action, 'reason': reason, 'reasons': sorted(set(r.get('reasons') or [])), 'entry': r.get('entry'),
			'radio': case.get('radio', fields.get('radio')), 'firmware': case.get('firmware', fields.get('firmware')),
			'hw_rev': case.get('hw_rev', fields.get('hw_rev')), 'symptom': case.get('symptom', fields.get('symptom')),
			'mode': case.get('mode', fields.get('mode')), 'case_kind': case.get('kind'),
			# the engine's redacted excerpt; suspicious input keeps none (its defanged form is still the sender's words)
			'excerpt': None if action == 'isolate' else case.get('excerpt'),
			'mention': bool(self.bot_mention.search(raw)), 'sig': sig, 'dup_of': None, 'count': 1, 'flags': [],
			'would_be': None, 'first_seen': now, 'last_seen': now, 'pin': None, 'source': self.q.source,
			'synthetic': self.q.source == 'synthetic',
		}
		# duplicates: every message gets its own record, so the owner can pin the newest one; dup_of points to the
		# first. One person's repeat shares that person's group, which is answered at most once (approve and send).
		first = next((k for k, x in self.q.records.items() if sig and x.get('sig') == sig and not x.get('dup_of') and
			now - x['created_ms'] / 1000 < self.q.retention_s), None) if sig else None
		if first:
			rec['dup_of'] = first
			self.q.records[first]['count'] += 1
			self.q.records[first]['last_seen'] = now
			if self.q.records[first]['user_ref'] == user:
				self.q.flag(rec, 'repeat')
		problem = bool(rec['symptom'] and rec['symptom'] != 'unknown') or reason in ('CLARIFY_REPORT', 'COMPAT_MISMATCH')
		if action == 'isolate':
			rec['category'], rec['status'] = 'suspicious', 'abstained'
			self.q.flag(rec, 'suspicious')
		else:
			rec['category'] = 'radio_issue' if problem else 'would_answer' if reason in SENDABLE else 'unanswered'
			text_out = r.get('text')
			bad = self.check_text(reason, rec['entry'], text_out)
			if bad:
				rec['status'] = 'abstained'
				self.q.flag(rec, bad)
			else:
				rec['status'], rec['would_be'] = 'queued', text_out
		if rec['dup_of']:
			self.q.flag(rec, 'duplicate')
		rid = self.q.rec_id(mid)
		self.q.records[rid] = rec
		self.save()
		self.log('queued', rec=rid, category=rec['category'], status=rec['status'], reason=reason, mention=rec['mention'],
			flags=rec['flags'])
		return 'queued'

	def check_text(self, reason, entry, text):
		"""A reply is a checked FAQ answer or a fixed clarification, and passes the send checks. Else a flag."""
		if reason not in SENDABLE:
			return 'abstain_' + str(reason).lower()
		if not isinstance(text, str):
			return 'abstain_no_text'
		if reason == 'MATCH':
			want = self.bridge.ask({'op': 'faq', 'entry': entry}).get('text') if isinstance(entry, str) else None
			if not want or text != want:
				return 'abstain_faq_unchecked'
		elif text not in self.clarify:
			return 'abstain_clarify_unchecked'
		if cl.safe_reply(text):
			return 'abstain_send_check'
		if CASE_ID_RE.search(text):
			return 'abstain_case_data'
		return None

	# ---- edits, deletes, reactions ----

	def _rec_for(self, d):
		if not self.active or not isinstance(d, dict) or d.get('guild_id') != self.g['guild_id'] or \
				d.get('channel_id') != self.g['channel_id']:
			return None, None
		rid = self.q.rec_id(str(d.get('message_id') or d.get('id') or ''))
		return rid, self.q.records.get(rid)

	def on_update(self, d):
		rid, r = self._rec_for(d)
		if r is None or 'content' not in d and not d.get('edited_timestamp'):
			return None
		if d.get('edited_timestamp') or self.q.mac('text|' + (d.get('content') or '')) != r['content_mac']:
			if r['status'] == 'queued':
				r['status'] = 'skipped'
			self.q.flag(r, 'edited')
			self.save()
			self.log('edited', rec=rid)
			return 'edited'
		return None

	def on_delete(self, d):
		rid, r = self._rec_for(d)
		if r is None:
			return None
		if r['status'] == 'queued':
			r['status'] = 'skipped'
		self.q.flag(r, 'removed')
		r['excerpt'] = None
		self.save()
		self.log('removed', rec=rid)
		return 'removed'

	def reaction_ok(self, d):
		"""A fresh owner pushpin on a queued message, or a reason it is not."""
		if not self.active or not self.owner_ok:
			return 'off'
		if not isinstance(d, dict) or d.get('guild_id') != self.g['guild_id'] or d.get('channel_id') != self.g['channel_id']:
			return 'place'
		if str(d.get('user_id')) != self.g['owner_id']:
			return 'not_owner'
		if ((d.get('member') or {}).get('user') or {}).get('bot'):
			return 'not_owner'
		e = d.get('emoji') or {}
		if e.get('id') is not None or e.get('name') != PUSHPIN or e.get('animated'):
			return 'emoji'
		if d.get('burst') or d.get('type', 0) != 0:
			return 'emoji'
		if str(d.get('message_author_id', '')) == self.g['bot_id']:
			return 'own_message'
		return None

	def on_reaction(self, d):
		"""Returns the record id to approve, or None. The caller then runs approve() and send() off the event loop."""
		why = self.reaction_ok(d)
		if why:
			if why not in ('place',):
				self.log('pin_skip', reason=self._count('pin_' + why))
			return None
		rid, r = self._rec_for(d)
		if r is None:
			self.log('pin_skip', reason=self._count('pin_unknown'))	# an old message, or one never queued
			return None
		r['pin'] = {'at': self.now()}
		self.save()
		return rid

	def on_reaction_remove(self, d):
		rid, r = self._rec_for(d)
		if r is not None and str(d.get('user_id')) == self.g['owner_id'] and (d.get('emoji') or {}).get('name') == PUSHPIN:
			r['pin'] = None
			self.save()

	# ---- the send ----

	def approve(self, rid, api):
		"""Every check, the REST re-check last. Returns (Permit, None) or (None, reason)."""
		r = self.q.records.get(rid)

		def skip(why, final=False):
			if r is not None:
				self.q.flag(r, 'skip_' + why)
				if final and r['status'] == 'queued':
					r['status'] = 'skipped'
				self.save()
			self.log('send_skip', rec=rid, reason=self._count('send_' + why))
			return None, why

		if not self.active or not self.owner_ok:
			return skip('off')
		if r is None:
			return skip('unknown')
		if r['status'] != 'queued' or r.get('category') not in ('would_answer', 'radio_issue') or not r.get('would_be'):
			return skip('not_queued')
		if rid in self.q.data['replied']:
			return skip('replied')
		g = self.group(r)
		if g and g in self.q.data['answered']:
			return skip('repeat_answered', final=True)	# this person's same question already got its reply
		h = r.get('human')
		if h is not None:
			dec = h.get('decision') if isinstance(h, dict) else None
			if dec not in HUMAN_KNOWN:
				return skip('human_conflict')
			if dec in HUMAN_BLOCK:
				return skip('human_' + dec)
		t = self.now()
		pin = r.get('pin') or {}
		if not pin or t - r['created_ms'] / 1000 > self.g['pin_window_s'] or pin.get('at', 0) < r['first_seen']:
			return skip('stale', final=True)
		self.q.data['sends'] = [s for s in self.q.data['sends'] if t - s < 86400]
		if len(self.q.data['sends']) >= self.g['sends_per_day'] or \
				len([s for s in self.q.data['sends'] if t - s < 3600]) >= self.g['sends_per_hour']:
			return skip('rate')
		bad = self.check_text(r['reason'], r.get('entry'), r['would_be'])
		if bad:
			return skip(bad, final=True)
		bad = self.triage.conflict(r['message_id'])
		if bad:
			return skip(bad, final=bad == 'triage_conflict')
		# the re-check, right before the send
		st, guild = api.guild()
		if st != 200 or not isinstance(guild, dict):
			return skip('recheck_guild')
		if not self.verify_owner(guild.get('owner_id')):
			return skip('owner_mismatch')
		# the rights can change while the monitor runs (a role, a channel overwrite): checked again, fail closed
		st, ch = api.channel()
		st2, me = api.member(self.g['bot_id'])
		if st != 200 or st2 != 200 or not isinstance(ch, dict) or not isinstance(me, dict):
			return skip('recheck_permissions')
		bad = permission_problem(guild, me, ch, self.g['bot_id'])
		if bad:
			self.off(bad)
			return skip(bad)
		st, m = api.message(r['message_id'])
		if st == 404:
			r['excerpt'] = None
			return skip('removed', final=True)
		if st != 200 or not isinstance(m, dict) or str(m.get('id')) != r['message_id'] or \
				m.get('channel_id') != self.g['channel_id']:
			return skip('recheck_message')
		a = m.get('author') or {}
		if a.get('bot') or cl.user_ref(self.q.key, str(a.get('id'))) != r['user_ref'] or m.get('webhook_id'):
			return skip('author_changed', final=True)
		if m.get('edited_timestamp') or self.q.mac('text|' + (m.get('content') or '')) != r['content_mac']:
			return skip('edited', final=True)
		for x in m.get('reactions') or []:
			e = x.get('emoji') or {}
			if x.get('me') and e.get('id') is None and e.get('name') in self.done_emoji:
				return skip('triage_done', final=True)	# the review flow already answered or closed it
		reactors = api.pin_reactors(r['message_id'])
		if reactors is None:
			return skip('recheck_reactions')
		if self.g['owner_id'] not in reactors:
			r['pin'] = None
			return skip('unpinned')
		nonce = 'cg' + self.q.mac('nonce|' + rid)[:23]
		return Permit(rid, r['message_id'], r['would_be'], nonce), None

	def send(self, permit, api):
		"""Write ahead, post once, record. Never retried: a lost answer is better than a second one."""
		r = self.q.records.get(permit.rec_id) if isinstance(permit, Permit) else None
		if r is None or r['status'] != 'queued' or permit.rec_id in self.q.data['replied']:
			self.log('send_skip', rec=getattr(permit, 'rec_id', None), reason=self._count('send_not_queued'))
			return False
		g = self.group(r)
		if g and g in self.q.data['answered']:
			self.log('send_skip', rec=permit.rec_id, reason=self._count('send_repeat_answered'))
			return False
		t = self.now()
		r['status'] = 'sending'
		self.q.data['replied'][permit.rec_id] = t
		if g:
			self.q.data['answered'][g] = t
		self.q.data['sends'].append(t)
		if not self.save():
			return False	# no write-ahead on disk, no post
		st, j = api.post(permit)
		ok = st == 200 and isinstance(j, dict) and j.get('channel_id') == self.g['channel_id']
		if ok:
			r['status'], r['reply_id'] = 'sent', str(j.get('id'))
		elif st == Api.LOCAL_REFUSAL:
			r['status'] = 'failed'	# refused here, before any request: certainly not sent
			self.q.flag(r, 'send_refused_local')
		elif 400 <= st < 500:
			r['status'] = 'failed'	# refused by Discord (429 included), so not sent; still never retried
			self.q.flag(r, 'send_rate_limited' if st == 429 else 'send_refused')
		else:
			r['status'] = 'uncertain'	# a timeout or a 5xx may have posted it
			self.q.flag(r, 'send_unconfirmed')
		self.save()
		self.log('sent' if ok else 'send_fail', rec=permit.rec_id, status=st)
		return ok

	def handle_pin(self, d, api):
		rid = self.on_reaction(d)
		if rid is None:
			return False
		permit, _ = self.approve(rid, api)
		return self.send(permit, api) if permit else False

	def dispatch(self, t, d, api=None):
		"""One gateway event for the monitor. Never raises: an unexpected error turns the monitor off (fail closed)
		instead of breaking the session, so the test channel's replies go on and nothing loops."""
		try:
			if t in ('GUILD_CREATE', 'GUILD_UPDATE'):
				if isinstance(d, dict) and d.get('id') == self.g['guild_id'] and 'owner_id' in d:
					self.verify_owner(d.get('owner_id'))	# an ownership transfer turns the monitor off
				return None
			if not self.active:
				return 'off'
			if t == 'MESSAGE_CREATE':
				return self.intake(d)
			if t == 'MESSAGE_UPDATE':
				return self.on_update(d)
			if t == 'MESSAGE_DELETE':
				return self.on_delete(d)
			if t == 'MESSAGE_REACTION_ADD':
				return self.handle_pin(d, api or self.api)
			if t == 'MESSAGE_REACTION_REMOVE':
				return self.on_reaction_remove(d)
		except Exception as e:
			self.off('error_' + type(e).__name__)
			return 'error'
		return None


def briefing(q, out=None):
	"""Counts, flags and record ids. No message text, no excerpt, no would-be answer text, no Discord ids."""
	out = out or sys.stdout
	recs = q.records
	by = {}
	for r in recs.values():
		k = (r.get('category'), r.get('status'))
		by[k] = by.get(k, 0) + 1
	print('crucci #general queue (%s%s): %d records' % (q.source, ', SYNTHETIC' if q.source == 'synthetic' else '',
		len(recs)), file=out)
	for (cat, st), n in sorted(by.items(), key=lambda x: (str(x[0][0]), str(x[0][1]))):
		print('  %-14s %-10s %d' % (cat, st, n), file=out)
	now = q.now()
	for rid, r in sorted(recs.items(), key=lambda x: x[1]['created_ms']):
		age = int(now - r['created_ms'] / 1000)
		print('  %s %-12s %-9s %-24s entry=%s radio=%s count=%d age=%ds%s%s%s' % (rid, r.get('category'), r.get('status'),
			r.get('reason'), r.get('entry') or '-', r.get('radio') or '-', r.get('count', 1), age,
			' dup_of=' + r['dup_of'] if r.get('dup_of') else '', ' flags=' + ','.join(r['flags']) if r.get('flags') else '',
			' human=' + str((r.get('human') or {}).get('decision')) if r.get('human') else ''), file=out)


def setup(home, dc, bridge_factory=None):
	"""Called by crucci_live.run: None when the monitor is off, else a ready Monitor. Raises Refused, or Transient when
	Discord could not be asked (the caller retries)."""
	gcfg = general_config(home.cfg)
	if gcfg is None:
		return None
	check_triage_flags(home)
	api = Api(dc, gcfg)
	start_checks(api, gcfg)
	src = 'synthetic' if gcfg['mode'] == 'rehearsal' else 'live'
	q = Queue(home, src, home.user_key(), gcfg['max_records'], gcfg['retention_s'], gcfg['pin_window_s'])
	if not q.save():
		raise Refused('queue_' + str(q.broken))
	bridge = (bridge_factory or (lambda: cl.Bridge(node=home.cfg.get('node', 'node'), args=('--monitor',))))()
	try:
		m = Monitor(home, gcfg, bridge, q)
	except Exception:
		bridge.close()
		raise
	m.verify_owner(gcfg['owner_id'])	# start_checks read the guild's owner_id
	m.api = api
	m.log('on', mode=gcfg['mode'], records=len(q.records))
	return m


def main(argv):
	import argparse
	ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
	sub = ap.add_subparsers(dest='cmd', required=True)
	b = sub.add_parser('briefing')
	b.add_argument('--synthetic', action='store_true')
	rp = sub.add_parser('replay')
	rp.add_argument('--synthetic', action='store_true', required=True)
	rp.add_argument('file')
	a = ap.parse_args(argv)
	home = cl.Home(os.environ.get('CRUCCI_HOME') or sys.exit('crucci: set CRUCCI_HOME'))
	gcfg = general_config(home.cfg)
	if gcfg is None:
		sys.exit('crucci: the general monitor is not enabled in config.json')
	src = 'synthetic' if a.synthetic else 'live'
	q = Queue(home, src, home.user_key(), gcfg['max_records'], gcfg['retention_s'], gcfg['pin_window_s'])
	if a.cmd == 'briefing':
		briefing(q)
		return 0
	# replay: synthetic only, offline, never Discord
	bridge = cl.Bridge(node=home.cfg.get('node', 'node'), args=('--monitor',))
	try:
		m = Monitor(home, gcfg, bridge, q)
		m.enabled_ms = 0
		with open(a.file, encoding='utf-8') as f:
			for line in f:
				if line.strip():
					m.intake(json.loads(line))
	finally:
		bridge.close()
	briefing(q)
	return 0


if __name__ == '__main__':
	sys.exit(main(sys.argv[1:]))
