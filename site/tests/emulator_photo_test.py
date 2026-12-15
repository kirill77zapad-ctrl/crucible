# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""The web emulator's photo view (site/crucible/radios/<id>/emulator.toml [photo]): every place on the photo is a key of
that radio, on the photo, its middle clear of the others, and the two halves of the channel knob are on the channel knob: where
the radio's drawing has its id="encoder", not on a volume knob.

    python3 site/tests/emulator_photo_test.py
"""
import re
import tomllib
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DRAWINGS = ROOT / "site/static/img/radios/src"
NEAR = 0.1	# of the radio's width and height: a drawing is not to the photo's scale


def photos():
	for f in sorted((ROOT / "site/crucible/radios").glob("*/emulator.toml")):
		conf = tomllib.loads(f.read_text())
		if "photo" in conf:
			yield f.parent.name, conf


def drawn_knob(board):
	"""The middle of the drawing's channel knob, as fractions of the drawing; None when it draws none."""
	svg = DRAWINGS / f"{board}.svg"
	if not svg.exists():
		return None
	root = ET.parse(svg).getroot()
	knob = next((e for e in root.iter() if e.get("id") == "encoder"), None)
	if knob is None:
		return None
	n = lambda a: float(knob.get(a, 0))
	cx, cy = (n("cx"), n("cy")) if knob.get("cx") else (n("x") + n("width") / 2, n("y") + n("height") / 2)
	x, y, w, h = map(float, re.split(r"[ ,]+", root.get("viewBox")))
	return (cx - x) / w, (cy - y) / h


class EmulatorPhoto(unittest.TestCase):
	def test_places_are_keys_on_the_photo(self):
		for board, conf in photos():
			ids = {k["id"] for k in conf["keys"]}
			x0, y0, pw, ph = conf["photo"]["crop"]
			places = list(conf["photo"]["keys"].items())
			for i, (name, (x, y, w, h)) in enumerate(places):
				with self.subTest(board=board, key=name):
					self.assertIn(name, ids)
					self.assertTrue(x0 <= x and x + w <= x0 + pw and y0 <= y and y + h <= y0 + ph, "off the photo")
					mx, my = x + w / 2, y + h / 2
					for other, (ox, oy, ow, oh) in places[:i] + places[i + 1:]:
						self.assertFalse(ox <= mx < ox + ow and oy <= my < oy + oh, f"its middle is under {other}")

	def test_knob_is_the_channel_knob(self):
		checked = 0
		for board, conf in photos():
			keys = conf["photo"]["keys"]
			if "enc-" not in keys:
				continue
			with self.subTest(board=board):
				(x, y, w, h), (rx, ry, rw, rh) = keys["enc-"], keys["enc+"]
				self.assertEqual((x + w, y, h), (rx, ry, rh), "the halves meet, down on the left")
				self.assertLessEqual(abs(w - rw), 2)
				drawn = drawn_knob(board)
				if drawn is None:
					continue
				x0, y0, pw, ph = conf["photo"]["crop"]
				self.assertAlmostEqual((rx - x0) / pw, drawn[0], delta=NEAR)
				self.assertAlmostEqual((y + h / 2 - y0) / ph, drawn[1], delta=NEAR)
				checked += 1
		self.assertTrue(checked, "no drawing has a channel knob: nothing was checked")


if __name__ == "__main__":
	unittest.main()
