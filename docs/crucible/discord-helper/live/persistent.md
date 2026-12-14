<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
# Crucci persistent mode: runbook

The persistent mode keeps the live test adapter ([README.md](README.md)) running in the one private test channel
without a time limit. A per-user LaunchAgent starts it at login. It is opt-in twice: the agent passes
`--persistent`, and `config.json` must say `"persistent": {"enabled": true}`. Without both, nothing runs.

The gate, the engine, the send checks and the synthetic triage labels are the same as in a smoke run. The persistent
mode changes only how the process starts, waits, stops and keeps its data.

Placeholders: `<CRUCCI_HOME>` is the local data directory, `<CHECKOUT>` the deployment checkout of this repository,
`<service>` and `<account>` the Keychain item. Never put real ids, paths or the token in this repository.

## Behavior

| Event | What the adapter does | Exit | Restarted by launchd |
|---|---|---|---|
| Login | Starts (RunAtLoad) | | |
| Login Keychain still locked, or the item is missing | Waits: 5 s, doubling to 5 min, with jitter. Logs `no_token` and the tool's exit code only | | |
| No network, a Discord outage or a rate limit at start | Waits the same way. Logs `preflight_fail` with `result: transient` | | |
| Gateway drop | Reconnects after 5 s, doubling to 5 min; a session that got READY resets the wait | | |
| Logout, shutdown, `launchctl bootout`, SIGTERM | Stops. Writes no STOP file, so the next login starts it again | 0 | No |
| `touch <CRUCCI_HOME>/STOP` | Stops within 5 s. Every later start sees STOP and exits at once | 0 | No |
| Bot identity, guild or channel differs; token refused; gateway close 4004 or 4010-4014; READY for another bot or guild | Writes `HALT` (a reason code and the time) and stops | 4 | Once; that start sees HALT and exits 0 |
| `--persistent` without `"enabled": true`, or `websockets` missing | Writes `HALT` and stops | 78 | Once, as above |
| The engine bridge does not start (a changed simulator pin, no Node) | Writes `HALT` and stops | 4 | Once, as above |
| A crash (any other exception) | Logs `crash` with the exception's kind only, no traceback | 70 | Yes, after 60 s |
| Another instance holds the lock | Exits | 1 | Yes, after 60 s |
| More than three starts in an hour | Waits before it connects: 30 s, doubling to 15 min. Logs `start_backoff` | | |
| Every 24 h | Starts a fresh engine (`bridge_recycle_h`), so its memory stays bounded | | |

There is no `max_runtime_s` or `cutoff_epoch` in this mode. The adapter logs `timers_ignored` if config.json sets
them. A smoke run by hand with the same config.json still uses them.

## Install

1. Use the macOS account that runs the bot. The token is in that account's login Keychain, which opens only at
   login (FileVault), so the agent is a LaunchAgent of that user, never a LaunchDaemon.
2. Make a deployment checkout at the merged commit. Do not use a development worktree: the agent runs the files at
   that path.
3. Make the data directory, outside any checkout:

   ```
   mkdir -m 700 <CRUCCI_HOME>
   ```

4. Make a Python environment with `websockets` in it:

   ```
   uv venv <CRUCCI_HOME>/venv
   uv pip install --python <CRUCCI_HOME>/venv/bin/python websockets==17.4
   ```

5. Write `<CRUCCI_HOME>/config.json` from [config.example.json](config.example.json). Set the bot, guild and
   channel ids, the Keychain item, `"node"` to the absolute path of Node 20 or later, and
   `"persistent": {"enabled": true}`. Then run `chmod 600 <CRUCCI_HOME>/config.json`.
6. Check the checkout and run a short smoke test by hand. Set `max_runtime_s` to 300 for it:

   ```
   cd <CHECKOUT>
   python3 docs/crucible/discord-helper/live/build_knowledge.py --check
   node --test docs/crucible/discord-helper/live/tests/
   python3 -m unittest discover -s docs/crucible/discord-helper/live/tests
   CRUCCI_HOME=<CRUCCI_HOME> <CRUCCI_HOME>/venv/bin/python docs/crucible/discord-helper/live/crucci_live.py
   ```

   The log must show `preflight_ok`, `start` and `ready`. Mention the bot once in the test channel, then let the run
   end or `touch <CRUCCI_HOME>/STOP`. Remove STOP before the next step.
7. Write the agent and check it:

   ```
   python3 docs/crucible/discord-helper/live/launchagent.py --python <CRUCCI_HOME>/venv/bin/python \
     --home <CRUCCI_HOME> --node "$(command -v node)" --out ~/Library/LaunchAgents/local.crucci-test.plist
   plutil -lint ~/Library/LaunchAgents/local.crucci-test.plist
   ```

8. Load it. It starts at once and then at every login:

   ```
   launchctl bootstrap gui/$(id -u) ~/Library/LaunchAgents/local.crucci-test.plist
   ```

## Check

```
launchctl print gui/$(id -u)/local.crucci-test | grep -E 'state|last exit code|runs'
tail -5 <CRUCCI_HOME>/crucci.log
```

A healthy agent is `state = running`, and the log ends with `start` and `ready`. After a logout and login, the log
shows `stopped` with `why: signal`, then a new `start`. `no_token` or `preflight_fail` with `result: transient`
lines mean that the agent waits for the Keychain or the network.

## Stop and resume

| To | Do |
|---|---|
| Stop until a person says otherwise | `touch <CRUCCI_HOME>/STOP` |
| Resume after STOP | `rm <CRUCCI_HOME>/STOP`, then `launchctl kickstart gui/$(id -u)/local.crucci-test` |
| Resume after HALT | Read the reason (`cat <CRUCCI_HOME>/HALT`) and the last log lines, correct the cause, `rm <CRUCCI_HOME>/HALT`, then kickstart as above |
| Restart now (after an update of the checkout) | Run the checks of install step 6, then `launchctl kickstart -k gui/$(id -u)/local.crucci-test` |
| Remove the agent | `launchctl bootout gui/$(id -u)/local.crucci-test`, then `rm ~/Library/LaunchAgents/local.crucci-test.plist` |
| Remove the data | After the agent is removed: delete `<CRUCCI_HOME>`. Delete the Keychain item if the bot is retired |

HALT reasons: `preflight_mismatch` (the bot, guild or channel is not the configured one, or the bot cannot read the
channel), `preflight_auth` (the token is refused), `gateway_close` (Discord closed the gateway for authentication
or intents), `gateway_identity` (READY named another bot or guild), `persistent_not_enabled`, `dependency`,
`bridge`.

## Data

All files are in `<CRUCCI_HOME>`, mode 0600 (the agent's umask is 077). The bounds are in config.json `retention`;
the table in [README.md](README.md#local-data) has the defaults. launchd keeps no output: the agent's stdout and
stderr go to `/dev/null`, and the adapter writes only its own bounded log.

Triage records stay marked `synthetic: true` and `source: live-test`. The channel is a test channel, so its cases
are test data. Never feed them into a real briefing, digest or statistics.

## Limits

- The token comes from the macOS Keychain only.
- The gate's rates are the test's (README, Limits). A wider audience needs design values first.
- One computer, one instance. Another computer running the same bot would answer twice.
