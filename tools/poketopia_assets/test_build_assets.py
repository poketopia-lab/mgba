#!/usr/bin/env python3
"""Regression tests for Poketopia HD asset palette & field expression parsing."""

from __future__ import annotations

import unittest
from pathlib import Path
from PIL import Image

import build_assets as ba


class TestBuildAssetsPaletteParsing(unittest.TestCase):
    def test_parse_field_int_evaluates_c_ternary_expressions(self) -> None:
        self.assertEqual(ba.parse_field_int(".iconPalIndex = 2,", "iconPalIndex"), 2)
        self.assertEqual(ba.parse_field_int(".iconPalIndex = 0 ? 1 : 4,", "iconPalIndex"), 4)
        self.assertEqual(ba.parse_field_int(".iconPalIndex = 0 ? 0 : 3,", "iconPalIndex"), 3)
        self.assertEqual(ba.parse_field_int(".iconPalIndex = 1 ? 1 : 4,", "iconPalIndex"), 1)
        self.assertEqual(ba.parse_field_int(".iconPalIndex = (0) ? 2 : 5,", "iconPalIndex"), 5)
        self.assertEqual(ba.parse_field_int(".iconPalIndex = 0 ? 1 : 2 }", "iconPalIndex"), 2)
        self.assertIsNone(ba.parse_field_int(".speciesName = \"Foo\",", "iconPalIndex"))

    def test_generated_icons_use_expected_palettes(self) -> None:
        assets_dir = Path(__file__).resolve().parents[2] / "build" / "poketopia_assets" / "icons"
        if not assets_dir.is_dir():
            self.skipTest("build/poketopia_assets/icons not generated yet")

        def unique_rgb(species_id: int) -> set[tuple[int, int, int]]:
            im = Image.open(assets_dir / f"{species_id}.png").convert("RGBA")
            data = im.get_flattened_data() if hasattr(im, "get_flattened_data") else im.getdata()
            return {(r, g, b) for r, g, b, a in data if a > 0}

        # Venusaur (id=3): pal4 green (123,156,74), never pal0 lavender (139,123,255)
        venusaur_rgb = unique_rgb(3)
        self.assertIn((123, 156, 74), venusaur_rgb)
        self.assertNotIn((139, 123, 255), venusaur_rgb)

        # Rapidash (id=78): pal3 flame red-orange (213,98,65) + cream (246,246,172), never pal0 lavender
        rapidash_rgb = unique_rgb(78)
        self.assertIn((213, 98, 65), rapidash_rgb)
        self.assertNotIn((139, 123, 255), rapidash_rgb)

        # Snorlax (id=143): pal3 teal (65,106,148), never pal0 bright yellow (246,246,41)
        snorlax_rgb = unique_rgb(143)
        self.assertIn((65, 106, 148), snorlax_rgb)
        self.assertNotIn((246, 246, 41), snorlax_rgb)

        # Jolteon (id=135): pal2 yellow (246,246,41), never pal0 indigo (98,74,205)
        jolteon_rgb = unique_rgb(135)
        self.assertIn((246, 246, 41), jolteon_rgb)
        self.assertNotIn((98, 74, 205), jolteon_rgb)


if __name__ == "__main__":
    unittest.main()
