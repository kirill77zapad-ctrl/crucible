// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The vprompt section (docs/spec/debuglink.md 3.5, docs/spec/voice-prompts.md 10): the voice pack in force, the
// Voice prompts settings, the sentence being played (its first key and length) and the player's counters. The HIL
// tests read it after the RADIO op that plays a key (DL_OP_VOICE_SAY). Not "voice.": the dmr section has those
#include "config.h"
#include "debuglink/debuglink.h"
#if CONFIG_VOICE_PROMPTS
#include "voice/voice_play.h"
#endif

void debuglink_view_vprompt(dl_text_t *t)
{
#if CONFIG_VOICE_PROMPTS
	static const char *const packs[] = { "ok", "none", "bad_header", "bad_format", "bad_layout", "bad_body", "read" };
	voice_pack_err_t e = voice_play_status();
	radio_settings_t s;
	radio_get_settings(&s);
	dl_text(t, "vprompt.built=1\nvprompt.pack=%s\nvprompt.level=%u\nvprompt.phonetic=%u\n",
		(unsigned)e < sizeof packs / sizeof packs[0] ? packs[e] : "?", (unsigned)s.voice_level,
		(unsigned)s.voice_phonetic);
	const voice_pack_t *p = voice_play_pack();
	char name[VOICE_PACK_NAME + 1u] = "";
	if (p != NULL) {
		(void)voice_pack_name(p, name);
	}
	dl_text_kv_str(t, "vprompt.lang", p != NULL ? p->lang : "");
	dl_text_kv_str(t, "vprompt.voice", name);
	const voice_clip_t *q;
	voice_stats_t st;
	voice_get_stats(&st);
	dl_text(t, "vprompt.version=%lu\nvprompt.clips_in_pack=%lu\nvprompt.busy=%u\nvprompt.key=%08lX\nvprompt.queue=%u\n",
		p != NULL ? (unsigned long)p->version : 0ul, p != NULL ? (unsigned long)p->clips : 0ul, (unsigned)voice_busy(),
		(unsigned long)voice_say_first(), (unsigned)voice_say_queue(&q));
	dl_text(t, "vprompt.sentences=%lu\nvprompt.clips=%lu\nvprompt.missing=%lu\nvprompt.dropped=%lu\n"
		   "vprompt.underruns=%lu\nvprompt.read_errors=%lu\n",
		(unsigned long)st.sentences, (unsigned long)st.clips, (unsigned long)st.missing, (unsigned long)st.dropped,
		(unsigned long)st.underruns, (unsigned long)st.read_errors);
#else
	dl_text(t, "vprompt.built=0\n");
#endif
}
