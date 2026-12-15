# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""registry.json's stale notice (rfoundry/boards.py _warn_if_stale): a board file newer than an up-to-date registry.json,
as a checkout can leave it, gives no warning and moves registry.json's time up; one whose content differs still warns.
The notice is a "warning:" line, which fails tools/ci.sh's host step.

    python3 -m unittest discover -s tools/rfoundry/tests -v        (tools/ci.sh runs this)
"""
import contextlib
import glob
import io
import os
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from rfoundry import boards  # noqa: E402

ROOT = os.path.normpath(os.path.join(HERE, "..", "..", ".."))


def newest_source():
    """The newest registry source's time (boards._warn_if_stale's patterns): the copy is set an hour before it, so a
    source is newer however long ago the checkout was made"""
    pats = ("boards/*/board.toml", "boards/*/board.mk", "boards/*/*.ld", "boards/*/pins.h", "platform/*/platform.toml")
    return max(os.path.getmtime(p) for pat in pats for p in glob.glob(os.path.join(ROOT, pat)))


def run(registry):
    err = io.StringIO()
    with contextlib.redirect_stderr(err):
        got = boards._warn_if_stale(registry, ROOT)
    return got, err.getvalue()


class Stale(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.reg = os.path.join(self.tmp, "registry.json")
        shutil.copyfile(boards.REGISTRY, self.reg)
        self.old = newest_source() - 3600	# older than the newest board file, whatever the checkout's age
        os.utime(self.reg, (self.old, self.old))

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_same_bytes_no_warning(self):
        before = os.path.getmtime(self.reg)
        got, err = run(self.reg)
        self.assertIsNone(got)
        self.assertNotIn("warning:", err)
        self.assertGreater(os.path.getmtime(self.reg), before, "touched, so the check runs once")
        self.assertEqual(run(self.reg), (None, ""))

    def test_different_bytes_warns(self):
        with open(self.reg, "a", encoding="utf-8") as f:
            f.write(" ")
        os.utime(self.reg, (self.old, self.old))
        got, err = run(self.reg)
        self.assertIn("warning:", err)
        self.assertIn("is older than boards/", got)
        self.assertAlmostEqual(os.path.getmtime(self.reg), self.old, delta=1, msg="not touched")	# a touch is an hour on

    def test_newer_registry_skips_the_check(self):
        os.utime(self.reg)
        self.assertEqual(run(self.reg), (None, ""))


if __name__ == "__main__":
    unittest.main()
