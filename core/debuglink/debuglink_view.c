// SPDX-License-Identifier: MIT AND GPL-3.0-or-later
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// Copyright (c) 2026 Henri Lavikainen OH6HL (changes)
// The radio view as key=value text for GET_VIEW (docs/spec/debuglink.md 3.7). One key per line; keys are stable
// (DL_VIEW_VERSION is bumped when one changes meaning or goes away); new keys may appear anywhere in a section.
#include <string.h>
#include "config.h"
#include "board.h"
#include "app/temp.h"
#include "hal_time.h"
#include "debuglink/debuglink.h"
#include "hostlink/hostlink.h"
#include "input/input.h"
#include "ui/ui.h"
#include "ui/i18n.h"
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_tag.h"
#include "codeplug/zone_edit.h"
#include "settings/settings.h"
#include "radio/noise_floor.h"
#include "radio/ref_trim.h"
#include "radio/tx_limit.h"
#include "radio/pa_keyup.h"
#include "storage/storage.h"
#if CONFIG_DMR
#include "codeplug/dmr_iddb.h"
#endif
#if CONFIG_CLOCK
#include "clock/clock.h"
#endif
#if CONFIG_VOICE_CAPTURE
#include "dmr/ambe/ambeVoice.h"
#endif
#if CONFIG_DMR_DATA_CORE
#include "codeplug/codeplug_kv.h"
#endif
#if CONFIG_APRS
#include "aprs/aprs.h"
#endif
#if CONFIG_NET_USRP
#include "usbaudio/usrp_net.h"
#endif
#if CONFIG_CPS_OPENFW
#include "cps/cps_openfw.h"
#endif
#if CONFIG_CPS_FAST
#include "cps/cps_fast.h"
#endif
#if CONFIG_HOTSPOT
#include "hotspot/hotspot.h"
#if CONFIG_SFR
#include "hotspot/hotspotSfr.h"
#endif
#endif
#if CONFIG_SFR
#include "radio/radio_sfr.h"
#endif
#if CONFIG_DMR_IP_GATEWAY
#include "hostlink/hostlink_net.h"
#include "hostlink/hostlink_net_air.h"
#include "dmr/ipGateway.h"
#if CONFIG_NET_PPP
#include "net/ppp.h"
#endif
#endif
#if CONFIG_HOTSPOT_AIR
#include "hotspot/hotspotAir.h"
#endif
#if CONFIG_HOTSPOT_M17
#include "hotspot/hotspotM17.h"
#endif
#if CONFIG_HOTSPOT_NXDN
#include "hotspot/hotspotNxdn.h"
#endif
#if CONFIG_HOTSPOT_YSF
#include "hotspot/hotspotYsf.h"
#endif
#if CONFIG_HOTSPOT_DSTAR
#include "hotspot/hotspotDstar.h"
#endif

static const char *state_key(uint8_t s)
{
	static const char *const names[] = { "idle", "rx", "tx", "tx_denied" };
	return s < 4 ? names[s] : "?";
}

// The channel's mode (radio_mode_t) as the view names it
static const char *mode_key(uint8_t m)
{
	static const char *const names[] = { "fm", "dmr", "p25", "nxdn", "ysf", "m17", "dstar" };
	return m < sizeof(names) / sizeof(names[0]) ? names[m] : "?";
}

static const char *deny_key(uint8_t d)
{
	static const char *const names[] = { "none", "rx_only", "band", "timeout", "no_freq", "mode", "no_codec",
					     "no_dmr", "busy", "no_repeater", "rejected", "hotspot", "no_id", "inhibit",
					     "battery", "am", "bcast", "sfr_rpt", "hwopt", "refused", "ceased", "bench",
					     "trunk", "air_no_tx", "aes_key", "aes_wait", "not_dmr",
					     "data_encrypted", "aes_migration", "encrypted", "modem_fault", "modem_version", "no_pa_cal" };
	return d < sizeof(names) / sizeof(names[0]) ? names[d] : "?";
}

static void tone(dl_text_t *t, const char *key, const subtone_t *s)
{
	static const char *const types[] = { "none", "ctcss", "dcs", "dcs_inv" };
	dl_text(t, "%s=%s:%u\n", key, s->type < 4 ? types[s->type] : "?", s->value);
}

static void core_section(const radio_view_t *v, dl_text_t *t)
{
	const char *pw = board_power_name(v->power, v->ch.tx_hz);
	static const char *const sources[] = { "none", "builtin", "open-firmware" };

	dl_text(t, "view=%u\n", DL_VIEW_VERSION);
	dl_text(t, "state=%s\n", state_key((uint8_t)v->state));
	dl_text(t, "tx_deny=%s\n", deny_key(v->tx_deny));
	dl_text(t, "data_deny=%s\npacket_deny=%s\n", deny_key(v->data_deny), deny_key(v->packet_deny));
	dl_text(t, "can_tx=%u\n", board_can_tx() ? 1u : 0u);
	{
		tx_limit_info_t l;
		tx_limit_get(&l, NULL, 0);
		dl_text(t, "txlim=%s\ntxlim.n=%u\ntxlim.refused=%u\ntxlim.last_hz=%u\n",
			l.block ? "block" : l.n != 0 ? "list" : "off", l.n, (unsigned)l.refused, (unsigned)l.last_hz);
	}
	dl_text(t, "mode=%s\n", mode_key(v->ch.mode));
	dl_text(t, "am=%u\nam_fault=%u\nbcast=%u\nbcast_fault=%u\nbcast_khz=%u\n", v->am, v->am_fault, v->bcast, v->bcast_fault,
		(unsigned)v->bcast_khz);
	dl_text(t, "vfo=%u\nvfo_index=%u\n", v->vfo, v->vfo_index);
#if CONFIG_SATELLITE_TLE
	radio_satellite_view_t satellite;
	bool have_satellite = radio_get_satellite_view(&satellite);
	dl_text(t, "satellite.tracking=%u\nsatellite.index=%u\nsatellite.status=%u\nsatellite.pass_valid=%u\n",
		satellite.tracking.tracking, satellite.tracking.index, satellite.tracking.status,
		have_satellite && satellite.valid);
	// The session's squelch in force (0 open .. 9): the pass squelch, or with squelch_wait 1 the level the radio waits
	// on before AOS; none: the radio's own squelch (satellite.md, Pass squelch)
	if (satellite.tracking.tracking && satellite.tracking.squelch <= 9u)
		dl_text(t, "satellite.squelch=%u\nsatellite.squelch_wait=%u\n", satellite.tracking.squelch,
			satellite.tracking.squelch_wait);
	else
		dl_text(t, "satellite.squelch=none\n");
#endif
#if CONFIG_CLOCK
	{
		// UTC seconds as an unsigned (good to 2106), where it came from and how long ago; clock.rtc: the board has one
		static const char *const clock_src[] = { "none", "rtc", "manual", "host", "gps" };
		int64_t utc_s = 0;
		uint8_t src = CLOCK_SRC_NONE;
		uint32_t now = hal_millis();
		bool set = clock_now(&utc_s, &src, now);
		dl_text(t, "clock.utc=%u\nclock.src=%s\nclock.age_s=%u\nclock.rtc=%u\n", set ? (unsigned)utc_s : 0u,
			clock_src[src <= CLOCK_SRC_GPS ? src : 0], set ? (unsigned)clock_age_s(now) : 0u,
			board.system != NULL && board.system->rtc_get != NULL);
	}
#endif
	dl_text(t, "zone_index=%u\nzone_pos=%u\nzone_size=%u\nzone_count=%u\n", v->zone_index, v->zone_pos, v->zone_size,
		(unsigned)codeplug_zone_count());
	dl_text_kv_str(t, "zone_name", v->zone_name);
	dl_text(t, "channel_number=%u\n", v->channel_number);
	dl_text_kv_str(t, "channel_name", v->ch.name);
	dl_text(t, "rx_hz=%u\ntx_hz=%u\n", (unsigned)v->ch.rx_hz, (unsigned)v->ch.tx_hz);
	dl_text(t, "power=%u\n", v->power);
	dl_text_kv_str(t, "power_name", pw);
	dl_text(t, "power_count=%u\n", board.power_count);
	// Every level's name at the channel's transmit frequency (per band), so a host picks a level by its power
	dl_text(t, "power_names=");
	for (uint8_t l = 0; l < board.power_count; l++) {
		dl_text(t, l ? "/%s" : "%s", board_power_name(l, v->ch.tx_hz));
	}
	dl_text(t, "\n");
	dl_text(t, "temporary=%u\ntemp=0x%02x\n", v->temporary, v->temp);
	dl_text(t, "split=%u\nsplit_ok=%u\n", v->split, v->split_ok);	// radio-features.md 6.3
	dl_text(t, "squelch=%u\nmonitor=%u\ntone_ok=%u\n", v->squelch, v->monitor, v->tone_ok);
#if CONFIG_TONE_SEARCH
	// Tools > Tone search (radio/tone_search.h): what it does now, and the tone it found
	static const char *const tsearch[] = { "idle", "wait", "check", "found", "none" };
	dl_text(t, "tsearch=%s\n", v->tone_search < 5 ? tsearch[v->tone_search] : "?");
	tone(t, "tsearch.found", &v->tone_search_found);
#endif
#if CONFIG_MODE_SEARCH
	// Tools > Mode search (radio/mode_search.h): what it does now, the mode it tries or found, and what it heard
	static const char *const msearch[] = { "idle", "run", "found", "none" };
	static const char *const ms_mode[] = { "dmr", "ysf", "nxdn", "p25", "m17", "nxdn9600", "dstar" };
	dl_text(t, "msearch=%s\n", v->mode_search < 4 ? msearch[v->mode_search] : "?");
	dl_text(t, "msearch.mode=%s\n", v->mode_search == 0 || v->mode_search == 3 ? "" :
		v->mode_search_mode < 7 ? ms_mode[v->mode_search_mode] : "?");
	dl_text(t, "msearch.id=%u\nmsearch.ts=%u\n", v->mode_search == 2 ? v->mode_search_id : 0,
		v->mode_search == 2 ? v->mode_search_ts : 0);
#endif
	dl_text(t, "rssi_dbm=%d\nnoise=%u\nsql_close=%u\n", v->rssi_dbm, v->noise, v->sql_close);
#if CONFIG_SQL_TONE_HOLD
	// The Experimental squelch: the setting (SETTING 125), then radio_tsq_view_t's counts since boot, for a test away
	// from the computer
	radio_settings_t rs;
	radio_get_settings(&rs);
	dl_text(t, "set.tone_hold=%u\nset.sql_floor_vhf=%d\nset.sql_floor_uhf=%d\n", rs.tone_hold, rs.sql_floor_dbm[0],
		rs.sql_floor_dbm[1]);
	const radio_tsq_view_t *q = &v->tsq;
	dl_text(t, "tsq.active=%u\ntsq.grace=%u\ntsq.grace_max=%u\ntsq.last_noise=%u\ntsq.opens=%u\ntsq.rides=%u\n",
		q->active, q->grace, q->grace_max, q->last_noise, q->opens, q->rides);
	dl_text(t, "tsq.close_gone=%u\ntsq.close_lost=%u\ntsq.close_tail=%u\ntsq.close_max=%u\ntsq.tail_hook=%u\n",
		q->close_gone, q->close_lost, q->close_tail, q->close_max, board.radio->rx_tone_tail != NULL);
	// The noise floor per band (radio/noise_floor.h): learned (none before an idle poll), samples, ms since the last
	// one (as of the view), opens the floor line refused; the band tuned now and whose floor rules it
	static const char *const band[] = { "vhf", "uhf" };
	uint32_t now = hal_millis();
	for (unsigned b = 0; b < 2; b++) {
		if (q->floor_dbm[b] == NOISE_FLOOR_NONE) {
			dl_text(t, "floor.%s=none\n", band[b]);
		} else {
			dl_text(t, "floor.%s=%d\n", band[b], q->floor_dbm[b]);
		}
		dl_text(t, "floor.%s_n=%lu\nfloor.%s_age_ms=%lu\nfloor.%s_refused=%u\n", band[b], (unsigned long)q->floor_n[b],
			band[b], (unsigned long)(q->floor_n[b] != 0 ? now - q->floor_ms[b] : 0), band[b], q->floor_refused[b]);
	}
	dl_text(t, "floor.band=%s\nfloor.src=%s\n", band[q->floor_band & 1u], q->floor_set ? "set" : "learned");
#endif
	// The second receiver's last status (hal_rx2.h): all 0 on a radio with one receiver
	rx2_status_t r2 = { 0 };
	if (board.rx2 != NULL) {
		board.rx2->status(&r2);
	}
	dl_text(t, "rx2.up=%u\nrx2.tuned=%u\nrx2.active=%u\nrx2.heard=%u\nrx2.dmr=%u\nrx2.sense=%u\nrx2.rssi_dbm=%d\n", r2.up,
		r2.tuned, r2.active, r2.heard, r2.dmr, r2.sense, r2.rssi_dbm);
	dl_text(t, "tx_elapsed_ms=%u\ntot_s=%u\n", (unsigned)v->tx_elapsed_ms, v->tot_s);
	dl_text(t, "last_rx_ms=%u\nlast_tx_ms=%u\ntx_auto=%u\nwakes=%u\n", (unsigned)v->last_rx_ms,
		(unsigned)v->last_tx_ms, v->tx_auto, radio_view_wakes(v));
	dl_text(t, "vfo_step_hz=%u\nvfo_drop=%u\nvfo_profile=%u\nsafe_start=%u\n", (unsigned)v->vfo_step_hz, v->vfo_drop,
		v->vfo_profile, v->safe_start);
	dl_text(t, "codeplug=%s\n", v->source < 3 ? sources[v->source] : "?");
	dl_text(t, "hotspot=%u\n", v->hotspot);
	if (v->hotspot) {
		dl_text(t, "hs_power=%u\n", v->hs_power);	// the power level the hotspot keys (the host's RF level)
	}
	uint32_t handled, dropped;
	radio_req_stats(&handled, &dropped);
	dl_text(t, "req_handled=%u\nreq_dropped=%u\nch_read_errors=%u\n", (unsigned)handled, (unsigned)dropped,
		(unsigned)codeplug_channel_errors());
	dl_text(t, "serial=%u\n", (unsigned)radio_view_serial());
}

// The transmit power's keys (power calibration, the DMR PA key-up), empty on a radio without either: in the core
// section until view version 6, where they made it outgrow a reply (truncated=1 before hs_power)
static void power_section(const radio_view_t *v, dl_text_t *t)
{
	if (board.radio != NULL && board.radio->tx_drive_level != NULL) {
		// The PA drive of each level at the channel's transmit frequency (power calibration)
		dl_text(t, "tx_drive=");
		for (uint8_t l = 0; l < board.power_count; l++) {
			dl_text(t, l ? "/%u" : "%u", (unsigned)board.radio->tx_drive_level(v->ch.tx_hz, l));
		}
		dl_text(t, "\n");
	}
#if CONFIG_DMR
	const pa_keyup_cfg_t *ku = pa_keyup_cfg();
	if (ku != NULL) {
		// The DMR PA key-up's constants (RADIO op 37), the board's limits (the earliest point, the highest drive) and
		// the last key-up: its drives and times, and the table's top drive and anchor it was planned against
		uint16_t top, ref, ahead, max;
		pa_keyup_t k = pa_keyup_last(&top, &ref);
		pa_keyup_limits(&ahead, &max);
		dl_text(t, "pa_keyup=%u/%u/%u/%u/%u/%u/%u/%u\n", (unsigned)ku->dead_pm, (unsigned)ku->knee_us,
			(unsigned)ku->slope_us, (unsigned)ku->window_us, (unsigned)ku->settle_us, (unsigned)ku->pa_us,
			(unsigned)ku->ease_pm, (unsigned)ku->lift_pm);
		dl_text(t, "pa_keyup.limits=%u/%u\n", (unsigned)ahead, (unsigned)max);
		dl_text(t, "pa_keyup.last=%u/%u/%u/%u/%u/%u/%u\n", (unsigned)k.boost, (unsigned)k.drive, (unsigned)k.boost_us,
			(unsigned)k.pa_us, (unsigned)k.drive_us, (unsigned)top, (unsigned)ref);
	}
#endif
}

static void channel_section(const radio_view_t *v, dl_text_t *t)
{
	const channel_t *c = &v->ch;

	dl_text_kv_str(t, "ch.name", c->name);
	dl_text(t, "ch.rx_hz=%u\nch.tx_hz=%u\n", (unsigned)c->rx_hz, (unsigned)c->tx_hz);
#if CONFIG_REPEATER_OPERATION
	dl_text(t, "ch.repeater_operation=%u\nch.repeater_reply=%u\nch.repeater_reply_seq=%u\n",
		(unsigned)v->repeater_operation, (unsigned)v->repeater_reply, (unsigned)v->repeater_reply_seq);
#endif
	dl_text(t, "ch.mode=%s\n", mode_key(c->mode));
	dl_text(t, "ch.kind=%u\n", c->kind);	// channel-modes.md 4: 0 a plain channel
	dl_text(t, "ch.bw=%s\n", c->bw == RADIO_BW_25K ? "25k" : "12k5");
	tone(t, "ch.rx_tone", &c->rx_tone);
	tone(t, "ch.tx_tone", &c->tx_tone);
	if (c->power == CODEPLUG_POWER_DEFAULT) {
		dl_text(t, "ch.power=default\n");
	} else {
		dl_text(t, "ch.power=%u\n", c->power);
	}
	dl_text(t, "ch.rx_only=%u\n", c->rx_only);
	dl_text(t, "ch.color_code=%u\nch.timeslot=%u\n", c->color_code, c->timeslot);
	dl_text(t, "ch.contact=%u\nch.listen_list=%u\n", c->contact, c->listen_list);
	dl_text(t, "ch.dmr_id=%u\nch.dmo=%u\n", (unsigned)c->dmr_id, c->dmo);
	dl_text(t, "ch.tone_burst=%u\n", c->tone_burst);
	// The SFR bytes A and B as stored (sfr.h; 0,0 = none); dmr.sfr_role is the role in force
	dl_text(t, "ch.sfr=%u,%u\n", c->sfr_flag1 ? c->sfr_a : 0u, c->sfr_flag1 ? c->sfr_b : 0u);
	// The second receiver while it has dual watch's other channel (v->rx2): a signal or a call for us there, and the
	// DMR call's source. A HIL test sees a call on that channel here: the main receiver never goes there
	rx2_status_t r2;
	memset(&r2, 0, sizeof(r2));
	if (v->rx2 && board.rx2 != NULL) {
		board.rx2->status(&r2);
	}
	dl_text(t, "rx2.active=%u\nrx2.src=%u\n", r2.tuned && r2.active, (unsigned)r2.src);
}

// mtu_lines and ppp_lines are not inlined: net_link_section is, into debuglink_view_section, which is on the host
// task's deepest path (docs/dev/stack-check.md), and their locals would add to it
#if CONFIG_DMR_IP_GATEWAY
// MTUs (usb-network.md 3.2): the link's (DHCP option 26), the air's (one transmission; the ICMP next-hop MTU)
__attribute__((noinline)) static void mtu_lines(dl_text_t *t)
{
	ipGatewayStats_t gs;

	ipGatewayGetStats(&gs);
	dl_text(t, "net.mtu=%u\nnet.air_mtu=%u\nnet.air_too_big=%u\nnet.frag_needed=%u\nnet.up_too_big=%u\n",
		(unsigned)IPGW_LINK_MTU, (unsigned)IPGW_AIR_MTU, (unsigned)gs.airTooBig, (unsigned)gs.fragNeeded,
		(unsigned)gs.upTooBig);
}
#endif

#if CONFIG_NET_PPP
// The PPP link on the serial host port (docs/spec/ppp.md): LCP / IPCP states as RFC 1661 numbers them (9 open), the
// MRU each way (ppp.md 2)
__attribute__((noinline)) static void ppp_lines(dl_text_t *t)
{
	ppp_stats_t ps;

	ppp_stats(&ps);
	dl_text(t, "ppp.running=%u\nppp.ip_up=%u\nppp.lcp=%u\nppp.ipcp=%u\n", ppp_running(), ppp_ip_up(), ps.lcp, ps.ipcp);
	dl_text(t, "ppp.rx_frames=%u\nppp.tx_frames=%u\nppp.rx_errors=%u\n", (unsigned)ps.rx_frames,
		(unsigned)ps.tx_frames, (unsigned)ps.rx_errors);
	dl_text(t, "ppp.mru=%u\nppp.peer_mru=%u\n", ps.mru, ps.peer_mru);
}
#endif

// Its own section: with them the hotspot section outgrew a reply on radios with PPP (truncated=1 before hs.starts)
static void net_link_section(dl_text_t *t)
{
#if CONFIG_DMR_IP_GATEWAY
	mtu_lines(t);
#endif
#if CONFIG_NET_PPP
	ppp_lines(t);
#endif
#if !CONFIG_DMR_IP_GATEWAY && !CONFIG_NET_PPP
	dl_text(t, "net_link.built=0\n");
#endif
}

static void hotspot_section(dl_text_t *t)
{
	static const char *const modes[] = { "idle", "hotspot", "cps", "tnc" };
	hostlink_mode_t m = hostlink_mode();

	static const char *const leaves[] = { "none", "user", "closed", "gone", "idle" };
	hostlink_leave_t l = hostlink_last_leave();

	dl_text(t, "hostlink=%s\n", (unsigned)m < 4 ? modes[m] : "?");
	dl_text(t, "hostlink.left=%s\n", (unsigned)l < 5 ? leaves[l] : "?");
	dl_text(t, "hostlink.noise=%lu\n", (unsigned long)hostlink_hotspot_noise());
	dl_text(t, "hostlink.noise_bytes=%u\n", (unsigned)hostlink_noise_bytes());
	dl_text(t, "usb.network=%u\nusb.net_up=%u\n", hostlink_network_mode(),
		(board.netif != NULL) && board.netif->up());
#if CONFIG_DMR_IP_GATEWAY
	hostlink_net_stats_t ns;
	// The three settings fields read in place: no copy of the whole settings on the host task's stack (its deepest
	// path comes through here, stack-check.md) nor a static one (RAM is tight on some radios)
	const settings_t *cfg = settings_begin();
	uint8_t usb_mode = cfg->usb_mode;
	uint8_t net_flags = cfg->net_flags;
	uint32_t link_ip = cfg->net_link_ip;

	settings_end(hal_millis());	// nothing changed: nothing to save
	// Control station mode (docs/spec/usb-network.md 5): the stored settings and what is in force
	dl_text(t, "usb.boot_network=%u\nnet.passthrough=%u\nnet.passthrough_active=%u\nnet.fixed_link=%u\n",
		usb_mode == 1, (net_flags & SETTINGS_NET_PASSTHROUGH) != 0, hostlink_net_passthrough_active(),
		(net_flags & SETTINGS_NET_FIXED_LINK) != 0);
	dl_text(t, "net.link_ip=%08x\nnet.link_in_force=%08x\n", (unsigned)link_ip, (unsigned)ipGatewayFixedLink());

	hostlink_net_stats(&ns);
	dl_text(t, "net.host_ip=%08x\nnet.radio_ip=%08x\n", (unsigned)ipGatewayHostIP(), (unsigned)ipGatewayRadioIP());
	// The board's host netif: without one the gateway's answers have nowhere to go (a link can still negotiate)
	dl_text(t, "net.netif=%u\n", board.netif != NULL);
	dl_text(t, "net.frames_in=%u\nnet.to_air=%u\nnet.to_air_refused=%u\n", (unsigned)ns.frames_in,
		(unsigned)ns.to_air, (unsigned)ns.to_air_refused);
	dl_text(t, "net.packets_air=%u\nnet.packets_up=%u\nnet.packets_dropped=%u\n", (unsigned)ns.packets_air,
		(unsigned)ns.packets_up, (unsigned)ns.packets_dropped);
	hostlink_net_air_stats_t as;

	hostlink_net_air_stats(&as);
	// air_busy: dropped after waiting for a busy service or for too long in the queue (view 3; view 2 counted
	// packets refused because the service was busy); air_full: refused because the air queue was full
	dl_text(t, "net.air_sent=%u\nnet.air_busy=%u\nnet.air_dropped=%u\nnet.air_failed=%u\nnet.air_full=%u\n",
		(unsigned)as.sent, (unsigned)as.dropped, (unsigned)(as.dropped + as.too_long),
		(unsigned)as.failed, (unsigned)as.refused_full);
#endif
#if CONFIG_HOTSPOT
	hotspot_view_t h;
	hotspot_stats_t s;

	hotspot_get_view(&h);
	hotspot_get_stats(&s);
	dl_text(t, "hs.running=%u\nhs.transmitting=%u\nhs.receiving=%u\n", h.running, h.transmitting, h.receiving);
	dl_text(t, "hs.rx_hz=%u\nhs.tx_hz=%u\nhs.cc=%u\n", (unsigned)h.rx_hz, (unsigned)h.tx_hz, h.cc);
	dl_text(t, "hs.src=%u\nhs.dst=%u\nhs.group=%u\nhs.from_net=%u\n", (unsigned)h.src, (unsigned)h.dst, h.group,
		h.from_net);
	dl_text(t, "hs.net_frames=%u\nhs.net_dropped=%u\nhs.net_calls=%u\n", (unsigned)s.net_frames,
		(unsigned)s.net_dropped, (unsigned)s.net_calls);
	dl_text(t, "hs.rf_bursts=%u\nhs.rf_frames_up=%u\nhs.rf_lost=%u\n", (unsigned)s.rf_bursts,
		(unsigned)s.rf_frames_up, (unsigned)s.rf_lost);
	dl_text(t, "hs.events_dropped=%u\nhs.tx_rejected=%u\n", (unsigned)s.events_dropped, (unsigned)s.tx_rejected);
	dl_text(t, "hs.cwid_requests=%u\nhs.cwid_unsent=%u\nhs.enter_attempts=%u\n", (unsigned)s.cwid_requests,
		(unsigned)s.cwid_unsent, (unsigned)s.enter_attempts);
	dl_text(t, "hs.starts=%u\nhs.stops=%u\n", (unsigned)s.starts, (unsigned)s.stops);
	dl_text(t, "hs.cooling=%u\nhs.guard_trips=%u\nhs.guard_duty_trips=%u\nhs.duty_fill=%u\n", h.cooling,
		(unsigned)s.guard_trips, (unsigned)s.guard_duty_trips, h.duty_fill);
#else
	dl_text(t, "hs.built=0\n");
#endif
}

// The SFR (docs/spec/sfr.md), its own section: in the hotspot section the replies outgrew DL_REPLY_MAX and the last
// keys were cut off. The runner of whichever mode runs: a channel's repeater role, else the MMDVM hotspot's SFR mode
static void sfr_section(dl_text_t *t)
{
#if CONFIG_SFR
	radio_sfr_view_t c;
	bool on, keyed, busy;
	uint8_t slot;
	const sfrRunnerStats_t *st;
	const char *mode;

	radio_sfr_get_view(&c);
	on = c.on;
	keyed = c.keyed;
	busy = c.inbound_busy;
	slot = c.inbound_slot;
	st = &c.stats;
	mode = c.on ? "channel" : "off";
#if CONFIG_HOTSPOT
	hotspot_sfr_view_t f;

	if (!c.on) {
		hotspot_sfr_get_view(&f);
		on = f.on;
		keyed = f.keyed;
		busy = f.inbound_busy;
		slot = f.inbound_slot;
		st = &f.stats;
		mode = f.on ? "hotspot" : "off";
	}
#endif
	dl_text(t, "sfr.on=%u\nsfr.mode=%s\nsfr.keyed=%u\nsfr.busy=%u\nsfr.slots=%u>%u\n", on, mode, keyed, busy,
		slot + 1u, 2u - slot);
	dl_text(t, "sfr.rx=%u\nsfr.repeated=%u\nsfr.ignored=%u\nsfr.echo=%u\nsfr.bad_crc=%u\n",
		(unsigned)st->rx_bursts, (unsigned)st->rx_repeated, (unsigned)st->rx_ignored,
		(unsigned)st->rx_echo, (unsigned)st->rx_bad_crc);
	dl_text(t, "sfr.tx_bursts=%u\nsfr.tx_idle=%u\nsfr.tx_starts=%u\nsfr.up=%u\nsfr.up_lost=%u\n",
		(unsigned)st->tx_bursts, (unsigned)st->tx_idle, (unsigned)st->tx_starts,
		(unsigned)st->up_bursts, (unsigned)st->up_lost);
	dl_text(t, "sfr.tx_beacons=%u\nsfr.tx_gaps=%u\nsfr.evq_drops=%u\nsfr.split=%u\n", (unsigned)st->tx_beacons,
		(unsigned)st->tx_gaps, (unsigned)c.evq_drops, st->tx_split);
	// The second transmitter (hal_dmr_modem_t.tx_split_stats): ready, the last transmission's place, its counts
	dmr_split_stats_t sp;
	memset(&sp, 0, sizeof(sp));
	if (board.dmr != NULL && board.dmr->tx_split_stats != NULL) {
		board.dmr->tx_split_stats(&sp);
	}
	dl_text(t, "sfr.split_ready=%u\nsfr.split_remote=%u\nsfr.split_events=%u\nsfr.split_bursts=%u\n", sp.ready,
		sp.remote, (unsigned)sp.events, (unsigned)sp.bursts);
	dl_text(t, "sfr.split_ends_forced=%u\nsfr.split_fallbacks=%u\n", (unsigned)sp.ends_forced,
		(unsigned)sp.fallbacks);
	// Why bursts were ignored: on the outbound slot, another color code; the last one's CC and type (sfrRunner.h)
	dl_text(t, "sfr.ignored_slot=%u\nsfr.ignored_cc=%u\nsfr.last_ignored=%02x\n", (unsigned)st->rx_ignored_slot,
		(unsigned)st->rx_ignored_cc, st->last_ignored);
	// The repeated voice's AMBE FEC as heard (frames, Golay bits corrected, frames lost)
	dl_text(t, "sfr.rx_fec=%u/%u/%u\n", (unsigned)st->rx_fec_frames, (unsigned)st->rx_fec_bits,
		(unsigned)st->rx_fec_lost);
	dl_text(t, "sfr.rx_fec_pos=%u/%u/%u\n", (unsigned)st->rx_fec_pos[0], (unsigned)st->rx_fec_pos[1],
		(unsigned)st->rx_fec_pos[2]);
#else
	dl_text(t, "sfr.built=0\n");
#endif
}

static void link_section(dl_text_t *t)
{
	uint32_t c[DL_LINK_COUNTERS];

	debuglink_link_counters(c);
	dl_text(t, "uptime_ms=%u\n", (unsigned)hal_millis());
	dl_text(t, "ui.screen=%s\n", ui_screen_name());
	ui_app_status_t u;
	ui_get_status(&u);
	dl_text(t, "ui.depth=%u\nui.focus=%u\nui.count=%u\nui.locked=%u\nui.unlock_key=%s\nui.gps=%u\n", (unsigned)u.depth,
		(unsigned)u.focus, (unsigned)u.count, (unsigned)u.locked, u.unlock_key, (unsigned)u.gps);
	dl_text(t, "ui.banner=%s\nui.toast=%s\nui.query=%s\nui.draws=%u\nui.dual=%u\nui.knob=%s\n", u.banner, u.toast,
		u.query, (unsigned)u.draws, u.dual, u.knob);
	dl_text(t, "ui.row=%s\n", u.row);
	dl_text(t, "input.idle_ms=%u\nui.backlight=%u\nui.backlight_level=%u\nui.backlight_ramp=%u\n", (unsigned)input_idle_ms(),
		ui_backlight(), ui_backlight_level(), ui_backlight_ramping() ? 1u : 0u);
	if (board.display != NULL && board.display->panel != NULL) {
		// A board's hook fills only what it knows: the rest must read as not known, never as stack contents
		hal_display_panel_t pi = { .factory = -1 };
		board.display->panel(&pi);
		if (pi.factory < 0) {
			dl_text(t, "display.panel_raw=none\n");
		} else {
			dl_text(t, "display.panel_raw=0x%02x\n", (unsigned)pi.factory);
		}
		dl_text(t, "display.panel_type=%u\n", pi.type);
		if (pi.controller != NULL) {
			dl_text(t, "display.panel_controller=%s\n", pi.controller);
		}
		if (pi.source != NULL) {
			dl_text(t, "display.panel_source=%s\n", pi.source);
		}
		if (pi.id_read) {
			dl_text(t, "display.panel_id=%02x%02x%02x\ndisplay.panel_id_reg=%02x%02x%02x\n", pi.id[0], pi.id[1],
				pi.id[2], pi.id_reg[0], pi.id_reg[1], pi.id_reg[2]);
		}
	}
	dl_text(t, "input.source=%s\n", input_last_source() == INPUT_SRC_HOST ? "host" : "keys");
	debuglink_view_keys(t);
	dl_text(t, "input.raw_keys=0x%08x\ninput.injected=0x%08x\n", (unsigned)input_raw_keys(),
		(unsigned)input_injected_keys());
	dl_text(t, "input.encoder_total=%d\n", (int)input_encoder_total());
	dl_text(t, "input.switch_pos=%d\n", (int)input_switch_pos());
	hal_encoder_stats_t es;
	uint32_t deferred;
	bool stats = input_encoder_stats(&es, &deferred);
	if (stats) {
		// The decoder's view, before the UI: transitions / detents should be enc_steps; illegal stays near 0
		dl_text(t, "input.enc_detents=%d\ninput.enc_transitions=%u\ninput.enc_illegal=%u\n", (int)es.detents,
			(unsigned)es.transitions, (unsigned)es.illegal);
		dl_text(t, "input.enc_reversals=%u\ninput.enc_steps=%u\n", (unsigned)es.reversals,
			(unsigned)es.steps_per_detent);
		if (es.irq_watch) {
			// Lost encoder interrupts the scan found and served; the state is the first stall's (0 until one)
			dl_text(t, "input.enc_irqs=%u\ninput.enc_stalls=%u\n", (unsigned)es.irqs, (unsigned)es.stalls);
		}
	}
	dl_text(t, "input.enc_deferred=%u\n", (unsigned)deferred);
	hal_hand_mic_stats_t hm;
	if (input_hand_mic_stats(&hm)) {
		dl_text(t, "input.hmic_present=%u\ninput.hmic_ptt=%u\ninput.hmic_key=%u\n", (unsigned)hm.present,
			(unsigned)hm.ptt, (unsigned)hm.key);
		dl_text(t, "input.hmic_frames=%u\ninput.hmic_errors=%u\n", (unsigned)hm.frames, (unsigned)hm.errors);
	}
	hal_bt_stats_t bt;
	if (CONFIG_BT_PTT && input_bt_stats(&bt)) {	// the test first: a build without the lines, LTO or not
		dl_text(t, "input.bt_present=%u\ninput.bt_ptt=%u\ninput.bt_key=%u\ninput.bt_keys=%u\n", (unsigned)bt.present,
			(unsigned)bt.ptt, (unsigned)bt.key, (unsigned)bt.keys);
		dl_text(t, "input.bt_lines=%u\ninput.bt_errors=%u\ninput.bt_links=%u\n", (unsigned)bt.lines,
			(unsigned)bt.errors, (unsigned)bt.links);
	}
	dl_text(t, "input.long_ms=%u\ninput.ptt_downs=%u\n", (unsigned)input_long_ms(), (unsigned)input_ptt_downs());
	if (board.system != NULL && board.system->irq_unhandled != NULL) {
		// Interrupts with no handler, each masked for good by the platform's fallback: any count here is a bug
		uint32_t n, src;
		board.system->irq_unhandled(&n, &src);
		dl_text(t, "irq.unhandled=%u\n", (unsigned)n);
		if (n != 0) {
			dl_text(t, "irq.unhandled_src=%u\n", (unsigned)src);
		}
	}
	dl_text(t, "dl.frames=%u\ndl.bad_crc=%u\ndl.too_long=%u\ndl.timeouts=%u\n", (unsigned)c[0], (unsigned)c[1],
		(unsigned)c[2], (unsigned)c[3]);
	if (stats && es.stalls != 0) {
		// Last, as the section is near the reply size: a full reply drops this detail, never the counters above.
		// Three words each, hex: the interrupt controller's two mask words and request record, the GPIO bank's
		// pending, enabled and masked bits
		dl_text(t, "input.enc_stall_ms=%u\ninput.enc_stall_handler=%u\n", (unsigned)es.stall_ms,
			(unsigned)es.stall_handler_ok);
		dl_text(t, "input.enc_stall_pic=%08x,%08x,%08x\n", (unsigned)es.stall_irq_mask[0],
			(unsigned)es.stall_irq_mask[1], (unsigned)es.stall_irq_pending);
		dl_text(t, "input.enc_stall_gpio=%08x,%08x,%08x\n", (unsigned)es.stall_gpio_pending,
			(unsigned)es.stall_gpio_enabled, (unsigned)es.stall_gpio_masked);
	}
}

#if CONFIG_DMR_DATA_CORE
// The codeplug settings area (docs/spec/codeplug-settings.md 5). noinline: inlined, its flash reads would sit under
// the caller's frame on the host task's deepest path
static void __attribute__((noinline)) cpkv_section(dl_text_t *t)
{
	static const char *const states[] = { [CODEPLUG_KV_EMPTY] = "empty", [CODEPLUG_KV_VALID] = "valid",
		[CODEPLUG_KV_BAD] = "bad", [CODEPLUG_KV_NEWER] = "newer" };
	uint16_t len, keys;
	codeplug_kv_state_t s = codeplug_kv_info(&len, &keys);
	dl_text(t, "cpkv.state=%s\ncpkv.length=%u\ncpkv.keys=%u\n", states[s], len, keys);
}
#endif

#if CONFIG_DMR
// 1: a DMR ID database is stored but runs past its room, so none is used: load it again, smaller (voice-prompts.md 7).
// noinline: its header read stays off storage_section's frame
static void __attribute__((noinline)) iddb_section(dl_text_t *t)
{
	dl_text(t, "iddb.too_big=%u\n", (unsigned)dmr_iddb_too_big());
}
#endif

static void storage_section(dl_text_t *t)
{
	static const char *const loads[] = { "ram", "defaults", "loaded", "upgraded", "foreign" };
	static const char *const regions[] = { "none", "ours", "foreign" };
	static const char *const sources[] = { "none", "builtin", "open-firmware" };
	settings_stats_t ss;
	storage_stats_t st;
	codeplug_source_t src = codeplug_source();

	settings_get_stats(&ss);
	storage_get_stats(&st);
#if CONFIG_DMR
	iddb_section(t);
#endif
	dl_text(t, "settings.load=%s\nsettings.dirty=%u\nsettings.seq=%u\n", ss.load < 5 ? loads[ss.load] : "?", ss.dirty,
		(unsigned)ss.seq);
	dl_text(t, "settings.saves=%u\nsettings.erases=%u\nsettings.failures=%u\n", (unsigned)ss.saves,
		(unsigned)ss.erases, (unsigned)ss.failures);
	dl_text(t, "settings.sector=%u\nsettings.slot=%u\nsettings.skipped=%u\n", ss.sector, ss.slot, ss.skipped);
	// The fields shown, read in place: no copy of the whole settings on the host task's stack (its deepest path
	// comes through here, stack-check.md), and the lock not held while formatting
	const settings_t *sv = settings_begin();
	unsigned auto_lock_s = sv->auto_lock_s, long_press_ms = sv->long_press_ms, repeat_ms = sv->repeat_ms;
	unsigned mic_gain = sv->mic_gain, theme = settings_theme(sv), ui_flags = sv->ui_flags;
	int ref_trim = sv->ref_trim_ppb, ref_trim_vhf = sv->ref_trim_vhf_ppb;
	unsigned updown_home = settings_updown_home(sv), low_batt_pct = sv->low_batt_pct, auto_off_min = sv->auto_off_min;
	unsigned privacy_type = sv->privacy_type[0], privacy_active = sv->privacy_active;
	// bit 0 noise reduction off, bit 1 AGC on (settings_t.accent bits 6-7)
	unsigned audio_flags = (unsigned)((sv->accent & SETTINGS_AUDIO_MASK) >> SETTINGS_AUDIO_SHIFT);
	// The UI's language, as the UI takes the stored one (UI_SET_LANGUAGE in ui_app.c): none stored is the build's
	// default, one this image lacks is English (HIL tests read English text)
	uint8_t lang = lang_find((int32_t)((uint8_t)sv->lang[0] << 8 | (uint8_t)sv->lang[1]));

	settings_end(hal_millis());	// nothing changed: nothing to save
	dl_text(t, "settings.auto_lock_s=%u\nsettings.long_press_ms=%u\nsettings.repeat_ms=%u\nsettings.mic_gain=%u\n",
		auto_lock_s, long_press_ms, repeat_ms, mic_gain);
	dl_text(t, "settings.theme=%u\nsettings.ui_flags=%u\nsettings.updown_home=%u\nsettings.low_batt_pct=%u\n",
		theme, ui_flags, updown_home, low_batt_pct);
	dl_text(t, "settings.auto_off_min=%u\nsettings.privacy_type=%u\nsettings.privacy_active=%u\n", auto_off_min,
		privacy_type, privacy_active);
	dl_text(t, "settings.audio_flags=%u\nsettings.lang=%s\n", audio_flags,
		lang_code(lang_built(lang) ? lang : LANG_ENGLISH));
	// The reference trims (UHF, VHF): stored, and in effect (the SETTING op's, or - on a radio without one), and the
	// one the board has now (the band tuned last)
	dl_text(t, "settings.ref_trim=%d\nsettings.ref_trim_vhf=%d\n", ref_trim, ref_trim_vhf);
	if (ref_trim_available()) {
		dl_text(t, "ref_trim=%d\nref_trim_vhf=%d\nref_trim_board=%d\n", (int)radio_ref_trim(),
			(int)radio_ref_trim_vhf(), (int)radio_ref_trim_board());
		// What each trim moves a carrier at the band's calling frequency (440, 144 MHz) by, and the least the board
		// can move one there, in Hz (hal_radio_t.ref_trim_hz)
		dl_text(t, "ref_trim_hz=%d\nref_trim_vhf_hz=%d\nref_trim_step_hz=%d\nref_trim_vhf_step_hz=%d\n",
			(int)ref_trim_shift_hz(440000000u, radio_ref_trim()),
			(int)ref_trim_shift_hz(144000000u, radio_ref_trim_vhf()), (int)ref_trim_step_hz(440000000u),
			(int)ref_trim_step_hz(144000000u));
	} else {
		dl_text(t, "ref_trim=-\nref_trim_vhf=-\nref_trim_board=-\n");
	}
	dl_text(t, "storage.job_busy=%u\n", storage_job_busy());
	dl_text(t, "storage.sector_writes=%u\nstorage.sector_skips=%u\n", (unsigned)st.sector_writes,
		(unsigned)st.sector_skips);
	dl_text(t, "storage.replays=%u\nstorage.errors=%u\n", (unsigned)st.replays, (unsigned)st.errors);
	storage_region_t rg = storage_region();
	dl_text(t, "storage.region=%s\nstorage.journal=%s\n", (unsigned)rg < 3 ? regions[rg] : "?",
		rg == STORAGE_REGION_FOREIGN ? "foreign" : (rg == STORAGE_REGION_OURS ? "ok" : "none"));
	dl_text(t, "storage.foreign_slots=%u\nstorage.foreign_refusals=%u\nstorage.claim_pending=%u\n",
		st.foreign_slots, (unsigned)st.foreign_refusals, st.claim_pending);
	dl_text(t, "codeplug.source=%s\ncodeplug.serial=%u\n", (unsigned)src < 3 ? sources[src] : "?",
		(unsigned)codeplug_serial());
	uint16_t ev_good, ev_bad;
	codeplug_evidence(&ev_good, &ev_bad);
	dl_text(t, "codeplug.foreign=%u\ncodeplug.accepted=%u\ncodeplug.evidence=%u,%u\n", codeplug_foreign(),
		codeplug_acceptance() == CODEPLUG_ACCEPT_YES, ev_good, ev_bad);
	uint16_t other_tags;
	bool other = codeplug_tag_other_layout(&other_tags);
	dl_text(t, "codeplug.other_layout=%u\ncodeplug.other_tags=%u\n", other, other_tags);
	uint32_t zone_edits;
	uint8_t zone_last;
	zone_edit_stats(&zone_edits, &zone_last);
	dl_text(t, "zone.edits=%u\nzone.edit_last=%u\n", (unsigned)zone_edits, zone_last);
}

// The CPS shims' counters (were in the storage section until view version 5: with the codeplug keys it outgrew a
// reply)
static void cps_section(dl_text_t *t)
{
#if CONFIG_CPS_OPENFW
	cps_stats_t c;

	cps_get_stats(&c);
	// Where the image starts in the flash: what a CPS client adds to its addresses (0 on the STM32 radios)
	const hal_flash_map_t *fm = storage_map();
	dl_text(t, "cps.built=1\ncps.openfw_eeprom=0x%x\n", fm != NULL ? (unsigned)fm->openfw_eeprom : 0u);
	dl_text(t, "cps.requests=%u\ncps.reads=%u\ncps.commits=%u\n", (unsigned)c.requests, (unsigned)c.reads,
		(unsigned)c.commits);
	dl_text(t, "cps.refused=%u\ncps.overflows=%u\ncps.last=0x%02x\n", (unsigned)c.refused, (unsigned)c.overflows,
		c.last);
	dl_text(t, "cps.session=%u\ncps.pending=%u\ncps.junk=%u\n", c.session, c.pending, (unsigned)c.junk);
	dl_text(t, "cps.reboots_ignored=%u\n", (unsigned)c.reboots_ignored);
#else
	dl_text(t, "cps.built=0\n");
#endif
#if CONFIG_CPS_FAST
	cps_fast_stats_t f;

	cps_fast_get_stats(&f);
	dl_text(t, "cpsf.state=%u\ncpsf.read=%u\ncpsf.written=%u\ncpsf.commits=%u\ncpsf.refused=%u\n", f.state,
		(unsigned)f.blocks_read, (unsigned)f.blocks_written, (unsigned)f.commits, (unsigned)f.refused);
#endif
}

// The hotspot_air section: the MMDVM hotspot's raw air modes (docs/spec/hotspot-air.md 8): what the hotspot screen
// shows while one holds the radio, the shared layer's counters, and each mode's own. In a section of its own (hotspot
// and m17 each fill a reply on some radios). "hsair.built=0" without CONFIG_HOTSPOT_AIR
static void view_hotspot_air(dl_text_t *t)
{
#if CONFIG_HOTSPOT_AIR
	hotspot_view_t h;
	hotspot_air_stats_t s;
	const hotspot_air_mode_t *on = hotspot_air_on();

	hotspot_get_view(&h);
	hotspot_air_get_stats(&s);
	dl_text(t, "hsair.built=1\nhsair.modes=");
	for (uint8_t i = 0; hotspot_air_mode_at(i) != NULL; i++) {
		const hotspot_air_mode_t *m = hotspot_air_mode_at(i);

		dl_text(t, "%s%s%s", i ? "," : "", m->name, hotspot_air_available(m) ? "" : "-");	// "-": the provider can't
	}
	dl_text(t, "\nhsair.on=%s\nhsair.tx=%u\nhsair.rx=%u\nhsair.space=%u\n", on != NULL ? on->name : "",
		hotspot_air_transmitting(), hotspot_air_carrier(), on != NULL ? hotspot_air_space(on) : 0);
	dl_text(t, "hsair.call=%u\nhsair.from_net=%u\nhsair.code=%s%u\nhsair.src=%s\nhsair.dst=%s\n", h.air_call,
		h.air_from_net, h.air_code_name != NULL ? h.air_code_name : "", h.air_code, h.air_src, h.air_dst);
	dl_text(t, "hsair.net_frames=%u\nhsair.net_refused=%u\nhsair.tx_keyups=%u\nhsair.tx_frames=%u\n",
		(unsigned)s.net_frames, (unsigned)s.net_refused, (unsigned)s.tx_keyups, (unsigned)s.tx_frames);
	dl_text(t, "hsair.tx_fill=%u\nhsair.tx_preambles=%u\nhsair.rx_frames=%u\nhsair.rx_flywheel=%u\n",
		(unsigned)s.tx_fill, (unsigned)s.tx_preambles, (unsigned)s.rx_frames, (unsigned)s.rx_flywheel);
	dl_text(t, "hsair.rx_eot=%u\nhsair.rx_lost=%u\nhsair.rx_dropped=%u\nhsair.opens=%u\nhsair.open_fails=%u\n",
		(unsigned)s.rx_eot, (unsigned)s.rx_lost, (unsigned)s.rx_dropped, (unsigned)s.opens,
		(unsigned)s.open_fails);
	dl_text(t, "hsair.takes=%u\nhsair.gives=%u\n", (unsigned)s.takes, (unsigned)s.gives);
#if CONFIG_HOTSPOT_M17
	hotspot_m17_stats_t m;

	hotspot_m17_get_stats(&m);
	// LSFs decoded for the screen, and late-entry locks on a stream sync the next frame didn't confirm (noise kept
	// from the host)
	dl_text(t, "hsm17.lsf_ok=%u\nhsm17.lsf_bad=%u\nhsm17.rx_unconfirmed=%u\n", (unsigned)m.lsf_ok,
		(unsigned)m.lsf_bad, (unsigned)m.rx_unconfirmed);
#endif
#if CONFIG_HOTSPOT_NXDN
	hotspot_nxdn_stats_t x;

	hotspot_nxdn_get_stats(&x);
	// First and last frames decoded for the screen, and late-entry locks on an FSW the next frame didn't confirm
	dl_text(t, "hsnxdn.vcall_ok=%u\nhsnxdn.vcall_bad=%u\nhsnxdn.rx_unconfirmed=%u\n", (unsigned)x.vcall_ok,
		(unsigned)x.vcall_bad, (unsigned)x.rx_unconfirmed);
#endif
#if CONFIG_HOTSPOT_YSF
	hotspot_ysf_stats_t y;

	hotspot_ysf_get_stats(&y);
	// Headers and terminators decoded for the screen
	dl_text(t, "hsysf.head_ok=%u\nhsysf.head_bad=%u\nhsysf.lodev=%u\n", (unsigned)y.head_ok, (unsigned)y.head_bad,
		(unsigned)y.lodev);
#endif
#if CONFIG_HOTSPOT_DSTAR
	hotspot_dstar_stats_t d;

	hotspot_dstar_get_stats(&d);
	// Headers heard (decoded, FCS failed, bits corrected), headers coded for the air, end patterns, late entries,
	// silence frames in a gap and host frames whose data sync was moved to the count
	dl_text(t, "hsdstar.hdr_ok=%u\nhsdstar.hdr_bad=%u\nhsdstar.hdr_fixed=%u\nhsdstar.hdr_tx=%u\nhsdstar.eot_rx=%u\n"
		"hsdstar.late=%u\nhsdstar.tx_silence=%u\nhsdstar.tx_resync=%u\n", (unsigned)d.hdr_ok, (unsigned)d.hdr_bad,
		(unsigned)d.hdr_fixed, (unsigned)d.hdr_tx, (unsigned)d.eot_rx, (unsigned)d.late, (unsigned)d.tx_silence,
		(unsigned)d.tx_resync);
#endif
#else
	dl_text(t, "hsair.built=0\n");
#endif
}

// The temperature sensors and the fan (docs/spec/temperature.md): each sensor's kind, output in mV and temperature in
// 0.1 degree C, "-" where the board has none
static void sensors_section(dl_text_t *t)
{
#if !RFOUNDRY_TEMP
	dl_text(t, "sensor.count=0\nfan.on=-\n");	// not read in this build
#else
	static const char *const kinds[] = { "?", "pa", "board", "mcu", "battery" };
	const hal_temp_t *h = board.temp;
	dl_text(t, "sensor.count=%u\n", h != NULL ? h->count : 0u);
	temp_reading_t r;
	for (uint8_t i = 0; temp_read(h, i, &r); i++) {
		dl_text(t, "sensor.%u.kind=%s\n", i, r.kind < 5 ? kinds[r.kind] : "?");
		if (r.has_mv) {
			dl_text(t, "sensor.%u.mv=%u\n", i, r.mv);
		} else {
			dl_text(t, "sensor.%u.mv=-\n", i);
		}
		if (r.has_dc) {
			dl_text(t, "sensor.%u.dc=%d\n", i, r.dc);
		} else {
			dl_text(t, "sensor.%u.dc=-\n", i);
		}
	}
	if (h != NULL && h->fan_on != NULL) {
		dl_text(t, "fan.on=%u\n", h->fan_on() ? 1u : 0u);
	} else {
		dl_text(t, "fan.on=-\n");
	}
#endif
}

// The board's name and its own keys, each prefixed "board." (bring-up readings a HIL test checks; docs/spec/debuglink.md
// 3.7)
static void board_section(dl_text_t *t)
{
	char line[80];

	dl_text_kv_str(t, "board.name", board.name);
	dl_text(t, "board.variant_mismatch=%u\n", board_variant_mismatch() ? 1u : 0u);
	// The bands in Hz, so a HIL test skips a frequency the radio can't tune. In the core section until view version
	// 7, where a radio with many bands made it outgrow a reply (truncated=1 before hs_power)
	dl_text(t, "board.bands=");
	for (uint8_t i = 0; i < board_band_count(); i++) {
		dl_text(t, "%s%u-%u", i != 0 ? "," : "", (unsigned)board.bands[i].lo_hz, (unsigned)board.bands[i].hi_hz);
	}
	dl_text(t, "\n");
	for (uint8_t i = 0; board.view_line != NULL && i < 0xFFu && !t->full; i++) {
		if (!board.view_line(i, line, sizeof(line))) {
			break;
		}
		dl_text(t, "board.%s\n", line);
	}
}

// The voice frames captured, in order: 18 hex digits a frame, L a lost one
static void voice_cap_section(dl_text_t *t)
{
#if CONFIG_VOICE_CAPTURE
	const ambe_cap_entry_t *e;
	uint8_t want;
	uint8_t n = ambeVoiceCapture(&e, &want);
	dl_text(t, "vcap.built=1\nvcap.want=%u\nvcap.count=%u\nvcap.frames=", want, n);
	for (uint8_t i = 0; i < n; i++) {
		if (i != 0) {
			dl_text(t, ",");
		}
		if (e[i].lost) {
			dl_text(t, "L");
			continue;
		}
		for (uint8_t k = 0; k < sizeof e[i].frame; k++) {
			dl_text(t, "%02x", e[i].frame[k]);
		}
	}
	dl_text(t, "\n");
#else
	dl_text(t, "vcap.built=0\n");
#endif
}

// Indexed by number (DL_VIEW_TABLE)
#define DL_VIEW_NAME(id, n, name)	[n] = name,
static const char *const section_names[DL_VIEW_COUNT] = { DL_VIEW_TABLE(DL_VIEW_NAME) };
#undef DL_VIEW_NAME

const char *debuglink_view_name(uint8_t section)
{
	return (section < DL_VIEW_COUNT) ? section_names[section] : NULL;
}

void debuglink_view_section(uint8_t section, const radio_view_t *v, dl_text_t *t)
{
	if (section >= DL_VIEW_COUNT) {
		return;
	}
	dl_text(t, "section=%s\n", section_names[section]);
	// No default: a section without its case is a -Wswitch warning in the build that leaves it out
	switch ((dl_view_t)section) {
	case DL_VIEW_CORE:
		core_section(v, t);
		break;
	case DL_VIEW_CHANNEL:
		channel_section(v, t);
		break;
	case DL_VIEW_DMR:
		debuglink_view_dmr(0, v, t);
		break;
	case DL_VIEW_DMR_CALL:
		debuglink_view_dmr(1, v, t);
		break;
	case DL_VIEW_DMR_STATS:
		debuglink_view_dmr(2, v, t);
		break;
	case DL_VIEW_HOTSPOT:
		hotspot_section(t);
		break;
	case DL_VIEW_LINK:
		link_section(t);
		break;
	case DL_VIEW_FEATURES:
		debuglink_view_radio(v, t);
		break;
	case DL_VIEW_DMR_DATA:
		debuglink_view_dmr_data(0, t);
		break;
	case DL_VIEW_STORAGE:
		storage_section(t);
		break;
	case DL_VIEW_DMR_EXT:
		debuglink_view_dmr_ext(t);
		break;
	case DL_VIEW_DMR_DATA_STATS:
		debuglink_view_dmr_data(1, t);
		break;
	case DL_VIEW_ROAM:
		debuglink_view_roam(v, t);
		break;
	case DL_VIEW_APRS:
		debuglink_view_aprs(0, t);
#if CONFIG_APRS
		// The level an APRS RF transmission keys at (its own setting, else the radio's current one; HIL tests check
		// it before keying)
		dl_text(t, "aprs.tx_power=%u\n", aprs_tx_power(v->power));
#endif
#if CONFIG_MDC1200
		{
			radio_settings_t rs;
			radio_get_settings(&rs);
			debuglink_view_mdc(v, &rs, hal_millis(), t);
		}
#else
		debuglink_view_mdc(v, NULL, 0, t);	// mdc.built=0, without a copy of the settings
#endif
		debuglink_view_position(0, t);
		break;
	case DL_VIEW_APRS_SET:
		debuglink_view_aprs(1, t);
		debuglink_view_position(1, t);
		break;
	case DL_VIEW_DMR_IP:
		debuglink_view_dmr_data(2, t);
		break;
	case DL_VIEW_NET:
		debuglink_view_net(t);
		break;
	case DL_VIEW_SNMP:
		debuglink_view_snmp(t);
		break;
	case DL_VIEW_SFR:
		sfr_section(t);
		break;
	case DL_VIEW_TASKS:
		debuglink_view_tasks(t);
		break;
	case DL_VIEW_CRASH:
		debuglink_view_crash(t);
		break;
	case DL_VIEW_WATCHDOG:
		debuglink_view_watchdog(t);
		break;
	case DL_VIEW_BOARD:
		board_section(t);
		break;
	case DL_VIEW_RESET:
		debuglink_view_reset(t);
		break;
	case DL_VIEW_AIR:
		debuglink_view_air(t);
		break;
	case DL_VIEW_NET_SVC:
		debuglink_view_net_svc(t);
		break;
	case DL_VIEW_NET_LINK:
		net_link_section(t);
		break;
	case DL_VIEW_CPS:
		cps_section(t);
#if CONFIG_DMR_DATA_CORE
		cpkv_section(t);
#endif
		break;
	case DL_VIEW_AUDIO:
		debuglink_view_audio(t);
		break;
	case DL_VIEW_SENSORS:
		sensors_section(t);
		break;
	case DL_VIEW_P25_PARROT:
		debuglink_view_p25_parrot(t);
		break;
	case DL_VIEW_P25_VOICE:
		debuglink_view_p25_voice(t);
		break;
	case DL_VIEW_T3:
		debuglink_view_t3(v, t);
		break;
	case DL_VIEW_T3_SVC:
		debuglink_view_t3_svc(v, t);
		break;
	case DL_VIEW_T3_ROAM:
		debuglink_view_t3_roam(v, t);
		break;
	case DL_VIEW_VOICE_CAP:
		voice_cap_section(t);
		break;
	case DL_VIEW_T3_MSG:
		debuglink_view_t3_msg(v, t);
		break;
	case DL_VIEW_T3_RA:
		debuglink_view_t3_ra(v, t);
		break;
	case DL_VIEW_P25:
		debuglink_view_p25(v, t);
		break;
	case DL_VIEW_P25_TRUNK:
		debuglink_view_p25_trunk(t);
		break;
	case DL_VIEW_NXDN:
		debuglink_view_nxdn(v, t);
		break;
	case DL_VIEW_DMR_TX_AUDIO:
		debuglink_view_dmr_tx_audio(t);
		break;
	case DL_VIEW_POWER:
		debuglink_view_power(t);
		power_section(v, t);
		break;
	case DL_VIEW_YSF:
		debuglink_view_ysf(v, t);
		break;
	case DL_VIEW_M17:
		debuglink_view_m17(v, t);
		break;
	case DL_VIEW_TXMIC:
		debuglink_view_txmic(t);
		break;
	case DL_VIEW_SCAN:
		debuglink_view_scan(v, t);
		break;
	case DL_VIEW_DSTAR:
		debuglink_view_dstar(v, t);
		break;
	case DL_VIEW_VPROMPT:
		debuglink_view_vprompt(t);
		break;
	case DL_VIEW_HOTSPOT_AIR:
		view_hotspot_air(t);
		break;
	case DL_VIEW_DMRIP:
#if CONFIG_DEBUGLINK_DMRIP
		debuglink_view_dmrip(t);
#else
		dl_text(t, "dmrip.built=0\n");
#endif
		break;
	case DL_VIEW_ROAM_EXTRA:
		debuglink_view_roam_extra(v, t);
		break;
	case DL_VIEW_USRP:
#if CONFIG_NET_USRP
		usrp_net_view(t);
#else
		dl_text(t, "usrp.built=0\n");
#endif
		break;
	}
}
