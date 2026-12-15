// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The dstar section: D-STAR on the channel (docs/spec/dstar.md 9, core/radio/radio_dstar.h): the call heard, what the
// board's provider gives D-STAR, the engine's and the voice path's counters. "dstar.built=0" without CONFIG_DSTAR
#include "config.h"
#include "debuglink/debuglink.h"
#if CONFIG_DSTAR
#include "radio/radio_dstar.h"
#endif

void debuglink_view_dstar(const radio_view_t *v, dl_text_t *t)
{
#if CONFIG_DSTAR
	const radio_dstar_view_t *d = &v->dstar;
	radio_dstar_stats_t c;

	// The call heard now, or the last one (on=0: the engine is not running on this channel). hdr=0: no header yet
	// (a late join reads it from the slow data); the callsigns are blank until it comes
	dl_text(t, "dstar.built=1\ndstar.on=%u\ndstar.fit=%u\n", (d->flags & RADIO_DSTAR_ON) != 0, d->fit);
	dl_text(t, "dstar.rx=%u\ndstar.rx.played=%u\ndstar.rx.late=%u\ndstar.rx.hdr=%u\ndstar.rx.rpt=%u\n",
		(d->flags & RADIO_DSTAR_RX) != 0, (d->flags & RADIO_DSTAR_PLAYED) != 0,
		(d->flags & RADIO_DSTAR_LATE) != 0, (d->flags & RADIO_DSTAR_HDR) != 0, (d->flags & RADIO_DSTAR_RPT) != 0);
	dl_text(t, "dstar.rx.my=%s\ndstar.rx.sfx=%s\ndstar.rx.ur=%s\ndstar.rx.rpt1=%s\ndstar.rx.rpt2=%s\ndstar.rx.msg=%s\n",
		d->my, d->suffix, d->ur, d->rpt1, d->rpt2, d->msg);
	// The caller's D-PRS position, with the D-PRS setting on (pos=0: none, or the setting off)
	dl_text(t, "dstar.rx.pos=%u\ndstar.rx.lat_e7=%d\ndstar.rx.lon_e7=%d\n", (d->flags & RADIO_DSTAR_POS) != 0,
		(int)d->lat_e7, (int)d->lon_e7);
	// The last message and position heard, past their calls (dstar.md 9.1): whose, and when (hal_millis)
	radio_dstar_last_t last;
	const radio_dstar_last_t *l = &last;
	radio_dstar_last(&last);
	dl_text(t, "dstar.last.msg=%s\ndstar.last.msg_my=%s\ndstar.last.msg_ms=%u\n", l->msg, l->msg_my,
		(unsigned)l->msg_ms);
	dl_text(t, "dstar.last.pos=%u\ndstar.last.pos_my=%s\ndstar.last.lat_e7=%d\ndstar.last.lon_e7=%d\n"
		"dstar.last.pos_ms=%u\n", l->pos, l->pos_my, (int)l->lat_e7, (int)l->lon_e7, (unsigned)l->pos_ms);
	// Transmit: built (CONFIG_DSTAR_TX; 0: PTT is refused), the engine's state (air_tx_state_t), no callsign to send
	// as, and why the last PTT was refused (TXDENY_*)
#if CONFIG_DSTAR_TX
	dl_text(t, "dstar.tx.built=1\ndstar.tx=%u\ndstar.tx.no_call=%u\ndstar.tx.deny=%u\n", d->tx,
		(d->flags & RADIO_DSTAR_NO_CALL) != 0, v->tx_deny);
#else
	dl_text(t, "dstar.tx.built=0\ndstar.tx.deny=%u\n", v->tx_deny);
#endif
	radio_dstar_stats(&c);
	dl_text(t, "dstar.begins=%u\ndstar.begin_fails=%u\ndstar.rx_calls=%u\ndstar.rx_chunks=%u\n",
		(unsigned)c.begins, (unsigned)c.begin_fails, (unsigned)c.air.rx_calls, (unsigned)c.air.rx_chunks);
	// The engine: headers decoded, headers whose FCS failed, coded bits the header decoder corrected, late joins,
	// voice frames, calls ended by the end pattern or by the signal lost
	dl_text(t, "dstar.headers=%u\ndstar.hdr_fail=%u\ndstar.hdr_fixed=%u\ndstar.late=%u\ndstar.frames=%u\n",
		(unsigned)c.headers, (unsigned)c.hdr_fail, (unsigned)c.hdr_fixed, (unsigned)c.late, (unsigned)c.frames);
	dl_text(t, "dstar.ends=%u\ndstar.lost=%u\ndstar.positions=%u\n", (unsigned)c.ends, (unsigned)c.lost,
		(unsigned)c.positions);
	// The voice path: frames played, frames the FEC could not trust, bits it corrected, blocks concealed, blocks with
	// nothing queued, frames dropped with the queue full
	dl_text(t, "dstar.v_frames=%u\ndstar.v_bad=%u\ndstar.v_bits=%u\ndstar.v_concealed=%u\ndstar.v_underruns=%u\n",
		(unsigned)c.v_frames, (unsigned)c.v_bad, (unsigned)c.v_bits, (unsigned)c.v_concealed,
		(unsigned)c.v_underruns);
	dl_text(t, "dstar.v_overflows=%u\n", (unsigned)c.v_overflows);
#if CONFIG_DSTAR_TX
	// Transmissions, voice frames the encoder had none ready for (silence sent), the provider's underruns, symbols sent
	dl_text(t, "dstar.tx_calls=%u\ndstar.tx_filler=%u\ndstar.tx_underruns=%u\ndstar.tx_syms=%u\n",
		(unsigned)c.air.tx_calls, (unsigned)c.air.tx_filler, (unsigned)c.air.tx_underruns, (unsigned)c.air.tx_syms);
	// What a transmission sends: a TX message set, Send D-PRS on, the last D-PRS line's length (0: none sent)
	radio_dstar_tx_info_t ti;
	radio_dstar_tx_info(&ti);
	dl_text(t, "dstar.tx.msg=%u\ndstar.tx.dprs_on=%u\ndstar.tx.dprs_len=%u\n", ti.msg, ti.dprs_on, ti.dprs_len);
	// The last transmission: voice frames, and those whose slow data carried the header, the message, D-PRS
	dl_text(t, "dstar.tx.frames=%u\ndstar.tx.slow_hdr=%u\ndstar.tx.slow_msg=%u\ndstar.tx.slow_dprs=%u\n",
		(unsigned)c.tx_frames, (unsigned)c.tx_slow_hdr, (unsigned)c.tx_slow_msg, (unsigned)c.tx_slow_dprs);
#endif
#else
	(void)v;
	dl_text(t, "dstar.built=0\n");
#endif
}

void debuglink_dstar_reset(void)
{
#if CONFIG_DSTAR
	radio_dstar_reset_stats();
#endif
}
