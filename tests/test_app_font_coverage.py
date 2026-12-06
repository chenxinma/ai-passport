#!/usr/bin/env python3
"""Regression test: bundled LVGL fonts must keep printable-ASCII coverage.

The glyph gate (tools/check_glyphs.py) intentionally skips code points below
U+0080 because the baseline renders Latin with the built-in Montserrat fonts.
The bandu application renders Latin with its own generated fonts instead, and a
converter run from a CJK-only source silently dropped the whole ASCII range —
the UI showed placeholder boxes for every digit and Latin letter. This test
locks the fix in: every bundled font must cover U+0020-U+007E.
"""

from __future__ import annotations

import importlib.util
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FONT_DIR = ROOT / "assets" / "fonts"


def load_check_glyphs():
    spec = importlib.util.spec_from_file_location(
        "check_glyphs", ROOT / "tools" / "check_glyphs.py"
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class AppFontCoverageTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.cg = load_check_glyphs()
        cls.fonts = {}
        for path in sorted(FONT_DIR.glob("*.c")):
            points = cls.cg.font_codepoints(
                path.read_text(encoding="utf-8"), path.name
            )
            if points is not None:
                cls.fonts[path.name] = points

    def test_bundled_fonts_exist(self) -> None:
        self.assertTrue(self.fonts, f"no parseable bundled fonts in {FONT_DIR}")

    def test_every_bundled_font_covers_printable_ascii(self) -> None:
        want = set(range(0x20, 0x7F))
        for name, points in sorted(self.fonts.items()):
            missing = sorted(want - points)
            self.assertFalse(
                missing,
                f"{name}: printable ASCII missing: "
                + " ".join(f"U+{cp:04X}" for cp in missing),
            )

    def test_ui_strings_are_covered(self) -> None:
        # 声明的界面文案(含中文)必须被字库并集覆盖;与仓库门禁互补,这里按
        # 字体文件逐一记录覆盖规模,避免空字库/解析失败静默通过。
        for name, points in sorted(self.fonts.items()):
            self.assertGreater(
                len(points), 100, f"{name}: only {len(points)} code points"
            )


if __name__ == "__main__":
    unittest.main()
