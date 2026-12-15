<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# 0.10.1 upstream sync review

This page records what the review of RadioFoundry and the DM32-nxdn-p25 fork after 0.10.0 found, and what 0.10.1
takes, defers or skips. The review is tracked in [issue #419](https://github.com/wc8mi/crucible/issues/419). Dave
approved the dispositions on 2026-12-08. PR states and heads are as of the recheck below.

| Source | What was reviewed |
| --- | --- |
| Crucible | Baseline v0.10.0, [`6a4db09d9`](https://github.com/wc8mi/crucible/commit/6a4db09d9bb768b847eaa300f424066d8a32cbec). The `release/0.10.1` branch is cut from `main` at [`5a4aa120f`](https://github.com/wc8mi/crucible/commit/5a4aa120fff03d97c8292ea94b86a9e4708b2473), which adds only the 0.10.0 release record. |
| RadioFoundry | `main` at [`62c516ff6`](https://github.com/RadioFoundry/RadioFoundry/commit/62c516ff62e6ecc17e76f1f2dc3a09bf73127956), plus the open PRs below. |
| DM32-nxdn-p25 | `main` at [`52ec6d212`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/52ec6d212ff60cee4a88d2b6b76589b7b02e0005). |

## Cards

Each change the review takes has its own card. A card's detail is its spec: the pinned head, the hunks to take and
the tests.

| Card | Change | Source | Milestone |
| --- | --- | --- | --- |
| u190 | Keep the DMR talk target and privacy fixed while transmitting | [RadioFoundry #1548](https://github.com/RadioFoundry/RadioFoundry/pull/1548) (target); privacy and save are Crucible's own | 0.10.1 |
| u191 | Keep the DMR inband rotation returning to the voice LC on long overs | [RadioFoundry #1550](https://github.com/RadioFoundry/RadioFoundry/pull/1550), rotation fix only | 0.10.1 |
| u185 | Fix DMR repeater wake-up and polite access | [RadioFoundry #1558](https://github.com/RadioFoundry/RadioFoundry/pull/1558), keeping the 600 ms wake-up listen | 0.10.1 |
| u192 | Assemble split-duplex embedded LC from one superframe | [RadioFoundry #1550](https://github.com/RadioFoundry/RadioFoundry/pull/1550), `dmr_emb_rx_push` | 0.10.1 |
| u186 | End the DMR reply window when a scan leaves a stop | [RadioFoundry #1609](https://github.com/RadioFoundry/RadioFoundry/pull/1609), adapted to the zone-priority look | 0.10.1 |
| u187 | Send the APRS DMR report before the FM beacon retunes | Fork [`d571b234`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/d571b2344ee7bc42a7fa3ab65135a276ebde53d5), order fix only | 0.10.1 |
| u188 | Keep NXDN scrambled voice through one SACCH error | Fork #302 | 0.10.1 |
| u189 | DMR receive gap: end a call whose terminator and the next header were lost | [RadioFoundry #1550](https://github.com/RadioFoundry/RadioFoundry/pull/1550), `rx_voice_gap` with a batching guard | 0.10.1 |
| u193 | DM-32UV FM squelch on strong signals | [RadioFoundry #1615](https://github.com/RadioFoundry/RadioFoundry/pull/1615), board-gated by `BOARD_FD6818_FM_SQL_RSSI` | 0.10.1 |
| u195 | DMR TX time-out counted from the PTT press | [RadioFoundry #1550](https://github.com/RadioFoundry/RadioFoundry/pull/1550) `ab08369b`, after u185 and u191 | 0.10.1 |
| u194 | This page | | 0.10.1 |

Changes Dave made on 2026-12-08. Every card from #419 is now in 0.10.1, so that everything is tested together; no
0.10.2 work is left from the review.

- The #1550 TX time-out rework is taken in 0.10.1, as its own card, u195.
- u189 takes upstream's `rx_voice_gap` rule, in place of a new design, because Dave has seen late-entry merges on the
  air. A batching guard skips the wall-time clause when the rest of a late batch is already queued, so u160's batched
  replay (k=1) keeps working. A new `call.rx_gap_end` counter records each call the rule ends. Timing-edge case 11
  takes upstream's behavior; the u189 PR gives the reason.
- u193 ports #1615 behind the board define `BOARD_FD6818_FM_SQL_RSSI`: on for the DM-32UV, off for the DM-36. Dave
  then qualifies it on the radio against v0.10.0. If it opens on noise, the define turns it off. The fork's VHF curve
  (u165) is not taken.

## Other dispositions

| Item | Pinned | Decision | Why |
| --- | --- | --- | --- |
| RadioFoundry #1550 TX time-out rework | open [`3755d40f`](https://github.com/RadioFoundry/RadioFoundry/pull/1550/commits/3755d40f167753f095c8dba1c6507e6d15f4be30) | Take in 0.10.1 (u195) | Split from u191, which takes only the rotation fix. The rework counts TOT from the PTT press, so access, permit and wake-up now count. It denies during access or permit, and adds an `if (tot_s && !started) return;` gate at every boundary on every TOT channel. Tested on air on one C7000 only; the one measured overrun was about 0.4 s on a DM-36 (a talk-permit wait can add to it in v0.10.0). The port needs: the `dmr-voice.md`/`09-dmr.md` TOT text (and `site/crucible/docs/dmr.md` if it describes the TOT); `tests/hil/test_dmr_tx.py::test_dmr_tx_timeout` run with `--allow-rf` on one HR_C6000 and one HR_C7000 radio; host cases `test_tx_timeout_boundary` (`released`, `permit`, `busy tail`, `queued ahead`) under the existing sim knobs `held_slot_numbers`, `align_needs_repeater` and `free_ticks` with `sim.underflows == 0`; an encrypted over with two PI headers (0.10.0's `85d108ec5`); a note on the radio's own TOT warning beep (`tx_timer`). It rebases onto u185's drop path |
| RadioFoundry #1550 receive gap (`rx_voice_gap`) | open [`3755d40f`](https://github.com/RadioFoundry/RadioFoundry/pull/1550/commits/3755d40f167753f095c8dba1c6507e6d15f4be30) | Take in 0.10.1 (u189) | On v0.10.0 the plain hunk breaks u160's batched replay with 85 failures (k=1 plays 9 of 90 frames, and timing-edge case 11 fails). A counter-only variant breaks the stalled-counter test. u189 takes upstream's rule plus a batching guard: the wall-time clause is skipped when the rest of a late batch is already queued, so the batched replay keeps working. A new `call.rx_gap_end` counter comes with it. Timing-edge case 11 takes upstream's behavior. Dave chose this because late-entry merges happen on the air |
| RadioFoundry #1553 MMDVM stream ownership | open [`5ad5bc46`](https://github.com/RadioFoundry/RadioFoundry/pull/1553/commits/5ad5bc4603dc1ba1261565015be71339675c724b) | Defer to 0.11.0, or until upstream merges | Hotspot image only. +1408/-176 with a new `dmrVoicePlayout` module and changes to the existing `bsOutbound`. It must land after #1550, and its fuzzer still shows 622 `voice_order` seeds. u192 takes the `dmr_emb_rx_push` API it needs. One identity bug is real in the shipped hotspot image: on an SFR hotspot, two queued network calls put call 2's source in call 1's embedded LC. When the hotspot line is revisited, extract the "embedded LC bound to the queued call" hunk first |
| RadioFoundry #1591 stub link check and carry-on | open [`8b3f32ca`](https://github.com/RadioFoundry/RadioFoundry/pull/1591/commits/8b3f32ca07a639c85ce60f7dc80e63e2d0919f12) | Defer to a flasher card after upstream merges | Our radios use the same stub routes (`CONFIG_STUB_ENTRY`): the STM32F4 loader on dm1701, md9600 and mduv380, and the HR_C7000 stub on dm32, db25d and dm36. Crucible's flasher uses them for install and update (`app.js` `stubRoute()`, `F4Stub`, `c7000ui.js`, `stub.js`), so an interrupted stub write can leave one of our radios without firmware, as in #1585. Recovery stays the ROM DFU (STM32) or the boot ROM loader (C7000), with a full power removal. Deferred because the PR is open, untested on a radio, flasher-side (deployed apart from firmware), and 7 of 19 `app.js` hunks conflict. It also changes the firmware banner text, with four translations |
| RadioFoundry #1558 `DMR_CALL_WAKEUP_LISTEN_MS` 360 ms | part of [`954ae3c6`](https://github.com/RadioFoundry/RadioFoundry/pull/1558/commits/954ae3c6a6f88b32633379a189ed38c838cb9a2f) | Defer | ETSI value, but untested on a repeater. Crucible keeps 600 ms (u185). A revisit needs an A/B of 600 ms against 360 ms on the same repeater, recording time to permit, failed wake-ups and the attempts used |
| Fork d571b234 APRS `dmr_ready` gating | [`d571b234`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/d571b2344ee7bc42a7fa3ab65135a276ebde53d5) | Defer to 0.11.0 | Split from u187. It is a behavior change: a new view field, `aprs_send_now` refusing a DMR-only Send now off DMR, `aprs_ax25_can_send_is`, no `dmr_failed`, and the beacon timer no longer reset. It rewrites existing test lines and `aprs.md` §8. GPL-3.0-or-later, so it needs credit if taken |
| RadioFoundry #1469 + #1332 scan timing defines | merged [`8e4ca588`](https://github.com/RadioFoundry/RadioFoundry/commit/8e4ca588dc42595c9124a352808ebaa2dbeff7ea), [`f77e17f2`](https://github.com/RadioFoundry/RadioFoundry/commit/f77e17f2c50c09077f5da18043acef77951b44c2) | No 0.10.1 action. Arrives with the next upstream merge | [Merge rule below](#next-upstream-merge). Crucible's carried change is the zone settle (u88, `cef09eca7`, 25 ms). The stored `scan_dwell_ms` is old upstream behavior with no menu in Crucible, so take #1469's board dwell and #1332's measured DM-32UV dwell |
| RadioFoundry #1331 MD-380 scan timing | merged [`62c516ff`](https://github.com/RadioFoundry/RadioFoundry/commit/62c516ff62e6ecc17e76f1f2dc3a09bf73127956) | No action. Arrives with the next merge | The merged commit touches only `boards/md380/board.mk`, which is not shipped |
| RadioFoundry #1624 Quick 6 Talkaround without VOX | open [`e9304def`](https://github.com/RadioFoundry/RadioFoundry/pull/1624/commits/e9304def8b75530fc9fd7870e2fa160ada54b462) | Skip | Not MD-380-specific: it touches every `CONFIG_VOX=n` build (DB25-D PRO, DM-32UV, DM-36, hotspot). But Crucible's ADR 009 Quick table has no VOX tile, and u171 shipped the Talkaround and Reverse keys. It is a feature |
| Fork d571b234 APRS keypad entry | [`d571b234`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/d571b2344ee7bc42a7fa3ab65135a276ebde53d5) | Skip | New UI and strings. The order fix is u187 |
| Fork P25 Phase 2 | [`52ec6d21`](https://github.com/donttellmeimcute/DM32-nxdn-p25/blob/52ec6d212ff60cee4a88d2b6b76589b7b02e0005/docs/p25-phase2.md) | Skip | Trunked only (`P25T`), and Crucible ships P25 trunking off. TX needs measured calibration, and the build drops DMR call replay to fit RAM |

## Open PR recheck

Rechecked on 2026-12-08 with `gh pr view`, at release-branch time. All eight PRs are still open, and each head is the
one the cards pin, so no taken card has to follow a new head. RadioFoundry `main` is still `62c516ff6`, and the fork's
`main` is still `52ec6d212`.

| PR | State | Head | Pinned by | Changed |
| --- | --- | --- | --- | --- |
| [#1548](https://github.com/RadioFoundry/RadioFoundry/pull/1548) | Open | `3e148913` | u190 | No |
| [#1550](https://github.com/RadioFoundry/RadioFoundry/pull/1550) | Open | `3755d40f` | u191, u192, u189, u195 | No |
| [#1553](https://github.com/RadioFoundry/RadioFoundry/pull/1553) | Open | `5ad5bc46` | Deferral | No |
| [#1558](https://github.com/RadioFoundry/RadioFoundry/pull/1558) | Open | `954ae3c6` | u185, wake-up deferral | No |
| [#1591](https://github.com/RadioFoundry/RadioFoundry/pull/1591) | Open | `8b3f32ca` | Deferral | No |
| [#1609](https://github.com/RadioFoundry/RadioFoundry/pull/1609) | Open | `76ad1eeb` | u186 | No |
| [#1615](https://github.com/RadioFoundry/RadioFoundry/pull/1615) | Open | `2a7004b9` | u193 | No |
| [#1624](https://github.com/RadioFoundry/RadioFoundry/pull/1624) | Open | `e9304def` | Skip | No |

## Next upstream merge

The #1469 checklist. Expect a conflict in `scan_config` (`core/radio/radio_sm.c` L5937-L5951 at v0.10.0). Resolve it
as follows:

- Keep `RADIO_SCAN_ZONE_SETTLE_MS` for `SCAN_ZONE`. That is Crucible's carried change.
- Take #1469's overridable board defines (`RADIO_SCAN_DWELL_MS`, the probe times, `SCAN_SETTLE_MS`),
  `RADIO_DUAL_DWELL_MS` and the use of the board dwell in place of the stored `scan_dwell_ms`.
- Take #1332's DM-32UV `SCAN_SETTLE_MS=45`, `RADIO_SCAN_DWELL_MS=75`. Since the DM-36 includes
  `boards/dm32/board.mk`, decide whether the DM-36 inherits them or overrides them back.
- Keep `scan_ctcss_min_ms`.
- Port `test_scan_board_dwell`, and confirm u88's zone-scan stop-time tests still pass.

## Review checkpoints

- [x] Record the dispositions, the pinned heads and the #1469 checklist on this page (u194).
- [x] Recheck the open PRs at release-branch time. No PR merged and no head changed.
- [ ] At the next upstream merge, apply the #1469 checklist and record the result in that merge's sync notes.

[Review tracker #419](https://github.com/wc8mi/crucible/issues/419) · [0.10.0 precedent](upstream-sync-0.10.0.md) ·
[RadioFoundry #1469](https://github.com/RadioFoundry/RadioFoundry/pull/1469)
