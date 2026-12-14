<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
# Crucci live test adapter

A Discord adapter for a test of the helper in one private test channel. It runs the simulator's engine
(`../src/engine.js`) and FAQ (`../src/data.js`) at a pinned revision on real, already gated messages, and adds a
source-linked knowledge layer. It runs on a maintainer's computer in one of two modes:

| Mode | Start | Ends |
|---|---|---|
| Smoke (the default) | By hand | On its own after `max_runtime_s` or at `cutoff_epoch`, or on STOP or a signal |
| Persistent (opt-in) | A per-user LaunchAgent at login ([persistent.md](persistent.md)) | Only on STOP, on a fail-closed HALT, or on a signal (logout, shutdown) until the next login |

Both modes answer the same test channel the same way: the gate, the engine and the send checks do not change.

| It does | It does not |
|---|---|
| Answer direct mentions of the bot in one configured channel: FAQ answers, radio compatibility from `crucible.toml` and `board.toml`, a request for missing facts, a deferral to a private case | Read threads, DMs, other channels, bots or webhooks; post unprompted; call a model; fetch anything a message names; keep raw text; change permissions; run as a system service |

## Files

| Path | What |
|---|---|
| `knowledge.toml` | The live FAQ entries, reply templates and compatibility words, each answer with its docs source; the simulator pin |
| `build_knowledge.py` | Renders `knowledge.json` from `knowledge.toml`, `crucible.toml`, `boards/*/board.toml` and the docs headings. `--check` fails when a source changed |
| `knowledge.json` | Generated. Records the SHA-256 of every source file |
| `live.js` | The live layer: the engine, the compatibility resolver, the action for each engine result. Pure |
| `bridge.js` | `live.js` as a child process: one JSON line in, one out |
| `crucci_live.py` | The Discord adapter: preflight, the gate, the gateway, the last check before a send, triage |
| `config.example.json` | The shape of the local config. The real one stays outside the repository |
| `launchd/crucci-test.plist.in` | The persistent mode's LaunchAgent template |
| `launchagent.py` | Fills in the template with local paths. Writes a file only: it never runs `launchctl` |
| `persistent.md` | The persistent mode's runbook: install, check, stop, resume, remove |
| `tests/` | `node --test` and `python3 -m unittest`, offline |

## Pipeline

1. **Gate** (Python, before the text is read): the configured guild and channel (a thread has its own channel id, a
   DM has no guild), a person (not a bot, webhook, application or the bot itself), a normal message or reply, the
   bot's own mention token in the text (a role, `@everyone` or a reply ping is not enough), a new message id, 20 s
   per person, 8 a minute and 60 an hour in all.
2. **Engine** (the pinned simulator): suspicious-input checks, chatter, FAQ matching, cooldowns, cases, redaction.
3. **Live layer**: a radio Crucible does not ship, a hardware version the radio needs, two radios at once or an image
   for another radio overrides any FAQ answer. Facts come only from `knowledge.json`; a release is never confirmed for
   a radio.
4. **Action**: `reply` (FAQ or compatibility), `clarify` (missing radio, hardware version or release), `defer`
   (private case), `isolate` (suspicious: no reply, defanged case), `ignore`.
5. **Send** (Python): at most 1,900 characters, no `@`, no control characters, links only to the allowed hosts,
   `allowed_mentions` empty, embeds suppressed, a reply to the asker's message.

## Run

The adapter reads `$CRUCCI_HOME/config.json` (see `config.example.json`). The token is a macOS Keychain item named
there; it is read inside the process and never written or printed.

```
python3 docs/crucible/discord-helper/live/build_knowledge.py --check
node --test docs/crucible/discord-helper/live/tests/
python3 -m unittest discover -s docs/crucible/discord-helper/live/tests
CRUCCI_HOME=<dir> uv run --no-project --with websockets python3 docs/crucible/discord-helper/live/crucci_live.py
```

Stop: `touch $CRUCCI_HOME/STOP` (it stays stopped until a person removes the file) or SIGTERM (this run only; a
signal never writes STOP). A smoke run also stops on its own after `max_runtime_s` or at `cutoff_epoch`. A run never
starts while `STOP` or `HALT` is present. For the persistent mode, see [persistent.md](persistent.md).

## Local data

All of it stays in `$CRUCCI_HOME`, mode 0600. The bounds are config.json `retention` (defaults shown):

| File | Holds |
|---|---|
| `crucci.log` | Events, reason codes, actions, case ids and message ids. Never message text or the token. Rotated at 1 MiB to `crucci.log.1` to `.3`; a rotated file older than 30 days is deleted |
| `triage.json` | Marked `synthetic: true`, `source: live-test`, file and records: test prompts, never real briefing or digest data. Kept 30 days after a case was last seen, at most 500 cases; a suspicious case's excerpt is cleared after 14 days. One record per case: reason codes, radio, release, hardware version, symptom, the engine's redacted excerpt (a defanged 80-character ASCII form for suspicious input), a keyed user reference (an HMAC of the Discord user id under `user.key`, the same for one person in every run; the engine's per-run slot reference never reaches a case), a count of repeats. Records from before `crucci-triage/2` keep their old reference as `legacy_user_ref` and never merge with a new case |
| `user.key` | The key of the user references |
| `STOP` | Made by a person: an intentional stop |
| `HALT` | Made by the adapter when a check fails closed: a reason code and the time only |
| `state.json` | Persistent mode: the start times of the last day, for the restart backoff |
| `crucci.lock`, `crucci.pid` | One instance at a time; the running process id |

## Limits

- The engine's per-person limits work on member slots: the bridge gives each keyed user reference its own slot, up to
  256 a run; past that, people share slots.
- No gateway resume: a reconnect identifies again, and messages sent while the adapter was away get no answer.
- A restart (a crash, a login, the persistent mode's daily fresh engine) clears the engine's cooldowns and the gate's
  duplicate list. The gateway does not replay old messages, so nothing is answered twice.
- Replies promise no reader: the footer and the deferral say how to reach a person (the Crucible community or an
  issue). The simulator's own footer ("a person will read it") is replaced on every FAQ answer.
- Rates are the test's, not the design's. Simulator defaults: 1 answer a person in 10 min, 5 a day, 6 a channel and
  20 in all an hour, 60 a day, a flood mute of 24 h after 5 triggers in 10 min. Live test: the gate allows 1 message
  a person in 20 s, 8 a minute and 60 an hour; the engine 1 answer a person in 20 s, 60 a day, 40 a channel and 60 in
  all an hour, 200 a day, a mute of 10 min after 24 triggers in 10 min. Testers send a prompt list in minutes.
- Matching is the simulator's: word-based, English, thresholds not yet tuned on real traffic.
- The compatibility resolver knows the names in `board.toml` and the simulator's aliases. Another name for a listed
  radio gets the not-listed answer, which asks for the maker and model as printed on the radio.
