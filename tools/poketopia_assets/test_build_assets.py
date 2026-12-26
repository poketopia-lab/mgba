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

    def test_species_rank_tsv_matches_relative_anchors(self) -> None:
        """Verify generated species_rank.tsv schema, counts, and curated relative anchors.

        Skips only when build/poketopia_assets has not been built yet so an existing
        asset output missing species_rank.tsv fails loudly instead of silently passing.
        """
        assets_dir = Path(__file__).resolve().parents[2] / "build" / "poketopia_assets"
        # Skip cleanly before the first asset build, matching the icon palette test.
        if not assets_dir.is_dir():
            self.skipTest("build/poketopia_assets not generated yet")

        tsv_path = assets_dir / "species_rank.tsv"
        # Fail loudly if the asset pack exists without species_rank.tsv.
        self.assertTrue(tsv_path.is_file(), f"Missing generated species rank table: {tsv_path}")

        lines = tsv_path.read_text(encoding="utf-8").splitlines()
        self.assertGreaterEqual(len(lines), 1, "species_rank.tsv must contain a header line")
        self.assertEqual(lines[0], "species_id\tsymbol\tcost_quarter\ttier\tflags")

        # Parse all non-empty data rows by species symbol for exact anchor checks.
        rows_by_symbol: dict[str, tuple[int, str, int]] = {}
        scout_eligible = 0
        for raw_line in lines[1:]:
            if not raw_line.strip():
                continue
            cols = raw_line.split("\t")
            self.assertEqual(len(cols), 5, f"Expected 5 columns in row: {raw_line!r}")
            cost_q = int(cols[2])
            tier = cols[3]
            flags = int(cols[4])
            rows_by_symbol[cols[1]] = (cost_q, tier, flags)
            if flags & 1:
                scout_eligible += 1

        self.assertEqual(len(rows_by_symbol), 1571)
        self.assertEqual(scout_eligible, 675)

        expected_anchors = {
            "SPECIES_ARCEUS_NORMAL": (38, "EX"),
            "SPECIES_GARCHOMP": (21, "A"),
            "SPECIES_MANAPHY": (13, "C"),
            "SPECIES_PHIONE": (6, "E"),
            "SPECIES_CALYREX": (5, "E"),
            "SPECIES_COSMOG": (1, "F"),
        }
        for symbol, (exp_cost, exp_tier) in expected_anchors.items():
            self.assertIn(symbol, rows_by_symbol, f"Missing anchor species: {symbol}")
            actual_cost, actual_tier, _ = rows_by_symbol[symbol]
            self.assertEqual((actual_cost, actual_tier), (exp_cost, exp_tier), symbol)


if __name__ == "__main__":
    unittest.main()
