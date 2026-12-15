#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Voice prompt packs (docs/spec/voice-prompts.md, ADR 011): build one from WAVs, check one, and hear a sentence the
way the radio plays it.

  voice_pack.py build --tts wav:<folder> --lang en --name "My voice" --out en.cvp
  voice_pack.py check en.cvp
  voice_pack.py say en.cvp "KF8S" --spell --out kf8s.wav
  voice_pack.py say en.cvp "Local RPT 2" --out name.wav
  voice_pack.py phrases
  voice_pack.py collisions
  voice_pack.py decode en.cvp VOICE_POINT --out point.wav
  voice_pack.py --self-test

The phrase list (core/ui/voice/phrases.txt) names every key a pack holds and the English each one says; build warns
about a key it lists that the folder lacks, and adds each word's aliases. A VOICE_ key is stored under the hash of its
name; a TR key under the hash of its English as the screen shows it (text_hash, voice-prompts.md 2), so keys with the
same English share a clip, and in a translated pack also under the hash of its translation, which is what the radio
hashes when it shows that language. build notes two keys translated the same with different English (one clip says
both); collisions lists that for every catalog. say spells text exactly as the firmware's
sentence builder does (core/voice/voice_say.c); tests/host/voicePackTest.c checks the two against each other.

wav:<folder> takes one WAV per key, named <KEY>.wav (16-bit PCM, mono or stereo, any sample rate). Each clip is
resampled to 8 kHz behind a 3.4 kHz low-pass, trimmed to a 5 ms margin, faded in and out over 5 ms, set to the same
loudness, and encoded as IMA ADPCM 4-bit with a trellis (look-ahead) encoder. The encoder's arithmetic is the
firmware decoder's (core/voice/ima_adpcm.c), so what decode and say write is what the radio plays.

Standard library only. NumPy, when it is installed, speeds up the resampler; the output is the same to within a
rounding step and the encoder is integer arithmetic either way.
"""
import argparse
import array
import datetime
import io
import math
import os
import re
import struct
import sys
import wave
import zlib

MAGIC = b"CVP1"
FORMAT = 1
CODEC_IMA4 = 1
RATE = 8000
HEADER = 64
NAME = 32
INDEX_AT = HEADER + NAME
ENTRY = 12
CLIP_HEADER = 4
MAX_PACK = 768 * 1024			# ADR 011 4: the smallest area a Crucible radio gives a pack
LANG_LEN = 8
GAP_MS = 70				# silence between spelled symbols (ADR 011 5)
LOWPASS_HZ = 3400.0
TRIM_DB = -45.0				# a sample under this (dBFS) is silence at a clip's ends
MARGIN_MS = 5
FADE_MS = 5
TARGET_DBFS = -20.0			# each clip's RMS over its voiced part
PEAK = 29000				# the loudness match never lifts a peak above this
KEY_RE = re.compile(r"^[A-Z][A-Z0-9_]*$")
PHRASES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "core", "ui", "voice", "phrases.txt")
WORD_MAX = 24				# a longer word in a name is spelled (VOICE_SAY_WORD_MAX)

STEP = (
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
	118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
	6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
	32767,
)
INDEX_ADJ = (-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8)


class PackError(Exception):
	pass


def key_hash(key):
	"""FNV-1a over the key's ASCII, as core/voice/voice_pack.c voice_key_hash"""
	h = 0x811C9DC5
	for b in key.encode("ascii"):
		h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
	return h


# --- IMA ADPCM, the firmware's arithmetic ---

def ima_step(pred, index, code):
	"""One code from (pred, index): the next (pred, index), exactly as ima_decode"""
	step = STEP[index]
	diff = step >> 3
	if code & 4:
		diff += step
	if code & 2:
		diff += step >> 1
	if code & 1:
		diff += step >> 2
	p = pred - diff if code & 8 else pred + diff
	p = 32767 if p > 32767 else -32768 if p < -32768 else p
	i = index + INDEX_ADJ[code]
	i = 0 if i < 0 else 88 if i > 88 else i
	return p, i


def ima_decode(data):
	"""A clip (its 4-byte header and its codes) to samples"""
	if len(data) < CLIP_HEADER:
		raise PackError("clip shorter than its header")
	pred = struct.unpack_from("<h", data, 0)[0]
	index = min(data[2], 88)
	out = array.array("h")
	for b in data[CLIP_HEADER:]:
		for code in (b & 15, b >> 4):
			pred, index = ima_step(pred, index, code)
			out.append(pred)
	return out


def greedy_code(pred, index, x):
	"""The code a plain IMA encoder picks for sample x"""
	step = STEP[index]
	d = x - pred
	code = 0
	if d < 0:
		code = 8
		d = -d
	# the quantizer that rounds to the decoder's (code + 0.5) * step / 4
	if d >= step:
		code |= 4
		d -= step
	if d >= step >> 1:
		code |= 2
		d -= step >> 1
	if d >= step >> 2:
		code |= 1
	return code


def start_index(samples):
	"""A step index that fits the clip's opening, so the first samples don't ramp up from the smallest step"""
	head = samples[1:9]
	if not head:
		return 0
	d = max(abs(head[k] - (samples[k] if k < len(samples) else 0)) for k in range(len(head)))
	for i, s in enumerate(STEP):
		if s >= d:
			return max(0, i - 4)
	return 88


def ima_encode(samples, width=4):
	"""Samples to a clip. width 0 is the plain greedy encoder; above 0 a trellis that keeps the width best paths (by
	squared error) and tries each path's greedy code and its neighbors. The output is a normal IMA stream"""
	n = len(samples)
	if n % 2:
		samples = list(samples) + [samples[-1]]
		n += 1
	if n == 0:
		return struct.pack("<hBB", 0, 0, 0)
	pred0 = samples[0]
	index0 = start_index(samples)
	header = struct.pack("<hBB", pred0, index0, 0)
	codes = []
	if width <= 0:
		pred, index = pred0, index0
		for x in samples:
			c = greedy_code(pred, index, x)
			pred, index = ima_step(pred, index, c)
			codes.append(c)
	else:
		# Each path: (error, pred, index); back[t] holds (parent, code) per kept path
		paths = [(0, pred0, index0)]
		back = []
		for x in samples:
			cand = {}
			for pi, (err, pred, index) in enumerate(paths):
				g = greedy_code(pred, index, x)
				mag, sign = g & 7, g & 8
				tries = {g}
				if mag > 0:
					tries.add(sign | (mag - 1))
				if mag < 7:
					tries.add(sign | (mag + 1))
				if mag <= 1:
					tries.add((sign ^ 8) | 0)
				for c in tries:
					p, i = ima_step(pred, index, c)
					e = err + (x - p) * (x - p)
					k = (p, i)
					old = cand.get(k)
					if old is None or e < old[0]:
						cand[k] = (e, pi, c)
			best = sorted(cand.items(), key=lambda kv: (kv[1][0], kv[0]))[:width]
			back.append([(v[1], v[2]) for _, v in best])
			paths = [(v[0], k[0], k[1]) for k, v in best]
		at = 0		# the paths are sorted: 0 is the best
		for t in range(n - 1, -1, -1):
			parent, c = back[t][at]
			codes.append(c)
			at = parent
		codes.reverse()
	body = bytes(codes[k] | codes[k + 1] << 4 for k in range(0, n, 2))
	return header + body


# --- Audio preparation ---

def read_wav(path):
	"""A WAV file to (samples as floats in -1..1, sample rate). Stereo is mixed to mono"""
	with wave.open(path, "rb") as w:
		if w.getsampwidth() != 2:
			raise PackError("%s: %d-bit samples; only 16-bit PCM is read" % (path, 8 * w.getsampwidth()))
		ch, rate = w.getnchannels(), w.getframerate()
		raw = array.array("h", w.readframes(w.getnframes()))
	if sys.byteorder == "big":
		raw.byteswap()
	if ch > 1:
		raw = [sum(raw[k:k + ch]) / ch for k in range(0, len(raw), ch)]
	return [s / 32768.0 for s in raw], rate


def write_wav(path_or_file, samples, rate=RATE):
	a = array.array("h", samples)
	if sys.byteorder == "big":
		a.byteswap()
	with wave.open(path_or_file, "wb") as w:
		w.setnchannels(1)
		w.setsampwidth(2)
		w.setframerate(rate)
		w.writeframes(a.tobytes())


def resample(x, rate):
	"""To 8 kHz behind a 3.4 kHz low-pass: a Blackman-windowed sinc evaluated at each output instant"""
	if not x:
		return []
	ratio = rate / RATE
	fc = LOWPASS_HZ / rate				# cutoff in cycles per input sample
	half = int(math.ceil(5.0 / fc))		# five cutoff periods each side: 4 kHz and up at least 30 dB down
	n_out = int(len(x) / ratio)
	try:
		import numpy as np
	except ImportError:
		np = None
	if np is not None:
		xa = np.asarray(x, dtype=np.float64)
		pos = np.arange(n_out) * ratio
		base = np.floor(pos).astype(np.int64)
		k = np.arange(-half + 1, half + 1)
		idx = base[:, None] + k[None, :]
		t = idx - pos[:, None]
		w = 0.42 + 0.5 * np.cos(np.pi * t / half) + 0.08 * np.cos(2 * np.pi * t / half)
		w[np.abs(t) >= half] = 0.0
		h = 2 * fc * np.sinc(2 * fc * t) * w
		valid = (idx >= 0) & (idx < len(xa))
		vals = np.where(valid, xa[np.clip(idx, 0, len(xa) - 1)], 0.0)
		return list((vals * h).sum(axis=1))
	out = []
	for n in range(n_out):
		pos = n * ratio
		base = int(pos)
		acc = 0.0
		for k in range(base - half + 1, base + half + 1):
			if 0 <= k < len(x):
				t = k - pos
				if abs(t) < half:
					w = 0.42 + 0.5 * math.cos(math.pi * t / half) + 0.08 * math.cos(2 * math.pi * t / half)
					a = 2 * fc * t
					s = 1.0 if a == 0 else math.sin(math.pi * a) / (math.pi * a)
					acc += x[k] * 2 * fc * s * w
		out.append(acc)
	return out


def prepare(x):
	"""8 kHz floats to a trimmed, faded, loudness-matched clip of 16-bit integers"""
	thr = 10 ** (TRIM_DB / 20)
	loud = [k for k, s in enumerate(x) if abs(s) >= thr]
	if not loud:
		raise PackError("the clip is silent")
	m = RATE * MARGIN_MS // 1000
	x = x[max(0, loud[0] - m):min(len(x), loud[-1] + 1 + m)]
	voiced = [s for s in x if abs(s) >= thr]
	rms = math.sqrt(sum(s * s for s in voiced) / len(voiced))
	gain = 10 ** (TARGET_DBFS / 20) / rms
	peak = max(abs(s) for s in x)
	gain = min(gain, PEAK / 32768.0 / peak)
	f = min(RATE * FADE_MS // 1000, len(x) // 2)
	out = []
	for k, s in enumerate(x):
		g = gain
		if k < f:
			g *= k / f
		elif k >= len(x) - f:
			g *= (len(x) - 1 - k) / f
		v = int(round(s * g * 32768))
		out.append(32767 if v > 32767 else -32768 if v < -32768 else v)
	return out


# --- The pack ---

def pack_bytes(clips, lang, name, version, gap_ms=GAP_MS, english=None, aliases=None):
	"""clips: {key: encoded clip}; aliases: {hash: key}, more entries for a key's clip (translation_aliases). The
	whole pack, or PackError. TR keys with one English share an entry"""
	if not re.match(r"^[A-Za-z0-9-]{2,8}$", lang):
		raise PackError("language tag %r: 2 to 8 letters, digits or hyphens (BCP 47)" % lang)
	nb = name.encode("utf-8")
	if len(nb) > NAME:
		raise PackError("name longer than %d bytes" % NAME)
	seen = {}
	for key in clips:
		if not KEY_RE.match(key):
			raise PackError("key %r: capital letters, digits and underscores, starting with a letter" % key)
		h = clip_hash(key, english)
		if h in seen:
			if not key.startswith("VOICE_") and not seen[h].startswith("VOICE_"):
				continue	# the same English: one clip; each translation has its own alias
			raise PackError("keys %s and %s have the same hash %08x" % (seen[h], key, h))
		seen[h] = key
	for h, key in sorted((aliases or {}).items()):
		if key not in clips:
			raise PackError("alias %08x: no clip %s" % (h, key))
		seen.setdefault(h, key)
	# A clip given under two keys (a word and its aliases) is stored once; both index entries point at it
	index, data, stored = [], bytearray(), {}
	for h in sorted(seen):
		clip = bytes(clips[seen[h]])
		if len(clip) >= 1 << 24:
			raise PackError("clip %s too long" % seen[h])
		off = stored.get(clip)
		if off is None:
			off = stored[clip] = len(data)
			data += clip
		index.append(struct.pack("<II", h, off) + struct.pack("<I", len(clip))[:3] + b"\0")
	idx = b"".join(index)
	data_at = INDEX_AT + len(idx)
	total = data_at + len(data)
	if total > MAX_PACK:
		raise PackError("pack is %d bytes, over the %d-byte limit" % (total, MAX_PACK))
	body = nb.ljust(NAME, b"\0") + idx + bytes(data)
	h = bytearray(HEADER)
	h[0:4] = MAGIC
	struct.pack_into("<BBH", h, 4, FORMAT, CODEC_IMA4, RATE)
	h[8:16] = lang.encode("ascii").ljust(LANG_LEN, b"\0")
	struct.pack_into("<IIIIIII", h, 16, version, len(seen), INDEX_AT, len(idx), data_at, len(data), total)
	struct.pack_into("<H", h, 44, gap_ms)
	struct.pack_into("<I", h, 48, zlib.crc32(body))
	struct.pack_into("<I", h, 60, zlib.crc32(bytes(h[:60])))
	return bytes(h) + body


def parse(pack):
	"""Check a pack as the firmware does, and more (sorted index, clips inside the data). Returns its fields and
	{hash: clip bytes}, or PackError"""
	if len(pack) < INDEX_AT or pack[:4] != MAGIC:
		raise PackError("not a voice pack (no CVP1 header)")
	if zlib.crc32(pack[:60]) != struct.unpack_from("<I", pack, 60)[0]:
		raise PackError("header CRC fails")
	fmt, codec, rate = struct.unpack_from("<BBH", pack, 4)
	if fmt != FORMAT or codec != CODEC_IMA4 or rate != RATE:
		raise PackError("format %d, codec %d, rate %d: this tool reads format 1, IMA 4-bit, 8000 Hz" % (fmt, codec, rate))
	version, clips, idx_at, idx_size, data_at, data_size, total = struct.unpack_from("<IIIIIII", pack, 16)
	gap = struct.unpack_from("<H", pack, 44)[0]
	if total != len(pack):
		raise PackError("header says %d bytes, the file has %d" % (total, len(pack)))
	if total > MAX_PACK:
		raise PackError("pack is %d bytes, over the %d-byte limit" % (total, MAX_PACK))
	if idx_at != INDEX_AT or idx_size != clips * ENTRY or data_at != idx_at + idx_size or data_at + data_size != total:
		raise PackError("index or data out of place")
	if zlib.crc32(pack[HEADER:]) != struct.unpack_from("<I", pack, 48)[0]:
		raise PackError("body CRC fails")
	out, last = {}, -1
	for k in range(clips):
		h, off, l3 = struct.unpack_from("<II3s", pack, idx_at + k * ENTRY)
		ln = int.from_bytes(l3, "little")
		if h <= last:
			raise PackError("index not sorted by hash, or a hash twice (entry %d)" % k)
		if ln < CLIP_HEADER or off + ln > data_size:
			raise PackError("entry %d (hash %08x) points outside the data" % (k, h))
		out[h] = pack[data_at + off:data_at + off + ln]
		last = h
	info = {
		"lang": pack[8:16].rstrip(b"\0").decode("ascii", "replace"),
		"version": version, "clips": clips, "gap_ms": gap, "size": total,
		"name": pack[HEADER:HEADER + NAME].rstrip(b"\0").decode("utf-8", "replace"),
	}
	return info, out


def read_phrases(path=PHRASES):
	"""The phrase list: [{level, key, say, alias}] in file order, or PackError naming the line"""
	out, keys = [], {}
	with open(path, encoding="utf-8") as f:
		for n, line in enumerate(f, 1):
			line = line.strip()
			if not line or line.startswith("#"):
				continue
			where = "%s:%d" % (os.path.basename(path), n)
			m = re.match(r'^([1-3])\s+([A-Z][A-Z0-9_]*)((?:\s+[a-z]+="[^"]*")*)$', line)
			if not m:
				raise PackError('%s: want <level 1-3> <KEY> [say="..."] [alias="..."]' % where)
			attrs = dict(re.findall(r'([a-z]+)="([^"]*)"', m.group(3)))
			bad = set(attrs) - {"say", "alias"}
			if bad:
				raise PackError("%s: unknown field %s" % (where, ", ".join(sorted(bad))))
			key = m.group(2)
			if key.startswith("VOICE_") and not attrs.get("say"):
				raise PackError("%s: %s needs say=" % (where, key))
			alias = attrs.get("alias", "").split()
			if alias and not key.startswith("VOICE_WORD_"):
				raise PackError("%s: alias= is for VOICE_WORD_ keys" % where)
			for a in alias:
				if not re.match(r"^[A-Z]{1,%d}$" % WORD_MAX, a):
					raise PackError("%s: alias %r: capital letters only, as a name's word is looked up" % (where, a))
			for k in [key] + ["VOICE_WORD_" + a for a in alias]:
				if k in keys:
					raise PackError("%s: %s is also on line %d" % (where, k, keys[k]))
				keys[k] = n
			out.append({"level": int(m.group(1)), "key": key, "say": attrs.get("say"), "alias": alias})
	hashes = {}
	for k in keys:
		h = key_hash(k)
		if h in hashes:
			raise PackError("%s and %s have the same hash %08x: rename one" % (hashes[h], k, h))
		hashes[h] = k
	return out


_english = None


def tr_english():
	"""{TR key: its English}, from the source as tools/i18n.py reads it (TR, TRN and TRX marks)"""
	global _english
	if _english is None:
		sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
		import i18n
		src, trx = i18n.extract()
		_english = dict(trx)
		_english.update((k, t) for k, t, _ in src)
	return _english


def said_bytes(b):
	"""The bytes of a stored text as it is said, as core/voice/voice_text.c: the first of each group of text
	alternates (TEXT_ALT_OPEN 0x1d, _NEXT 0x1f, _CLOSE 0x1e), without the spaces and font.h glyphs (0x80-0x88) at its
	ends; at the end, a byte that closes a three-byte UTF-8 character is a letter"""
	out, alt, skip = bytearray(), False, False
	for c in b:
		if c == 0x1D:
			alt, skip = True, False
		elif c == 0x1F:
			skip = alt
		elif c == 0x1E:
			alt = skip = False
		elif not skip:
			out.append(c)
	edge = lambda c: c == 0x20 or 0x80 <= c <= 0x88
	first = next((i for i, c in enumerate(out) if not edge(c)), len(out))
	last = 0
	for i in range(first, len(out)):
		utf8_end = i >= 2 and 0xE0 <= out[i - 2] <= 0xEF and 0x80 <= out[i - 1] <= 0xBF
		if not edge(out[i]) or (out[i] >= 0x80 and utf8_end):
			last = i + 1
	return bytes(out[first:last])


def stored(text, lang="en"):
	"""A text in the catalogs' notation (UTF-8, {longest|shorter} alternates, font.h glyphs as their characters) as
	the radio stores it: one byte a character, or UTF-8 in a CJK catalog (tools/i18n.py)"""
	sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
	import i18n
	if lang.split("-")[0].lower() in i18n.CJK_LANGS:
		return i18n.text_to_bytes_wide(text, lang)
	return i18n.text_to_bytes(text, lang)


def text_hash(text, lang="en"):
	"""The hash of a text the screen shows, as core/voice/voice_text.c voice_text_hash: FNV-1a over its bytes as the
	radio stores and says them (said_bytes), ASCII letters in lower case. text is in the catalogs' notation"""
	h = 0x811C9DC5
	for c in said_bytes(stored(text, lang)):
		if 0x41 <= c <= 0x5A:
			c += 0x20
		h = ((h ^ c) * 0x01000193) & 0xFFFFFFFF
	return h


def clip_hash(key, english=None):
	"""The hash a key's clip is stored under: a VOICE_ key's name, a TR key's English as the screen shows it (the
	firmware's voice_text_hash of the item's text: an English-only build has no key to hash). A translated pack also
	stores each TR key under its translation (translation_aliases). PackError for a TR key the source lacks"""
	if key.startswith("VOICE_"):
		return key_hash(key)
	english = tr_english() if english is None else english
	if key not in english:
		raise PackError("%s: not a VOICE_ key and not a TR key in the source" % key)
	return text_hash(english[key])


def translations(lang, po_dir=None):
	"""{TR key: its text in <lang>.po}; {} for English or a language without a catalog"""
	base = lang.split("-")[0].lower()
	po_dir = po_dir or os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "core", "ui", "lang")
	path = os.path.join(po_dir, base + ".po")
	if base == "en" or not os.path.exists(path):
		return {}
	sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
	import i18n
	_, entries = i18n.read_po(path)
	return {k: s for k, _, s, _ in entries if k and s}


def translation_aliases(lang, keys, english=None, po_dir=None):
	"""A translated pack's second index entry for each TR key: the hash of its translation, which the radio hashes
	when it shows that language (voice-prompts.md 2). Returns ({hash: key}, info lines). Two keys with one translation
	but different English share the alias: the first key's clip is said for both (an info line names them). An alias
	equal to a pack's own English hash, or to a key that is not TR, is left out: the English entry wins"""
	said = translations(lang, po_dir)
	if not said:
		return {}, []
	english = tr_english() if english is None else english
	base = lang.split("-")[0].lower()
	own = {clip_hash(k, english) for k in keys if k.startswith("VOICE_") or k in english}
	alias, info = {}, []
	for key in sorted(k for k in keys if not k.startswith("VOICE_") and k in english and k in said):
		h = text_hash(said[key], lang)
		first = alias.get(h)
		if first is not None:
			if text_hash(english[first]) != text_hash(english[key]):
				info.append("%s: %s and %s are both %r here but %r and %r in English: one clip says both" % (
					base, first, key, said[key], english[first], english[key]))
			continue
		if h in own and h != clip_hash(key, english):
			continue
		alias[h] = key
	return alias, info


def collisions(lang, keys, english=None, po_dir=None):
	"""Info lines for a language: TR keys in keys translated the same in <lang>.po but with different English. Both
	English texts keep their clips; the translation's alias says the first key's. [] for English or no catalog"""
	return translation_aliases(lang, keys, english, po_dir)[1]


def add_aliases(clips, phrases):
	"""Each listed word's aliases, as keys for the word's clip"""
	for ph in phrases:
		if ph["key"] in clips:
			for a in ph["alias"]:
				clips.setdefault("VOICE_WORD_" + a, clips[ph["key"]])
	return clips


def build_from_wavs(folder, lang, name, version, width=4, gap_ms=GAP_MS, log=None, phrases=None):
	clips = {}
	files = sorted(f for f in os.listdir(folder) if f.lower().endswith(".wav"))
	if not files:
		raise PackError("%s: no WAV files" % folder)
	for f in files:
		key = f[:-4]
		if not KEY_RE.match(key):
			raise PackError("%s: a file is named by its key, <KEY>.wav (capitals, digits, underscores)" % f)
		x, rate = read_wav(os.path.join(folder, f))
		try:
			pcm = prepare(resample(x, rate))
		except PackError as e:
			raise PackError("%s: %s" % (f, e))
		clips[key] = ima_encode(pcm, width)
		if log:
			log("%-32s %5d ms %6d B" % (key, 1000 * len(pcm) // RATE, len(clips[key])))
	if phrases is not None:
		listed = {ph["key"] for ph in phrases}
		lacking = [ph["key"] for ph in phrases if ph["key"] not in clips]
		if log and lacking:
			log("warning: %d listed keys have no WAV (the radio skips them): %s%s" % (
				len(lacking), " ".join(lacking[:8]), " ..." if len(lacking) > 8 else ""))
		for key in sorted(set(clips) - listed):
			if log:
				log("warning: %s is not in the phrase list" % key)
		add_aliases(clips, phrases)
	aliases, info = translation_aliases(lang, set(clips)) if any(not k.startswith("VOICE_") for k in clips) \
		else ({}, [])
	if log:
		for w in info:
			log("info: " + w)
	return pack_bytes(clips, lang, name, version, gap_ms, aliases=aliases)


# --- Sentences ---

def _ascii_upper(c):
	return chr(ord(c) - 32) if "a" <= c <= "z" else c


def spell_tries(token, phonetic=False):
	"""A token spelled as core/voice/voice_say.c spells it: each letter, digit and point, in its place (initial,
	medial, final; a lone symbol is final). Each symbol is a list of keys, best first: its place's clip, the medial
	clip, the plain key; a phonetic letter falls back to the letter"""
	syms = [u for u in map(_ascii_upper, token) if "A" <= u <= "Z" or "0" <= u <= "9" or u == "."]
	out = []
	for k, c in enumerate(syms):
		if c == ".":
			out.append(["VOICE_POINT"])
			continue
		pos = "FINAL" if k == len(syms) - 1 else "INITIAL" if k == 0 else "MEDIAL"
		bases = ["VOICE_DIGIT_" + c] if c.isdigit() else ["VOICE_LETTER_" + c]
		if phonetic and not c.isdigit():
			bases.insert(0, "VOICE_NATO_" + c)
		tries = []
		for b in bases:
			tries += [b + "_" + pos, b + "_MEDIAL", b]
		out.append(tries)
	return out


def name_word(token):
	"""The VOICE_WORD_ key a name's token may be said as (its letters, punctuation dropped), or None: a token with a
	digit, or longer than WORD_MAX letters, is spelled"""
	chars = [u for u in map(_ascii_upper, token) if "A" <= u <= "Z" or "0" <= u <= "9"]
	if not chars or len(chars) > WORD_MAX or any(c.isdigit() for c in chars):
		return None
	return "VOICE_WORD_" + "".join(chars)


def sentence(hashes, text, mode="name", phonetic=False):
	"""The keys the radio plays for text: (keys, missing). hashes: the pack's key hashes. mode "spell" spells every
	token (callsigns, typed digits); "name" says a listed word and spells the rest (channel and zone names), its
	words broken at spaces and - / _. A token
	with an underscore that is a key is that key (a tool convenience: the radio asks for keys by name)"""
	keys, missing = [], []
	for token in text.split():
		if KEY_RE.match(token) and "_" in token:
			try:
				h = clip_hash(token)
			except PackError:
				h = None
			(keys if h in hashes else missing).append(token)
			continue
		# A name's words also break at - / _ ("Wx-Net"); a callsign stays whole ("W1AW/P")
		for part in (re.split(r"[-/_]+", token) if mode == "name" else [token]):
			word = name_word(part) if mode == "name" else None
			if word and key_hash(word) in hashes:
				keys.append(word)
				continue
			for tries in spell_tries(part, phonetic):
				for key in tries:
					if key_hash(key) in hashes:
						keys.append(key)
						break
				else:
					missing.append(tries[0])
	return keys, missing


def say(pack, text, mode="name", phonetic=False):
	"""A sentence as the radio would play it: each clip, the pack's gap between clips. Returns (samples, missing)"""
	info, clips = parse(pack)
	keys, missing = sentence(clips, text, mode, phonetic)
	gap = [0] * (RATE * info["gap_ms"] // 1000)
	out = array.array("h")
	for key in keys:
		if out:
			out.extend(gap)
		out.extend(ima_decode(clips[clip_hash(key)]))
	return out, missing


# --- Host test fixture (tests/host: the C decoder against this one) ---

def synth(kind, seconds=0.35, rate=24000):
	"""Test speech stand-ins: a vowel-like harmonic stack, a chirp, noise bursts. No recordings are committed"""
	n = int(seconds * rate)
	out = []
	seed = 12345
	for k in range(n):
		t = k / rate
		env = math.sin(math.pi * k / n) ** 2
		if kind == 0:
			f0 = 140 + 30 * math.sin(2 * math.pi * 3 * t)
			v = sum(math.sin(2 * math.pi * f0 * h * t) / h for h in range(1, 12))
			v *= 0.3
		elif kind == 1:
			v = 0.6 * math.sin(2 * math.pi * (200 * t + 4000 * t * t))
		else:
			seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
			v = 0.5 * ((seed >> 8) / 4194304.0 - 1.0) * (1.0 if int(t * 20) % 2 else 0.1)
		out.append(int(32767 * 0.8 * env * v))
	return out, rate


FIXTURE_KEYS = ("VOICE_LETTER_K_INITIAL", "VOICE_LETTER_F_MEDIAL", "VOICE_DIGIT_8_MEDIAL", "VOICE_LETTER_S_FINAL",
		"VOICE_POINT", "VOICE_MEGAHERTZ")


def fixture(out_dir):
	"""Synthesized WAVs, a pack built from them, and each clip as Python decodes it (<KEY>.pcm, little-endian), for
	tests/host/voicePackTest.c to decode with the firmware's code and compare"""
	wavs = os.path.join(out_dir, "wav")
	os.makedirs(wavs, exist_ok=True)
	for f in os.listdir(wavs):
		os.remove(os.path.join(wavs, f))
	for k, key in enumerate(FIXTURE_KEYS):
		s, rate = synth(k % 3, 0.2 + 0.05 * k, (24000, 16000, 44100)[k % 3])
		write_wav(os.path.join(wavs, key + ".wav"), s, rate)
	pack = build_from_wavs(wavs, "en", "fixture", 202612031, width=4)
	with open(os.path.join(out_dir, "fixture.cvp"), "wb") as f:
		f.write(pack)
	_, clips = parse(pack)
	with open(os.path.join(out_dir, "keys.txt"), "w") as f:
		for key in FIXTURE_KEYS:
			pcm = ima_decode(clips[key_hash(key)])
			if sys.byteorder == "big":
				pcm.byteswap()
			with open(os.path.join(out_dir, key + ".pcm"), "wb") as p:
				p.write(pcm.tobytes())
			f.write(key + "\n")


# The sentence builder's cross test (tests/host/voicePackTest.c): a pack with some clips left out on purpose, so the
# fallbacks run, and the keys this tool picks for each case
SAY_CASES = (
	("spell", 0, "KF8S"), ("spell", 0, "kf8s"), ("spell", 1, "KF8S"), ("spell", 0, "W1AW/P"), ("spell", 0, "A"),
	("spell", 0, "146.940"), ("spell", 1, "QZX ab"), ("spell", 0, "e\u00e9e"), ("spell", 0, "--"),
	("name", 0, "Local RPT 2"), ("name", 0, "rpt. Simplex"), ("name", 1, "Net KF8S"), ("name", 0, "Wx-Net"),
	("name", 0, "REPEATERREPEATERREPEATERX"), ("name", 0, "tac3 Hotspot"),
	("name", 0, "KF8S/Rpt_net"), ("name", 0, "  "),
)


def say_fixture_clips():
	"""Every letter and digit in all three places except: Q none, X the medial clip only, Z the plain key only. The
	phonetic words for A, B and K. A few words, with aliases. Say status's battery words, no megahertz"""
	keys = []
	for c in "ABCDEFGHIJKLMNOPRSTUVWY0123456789":
		kind = "DIGIT" if c.isdigit() else "LETTER"
		keys += ["VOICE_%s_%s_%s" % (kind, c, p) for p in ("INITIAL", "MEDIAL", "FINAL")]
	keys += ["VOICE_LETTER_X_MEDIAL", "VOICE_LETTER_Z", "VOICE_POINT", "VOICE_MINUS", "VOICE_BATTERY", "VOICE_PERCENT"]
	keys += ["VOICE_NATO_%s_%s" % (c, p) for c in "ABK" for p in ("INITIAL", "MEDIAL", "FINAL")]
	keys += ["VOICE_WORD_LOCAL", "VOICE_WORD_REPEATER", "VOICE_WORD_SIMPLEX", "VOICE_WORD_NET", "VOICE_WORD_HOTSPOT"]
	# Short, distinct clips: the test compares which clip plays, not how it sounds
	clips = {k: ima_encode([((n * 37 + j * 11) % 200 - 100) * 50 for j in range(40 + n % 7)], 0)
		 for n, k in enumerate(keys)}
	return add_aliases(clips, [{"key": "VOICE_WORD_REPEATER", "alias": ["RPT", "RPTR"]}])


def say_fixture(out_dir):
	pack = pack_bytes(say_fixture_clips(), "en", "say fixture", 202612031)
	os.makedirs(out_dir, exist_ok=True)
	with open(os.path.join(out_dir, "say.cvp"), "wb") as f:
		f.write(pack)
	_, clips = parse(pack)
	with open(os.path.join(out_dir, "say.txt"), "w", encoding="utf-8") as f:
		for mode, phon, text in SAY_CASES:
			keys, missing = sentence(clips, text, mode, bool(phon))
			f.write("%s\t%d\t%s\t%d\t%s\n" % (mode, phon, text, len(missing), " ".join(keys)))


# --- Self-test ---

def snr_db(ref, got):
	n = min(len(ref), len(got))
	sig = sum(float(ref[k]) ** 2 for k in range(n))
	err = sum(float(ref[k] - got[k]) ** 2 for k in range(n)) or 1e-9
	return 10 * math.log10(sig / err)


def self_test():
	fails = []

	def check(cond, what):
		if not cond:
			fails.append(what)

	# The FNV-1a vectors (the reference offset basis and prime), and the C test's
	check(key_hash("") == 0x811C9DC5, "hash of empty")
	check(key_hash("a") == 0xE40C292C, "hash of 'a'")
	check(key_hash("foobar") == 0xBF9CF968, "hash of 'foobar'")
	# Decoder edge cases: the step table's ends and the clamp
	p, i = ima_step(32700, 88, 7)
	check(p == 32767 and i == 88, "clamp high")
	p, i = ima_step(-32700, 88, 15)
	check(p == -32768 and i == 88, "clamp low")
	p, i = ima_step(0, 0, 0)
	check(p == 0 and i == 0, "index floor")
	# Encoders on a synthesized vowel at 8 kHz: the trellis beats greedy and both decode to the same length
	vowel, _ = synth(0, 0.3, RATE)
	g = ima_encode(vowel, 0)
	t = ima_encode(vowel, 4)
	check(len(g) == len(t) == CLIP_HEADER + len(vowel) // 2, "clip length")
	sg, st = snr_db(vowel, ima_decode(g)), snr_db(vowel, ima_decode(t))
	check(sg > 15, "greedy SNR %.1f dB" % sg)
	check(st >= sg, "trellis %.1f dB below greedy %.1f dB" % (st, sg))
	check(len(ima_encode([], 4)) == CLIP_HEADER and len(ima_encode([5], 4)) == CLIP_HEADER + 1, "short clips")
	# Prepare and resample: a 24 kHz tone above the low-pass is gone, one below stays
	lo = [math.sin(2 * math.pi * 1000 * k / 24000) for k in range(2400)]
	hi = [math.sin(2 * math.pi * 4500 * k / 24000) for k in range(2400)]
	rl, rh = resample(lo, 24000), resample(hi, 24000)
	pl = max(abs(s) for s in rl[100:-100])
	ph = max(abs(s) for s in rh[100:-100])
	check(len(rl) == 800, "resampled length %d" % len(rl))
	check(0.9 < pl < 1.1, "1 kHz passes (%.2f)" % pl)
	check(ph < 0.03, "4.5 kHz stopped, no alias (%.3f)" % ph)
	clip = prepare([0.0] * 400 + [0.3 * s for s in rl] + [0.0] * 400)
	m = RATE * MARGIN_MS // 1000
	check(len(clip) <= len(rl) + 2 * m + 2, "trim (%d samples)" % len(clip))
	check(clip[0] == 0 and clip[-1] == 0, "fades end at zero")
	try:
		prepare([0.0] * 100)
		check(False, "silent clip accepted")
	except PackError:
		pass
	# A pack round trip, with say
	clips = {k: ima_encode(vowel[:800 + 80 * n], 2) for n, k in enumerate(FIXTURE_KEYS)}
	pack = pack_bytes(clips, "en", "self-test", 202612031)
	info, got = parse(pack)
	check(info["clips"] == len(FIXTURE_KEYS) and info["lang"] == "en" and info["name"] == "self-test", "header fields")
	check(all(got[key_hash(k)] == v for k, v in clips.items()), "clips round trip")
	pcm, missing = say(pack, "KF8S VOICE_MEGAHERTZ", "spell")
	check(missing == [], "say missing %r" % missing)
	gap = RATE * GAP_MS // 1000
	want = sum(len(ima_decode(clips[k])) for k in FIXTURE_KEYS if k != "VOICE_POINT") + 4 * gap
	check(len(pcm) == want, "say length %d, want %d" % (len(pcm), want))
	_, missing = say(pack, "Q")
	check(missing == ["VOICE_LETTER_Q_FINAL"], "say reports a missing symbol")
	# The shown text's hash (voice_text_hash): case, edge spaces and a draw's trailing markers don't count
	check(text_hash("Off") == key_hash("off") and text_hash("  OFF \u2192") == key_hash("off") and
	      text_hash("\u2913 Scan\u2026") == key_hash("scan") and text_hash("") == key_hash("") and
	      text_hash("{Distance|Dist|}") == key_hash("distance") and text_hash("{Position age|Pos age} ") ==
	      key_hash("position age"), "text hash normalizes")
	check(text_hash("Apagado") != text_hash("Apagada") and text_hash("Ñ") != text_hash("ñ") and
	      text_hash("a\u2026b") != key_hash("ab"), "text hash keeps the rest (no fold past ASCII, a glyph inside)")
	check(said_bytes("\u4e00".encode("utf-8")) == "\u4e00".encode("utf-8") and said_bytes(b"\x80\x80") == b"",
	      "a CJK character ending in 0x80 is kept, glyphs alone are not")
	# A TR key's clip under its English's hash; two keys with one English share an entry
	en = {"SET_A_OFF": "Off", "SET_B_OFF": "Off", "SET_C_ON": "On", "SET_D_DISABLED": "Disabled"}
	check(clip_hash("SET_A_OFF", en) == text_hash("Off") and clip_hash("VOICE_POINT", en) == key_hash("VOICE_POINT"),
	      "TR keys hash their English")
	clips = {"SET_A_OFF": b"\0\0\0\0\x11", "SET_B_OFF": b"\0\0\0\0\x12", "SET_C_ON": b"\0\0\0\0\x22",
		 "SET_D_DISABLED": b"\0\0\0\0\x33"}
	shared = pack_bytes({k: clips[k] for k in ("SET_A_OFF", "SET_B_OFF", "SET_C_ON")}, "en", "t", 1, english=en)
	check(parse(shared)[0]["clips"] == 2, "one English, one entry")
	# A translated pack: each key also under its translation. Two keys with one English but two Spanish words each
	# keep their own clip; two with one Spanish word but different English share the alias (an info line, no warning)
	import tempfile
	with tempfile.TemporaryDirectory() as d:
		with open(os.path.join(d, "es.po"), "w", encoding="utf-8") as f:
			for k, s in (("SET_A_OFF", "Apagado"), ("SET_B_OFF", "Desactivado"), ("SET_C_ON", "Encendido"),
				     ("SET_D_DISABLED", "Desactivado")):
				f.write('msgctxt "%s"\nmsgid "%s"\nmsgstr "%s"\n\n' % (k, en[k], s))
		alias, info = translation_aliases("es", set(clips), en, d)
		check(alias.get(text_hash("Apagado")) == "SET_A_OFF" and alias.get(text_hash("Desactivado")) == "SET_B_OFF"
		      and alias.get(text_hash("Encendido")) == "SET_C_ON", "an alias per translation %r" % alias)
		check(len(info) == 1 and "SET_B_OFF" in info[0] and "SET_D_DISABLED" in info[0],
		      "same translation, different English is noted: %r" % info)
		_, got = parse(pack_bytes(clips, "es", "t", 1, english=en, aliases=alias))
		check(got[text_hash("Apagado")] == clips["SET_A_OFF"] and got[text_hash("Desactivado")] == clips["SET_B_OFF"]
		      and got[text_hash("Off")] == clips["SET_A_OFF"] and got[text_hash("Disabled")] == clips["SET_D_DISABLED"],
		      "the Spanish words say their own clips, the English the first")
		check(collisions("es", {"SET_A_OFF", "SET_B_OFF", "SET_C_ON"}, en, d) == [] and
		      collisions("en", set(clips), en, d) == [], "nothing noted without a shared translation")
	# Spelling: places, fallbacks, phonetic, names
	sc = {key_hash(k) for k in say_fixture_clips()}
	keys, _ = sentence(sc, "KF8S", "spell")
	check(keys == ["VOICE_LETTER_K_INITIAL", "VOICE_LETTER_F_MEDIAL", "VOICE_DIGIT_8_MEDIAL", "VOICE_LETTER_S_FINAL"],
	      "spell places %r" % keys)
	keys, missing = sentence(sc, "QZX", "spell")
	check(keys == ["VOICE_LETTER_Z", "VOICE_LETTER_X_MEDIAL"] and missing == ["VOICE_LETTER_Q_INITIAL"],
	      "spell fallbacks %r %r" % (keys, missing))
	keys, _ = sentence(sc, "KF", "spell", True)
	check(keys == ["VOICE_NATO_K_INITIAL", "VOICE_LETTER_F_FINAL"], "phonetic falls back to the letter %r" % keys)
	keys, _ = sentence(sc, "Local rpt. 2", "name")
	check(keys == ["VOICE_WORD_LOCAL", "VOICE_WORD_RPT", "VOICE_DIGIT_2_FINAL"], "name words %r" % keys)
	keys, _ = sentence(sc, "Net-Local", "name")
	check(keys == ["VOICE_WORD_NET", "VOICE_WORD_LOCAL"], "name breaks at a hyphen %r" % keys)
	_, got = parse(pack_bytes(say_fixture_clips(), "en", "x", 1))
	check(got[key_hash("VOICE_WORD_RPT")] == got[key_hash("VOICE_WORD_REPEATER")], "alias clip")
	# The tree's phrase list reads, and a bad one is refused by line
	try:
		ph = read_phrases()
		check(len(ph) > 200 and all(p["say"] for p in ph if p["key"].startswith("VOICE_")), "phrase list")
	except PackError as e:
		check(False, "phrase list: %s" % e)
	import tempfile
	for bad in ('1 VOICE_X\n', '4 A_B\n', '1 A_B alias="X"\n', '2 VOICE_WORD_A say="a" alias="b"\n',
		    '1 A_B\n1 A_B\n', '1 A_B foo="x"\n'):
		with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
			f.write(bad)
		try:
			read_phrases(f.name)
			check(False, "bad phrase list accepted: %r" % bad)
		except PackError:
			pass
		finally:
			os.remove(f.name)
	# Damage: each check names its failure
	for at, what in ((0, "magic"), (20, "header CRC"), (HEADER + NAME + 2, "body CRC")):
		bad = bytearray(pack)
		bad[at] ^= 0x40
		try:
			parse(bytes(bad))
			check(False, "%s damage accepted" % what)
		except PackError:
			pass
	try:
		parse(pack[:-1])
		check(False, "short file accepted")
	except PackError:
		pass
	# Refusals: a bad key, an over-long name, the size limit
	for clips2, name, what in (({"lower": b"\0" * 4}, "x", "lowercase key"), ({"A_B": b"\0" * 4}, "x" * 33, "long name"),
				   ({"BIG": b"\0" * (MAX_PACK)}, "x", "size limit")):
		try:
			pack_bytes(clips2, "en", name, 1)
			check(False, what + " accepted")
		except PackError:
			pass
	# A WAV folder through build
	import tempfile
	with tempfile.TemporaryDirectory() as d:
		fixture(d)
		with open(os.path.join(d, "fixture.cvp"), "rb") as f:
			info, got = parse(f.read())
		check(info["clips"] == len(FIXTURE_KEYS), "fixture pack")
		open(os.path.join(d, "wav", "bad name.wav"), "wb").close()
		try:
			build_from_wavs(os.path.join(d, "wav"), "en", "x", 1)
			check(False, "badly named WAV accepted")
		except PackError:
			pass
	for f in fails:
		print("voice_pack self-test: FAIL " + f, file=sys.stderr)
	if not fails:
		print("voice_pack self-test: ok (greedy %.1f dB, trellis %.1f dB)" % (sg, st))
	return 1 if fails else 0


def today_version():
	return int(datetime.date.today().strftime("%Y%m%d")) * 10 + 1


def main(argv=None):
	ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
	ap.add_argument("--self-test", action="store_true", help="run the tool's own checks")
	sub = ap.add_subparsers(dest="cmd")
	b = sub.add_parser("build", help="write a pack from a folder of <KEY>.wav files")
	b.add_argument("--tts", required=True, help="wav:<folder> (one WAV per key)")
	b.add_argument("--lang", required=True, help="language tag, BCP 47 (en, es, pt-BR)")
	b.add_argument("--name", required=True, help="the voice and its source, up to 32 bytes")
	b.add_argument("--version", type=int, default=None, help="pack version, YYYYMMDDn (default today's, n = 1)")
	b.add_argument("--gap-ms", type=int, default=GAP_MS, help="silence between spelled symbols (default %(default)s)")
	b.add_argument("--trellis", type=int, default=4, help="encoder paths kept; 0 for the plain encoder (default 4)")
	b.add_argument("--phrases", default=PHRASES, help="the phrase list (default: the tree's)")
	b.add_argument("--out", required=True)
	c = sub.add_parser("check", help="check a pack and list its fields")
	c.add_argument("pack")
	c.add_argument("--phrases", default=PHRASES, help="the phrase list to count missing keys against")
	s = sub.add_parser("say", help="decode a sentence the way the radio plays it, to a WAV")
	s.add_argument("pack")
	s.add_argument("text")
	s.add_argument("--spell", action="store_true", help="spell every word, as a callsign (default: a name)")
	s.add_argument("--phonetic", action="store_true", help="letters as the phonetic alphabet")
	s.add_argument("--out", required=True)
	ph = sub.add_parser("phrases", help="list the phrase list's keys and their English")
	ph.add_argument("--phrases", default=PHRASES)
	co = sub.add_parser("collisions", help="list TR keys of the phrase list translated the same with different English")
	co.add_argument("--phrases", default=PHRASES)
	tf = sub.add_parser("tr-fixture", help=argparse.SUPPRESS)
	tf.add_argument("out")
	tf.add_argument("keys", nargs="+", help="TR keys, or ALL for every one in the source")
	d = sub.add_parser("decode", help="decode one clip to a WAV")
	d.add_argument("pack")
	d.add_argument("key")
	d.add_argument("--out", required=True)
	fx = sub.add_parser("fixture", help=argparse.SUPPRESS)
	fx.add_argument("dir")
	fs = sub.add_parser("say-fixture", help=argparse.SUPPRESS)
	fs.add_argument("dir")
	a = ap.parse_args(argv)
	if a.self_test:
		return self_test()
	try:
		if a.cmd == "build":
			if not a.tts.startswith("wav:"):
				raise PackError("--tts %s: this version reads wav:<folder> only" % a.tts)
			if not 0 <= a.gap_ms <= 1000:
				raise PackError("--gap-ms: 0 to 1000")
			pack = build_from_wavs(a.tts[4:], a.lang, a.name, a.version or today_version(), a.trellis, a.gap_ms,
					       log=lambda m: print(m, file=sys.stderr), phrases=read_phrases(a.phrases))
			with open(a.out, "wb") as f:
				f.write(pack)
			print("%s: %d bytes" % (a.out, len(pack)))
		elif a.cmd == "check":
			with open(a.pack, "rb") as f:
				info, clips = parse(f.read())
			for k in ("name", "lang", "version", "clips", "gap_ms", "size"):
				print("%-8s %s" % (k, info[k]))
			secs = sum(2 * (len(v) - CLIP_HEADER) for v in clips.values()) / RATE
			print("%-8s %.1f s" % ("audio", secs))
			lacking = [p["key"] for p in read_phrases(a.phrases) if clip_hash(p["key"]) not in clips]
			print("%-8s %d of the phrase list's keys%s" % ("missing", len(lacking),
				(": " + " ".join(lacking[:8]) + (" ..." if len(lacking) > 8 else "")) if lacking else ""))
			print("ok")
		elif a.cmd in ("say", "decode"):
			with open(a.pack, "rb") as f:
				pack = f.read()
			if a.cmd == "say":
				pcm, missing = say(pack, a.text, "spell" if a.spell else "name", a.phonetic)
				for m in missing:
					print("missing: %s" % m, file=sys.stderr)
			else:
				_, clips = parse(pack)
				clip = clips.get(clip_hash(a.key))
				if clip is None:
					raise PackError("no clip for %s" % a.key)
				pcm = ima_decode(clip)
			write_wav(a.out, pcm)
			print("%s: %.2f s" % (a.out, len(pcm) / RATE))
		elif a.cmd == "phrases":
			for p in read_phrases(a.phrases):
				print("%d %-28s %s%s" % (p["level"], p["key"], p["say"] or "(the screen text)",
					"  [also %s]" % " ".join(p["alias"]) if p["alias"] else ""))
		elif a.cmd == "collisions":
			keys = {p["key"] for p in read_phrases(a.phrases)}
			n = 0
			for lang in sorted(os.path.splitext(f)[0] for f in os.listdir(os.path.join(os.path.dirname(
					os.path.abspath(__file__)), "..", "core", "ui", "lang")) if f.endswith(".po")):
				for w in collisions(lang, keys):
					print(w)
					n += 1
			print("%d collisions" % n)
		elif a.cmd == "tr-fixture":
			# KEY HASH ES_HASH per line: what the tool stores each TR key's clip under, its English and its Spanish
			# alias (0 without a translation), for the host test to match
			es = translations("es")
			keys = sorted(tr_english()) if a.keys == ["ALL"] else a.keys
			with open(a.out, "w") as f:
				for k in keys:
					f.write("%s %08x %08x\n" % (k, clip_hash(k), text_hash(es[k], "es") if k in es else 0))
		elif a.cmd == "fixture":
			fixture(a.dir)
		elif a.cmd == "say-fixture":
			say_fixture(a.dir)
		else:
			ap.print_help()
			return 2
	except (PackError, OSError, wave.Error) as e:
		print("voice_pack: %s" % e, file=sys.stderr)
		return 1
	return 0


if __name__ == "__main__":
	sys.exit(main())
