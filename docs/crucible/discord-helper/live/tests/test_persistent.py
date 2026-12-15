# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Offline tests of the persistent mode: restarts, logout, an intentional stop, a locked Keychain, no network, a
mismatch, a crash, one instance, data bounds, and the LaunchAgent template. No network, no Discord, no launchctl.
The real-process tests run crucci_live.py on a temporary CRUCCI_HOME and a Keychain item that does not exist."""
import contextlib
import io
import json
import os
import plistlib
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
import crucci_live as c  # noqa: E402
import launchagent  # noqa: E402

BOT, GUILD, CHAN = '900000000000000001', '900000000000000002', '900000000000000003'
SCRIPT = os.path.join(HERE, '..', 'crucci_live.py')


def write_cfg(d, **kw):
	cfg = {'bot_id': BOT, 'guild_id': GUILD, 'channel_id': CHAN, 'keychain_service': 'crucci-test-none-%d' % os.getpid(),
		'keychain_account': 'none', 'persistent': {'enabled': True}}
	cfg.update(kw)
	with open(os.path.join(d, 'config.json'), 'w') as f:
		json.dump(cfg, f)


def events(home):
	if not os.path.exists(home.log_path):
		return []
	with open(home.log_path) as f:
		return [json.loads(x) for x in f]


class FakeBridge:
	info = {'ready': True, 'faq_version': '1.0', 'knowledge_version': 'k', 'engine_rev': 'e' * 40}

	def __init__(self, node='node'):
		self.closed = 0
		self.recycled = 0

	def ask(self, req):
		return {'action': 'ignore', 'reason': 'TEST'}

	def recycle(self):
		self.recycled += 1

	def close(self):
		self.closed += 1


def fake_discord(script):
	"""script: a list of (status for /users/@me, status for /channels) pairs, one per preflight; the last repeats."""
	calls = []

	class D:
		def __init__(self, token, cfg):
			assert token == 'TOKEN'
			self._token = token

		def req(self, method, path, body=None):
			calls.append(path)
			n = sum(1 for p in calls if p == '/users/@me') - 1
			me, ch = script[min(n, len(script) - 1)]
			if path == '/users/@me':
				if me == 'other':
					return 200, {'id': '1', 'bot': True}
				return (200, {'id': BOT, 'bot': True}) if me == 200 else (me, None)
			if ch == 'wrong_guild':
				return 200, {'id': CHAN, 'guild_id': '42', 'type': 0}
			return (ch, {'id': CHAN, 'guild_id': GUILD, 'type': 0}) if ch == 200 else (ch, None)
	return D, calls


class Rig:
	"""run() with fakes: waits are recorded and return at once unless a test says otherwise."""

	def __init__(self, test, **cfg):
		self.dir = tempfile.mkdtemp()
		test.addCleanup(shutil.rmtree, self.dir)
		write_cfg(self.dir, **cfg)
		self.home = c.Home(self.dir)
		self.term = threading.Event()
		self.waits = []
		self.tokens = []
		self.gateways = 0
		self.t = [1797300000.0]

	def wait(self, s):
		self.waits.append(s)
		self.t[0] += s
		return self.term.is_set() or self.home.stopped() or self.home.halted()

	def run(self, persistent=True, tokens=('TOKEN',), discord=((200, 200),), gateway=None):
		toks = list(tokens)

		def token_fn(cfg):
			self.tokens.append(1)
			return (toks.pop(0) if len(toks) > 1 else toks[0]), 44

		D, self.calls = fake_discord(list(discord))
		if gateway is None:
			def gateway(dc, home, crucci, should_stop, tick):
				self.gateways += 1
				return 'stop'
		self.term.clear()
		with contextlib.redirect_stdout(io.StringIO()) as out:
			code = c.run(self.home, persistent, self.term, token_fn=token_fn, discord_cls=D, bridge_cls=FakeBridge,
				gateway_fn=gateway, wait=self.wait, now=lambda: self.t[0])
		self.out = out.getvalue()
		return code


class RestartTest(unittest.TestCase):
	def test_signal_never_writes_stop_and_the_next_start_runs(self):
		r = Rig(self)

		def gw(dc, home, crucci, should_stop, tick):
			r.gateways += 1
			self.assertFalse(should_stop())
			r.term.set()	# what SIGTERM at logout does
			self.assertTrue(should_stop())
			return 'stop'
		self.assertEqual(r.run(gateway=gw), 0)
		self.assertFalse(r.home.stopped())
		self.assertFalse(r.home.halted())
		self.assertEqual(events(r.home)[-1]['why'], 'signal')
		self.assertEqual(r.run(gateway=gw), 0)	# login again: it runs again
		self.assertEqual(r.gateways, 2)

	def test_intentional_stop_stays_stopped(self):
		r = Rig(self)
		open(r.home.stop_path, 'w').close()
		for _ in range(3):	# three logins
			self.assertEqual(r.run(), 0)
		self.assertEqual(r.tokens, [])	# never read the Keychain
		self.assertEqual(r.gateways, 0)
		self.assertEqual(r.run(persistent=False), 1)

	def test_stop_while_running_ends_with_zero(self):
		r = Rig(self)

		def gw(dc, home, crucci, should_stop, tick):
			open(home.stop_path, 'w').close()
			self.assertTrue(should_stop())
			return 'stop'
		self.assertEqual(r.run(gateway=gw), 0)
		self.assertEqual(events(r.home)[-1]['why'], 'stop_file')

	def test_locked_keychain_waits_with_backoff(self):
		r = Rig(self)
		self.assertEqual(r.run(tokens=(None, None, None, 'TOKEN')), 0)
		self.assertEqual(len(r.tokens), 4)
		self.assertEqual(len(r.waits), 3)
		self.assertTrue(r.waits[0] < r.waits[1] < r.waits[2])
		self.assertEqual(r.gateways, 1)
		self.assertEqual([e['rc'] for e in events(r.home) if e['event'] == 'no_token'], [44, 44, 44])

	def test_keychain_wait_is_capped_and_ends_on_signal(self):
		r = Rig(self)

		def wait(s):
			r.waits.append(s)
			if len(r.waits) == 12:
				r.term.set()
			return r.term.is_set()
		r.wait = wait
		self.assertEqual(r.run(tokens=(None,)), 0)
		self.assertLessEqual(max(r.waits), 300 * 1.2)
		self.assertFalse(r.home.stopped())

	def test_smoke_without_token_exits_two(self):
		r = Rig(self)
		self.assertEqual(r.run(persistent=False, tokens=(None,)), 2)
		self.assertEqual(r.waits, [])

	def test_no_network_waits(self):
		r = Rig(self)
		self.assertEqual(r.run(discord=((0, 0), (503, 0), (200, 0), (200, 429), (200, 200))), 0)
		self.assertEqual(len(r.waits), 4)
		self.assertEqual(r.gateways, 1)
		self.assertFalse(r.home.halted())

	def test_mismatch_fails_closed_and_stays_closed(self):
		for script, reason in ((('other', 200),), 'preflight_mismatch'), (((401, 200),), 'preflight_auth'), \
				(((200, 'wrong_guild'),), 'preflight_mismatch'), (((200, 403),), 'preflight_mismatch'), \
				(((200, 404),), 'preflight_mismatch'):
			r = Rig(self)
			self.assertEqual(r.run(discord=script), 4, reason)
			self.assertTrue(r.home.halted())
			self.assertEqual(r.home.halt_reason(), reason)
			self.assertEqual(stat.S_IMODE(os.stat(r.home.halt_path).st_mode), 0o600)
			with open(r.home.halt_path) as f:
				self.assertEqual(set(json.load(f)), {'reason', 't'})	# no id, no path, no token
			# launchd restarts after the nonzero code: that start exits 0 at once, before the Keychain
			n = len(r.tokens)
			self.assertEqual(r.run(discord=script), 0)
			self.assertEqual(len(r.tokens), n)
			self.assertEqual(r.gateways, 0)

	def test_smoke_mismatch_exits_three_without_halt(self):
		r = Rig(self)
		self.assertEqual(r.run(persistent=False, discord=(('other', 200),)), 3)
		self.assertFalse(r.home.halted())

	def test_persistent_needs_the_config_switch(self):
		r = Rig(self, persistent={'enabled': False})
		self.assertEqual(r.run(), 78)
		self.assertEqual(r.home.halt_reason(), 'persistent_not_enabled')
		self.assertEqual(r.run(), 0)
		self.assertEqual(r.tokens, [])

	def test_persistent_has_no_time_limit(self):
		r = Rig(self, max_runtime_s=1, cutoff_epoch=1)

		def gw(dc, home, crucci, should_stop, tick):
			r.t[0] += 10 * 365 * 86400	# ten years later
			self.assertFalse(should_stop())
			r.gateways += 1
			return 'stop'
		self.assertEqual(r.run(gateway=gw), 0)
		self.assertEqual(r.gateways, 1)
		ev = events(r.home)
		self.assertIn('timers_ignored', [e['event'] for e in ev])
		self.assertIsNone([e for e in ev if e['event'] == 'start'][0]['deadline'])

	def test_smoke_keeps_its_cutoff(self):
		r = Rig(self, cutoff_epoch=1)
		self.assertEqual(r.run(persistent=False), 0)
		self.assertEqual(r.gateways, 0)
		self.assertEqual(events(r.home)[-1]['why'], 'cutoff')

	def test_gateway_errors_back_off_and_recover(self):
		r = Rig(self)
		seq = [RuntimeError('x'), OSError('y'), 'reconnect', 'ready_reconnect', 'stop']

		def gw(dc, home, crucci, should_stop, tick):
			r.gateways += 1
			x = seq.pop(0)
			if isinstance(x, Exception):
				raise x
			return x
		self.assertEqual(r.run(gateway=gw), 0)
		self.assertEqual(r.gateways, 5)
		self.assertEqual(len(r.waits), 4)
		self.assertTrue(r.waits[0] < r.waits[1] < r.waits[2])
		self.assertLess(r.waits[3], r.waits[2])	# a session that got READY resets the backoff
		self.assertFalse(r.home.halted())

	def test_fatal_close_and_ready_mismatch_halt(self):
		class Closed(Exception):
			def __init__(self, code):
				self.rcvd = type('Close', (), {'code': code})()
		for x, reason in ((Closed(4004), 'gateway_close'), (Closed(4014), 'gateway_close'), ('fatal', 'gateway_identity')):
			r = Rig(self)

			def gw(dc, home, crucci, should_stop, tick, x=x):
				if isinstance(x, Exception):
					raise x
				return x
			self.assertEqual(r.run(gateway=gw), 4)
			self.assertEqual(r.home.halt_reason(), reason)
			self.assertEqual(r.run(gateway=gw), 0)
		r = Rig(self)
		n = [0]

		def gw(dc, home, crucci, should_stop, tick):
			n[0] += 1
			if n[0] == 1:
				raise Closed(1006)	# an ordinary drop: reconnect
			return 'stop'
		self.assertEqual(r.run(gateway=gw), 0)
		self.assertFalse(r.home.halted())

	def test_a_crash_exits_seventy_with_no_traceback(self):
		r = Rig(self)
		old_env, old_run = os.environ.get('CRUCCI_HOME'), c.run
		handlers = {s: signal.getsignal(s) for s in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP)}
		os.environ['CRUCCI_HOME'] = r.dir

		def boom(*a, **kw):
			raise KeyError('SECRET-TEXT')
		c.run = boom
		try:
			self.assertEqual(c.main(['--persistent']), 70)
			with self.assertRaises(KeyError):
				c.main([])	# a smoke run shows the traceback to the person running it
		finally:
			c.run = old_run
			for s, h in handlers.items():
				signal.signal(s, h)
			if old_env is None:
				del os.environ['CRUCCI_HOME']
			else:
				os.environ['CRUCCI_HOME'] = old_env
		ev = events(r.home)
		self.assertEqual(ev[-1], {'t': ev[-1]['t'], 'event': 'crash', 'kind': 'KeyError'})
		with open(r.home.log_path) as f:
			self.assertNotIn('SECRET-TEXT', f.read())
		with contextlib.redirect_stdout(io.StringIO()):
			self.assertEqual(c.main(['--other']), 64)

	def test_one_instance(self):
		r = Rig(self)
		fd = c.acquire_lock(r.home)
		try:
			self.assertEqual(r.run(), 1)
			self.assertEqual(r.tokens, [])
		finally:
			os.close(fd)
		self.assertEqual(r.run(), 0)

	def test_restart_storm_backs_off_before_identify(self):
		r = Rig(self)
		delays = [c.start_delay(r.home, now=lambda: r.t[0] + i, rand=lambda: 0.5) for i in range(10)]
		self.assertEqual(delays[:3], [0, 0, 0])
		self.assertEqual(delays[3:6], [30, 60, 120])
		self.assertEqual(max(delays), 900)
		self.assertEqual(c.start_delay(r.home, now=lambda: r.t[0] + 7200, rand=lambda: 0.5), 0)	# an hour later
		self.assertEqual(stat.S_IMODE(os.stat(r.home.file('state.json')).st_mode), 0o600)

	def test_housekeeping_recycles_the_engine_daily(self):
		r = Rig(self)
		seen = {}

		def gw(dc, home, crucci, should_stop, tick):
			for _ in range(3):
				r.t[0] += 12 * 3600
				tick()
			seen['b'] = crucci.bridge
			return 'stop'
		self.assertEqual(r.run(gateway=gw), 0)
		self.assertEqual(seen['b'].recycled, 1)
		self.assertEqual(seen['b'].closed, 1)


class DataBoundsTest(unittest.TestCase):
	def test_log_rotation_is_bounded(self):
		d = tempfile.mkdtemp()
		self.addCleanup(shutil.rmtree, d)
		write_cfg(d, retention={'log_max_bytes': 65536, 'log_keep': 2})
		h = c.Home(d)
		for i in range(6000):
			h.log('ignored', reason='nomention', to=str(10 ** 17 + i))
		files = sorted(x for x in os.listdir(d) if x.startswith('crucci.log'))
		self.assertEqual(files, ['crucci.log', 'crucci.log.1', 'crucci.log.2'])
		for x in files:
			self.assertLessEqual(os.path.getsize(os.path.join(d, x)), 65536)
			self.assertEqual(stat.S_IMODE(os.stat(os.path.join(d, x)).st_mode), 0o600)

	def test_retention_values_are_clamped(self):
		d = tempfile.mkdtemp()
		self.addCleanup(shutil.rmtree, d)
		write_cfg(d, retention={'log_max_bytes': 1, 'log_keep': 99, 'triage_days': 'x', 'triage_max_cases': True})
		h = c.Home(d)
		self.assertEqual(h.retention['log_max_bytes'], 64 << 10)
		self.assertEqual(h.retention['log_keep'], 10)
		self.assertEqual(h.retention['triage_days'], 30)
		self.assertEqual(h.retention['triage_max_cases'], 500)

	def test_triage_retention(self):
		d = tempfile.mkdtemp()
		self.addCleanup(shutil.rmtree, d)
		p = os.path.join(d, 'triage.json')
		now = [1797300000.0]
		ret = dict((k, v[0]) for k, v in c.RETENTION.items())
		ret['triage_max_cases'] = 10
		t = c.Triage(p, ret, now=lambda: now[0])
		base = {'kind': 'question', 'reasons': ['DEFER'], 'excerpt': 'x'}
		for i in range(12):
			now[0] += 60
			t.add(dict(base, case_id='c-%012x' % i, sig='s%d' % i, user_ref='%016x' % i), 'defer', '1')
		self.assertEqual(len(t.data['cases']), 10)
		self.assertNotIn('c-%012x' % 0, t.data['cases'])	# the two seen longest ago went
		now[0] += 60
		t.add(dict(base, case_id='c-%012x' % 99, sig='sx', user_ref='%016x' % 99, kind='suspicious'), 'isolate', '1')
		now[0] += 15 * 86400
		t.housekeeping()
		self.assertIsNone(t.data['cases']['c-%012x' % 99]['excerpt'])
		self.assertTrue(t.data['cases']['c-%012x' % 99]['excerpt_purged'])
		now[0] += 16 * 86400
		t.housekeeping()
		self.assertEqual(t.data['cases'], {})
		self.assertTrue(json.load(open(p))['synthetic'])


class LaunchAgentTest(unittest.TestCase):
	def setUp(self):
		self.home = tempfile.mkdtemp()
		self.addCleanup(shutil.rmtree, self.home)

	def test_renders_a_user_agent_that_restarts_only_on_a_crash(self):
		pl = plistlib.loads(launchagent.render('/opt/venv/bin/python3', self.home, '/opt/node/bin/node'))
		self.assertEqual(pl['Label'], 'local.crucci-test')
		self.assertEqual(pl['ProgramArguments'], ['/opt/venv/bin/python3', launchagent.SCRIPT, '--persistent'])
		self.assertEqual(pl['EnvironmentVariables']['CRUCCI_HOME'], self.home)
		self.assertEqual(pl['EnvironmentVariables']['PATH'], '/opt/node/bin:/usr/bin:/bin:/usr/sbin:/sbin')
		self.assertIs(pl['RunAtLoad'], True)
		self.assertEqual(pl['KeepAlive'], {'SuccessfulExit': False})
		self.assertGreaterEqual(pl['ThrottleInterval'], 60)
		self.assertEqual(pl['LimitLoadToSessionType'], 'Aqua')
		self.assertEqual(pl['Umask'], 0o077)
		for k in ('UserName', 'GroupName', 'StartInterval', 'StartCalendarInterval', 'Sockets'):
			self.assertNotIn(k, pl)	# a LaunchAgent of the user, started at login, nothing else
		self.assertNotIn('@', json.dumps(pl))

	def test_template_lints(self):
		if not shutil.which('plutil'):
			self.skipTest('plutil is macOS only')
		out = os.path.join(self.home, 'a.plist')
		self.assertEqual(launchagent.main(['--python', '/opt/venv/bin/python3', '--home', self.home, '--node',
			'/opt/node/bin/node', '--out', out]), 0)
		self.assertEqual(stat.S_IMODE(os.stat(out).st_mode), 0o600)
		for p in (launchagent.TEMPLATE, out):
			r = subprocess.run(['plutil', '-lint', p], capture_output=True, text=True)
			self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

	def test_refuses_unsafe_values(self):
		inside = os.path.join(os.path.dirname(launchagent.SCRIPT), 'home')
		for args in (('venv/bin/python3', self.home), ('/opt/python3', 'home'), ('/opt/python3', inside),
				('/opt/python3', self.home + '/../x'), ('/opt/py\nthon', self.home)):
			with self.assertRaises(ValueError, msg=args):
				launchagent.render(*args)
		with self.assertRaises(ValueError):
			launchagent.render('/opt/python3', self.home, label='bad label')


class RealProcessTest(unittest.TestCase):
	"""crucci_live.py as launchd runs it: --persistent, SIGTERM, STOP, HALT, a second instance. The Keychain item does
	not exist, so a run waits for its token (as at login with a locked Keychain) and never reaches the network."""

	def setUp(self):
		self.dir = tempfile.mkdtemp()
		self.addCleanup(shutil.rmtree, self.dir)
		write_cfg(self.dir)
		self.home = c.Home(self.dir)
		self.env = {'CRUCCI_HOME': self.dir, 'PATH': '/usr/bin:/bin:/usr/sbin:/sbin'}

	def start(self, *args):
		p = subprocess.Popen([sys.executable, SCRIPT, *args], env=self.env, stdout=subprocess.PIPE,
			stderr=subprocess.PIPE, text=True)

		def reap():
			if p.poll() is None:
				p.kill()
			p.communicate()
		self.addCleanup(reap)
		return p

	def until(self, pred, timeout=20):
		end = time.time() + timeout
		while time.time() < end:
			if pred():
				return True
			time.sleep(0.1)
		return False

	def waiting(self):
		return any(e['event'] == 'no_token' for e in events(self.home))

	def test_logout_restart_and_intentional_stop(self):
		p = self.start('--persistent')
		self.assertTrue(self.until(self.waiting), 'no Keychain wait')
		p.send_signal(signal.SIGTERM)	# logout
		self.assertEqual(p.wait(timeout=10), 0)
		self.assertFalse(self.home.stopped())
		self.assertEqual(events(self.home)[-1]['why'], 'signal')
		os.remove(self.home.log_path)

		p = self.start('--persistent')	# the next login starts it again
		self.assertTrue(self.until(self.waiting), 'did not start again after a logout')
		q = self.start('--persistent')	# one instance only
		self.assertEqual(q.wait(timeout=10), 1)
		self.assertIn('already running', q.communicate()[0])
		open(self.home.stop_path, 'w').close()	# an intentional stop
		self.assertEqual(p.wait(timeout=10), 0)
		self.assertEqual(events(self.home)[-1]['why'], 'stop_file')

		p = self.start('--persistent')	# the next login: stays stopped
		self.assertEqual(p.wait(timeout=10), 0)
		self.assertEqual(events(self.home)[-1]['event'], 'stop_file_present')
		out, err = p.communicate()
		self.assertEqual(err, '')

	def test_halt_then_restart_stays_down(self):
		write_cfg(self.dir, persistent={'enabled': False})
		p = self.start('--persistent')
		self.assertEqual(p.wait(timeout=10), 78)
		p = self.start('--persistent')
		self.assertEqual(p.wait(timeout=10), 0)
		self.assertEqual(events(self.home)[-1]['event'], 'halt_present')

	def test_nothing_secret_in_output_or_files(self):
		p = self.start('--persistent')
		self.assertTrue(self.until(self.waiting))
		p.send_signal(signal.SIGTERM)
		out, err = p.communicate(timeout=10)
		blob = out + err
		for name in os.listdir(self.dir):
			if name != 'config.json':
				with open(os.path.join(self.dir, name), errors='replace') as f:
					blob += f.read()
				self.assertEqual(stat.S_IMODE(os.stat(os.path.join(self.dir, name)).st_mode) & 0o077, 0, name)
		for s in (BOT, GUILD, CHAN, self.dir):
			self.assertNotIn(s, blob)


if __name__ == '__main__':
	unittest.main()
