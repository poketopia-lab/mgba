#!/usr/bin/env python3
"""Regression tests for Poketopia HD asset palette & field expression parsing."""

from __future__ import annotations

import os
import tempfile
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

    def test_sync_balance_tsvs_exports_normalized_tables_without_touching_rom(self) -> None:
        """Verify sync_balance_tsvs exports all 4 balance TSVs with expected headers and rows.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          An emerald-poketopia checkout containing tools/custom_balance/gen_balance.py
          exists as a sibling directory (preferring the balance-mode worktree).
        Postconditions:
          Asserts exported schemas and sample rows inside a TemporaryDirectory and confirms
          no generated_balance.h file is written into the ROM repo by the sync call.
        Edge cases:
          Skips cleanly only if no checkout with tools/custom_balance/gen_balance.py exists.
        """
        parent_dir = Path(__file__).resolve().parents[3]
        candidates = (
            parent_dir / "emerald-poketopia-wt-balance-mode-hd-ai",
            parent_dir / "emerald-poketopia",
        )
        emerald_root = next(
            (p for p in candidates if (p / "tools" / "custom_balance" / "gen_balance.py").is_file()),
            None,
        )
        if emerald_root is None:
            self.skipTest("No emerald-poketopia checkout with gen_balance.py available")

        gen_header = emerald_root / "src" / "data" / "custom" / "generated_balance.h"
        header_existed = gen_header.exists()
        header_mtime_before = gen_header.stat().st_mtime_ns if header_existed else None

        with tempfile.TemporaryDirectory() as tmp_dir:
            out_dir = Path(tmp_dir) / "assets"
            counts = ba.sync_balance_tsvs(emerald_root, out_dir)

            # Confirm the ROM checkout header was not created or rewritten.
            self.assertEqual(gen_header.exists(), header_existed)
            if header_existed:
                self.assertEqual(gen_header.stat().st_mtime_ns, header_mtime_before)

            expected_headers = {
                "balance_species.tsv": "species_id\tspecies\thp\tatk\tdef\tspa\tspd\tspe\ttype1\ttype2\tability0\tability1\tability2",
                "balance_items.tsv": "item_id\titem\tholdEffect\tholdEffectParam\tflags",
                "balance_moves.tsv": "move_id\tmove\tpower\taccuracy\tpp\ttype\tpriority\tflags",
                "bonus_moves.tsv": "species_id\tspecies\tcount\tmove1\tmove2\tmove3\tmove4",
            }
            parsed_tables: dict[str, dict[str, list[str]]] = {}
            for fname, exp_header in expected_headers.items():
                fpath = out_dir / fname
                self.assertTrue(fpath.is_file(), f"Missing exported TSV: {fpath}")
                lines = fpath.read_text(encoding="utf-8").splitlines()
                self.assertGreater(len(lines), 1, f"{fname} must contain data rows")
                self.assertEqual(lines[0], exp_header, fname)
                table: dict[str, list[str]] = {}
                for row in lines[1:]:
                    cols = row.split("\t")
                    table[cols[1]] = cols
                parsed_tables[fname] = table

            self.assertEqual(counts["species"], len(parsed_tables["balance_species.tsv"]))
            self.assertEqual(counts["items"], len(parsed_tables["balance_items.tsv"]))
            self.assertEqual(counts["moves"], len(parsed_tables["balance_moves.tsv"]))
            self.assertEqual(counts["bonus"], len(parsed_tables["bonus_moves.tsv"]))

            # Sample rows: Ledian (490 BST, Bug/Fighting), Flutter Mane nerf.
            ledian = parsed_tables["balance_species.tsv"]["SPECIES_LEDIAN"]
            self.assertEqual(sum(int(c) for c in ledian[2:8]), 490)
            self.assertEqual((ledian[8], ledian[9]), ("TYPE_BUG", "TYPE_FIGHTING"))

            flutter = parsed_tables["balance_species.tsv"]["SPECIES_FLUTTER_MANE"]
            self.assertEqual((int(flutter[5]), int(flutter[6]), int(flutter[7])), (120, 120, 125))

            # Sample rows: Muscle Band (+15%), Rock Smash (+1 prio, 60 BP), Cut (Grass, 70 BP).
            muscle_band = parsed_tables["balance_items.tsv"]["ITEM_MUSCLE_BAND"]
            self.assertEqual((int(muscle_band[3]), int(muscle_band[4])), (15, 2))

            rock_smash = parsed_tables["balance_moves.tsv"]["MOVE_ROCK_SMASH"]
            self.assertEqual((int(rock_smash[2]), int(rock_smash[6])), (60, 1))

            cut_move = parsed_tables["balance_moves.tsv"]["MOVE_CUT"]
            self.assertEqual((int(cut_move[2]), cut_move[5]), (70, "TYPE_GRASS"))

            # Sample row: Ledian bonus moves populated with 4 moves.
            ledian_bonus = parsed_tables["bonus_moves.tsv"]["SPECIES_LEDIAN"]
            self.assertEqual(int(ledian_bonus[2]), 4)
            self.assertTrue(all(mv.startswith("MOVE_") and mv != "MOVE_NONE" for mv in ledian_bonus[3:7]))

    def test_write_ability_symbols_tsv_writes_all_abilities(self) -> None:
        """Verify write_ability_symbols_tsv exports sorted id-to-symbol mappings.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          None.
        Postconditions:
          Output contains sorted <id>\\t<ABILITY_*> lines excluding non-ABILITY_ keys.
        Edge cases:
          Includes ABILITY_NONE (0) and excludes sentinel/count symbols not prefixed ABILITY_.
        """
        with tempfile.TemporaryDirectory() as tmp_dir:
            dst = Path(tmp_dir) / "abilities_symbols.tsv"
            ba.write_ability_symbols_tsv(
                dst,
                {
                    "ABILITY_DROUGHT": 70,
                    "ABILITY_NONE": 0,
                    "ABILITY_DRIZZLE": 2,
                    "ABILITIES_COUNT": 320,
                },
            )
            self.assertEqual(
                dst.read_text(encoding="utf-8").splitlines(),
                [
                    "0\tABILITY_NONE",
                    "2\tABILITY_DRIZZLE",
                    "70\tABILITY_DROUGHT",
                ],
            )

    def test_sync_passive_tsv_exports_all_species_without_touching_rom(self) -> None:
        """Verify sync_passive_tsv exports passive_abilities.tsv without mutating the ROM repo.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          An emerald-poketopia checkout containing tools/custom_passive/gen_passive.py
          exists via EMERALD_REPO or as a sibling directory (preferring the passive-ability worktree).
        Postconditions:
          Asserts exact 6-column TSV schema, >= 1500 active species rows, valid column formats,
          unchanged ROM generated_passive.h, and graceful 0 return when gen_passive.py is absent.
        Edge cases:
          Skips cleanly only when no checkout with gen_passive.py exists on disk.
        """
        parent_dir = Path(__file__).resolve().parents[3]
        candidates: list[Path] = []
        env_repo = os.environ.get("EMERALD_REPO")
        if env_repo:
            candidates.append(Path(env_repo))
        candidates.extend([
            parent_dir / "emerald-poketopia-wt-passive-ability-ui",
            parent_dir / "emerald-poketopia",
        ])
        emerald_root = next(
            (p for p in candidates if (p / "tools" / "custom_passive" / "gen_passive.py").is_file()),
            None,
        )
        # Skip only when no ROM checkout with passive tooling is present.
        if emerald_root is None:
            self.skipTest("No emerald-poketopia checkout with gen_passive.py available")

        gen_header = emerald_root / "src" / "data" / "custom" / "generated_passive.h"
        header_existed = gen_header.exists()
        header_mtime_before = gen_header.stat().st_mtime_ns if header_existed else None

        with tempfile.TemporaryDirectory() as tmp_dir:
            out_dir = Path(tmp_dir) / "assets"
            row_count = ba.sync_passive_tsv(emerald_root, out_dir)

            # Confirm the ROM checkout header was neither created nor modified.
            self.assertEqual(gen_header.exists(), header_existed)
            if header_existed:
                self.assertEqual(gen_header.stat().st_mtime_ns, header_mtime_before)
            self.assertFalse((out_dir / "generated_passive.h").exists())

            tsv_path = out_dir / "passive_abilities.tsv"
            self.assertTrue(tsv_path.is_file(), f"Missing exported TSV: {tsv_path}")
            lines = [ln for ln in tsv_path.read_text(encoding="utf-8").splitlines() if ln.strip()]
            self.assertGreaterEqual(len(lines), 1501)
            self.assertEqual(
                lines[0],
                "species_id\tspecies_symbol\tpassive_ability_id\tpassive_ability_symbol\ttier\tsource",
            )
            self.assertEqual(row_count, len(lines) - 1)
            self.assertGreaterEqual(row_count, 1500)

            valid_tiers = {"F", "E", "D", "C", "B", "A", "S", "SS", "EX"}
            for raw_line in lines[1:]:
                cols = raw_line.split("\t")
                self.assertEqual(len(cols), 6, f"Expected 6 columns: {raw_line!r}")
                self.assertGreater(int(cols[0]), 0)
                self.assertTrue(cols[1].startswith("SPECIES_"), cols[1])
                self.assertGreater(int(cols[2]), 0)
                self.assertTrue(cols[3].startswith("ABILITY_"), cols[3])
                self.assertIn(cols[4], valid_tiers)
                self.assertTrue(bool(cols[5].strip()))

            # Missing ROM checkout / absent generator must return 0 cleanly without error.
            missing_dir = Path(tmp_dir) / "missing_rom"
            missing_out = Path(tmp_dir) / "missing_assets"
            self.assertEqual(ba.sync_passive_tsv(missing_dir, missing_out), 0)
            self.assertFalse((missing_out / "passive_abilities.tsv").exists())


if __name__ == "__main__":
    unittest.main()
