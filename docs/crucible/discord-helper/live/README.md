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
| `general_monitor.py` | The #general monitor: silent intake, a private queue, a reply only on the owner's pushpin. Off unless the local config enables it |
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

## The #general monitor

Off by default. `general` in the local config turns it on with the exact guild, channel, bot and owner ids
(`config.example.json`). It adds the intents GUILD_MESSAGE_REACTIONS and MESSAGE_CONTENT (privileged: it reads messages
that do not mention the bot) to GUILDS and GUILD_MESSAGES. No AI: the classifier is the same pinned engine.

| Step | Rule |
|---|---|
| Start | The guild's `owner_id` (REST) is the configured owner, and the channel is a text channel of the guild. The bot's permissions are computed as Discord does, with the channel's overwrites. It must have View Channel, Send Messages and Read Message History, and no admin, moderation, manage or mention-everyone right, in the guild or in the channel. The local files must carry the flags the monitor wrote. Any mismatch means nothing starts; a persistent run writes HALT. When Discord can't be reached (no network, 429, 5xx), the start retries with backoff and writes no HALT. A different `owner_id` in a later GUILD_CREATE, GUILD_UPDATE or re-check turns the monitor off |
| Intake | A new message (created after this run enabled the monitor) by a person in the channel itself. Never a thread, a DM, a bot, a webhook, the bot itself, a system message, a channel pin notice or a forward. Never a reply at intake, also not to a mention. No history read, no backfill |
| Queue | `general/live.json` (real traffic) or `general/synthetic.json` (rehearsal and offline runs), 0600, at most `max_records`. Category (`would_answer`, `radio_issue`, `unanswered`, `suspicious`), duplicates (`dup_of`, `count`, `repeat` when the same person asked again), the would-be answer, the engine's redacted excerpt (none for suspicious input), a keyed MAC of the text, never the text. A message with no words (an attachment, a sticker or a bare mention) is never a duplicate. A file whose flags name the other source is refused. When the file becomes unreadable while the monitor runs, the monitor turns off and leaves the file alone, and the next start refuses it. The test channel keeps answering |
| Approval | A fresh Unicode pushpin (U+1F4CC) by the owner on that exact message, seen while the monitor runs, within `pin_window_s` of the message. A channel pin, any other emoji, a custom emoji, a super reaction or a reaction by anyone else does nothing |
| Send | Only a checked FAQ answer (the engine's text for the entry, compared again) or a fixed clarification. Re-check right before the send: the guild owner, the bot's permissions, the message (removed, edited, other author: skip) and the pushpin reactors (removed: skip). The review triage's state shows no record of the message and the bot has no done or close mark on it. One person's same question gets one reply: the owner may pin the newest copy, and the others are then skipped. The send is written ahead to disk (no write-ahead, no post), posted once with a nonce and never retried. After a crash, a timeout or a 5xx it is `uncertain`; a refusal here, a 4xx or a 429 is `failed`. Neither is sent again. No mentions, no embeds, a reply to the message. `sends_per_hour`, `sends_per_day` |
| Abstain | Everything else: compatibility answers, deferrals, suspicious input, unknown reasons. Flagged in the queue, never posted |
| Human fields | A record's `human` object is a maintainer's: the monitor never overwrites it. `hold`, `no_reply` or `handled` blocks the reply; an unknown decision is a conflict and blocks it; `approve` never makes an abstained record sendable |

`mode: "rehearsal"` runs the same handler on the private test channel (its `channel_id` is the top-level one) with
synthetic records only, takes only questions that do not mention the bot, and turns that channel's mention replies
off for the run. `mode: "general"` refuses the test channel and requires `triage_state`: the SQLite state of the
review triage (crucible-triage), read only.

```
CRUCCI_HOME=<dir> python3 docs/crucible/discord-helper/live/general_monitor.py briefing [--synthetic]
CRUCCI_HOME=<dir> python3 docs/crucible/discord-helper/live/general_monitor.py replay --synthetic <messages.jsonl>
```

The briefing shows counts, categories, flags, reason codes and record ids: no message text, excerpt, answer text or
Discord id. The log holds the same kind of data.

## Local data

All of it stays in `$CRUCCI_HOME`, mode 0600. The bounds are config.json `retention` (defaults shown):

| File | Holds |
|---|---|
| `crucci.log` | Events, reason codes, actions, case ids and message ids. Never message text or the token. Rotated at 1 MiB to `crucci.log.1` to `.3`; a rotated file older than 30 days is deleted |
| `triage.json` | Marked `synthetic: true`, `source: live-test`, file and records: test prompts, never real briefing or digest data. Kept 30 days after a case was last seen, at most 500 cases; a suspicious case's excerpt is cleared after 14 days. One record per case: reason codes, radio, release, hardware version, symptom, the engine's redacted excerpt (a defanged 80-character ASCII form for suspicious input), a keyed user reference (an HMAC of the Discord user id under `user.key`, the same for one person in every run; the engine's per-run slot reference never reaches a case), a count of repeats. Records from before `crucci-triage/2` keep their old reference as `legacy_user_ref` and never merge with a new case |
| `user.key` | The key of the user references and the #general monitor's MACs |
| `STOP` | Made by a person: an intentional stop |
| `HALT` | Made by the adapter when a check fails closed: a reason code and the time only |
| `state.json` | Persistent mode: the start times of the last day, for the restart backoff |
| `crucci.lock`, `crucci.pid` | One instance at a time; the running process id |
| `general/live.json`, `general/synthetic.json` | The #general monitor's queues ([above](#the-general-monitor)) |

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
