#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Cuts a radio out of a photo on a white background, for the web emulator's photo view.

  uv run --no-project --with pillow --with numpy --with scipy python3 tools/emulator_photo.py PHOTOS

PHOTOS is a folder with one photo a radio, <board>.<jpg|png|webp>, each the photo that [photo] in
site/crucible/radios/<board>/emulator.toml was measured on. Writes PHOTOS/cut/<board>.webp, which
tools/crucible_emulator.py --photos PHOTOS/cut puts in the page. The cut ones are in
site/crucible/emulator/photos: add only ones whose owner allows it (CREDITS.md). The photos themselves are not in the
repository."""
import sys
import tomllib
from pathlib import Path

import numpy as np
from PIL import Image
from scipy import ndimage

ROOT = Path(__file__).resolve().parent.parent
LIGHT = 205		# a pixel this light, joined to the photo's edge through others, is background: [photo] light for a photo of its own
EDGE = 2		# the radio's own outline is mixed with the white behind it this far in


def cut(photo, crop, light=LIGHT):
    x, y, w, h = crop
    full = np.asarray(Image.open(photo).convert('RGB')).astype(float)
    low = full.min(axis=2)
    parts, _ = ndimage.label(low > light)
    rim = np.unique(np.concatenate([parts[0], parts[-1], parts[:, 0], parts[:, -1]]))
    back = np.isin(parts, rim[rim > 0])
    alpha = np.where(back, 0.0, 1.0)
    edge = ndimage.binary_dilation(back, iterations=EDGE) & ~back
    a = np.clip((250 - low) / 160, 0.05, 1)
    alpha[edge] = a[edge]
    rgb = np.where(edge[..., None], np.clip((full - (1 - alpha[..., None]) * 255) / np.maximum(alpha[..., None], .05), 0, 255), full)
    out = np.dstack([rgb, alpha * 255]).round().astype('uint8')
    return Image.fromarray(out, 'RGBA').crop((x, y, x + w, y + h))


def main():
    photos = Path(sys.argv[1])
    (photos / 'cut').mkdir(exist_ok=True)
    for conf in sorted((ROOT / 'site/crucible/radios').glob('*/emulator.toml')):
        board = conf.parent.name
        photo = tomllib.loads(conf.read_text()).get('photo')
        src = next((p for e in ('webp', 'png', 'jpg') if (p := photos / f'{board}.{e}').exists()), None)
        if photo and src:
            cut(src, photo['crop'], photo.get('light', LIGHT)).save(photos / 'cut' / f'{board}.webp', quality=90)
            print(f'{board}: {photos / "cut" / board}.webp')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main()
