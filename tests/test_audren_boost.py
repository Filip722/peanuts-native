# Peanuts Native Core - Audio renderer update boost tests
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 davdxpx
"""Source tests for the update boost (DM_AUDREN_BOOST): an update runs at the render thread's
priority while it holds the locks the render thread waits for (the render lock through a catch-up
render, the SDK's update lock through the SDK's Update), the switch is off by default, and the
underrun line names the longest gap and the render lock wait. The effect on underruns is measured
on a device."""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
AUDREN = ROOT / "engine" / "host" / "hle_audren.c"


def _func(src: str, header: str) -> str:
    start = src.index(header)
    return src[start:src.index("\n}\n", start)]


def _returns(code: str) -> int:
    """return statements in code, comments left out"""
    return len(re.findall(r"\breturn\b", re.sub(r"//[^\n]*", "", code)))


class TestAudrenBoost(unittest.TestCase):
    src = AUDREN.read_text(encoding="utf-8")

    def test_no_crlf(self) -> None:
        for p in (AUDREN, Path(__file__)):
            self.assertNotIn(b"\r", p.read_bytes(), p.name)

    def test_switch_read_once_and_off_by_default(self) -> None:
        upd = _func(self.src, "Result, h_ars_Update")
        self.assertIn('static int boost = -1; if (boost < 0) { const char *e = pn_env_get("DM_AUDREN_BOOST"); boost = e && atoi(e) != 0; }', upd)

    def test_boost_spans_catch_up_render_and_sdk_update(self) -> None:
        upd = _func(self.src, "Result, h_ars_Update")
        up = upd.index("if (up && setpriority(PRIO_PROCESS, (id_t)gettid(), -16))")
        catch_up = upd.index("render_once(a, sys, a->cq[t % CQ]")
        orig = upd.index("Result res = orig(sys, o, on, p, pn, in, inn);")
        down = upd.index("if (!errno && now == -16) setpriority(PRIO_PROCESS, (id_t)gettid(), nice0);")
        self.assertLess(up, catch_up)
        self.assertLess(catch_up, orig)
        self.assertLess(orig, down)
        self.assertLess(down, upd.index("return res;"))
        # a failed boost says so once
        self.assertIn('LOG("[RED] audren: the update boost failed (errno %d)", errno)', upd)
        # only when the priority was read and is below the render thread's (a thread already at -16 or above is left alone)
        self.assertIn("up = boost && !errno && nice0 > -16;", upd)
        # the one early return happens before the boost, so every boosted path reaches the restore
        self.assertEqual(_returns(upd[:up]), 1)
        self.assertEqual(_returns(upd[up:down]), 0)

    def test_render_thread_stays_at_audio_priority(self) -> None:
        self.assertIn("setpriority(PRIO_PROCESS, (id_t)gettid(), -16);", _func(self.src, "static void render_main(void *arg)"))

    def test_underrun_line(self) -> None:
        main = _func(self.src, "static void render_main(void *arg)")
        self.assertIn("longest gap between blocks handed to the output %.1f ms; render lock wait mean %.2f ms / max %.1f ms (last %llu frames)", main)
        # the frames counted are the frames whose lock wait was measured
        self.assertIn("uint64_t tl = now_ns(); render_lock(); tl = now_ns() - tl; st_lock_sum += tl; if (tl > st_lock_max) st_lock_max = tl; st_n++;", main)


if __name__ == "__main__":
    unittest.main()
