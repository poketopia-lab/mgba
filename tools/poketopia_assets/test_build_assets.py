#!/usr/bin/env python3
"""Regression tests for Poketopia HD asset palette & field expression parsing."""

from __future__ import annotations

import os
import tempfile
import unittest
from pathlib import Path
from PIL import Image

import ai_meta_gen as amg
import build_assets as ba
import move_detail_gen as mdg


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
        self.assertEqual(
            lines[0],
            "species_id\tsymbol\tcost_quarter\ttier\tflags\ts_base\td_base\ts_inv\td_inv"
            "\tg_mega\tg_z\tg_dmax\tg_tera\tbase_max"
            "\tdg_mega\tdg_z\tdg_dmax\tdg_tera"
            "\tsi_mega\tsi_z\tsi_dmax\tsi_tera"
            "\tdi_mega\tdi_z\tdi_dmax\tdi_tera",
        )

        valid_tiers = {
            "F", "E-", "E+", "D-", "D+", "C-", "C+", "B-",
            "B+", "A-", "A+", "S-", "S+", "SS-", "SS+", "EX",
        }
        # Parse all non-empty data rows by species symbol for exact anchor and 4x4 gimmick checks.
        rows_by_symbol: dict[str, tuple[int, str, int, list[int]]] = {}
        scout_eligible = 0
        for raw_line in lines[1:]:
            if not raw_line.strip():
                continue
            # Enforce LoadSpeciesRankTsv char line[512] buffer safety in src/gba/poketopia_ext.c.
            self.assertLess(len(raw_line.encode("utf-8")), 512, f"Line >= 512B: {raw_line[:80]}")
            cols = raw_line.split("\t")
            self.assertEqual(len(cols), 26, f"Expected 26 columns in row: {raw_line!r}")
            cost_q = int(cols[2])
            tier = cols[3]
            self.assertIn(tier, valid_tiers, f"Invalid 16-level tier {tier!r} in row: {raw_line!r}")
            flags = int(cols[4])
            extra = [int(c) for c in cols[5:]]
            rows_by_symbol[cols[1]] = (cost_q, tier, flags, extra)
            if flags & 1:
                scout_eligible += 1

        self.assertEqual(len(rows_by_symbol), 1571)
        self.assertEqual(scout_eligible, 675)

        expected_anchors = {
            "SPECIES_ARCEUS_NORMAL": (38, "EX"),
            "SPECIES_RAYQUAZA": (39, "EX"),
            "SPECIES_RAYQUAZA_MEGA": (39, "EX"),
            "SPECIES_PALKIA": (32, "SS+"),
            "SPECIES_PALKIA_ORIGIN": (31, "SS+"),
            "SPECIES_GARCHOMP": (26, "S+"),
            "SPECIES_GARCHOMP_MEGA": (18, "B+"),
            "SPECIES_ZYGARDE_50_POWER_CONSTRUCT": (37, "EX"),
            "SPECIES_HEATRAN": (25, "S+"),
            "SPECIES_SERPERIOR": (19, "A-"),
            "SPECIES_GOODRA_HISUI": (19, "A-"),
            "SPECIES_PAWMOT": (19, "A-"),
            "SPECIES_COMFEY": (17, "B+"),
            "SPECIES_ORTHWORM": (14, "C+"),
            "SPECIES_SABLEYE": (20, "A-"),
            "SPECIES_KLEFKI": (14, "C+"),
            "SPECIES_CINDERACE": (24, "S-"),
            "SPECIES_GOTHITELLE": (21, "A+"),
            "SPECIES_AUDINO": (13, "C+"),
            "SPECIES_KILOWATTREL": (20, "A-"),
            "SPECIES_DURANT": (21, "A+"),
            "SPECIES_DRACOZOLT": (17, "B+"),
            "SPECIES_LILLIGANT_HISUI": (21, "A+"),
            "SPECIES_FLAPPLE": (15, "B-"),
            "SPECIES_MINIOR_METEOR_RED": (17, "B+"),
            "SPECIES_COALOSSAL": (21, "A+"),
            "SPECIES_MIMIKYU_DISGUISED": (23, "S-"),
            "SPECIES_XURKITREE": (23, "S-"),
            "SPECIES_DECIDUEYE": (17, "B+"),
            "SPECIES_VICTINI": (20, "A-"),
            "SPECIES_SHEDINJA": (25, "S+"),
            "SPECIES_MANAPHY": (20, "A-"),
            "SPECIES_WISHIWASHI_SOLO": (14, "C+"),
            "SPECIES_REGIGIGAS": (14, "C+"),
            "SPECIES_SLAKING": (14, "C+"),
            "SPECIES_CALYREX": (7, "D-"),
            "SPECIES_PHIONE": (6, "E+"),
            "SPECIES_COSMOG": (1, "F"),
        }
        for symbol, (exp_cost, exp_tier) in expected_anchors.items():
            self.assertIn(symbol, rows_by_symbol, f"Missing anchor species: {symbol}")
            actual_cost, actual_tier, _, _ = rows_by_symbol[symbol]
            self.assertEqual((actual_cost, actual_tier), (exp_cost, exp_tier), symbol)

        # extra index map (cols 5..25):
        #   0..3: s_base, d_base, s_inv, d_inv
        #   4..7: g_mega, g_z, g_dmax, g_tera (S_NORMAL)
        #   8:    base_max
        #   9..12:  dg_mega, dg_z, dg_dmax, dg_tera (D_NORMAL)
        #   13..16: si_mega, si_z, si_dmax, si_tera (S_INVERSE)
        #   17..20: di_mega, di_z, di_dmax, di_tera (D_INVERSE)
        self.assertGreater(rows_by_symbol["SPECIES_PALKIA"][0], rows_by_symbol["SPECIES_PALKIA_ORIGIN"][0])
        self.assertGreater(rows_by_symbol["SPECIES_GARCHOMP"][0], rows_by_symbol["SPECIES_GARCHOMP_MEGA"][0])
        # Dynamax S/D & Normal/Inverse separation.
        self.assertGreaterEqual(rows_by_symbol["SPECIES_KILOWATTREL"][3][6], 6)  # S_NORM g_dmax
        self.assertEqual(rows_by_symbol["SPECIES_DRACOZOLT"][3][6], 4)  # S_NORM g_dmax (Hustle only)
        self.assertEqual(rows_by_symbol["SPECIES_LILLIGANT_HISUI"][3][6], 5)  # S_NORM g_dmax
        self.assertEqual(rows_by_symbol["SPECIES_GOTHITELLE"][3][6], 0)  # S_NORM g_dmax
        self.assertEqual(rows_by_symbol["SPECIES_COALOSSAL"][3][6], 5)   # S_NORM g_dmax (11+5=16)
        self.assertEqual(rows_by_symbol["SPECIES_COALOSSAL"][3][11], 11)  # D_NORM dg_dmax (10+11=21)
        self.assertEqual(rows_by_symbol["SPECIES_COALOSSAL"][3][15], 4)   # S_INV si_dmax (11+4=15)
        self.assertEqual(rows_by_symbol["SPECIES_COALOSSAL"][3][19], 7)   # D_INV di_dmax (11+7=18)
        self.assertEqual(rows_by_symbol["SPECIES_COBALION"][3][6], 0)     # S_NORM g_dmax
        self.assertGreaterEqual(rows_by_symbol["SPECIES_COBALION"][3][11], 4)  # D_NORM Beat Up + Justified
        self.assertGreaterEqual(rows_by_symbol["SPECIES_TYRANITAR"][3][6], 3)
        self.assertGreaterEqual(rows_by_symbol["SPECIES_METAGROSS"][3][6], 3)
        self.assertEqual(rows_by_symbol["SPECIES_SKARMORY"][3][6], -1)    # S_NORM passive phazer
        self.assertEqual(rows_by_symbol["SPECIES_SKARMORY"][3][11], 0)    # D_NORM exempt
        self.assertEqual(rows_by_symbol["SPECIES_HIPPOWDON"][3][6], -1)
        self.assertEqual(rows_by_symbol["SPECIES_HIPPOWDON"][3][11], 0)
        self.assertEqual(rows_by_symbol["SPECIES_TING_LU"][3][6], -1)
        self.assertEqual(rows_by_symbol["SPECIES_TING_LU"][3][11], 0)
        self.assertEqual(rows_by_symbol["SPECIES_BLISSEY"][3][6], -2)
        self.assertEqual(rows_by_symbol["SPECIES_BLISSEY"][3][11], -1)
        self.assertGreaterEqual(rows_by_symbol["SPECIES_DONDOZO"][3][6], 0)
        # Z-Move S/D & Normal/Inverse separation.
        self.assertEqual(rows_by_symbol["SPECIES_INCINEROAR"][3][5], 5)   # S_NORM Incinium Z (16+5=21)
        self.assertEqual(rows_by_symbol["SPECIES_INCINEROAR"][3][10], 1)  # D_NORM cap (25+1=26)
        self.assertEqual(rows_by_symbol["SPECIES_MIMIKYU_DISGUISED"][3][5], 4)  # S_NORM g_z
        self.assertEqual(rows_by_symbol["SPECIES_MIMIKYU_DISGUISED"][3][10], 3)  # D_NORM dg_z
        self.assertEqual(rows_by_symbol["SPECIES_XURKITREE"][3][5], 4)    # S_NORM Z-Hypnosis
        self.assertEqual(rows_by_symbol["SPECIES_XURKITREE"][3][10], 3)   # D_NORM
        self.assertEqual(rows_by_symbol["SPECIES_DECIDUEYE"][3][5], 2)
        self.assertEqual(rows_by_symbol["SPECIES_VICTINI"][3][5], 3)
        self.assertEqual(rows_by_symbol["SPECIES_KYUREM_BLACK"][3][5], 3)
        self.assertEqual(rows_by_symbol["SPECIES_PIKACHU"][3][5], 0)
        self.assertGreater(rows_by_symbol["SPECIES_SNORLAX"][3][14], rows_by_symbol["SPECIES_SNORLAX"][3][5])  # S_INV > S_NORM
        self.assertEqual(rows_by_symbol["SPECIES_SABLEYE"][3][5], 0)      # S_NORM no Z-Destiny Bond redirect
        self.assertGreaterEqual(rows_by_symbol["SPECIES_SABLEYE"][3][10], 1)  # D_NORM Follow Me redirect
        # Mega S/D & Normal/Inverse separation.
        self.assertEqual(rows_by_symbol["SPECIES_ZYGARDE_50_POWER_CONSTRUCT"][3][4], 8)
        self.assertEqual(rows_by_symbol["SPECIES_GENGAR"][3][4], 11)
        self.assertEqual(rows_by_symbol["SPECIES_CHARIZARD"][3][4], 9)    # S_NORM Dual X/Y (14+9=23)
        self.assertEqual(rows_by_symbol["SPECIES_CHARIZARD"][3][9], 11)   # D_NORM Mega Y (13+11=24)
        self.assertEqual(rows_by_symbol["SPECIES_SABLEYE"][3][4], 9)      # S_NORM (11+9=20)
        self.assertEqual(rows_by_symbol["SPECIES_SABLEYE"][3][9], 1)      # D_NORM (12+1=13)
        self.assertEqual(rows_by_symbol["SPECIES_MAWILE"][3][4], 11)      # S_NORM (11+11=22)
        self.assertEqual(rows_by_symbol["SPECIES_MAWILE"][3][13], 7)      # S_INV Steel/Fairy collapse (7+7=14)
        self.assertEqual(rows_by_symbol["SPECIES_KANGASKHAN"][3][17], 14)  # D_INV (14+14=28)
        self.assertEqual(rows_by_symbol["SPECIES_AUDINO"][3][4], 0)
        self.assertEqual(rows_by_symbol["SPECIES_DITTO"][3][4], 1)        # S_NORM Scarf Imposter
        self.assertEqual(rows_by_symbol["SPECIES_DITTO"][3][9], 0)        # D_NORM
        self.assertEqual(rows_by_symbol["SPECIES_PELIPPER"][3][4], 1)     # S_NORM Mega Swampert Rain
        self.assertEqual(rows_by_symbol["SPECIES_PELIPPER"][3][13], 0)    # S_INV
        # Tera S/D & Normal/Inverse separation.
        self.assertEqual(rows_by_symbol["SPECIES_SHEDINJA"][3][7], 15)    # S_NORM Tera
        self.assertEqual(rows_by_symbol["SPECIES_SHEDINJA"][3][16], 12)   # S_INV Tera
        self.assertEqual(rows_by_symbol["SPECIES_HEATRAN"][3][7], 4)
        self.assertEqual(rows_by_symbol["SPECIES_SERPERIOR"][3][7], 3)
        self.assertEqual(rows_by_symbol["SPECIES_GOODRA_HISUI"][3][7], 3)
        self.assertEqual(rows_by_symbol["SPECIES_ORTHWORM"][3][7], 2)
        self.assertEqual(rows_by_symbol["SPECIES_COMFEY"][3][7], 2)
        self.assertEqual(rows_by_symbol["SPECIES_COMFEY"][3][12], 3)      # D_NORM Triage Draining Kiss
        self.assertEqual(rows_by_symbol["SPECIES_PAWMOT"][3][7], 3)
        self.assertEqual(rows_by_symbol["SPECIES_TORKOAL"][3][7], 1)      # S_NORM
        self.assertEqual(rows_by_symbol["SPECIES_TORKOAL"][3][12], 2)     # D_NORM Sun Tera Fire Eruption
        self.assertGreaterEqual(rows_by_symbol["SPECIES_FERROTHORN"][3][16], 2)  # S_INV Steel weakness rescue
        self.assertEqual(rows_by_symbol["SPECIES_WOBBUFFET"][3][7], -2)   # S_NORM Tera Ghost escape
        self.assertEqual(rows_by_symbol["SPECIES_WOBBUFFET"][3][12], -1)  # D_NORM
        self.assertEqual(rows_by_symbol["SPECIES_WOBBUFFET"][3][16], 0)   # S_INV no Tera Ghost meta
        self.assertEqual(rows_by_symbol["SPECIES_SMEARGLE"][3][7], -2)
        self.assertEqual(rows_by_symbol["SPECIES_GOTHITELLE"][3][7], -1)
        self.assertEqual(rows_by_symbol["SPECIES_GOTHITELLE"][3][16], 0)  # S_INV
        self.assertEqual(rows_by_symbol["SPECIES_AMBIPOM"][3][7], -1)
        self.assertEqual(rows_by_symbol["SPECIES_HITMONCHAN"][3][7], 0)   # S_NORM
        self.assertEqual(rows_by_symbol["SPECIES_HITMONCHAN"][3][12], -1)  # D_NORM Fake Out dodged by Tera Ghost
        self.assertEqual(rows_by_symbol["SPECIES_SABLEYE"][3][7], -1)
        self.assertEqual(rows_by_symbol["SPECIES_AMOONGUSS"][3][12], 0)   # D_NORM
        self.assertEqual(rows_by_symbol["SPECIES_AMOONGUSS"][3][20], -1)  # D_INV ubiquitous Tera Grass
        self.assertGreater(rows_by_symbol["SPECIES_REGICE"][3][2], rows_by_symbol["SPECIES_REGICE"][3][0])  # s_inv > s_base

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
        candidates: list[Path] = []
        env_repo = os.environ.get("EMERALD_REPO")
        if env_repo:
            candidates.append(Path(env_repo))
        candidates.extend([
            parent_dir / "emerald-poketopia-wt-tsv-tune-parity",
            parent_dir / "emerald-poketopia-wt-custom-abilities",
            parent_dir / "emerald-poketopia-wt-balance-mode-hd-ai",
            parent_dir / "emerald-poketopia",
        ])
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
                "champions_moves.tsv": "move_id\tmove\tpower\taccuracy\tpp\ttype\tpriority\tflags",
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
            self.assertEqual(counts["champions_moves"], len(parsed_tables["champions_moves.tsv"]))
            self.assertEqual(counts["bonus"], len(parsed_tables["bonus_moves.tsv"]))
            self.assertEqual(counts["champions_moves"], 53)
            self.assertGreaterEqual(counts["species"], 97)
            self.assertGreaterEqual(counts["bonus"], 88)

            # Sample rows: Ledian (490 BST, Bug/Fighting), Flutter Mane nerf.
            ledian = parsed_tables["balance_species.tsv"]["SPECIES_LEDIAN"]
            self.assertEqual(sum(int(c) for c in ledian[2:8]), 490)
            self.assertEqual((ledian[8], ledian[9]), ("TYPE_BUG", "TYPE_FIGHTING"))

            flutter = parsed_tables["balance_species.tsv"]["SPECIES_FLUTTER_MANE"]
            self.assertEqual((int(flutter[5]), int(flutter[6]), int(flutter[7])), (120, 120, 125))

            # Newly buffed low-tier final evolutions in balance_species.tsv & bonus_moves.tsv.
            parasect = parsed_tables["balance_species.tsv"]["SPECIES_PARASECT"]
            self.assertEqual(sum(int(c) for c in parasect[2:8]), 510)
            self.assertEqual((parasect[8], parasect[9]), ("TYPE_BUG", "TYPE_GHOST"))

            farfetchd = parsed_tables["balance_species.tsv"]["SPECIES_FARFETCHD"]
            self.assertEqual((farfetchd[8], farfetchd[9]), ("TYPE_FIGHTING", "TYPE_FLYING"))
            self.assertIn("ABILITY_SHARPNESS", farfetchd[10:13])

            pachirisu = parsed_tables["balance_species.tsv"]["SPECIES_PACHIRISU"]
            self.assertEqual((pachirisu[8], pachirisu[9]), ("TYPE_ELECTRIC", "TYPE_FAIRY"))
            self.assertIn("ABILITY_PRANKSTER", pachirisu[10:13])

            spidops = parsed_tables["balance_species.tsv"]["SPECIES_SPIDOPS"]
            self.assertEqual((spidops[8], spidops[9]), ("TYPE_BUG", "TYPE_DARK"))

            delcatty = parsed_tables["balance_species.tsv"]["SPECIES_DELCATTY"]
            self.assertEqual((delcatty[8], delcatty[9]), ("TYPE_NORMAL", "TYPE_FAIRY"))

            chatot = parsed_tables["balance_species.tsv"]["SPECIES_CHATOT"]
            self.assertIn("ABILITY_PUNK_ROCK", chatot[10:13])

            wigglytuff = parsed_tables["balance_species.tsv"]["SPECIES_WIGGLYTUFF"]
            self.assertIn("ABILITY_FUR_COAT", wigglytuff[10:13])

            for sp_sym in (
                "SPECIES_PARASECT",
                "SPECIES_FARFETCHD",
                "SPECIES_PACHIRISU",
                "SPECIES_SPIDOPS",
                "SPECIES_DELCATTY",
                "SPECIES_CHATOT",
                "SPECIES_WIGGLYTUFF",
            ):
                sp_bonus = parsed_tables["bonus_moves.tsv"][sp_sym]
                self.assertEqual(int(sp_bonus[2]), 4, sp_sym)
                self.assertTrue(
                    all(mv.startswith("MOVE_") and mv != "MOVE_NONE" for mv in sp_bonus[3:7]),
                    sp_sym,
                )

            # Sample rows: Muscle Band (+12%), Rock Smash (+1 prio, 60 BP), Cut (Grass, 70 BP).
            muscle_band = parsed_tables["balance_items.tsv"]["ITEM_MUSCLE_BAND"]
            self.assertEqual((int(muscle_band[3]), int(muscle_band[4])), (12, 2))

            rock_smash = parsed_tables["balance_moves.tsv"]["MOVE_ROCK_SMASH"]
            self.assertEqual((int(rock_smash[2]), int(rock_smash[6])), (60, 1))

            cut_move = parsed_tables["balance_moves.tsv"]["MOVE_CUT"]
            self.assertEqual((int(cut_move[2]), cut_move[5]), (70, "TYPE_GRASS"))

            # Sample Champions Mode move rows: Protect PP 8, Rock Slide Acc 95, Growth Grass, Astral Barrage 110.
            protect_ch = parsed_tables["champions_moves.tsv"]["MOVE_PROTECT"]
            self.assertEqual(int(protect_ch[4]), 8)
            rock_slide_ch = parsed_tables["champions_moves.tsv"]["MOVE_ROCK_SLIDE"]
            self.assertEqual(int(rock_slide_ch[3]), 95)
            growth_ch = parsed_tables["champions_moves.tsv"]["MOVE_GROWTH"]
            self.assertEqual(growth_ch[5], "TYPE_GRASS")
            astral_ch = parsed_tables["champions_moves.tsv"]["MOVE_ASTRAL_BARRAGE"]
            self.assertEqual(int(astral_ch[2]), 110)

            # Sample row: Ledian bonus moves populated with 4 moves.
            ledian_bonus = parsed_tables["bonus_moves.tsv"]["SPECIES_LEDIAN"]
            self.assertEqual(int(ledian_bonus[2]), 4)
            self.assertTrue(all(mv.startswith("MOVE_") and mv != "MOVE_NONE" for mv in ledian_bonus[3:7]))

    def test_write_ability_symbols_tsv_writes_all_abilities(self) -> None:
        """Verify write_ability_symbols_tsv exports sorted id-to-symbol mappings without sentinels.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          None.
        Postconditions:
          Output contains sorted <id>\\t<ABILITY_*> lines excluding non-ABILITY_ keys
          and the ABILITY_CUSTOM_FIRST boundary sentinel alias.
        Edge cases:
          Includes ABILITY_NONE (0) and ABILITY_CUSTOM_FROST_AURA (320) while excluding
          ABILITIES_COUNT* and ABILITY_CUSTOM_FIRST (320).
        """
        with tempfile.TemporaryDirectory() as tmp_dir:
            dst = Path(tmp_dir) / "abilities_symbols.tsv"
            written = ba.write_ability_symbols_tsv(
                dst,
                {
                    "ABILITY_DROUGHT": 70,
                    "ABILITY_NONE": 0,
                    "ABILITY_DRIZZLE": 2,
                    "ABILITIES_COUNT": 328,
                    "ABILITIES_COUNT_CUSTOM": 328,
                    "ABILITY_CUSTOM_FIRST": 320,
                    "ABILITY_CUSTOM_FROST_AURA": 320,
                },
            )
            self.assertEqual(written, 4)
            self.assertEqual(
                dst.read_text(encoding="utf-8").splitlines(),
                [
                    "0\tABILITY_NONE",
                    "2\tABILITY_DRIZZLE",
                    "70\tABILITY_DROUGHT",
                    "320\tABILITY_CUSTOM_FROST_AURA",
                ],
            )

    def test_write_ability_descs_ja_tsv_merges_custom_symbols_by_compiled_id(self) -> None:
        """Verify custom Japanese ability descriptions resolve dynamically from compiled enum IDs.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          ba.CUSTOM_ABILITY_DESC_JA_OVERRIDES defines all 8 ABILITY_CUSTOM_* descriptions.
        Postconditions:
          Confirms (a) standard 320..327 merge, (b) upstream-shifted 350..357 relocation
          without hardcoded IDs, and (c) clean vanilla-only output when CUSTOM_ABILITIES == 0.
        Edge cases:
          Blank lines in source TSV are ignored and source file remains unmodified.
        """
        custom_syms = tuple(ba.CUSTOM_ABILITY_DESC_JA_OVERRIDES.keys())
        self.assertEqual(len(custom_syms), 10)

        with tempfile.TemporaryDirectory() as tmp_dir:
            src = Path(tmp_dir) / "abilities_desc_ja.tsv"
            src_content = (
                "0\t特性なし。\n"
                "\n"
                "2\t場に出たとき、5ターンのあいだ天候を「あめ」にする。\n"
                "319\t直接攻撃で受けるダメージを半減する。\n"
            )
            src.write_text(src_content, encoding="utf-8", newline="\n")

            # (a) Standard compiled IDs 320..327 merge onto vanilla base rows.
            std_ids = {"ABILITY_NONE": 0, "ABILITY_DRIZZLE": 2, "ABILITY_CUSTOM_FIRST": 320}
            for offset, sym in enumerate(custom_syms):
                std_ids[sym] = 320 + offset
            dst_std = Path(tmp_dir) / "out_std.tsv"
            std_count = ba.write_ability_descs_ja_tsv(src, dst_std, std_ids)
            self.assertEqual(std_count, 3 + len(custom_syms))
            std_rows = dict(ln.split("\t", 1) for ln in dst_std.read_text(encoding="utf-8").splitlines())
            self.assertEqual(std_rows["0"], "特性なし。")
            self.assertEqual(std_rows["319"], "直接攻撃で受けるダメージを半減する。")
            for offset, sym in enumerate(custom_syms):
                self.assertEqual(std_rows[str(320 + offset)], ba.CUSTOM_ABILITY_DESC_JA_OVERRIDES[sym])

            # (b) Upstream-shifted IDs 350..357 relocate descriptions without hardcoded numbers.
            shifted_ids = {"ABILITY_NONE": 0, "ABILITY_CUSTOM_FIRST": 350}
            for offset, sym in enumerate(custom_syms):
                shifted_ids[sym] = 350 + offset
            dst_shift = Path(tmp_dir) / "out_shift.tsv"
            shift_count = ba.write_ability_descs_ja_tsv(src, dst_shift, shifted_ids)
            self.assertEqual(shift_count, 3 + len(custom_syms))
            shift_rows = dict(ln.split("\t", 1) for ln in dst_shift.read_text(encoding="utf-8").splitlines())
            for offset, sym in enumerate(custom_syms):
                self.assertNotIn(str(320 + offset), shift_rows)
                self.assertEqual(shift_rows[str(350 + offset)], ba.CUSTOM_ABILITY_DESC_JA_OVERRIDES[sym])

            # (c) Compile-out (CUSTOM_ABILITIES == 0): emit strictly base vanilla rows.
            dst_off = Path(tmp_dir) / "out_off.tsv"
            off_count = ba.write_ability_descs_ja_tsv(src, dst_off, {"ABILITY_NONE": 0, "ABILITY_DRIZZLE": 2})
            self.assertEqual(off_count, 3)
            self.assertEqual(
                dst_off.read_text(encoding="utf-8").splitlines(),
                [
                    "0\t特性なし。",
                    "2\t場に出たとき、5ターンのあいだ天候を「あめ」にする。",
                    "319\t直接攻撃で受けるダメージを半減する。",
                ],
            )
            # Confirm the source vanilla file was never mutated.
            self.assertEqual(src.read_text(encoding="utf-8"), src_content)

    def test_generated_custom_abilities_assets_complete(self) -> None:
        """Verify generated custom ability names, descriptions, symbols, AI meta, and passives.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          build/poketopia_assets has been generated from a ROM checkout with CUSTOM_ABILITIES enabled.
        Postconditions:
          Asserts all 8 ABILITY_CUSTOM_* entries resolve dynamically with matching Japanese
          names/descriptions, exact AI metadata flags/immune types, no duplicate IDs or
          ABILITY_CUSTOM_FIRST sentinel rows, and all 8 curated passive_abilities.tsv mappings.
        Edge cases:
          Skips cleanly only when build/poketopia_assets does not exist yet.
        """
        repo_root = Path(__file__).resolve().parents[2]
        assets_dir = repo_root / "build" / "poketopia_assets"
        # Skip cleanly before the first asset build, matching sibling generated-asset tests.
        if not assets_dir.is_dir():
            self.skipTest("build/poketopia_assets not generated yet")

        # Parse abilities_symbols.tsv and confirm ABILITY_CUSTOM_FIRST sentinel is excluded.
        sym_to_id: dict[str, int] = {}
        id_to_syms: dict[int, list[str]] = {}
        for raw_line in (assets_dir / "abilities_symbols.tsv").read_text(encoding="utf-8").splitlines():
            if not raw_line.strip():
                continue
            aid_s, sym = raw_line.split("\t", 1)
            aid = int(aid_s)
            sym_to_id[sym] = aid
            id_to_syms.setdefault(aid, []).append(sym)
        self.assertNotIn("ABILITY_CUSTOM_FIRST", sym_to_id)

        expected_ai_meta: dict[str, tuple[int, int]] = {
            "ABILITY_CUSTOM_FROST_AURA": (amg.AFLAG_OFFENSIVE_BOOST, 0),
            "ABILITY_CUSTOM_TEMPEST_VEIL": (amg.AFLAG_DEFENSIVE_TRAIT | amg.AFLAG_TYPE_IMMUNE, 5),
            "ABILITY_CUSTOM_LUNAR_GUARD": (amg.AFLAG_DEFENSIVE_TRAIT, 0),
            "ABILITY_CUSTOM_CHRONO_STEP": (amg.AFLAG_OFFENSIVE_BOOST, 0),
            "ABILITY_CUSTOM_IRON_WILL": (
                amg.AFLAG_OFFENSIVE_BOOST | amg.AFLAG_ANTI_FLINCH | amg.AFLAG_CLEAR_BODY_LIKE,
                0,
            ),
            "ABILITY_CUSTOM_SOLAR_BLOOM": (amg.AFLAG_SUN_ABUSER, 0),
            "ABILITY_CUSTOM_ARCANE_LENS": (amg.AFLAG_OFFENSIVE_BOOST, 0),
            "ABILITY_CUSTOM_VENOM_CLOAK": (amg.AFLAG_DEFENSIVE_TRAIT | amg.AFLAG_TYPE_IMMUNE, 4),
            "ABILITY_CUSTOM_MYSTIC_CHORUS": (amg.AFLAG_DEFENSIVE_TRAIT | amg.AFLAG_OFFENSIVE_BOOST, 0),
            "ABILITY_CUSTOM_FAST_EATER": (amg.AFLAG_OFFENSIVE_BOOST, 0),
        }

        names_by_id = {
            int(ln.split("\t", 1)[0]): ln.split("\t", 1)[1]
            for ln in (assets_dir / "names_abilities.tsv").read_text(encoding="utf-8").splitlines()
            if ln.strip()
        }
        descs_by_id = {
            int(ln.split("\t", 1)[0]): ln.split("\t", 1)[1]
            for ln in (assets_dir / "abilities_desc_ja.tsv").read_text(encoding="utf-8").splitlines()
            if ln.strip()
        }

        # Verify source abilities_desc_ja.tsv stays strictly vanilla without hardcoded custom IDs.
        src_descs_ids = [
            int(ln.split("\t", 1)[0])
            for ln in (repo_root / "tools" / "poketopia_assets" / "abilities_desc_ja.tsv")
            .read_text(encoding="utf-8")
            .splitlines()
            if ln.strip()
        ]
        self.assertEqual(max(src_descs_ids), 319)

        # Parse abilities_ai_meta.tsv and guarantee zero duplicate ability ID rows.
        ai_meta_by_id: dict[int, tuple[int, int]] = {}
        for raw_line in (assets_dir / "abilities_ai_meta.tsv").read_text(encoding="utf-8").splitlines():
            if not raw_line.strip():
                continue
            cols = raw_line.split("\t")
            self.assertEqual(len(cols), 3, raw_line)
            aid = int(cols[0])
            self.assertNotIn(aid, ai_meta_by_id, f"Duplicate ability ID in abilities_ai_meta.tsv: {aid}")
            ai_meta_by_id[aid] = (int(cols[1], 16), int(cols[2]))

        # Validate all 8 custom abilities across names, descriptions, symbols, and AI metadata.
        seen_custom_ids: set[int] = set()
        for sym, expected_meta in expected_ai_meta.items():
            self.assertIn(sym, sym_to_id, f"Missing symbol in abilities_symbols.tsv: {sym}")
            aid = sym_to_id[sym]
            self.assertNotIn(aid, seen_custom_ids)
            seen_custom_ids.add(aid)
            self.assertEqual(id_to_syms[aid], [sym])
            self.assertEqual(names_by_id.get(aid), ba.CUSTOM_ABILITY_JA_OVERRIDES[sym], sym)
            self.assertEqual(descs_by_id.get(aid), ba.CUSTOM_ABILITY_DESC_JA_OVERRIDES[sym], sym)
            self.assertEqual(ai_meta_by_id.get(aid), expected_meta, sym)

        # Confirm all 8 curated species map to the 8 custom abilities in passive_abilities.tsv.
        passive_by_species: dict[str, tuple[int, str]] = {}
        for raw_line in (assets_dir / "passive_abilities.tsv").read_text(encoding="utf-8").splitlines()[1:]:
            if not raw_line.strip():
                continue
            cols = raw_line.split("\t")
            passive_by_species[cols[1]] = (int(cols[2]), cols[3])

        expected_passives = {
            "SPECIES_GLACEON": "ABILITY_CUSTOM_FROST_AURA",
            "SPECIES_ALTARIA": "ABILITY_CUSTOM_TEMPEST_VEIL",
            "SPECIES_UMBREON": "ABILITY_CUSTOM_LUNAR_GUARD",
            "SPECIES_KLINKLANG": "ABILITY_CUSTOM_CHRONO_STEP",
            "SPECIES_BASTIODON": "ABILITY_CUSTOM_IRON_WILL",
            "SPECIES_BELLOSSOM": "ABILITY_CUSTOM_SOLAR_BLOOM",
            "SPECIES_DELPHOX": "ABILITY_CUSTOM_ARCANE_LENS",
            "SPECIES_SWALOT": "ABILITY_CUSTOM_VENOM_CLOAK",
        }
        for sp_sym, ab_sym in expected_passives.items():
            self.assertIn(sp_sym, passive_by_species, sp_sym)
            self.assertEqual(passive_by_species[sp_sym], (sym_to_id[ab_sym], ab_sym), sp_sym)

    def test_sync_passive_tsv_exports_all_species_without_touching_rom(self) -> None:
        """Verify sync_passive_tsv exports passive_abilities.tsv without mutating the ROM repo.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          An emerald-poketopia checkout containing tools/custom_passive/gen_passive.py
          exists via EMERALD_REPO or as a sibling directory.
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
            parent_dir / "emerald-poketopia-wt-tsv-tune-parity",
            parent_dir / "emerald-poketopia-wt-custom-abilities",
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

            valid_tiers = {
                "F", "E-", "E+", "D-", "D+", "C-", "C+", "B-",
                "B+", "A-", "A+", "S-", "S+", "SS-", "SS+", "EX",
            }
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

    def test_move_detail_interaction_notes_unit_rules(self) -> None:
        """Verify ROM-flag-driven counterplay notes and primary-vs-secondary Covert Cloak boundaries.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          move_detail_gen.build_move_detail_row parses preprocessed gMovesInfo blocks.
        Postconditions:
          Asserts exact inclusion and exclusion of Mental Herb, Covert Cloak, Clear Amulet,
          White Herb, Priority blockers, Sound/Ballistic/Wind/Dance/Powder/Damp/Power Herb/
          Loaded Dice/Ability Shield/Magic Bounce/Good as Gold/Mirror Herb rules.
        Edge cases:
          Confirms primary additionalEffects (chance == 0) and self effects (self = 1) do
          NOT receive false Covert Cloak / Shield Dust notes, and Feint notes Quick Guard bypass.
        """
        eval_int = lambda expr: ba.eval_c_expr(expr, {})

        # Mental Herb + Aroma Veil (Encore: no Oblivious) vs Taunt (includes Oblivious).
        _, _, _, _, encore_notes = mdg.build_move_detail_row(
            "MOVE_ENCORE",
            """
            .effect = EFFECT_ENCORE, .category = DAMAGE_CATEGORY_STATUS,
            .target = TARGET_SELECTED, .magicCoatAffected = 1, .ignoresSubstitute = 1,
            .additionalEffects = (const struct AdditionalEffect[]) {{ .moveEffect = MOVE_EFFECT_ENCORE }},
            """,
            eval_int,
        )
        self.assertIn("メンタルハーブ", encore_notes)
        self.assertIn("アロマベール", encore_notes)
        self.assertIn("マジックミラー", encore_notes)
        self.assertIn("おうごんのからだ", encore_notes)
        self.assertNotIn("どんかん", encore_notes)

        _, _, _, _, taunt_notes = mdg.build_move_detail_row(
            "MOVE_TAUNT",
            """
            .effect = EFFECT_TAUNT, .category = DAMAGE_CATEGORY_STATUS,
            .target = TARGET_SELECTED, .magicCoatAffected = 1, .ignoresSubstitute = 1,
            .additionalEffects = (const struct AdditionalEffect[]) {{ .moveEffect = MOVE_EFFECT_TAUNT }},
            """,
            eval_int,
        )
        self.assertIn("どんかん", taunt_notes)
        self.assertIn("メンタルハーブ", taunt_notes)

        # Secondary effect (chance > 0, !self, !status) MUST mention Covert Cloak & Shield Dust.
        _, _, _, _, salt_notes = mdg.build_move_detail_row(
            "MOVE_SALT_CURE",
            """
            .effect = EFFECT_HIT, .category = DAMAGE_CATEGORY_PHYSICAL,
            .target = TARGET_SELECTED,
            .additionalEffects = (const struct AdditionalEffect[]) {{ .moveEffect = MOVE_EFFECT_SALT_CURE, .chance = 100 }},
            """,
            eval_int,
        )
        self.assertIn("おんみつマント", salt_notes)
        self.assertIn("りんぷん", salt_notes)

        # Primary effect (chance == 0) MUST NOT falsely claim Covert Cloak blocks it.
        _, _, _, _, clear_smog_notes = mdg.build_move_detail_row(
            "MOVE_CLEAR_SMOG",
            """
            .effect = EFFECT_HIT, .category = DAMAGE_CATEGORY_SPECIAL,
            .target = TARGET_SELECTED,
            .additionalEffects = (const struct AdditionalEffect[]) {{ .moveEffect = MOVE_EFFECT_CLEAR_SMOG }},
            """,
            eval_int,
        )
        self.assertNotIn("おんみつマント", clear_smog_notes)
        self.assertNotIn("りんぷん", clear_smog_notes)

        # Self stat drop (self = 1) MUST get White Herb / Eject Pack, NOT Covert Cloak.
        _, _, _, _, cc_notes = mdg.build_move_detail_row(
            "MOVE_CLOSE_COMBAT",
            """
            .effect = EFFECT_HIT, .category = DAMAGE_CATEGORY_PHYSICAL,
            .target = TARGET_SELECTED, .makesContact = 1,
            .additionalEffects = (const struct AdditionalEffect[]) {{ .moveEffect = MOVE_EFFECT_STAT_MINUS, .self = 1, .defense = 1, .spDef = 1 }},
            """,
            eval_int,
        )
        self.assertIn("しろいハーブ", cc_notes)
        self.assertIn("だっしゅつパック", cc_notes)
        self.assertNotIn("おんみつマント", cc_notes)

        # Feint: priority > 0 with ignoresProtect breaks Quick Guard, still blocked by Psychic Terrain / Armor Tail.
        _, _, _, _, feint_notes = mdg.build_move_detail_row(
            "MOVE_FEINT",
            """
            .effect = EFFECT_HIT, .category = DAMAGE_CATEGORY_PHYSICAL,
            .target = TARGET_SELECTED, .priority = 2, .ignoresProtect = 1,
            .additionalEffects = (const struct AdditionalEffect[]) {{ .moveEffect = MOVE_EFFECT_FEINT }},
            """,
            eval_int,
        )
        self.assertIn("テイルアーマー", feint_notes)
        self.assertIn("ファストガードは貫通", feint_notes)

    def test_generated_moves_detail_tsv_coverage_and_c_buffer_limits(self) -> None:
        """Verify generated moves_detail.tsv satisfies C UI buffer caps and comprehensive counter notes.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          build/poketopia_assets/moves_detail.tsv and names_moves.tsv have been built.
        Postconditions:
          Confirms every TSV line < 1536B (LoadMoveDetailTsv), every notes_pipe < 512B
          (HPTI nCopy[512]), every bullet <= 250B (HPTI bStr[256] / HPT8 noteBuf[256]),
          zero duplicate bullets, and expected counterplay entries across major categories.
        Edge cases:
          Skips cleanly only if build/poketopia_assets has not been generated yet.
        """
        assets_dir = Path(__file__).resolve().parents[2] / "build" / "poketopia_assets"
        if not assets_dir.is_dir():
            self.skipTest("build/poketopia_assets not generated yet")

        detail_path = assets_dir / "moves_detail.tsv"
        names_path = assets_dir / "names_moves.tsv"
        self.assertTrue(detail_path.is_file(), f"Missing {detail_path}")
        self.assertTrue(names_path.is_file(), f"Missing {names_path}")

        id_to_name: dict[int, str] = {}
        name_to_id: dict[str, int] = {}
        for line in names_path.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            mid_s, mname = line.split("\t", 1)
            mid = int(mid_s)
            id_to_name[mid] = mname
            name_to_id.setdefault(mname, mid)

        rows_by_id: dict[int, tuple[str, str, str, str, str]] = {}
        raw_lines = detail_path.read_text(encoding="utf-8").splitlines()
        self.assertGreaterEqual(len(raw_lines), 900)

        for raw_line in raw_lines:
            # Enforce LoadMoveDetailTsv char line[1536] cap.
            self.assertLess(len(raw_line.encode("utf-8")), 1536, f"Line >= 1536B: {raw_line[:80]}")
            cols = raw_line.split("\t")
            self.assertEqual(len(cols), 6, f"Expected 6 columns: {raw_line!r}")
            mid = int(cols[0])
            effect = cols[4]
            notes = cols[5]
            self.assertTrue(bool(effect.strip()), f"Empty effect on move {mid}")
            if notes:
                # Enforce HPTI char nCopy[512] cap.
                self.assertLess(
                    len(notes.encode("utf-8")),
                    512,
                    f"notes_pipe >= 512B on move {mid} ({id_to_name.get(mid)}): {len(notes.encode('utf-8'))}B",
                )
                bullets = notes.split("|")
                self.assertEqual(len(bullets), len(set(bullets)), f"Duplicate bullet on move {mid}")
                for bullet in bullets:
                    # Enforce HPTI char bStr[256] ("・%s") and HPT8 char noteBuf[256] caps.
                    self.assertLessEqual(
                        len(bullet.encode("utf-8")),
                        250,
                        f"Bullet > 250B on move {mid} ({id_to_name.get(mid)}): {bullet}",
                    )
            rows_by_id[mid] = (cols[1], cols[2], cols[3], effect, notes)

        def notes_for(ja_name: str) -> str:
            self.assertIn(ja_name, name_to_id, f"Move name not found: {ja_name}")
            return rows_by_id[name_to_id[ja_name]][4]

        # 1. Mental interference: Mental Herb + Aroma Veil across all 7 targets.
        for mv in ("アンコール", "ちょうはつ", "かなしばり", "いちゃもん", "かいふくふうじ", "メロメロ", "サイコノイズ"):
            n = notes_for(mv)
            self.assertIn("メンタルハーブ", n, mv)
            self.assertIn("アロマベール", n, mv)
        self.assertIn("どんかん", notes_for("ちょうはつ"))
        self.assertIn("どんかん", notes_for("メロメロ"))
        self.assertNotIn("どんかん", notes_for("アンコール"))

        # 2. Covert Cloak / Shield Dust on high-impact secondary effects, absent on primary effects.
        for mv in ("ねこだまし", "はやてがえし", "しおづけ", "サイコノイズ", "じごくづき", "ほっぺすりすり",
                   "こごえるかぜ", "バークアウト", "いわなだれ", "ねっとう", "フェイタルクロー", "なげつける"):
            n = notes_for(mv)
            self.assertIn("おんみつマント", n, mv)
            self.assertIn("りんぷん", n, mv)
        for primary_mv in ("クリアスモッグ", "ほのおのうず", "ひけん・ちえなみ", "はたきおとす", "フレアソング", "インファイト"):
            self.assertNotIn("おんみつマント", notes_for(primary_mv), primary_mv)

        # 3. Clear Amulet / White Herb / Eject Pack.
        for mv in ("こごえるかぜ", "バークアウト", "すてゼリフ", "ちからをすいとる", "あまえる"):
            self.assertIn("クリアチャーム", notes_for(mv), mv)
        for mv in ("インファイト", "りゅうせいぐん", "からをやぶる", "スケイルショット"):
            n = notes_for(mv)
            self.assertIn("しろいハーブ", n, mv)
            self.assertIn("だっしゅつパック", n, mv)

        # 4. Priority, Powder, Sound, Ballistic, Wind, Dance, Damp, Power Herb, Loaded Dice, Ability Shield.
        for mv in ("ねこだまし", "しんそく", "ふいうち", "じんらい", "フェイント"):
            self.assertIn("テイルアーマー", notes_for(mv), mv)
        for mv in ("キノコのほうし", "ねむりごな", "しびれごな", "いかりのこな"):
            self.assertIn("ぼうじんゴーグル", notes_for(mv), mv)
        for mv in ("ハイパーボイス", "バークアウト", "サイコノイズ", "フレアソング", "ほろびのうた"):
            self.assertIn("ぼうおん", notes_for(mv), mv)
        for mv in ("シャドーボール", "ヘドロばくだん", "きあいだま", "タネマシンガン"):
            self.assertIn("ぼうだん", notes_for(mv), mv)
        for mv in ("こごえるかぜ", "ねっぷう", "ぼうふう", "おいかぜ"):
            self.assertIn("かぜのり", notes_for(mv), mv)
        for mv in ("ちょうのまい", "りゅうのまい", "つるぎのまい", "ソウルビート"):
            self.assertIn("おどりこ", notes_for(mv), mv)
        for mv in ("だいばくはつ", "じばく", "ミストバースト", "ビックリヘッド"):
            self.assertIn("しめりけ", notes_for(mv), mv)
        for mv in ("ジオコントロール", "メテオビーム", "ソーラービーム", "ゴーストダイブ"):
            self.assertIn("パワフルハーブ", notes_for(mv), mv)
        for mv in ("タネマシンガン", "つららばり", "スケイルショット", "ネズミざん", "トリプルアクセル"):
            self.assertIn("いかさまダイス", notes_for(mv), mv)
        for mv in ("フォトンゲイザー", "いえき", "スキルスワップ"):
            self.assertIn("とくせいガード", notes_for(mv), mv)
        for mv in ("ステルスロック", "まきびし", "おにび", "でんじは", "どくどく"):
            self.assertIn("マジックミラー", notes_for(mv), mv)
        self.assertIn("ルームサービス", notes_for("トリックルーム"))
        self.assertIn("ばんのうがさ", notes_for("にほんばれ"))
        self.assertIn("ばんのうがさ", notes_for("あまごい"))
        self.assertIn("パンチグローブ", notes_for("ドレインパンチ"))
        self.assertIn("きれあじ", notes_for("むねんのつるぎ"))
        self.assertIn("しめつけバンド", notes_for("ほのおのうず"))
        self.assertIn("ものまねハーブ", notes_for("つるぎのまい"))

    def test_generated_champions_moves_detail_tsv_coverage_and_c_buffer_limits(self) -> None:
        """Verify generated champions_moves_detail.tsv satisfies C UI caps and Phase 1+2 overrides.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          build/poketopia_assets/champions_moves_detail.tsv and names_moves.tsv have been built.
        Postconditions:
          Confirms exact 27 Champions move-detail overrides, < 1536B line, < 512B notes_pipe,
          <= 250B per bullet, zero duplicate bullets, and verified Phase 1+2 wording/tags/target.
        Edge cases:
          Skips cleanly only if build/poketopia_assets has not been generated yet.
        """
        assets_dir = Path(__file__).resolve().parents[2] / "build" / "poketopia_assets"
        if not assets_dir.is_dir():
            self.skipTest("build/poketopia_assets not generated yet")

        ch_path = assets_dir / "champions_moves_detail.tsv"
        names_path = assets_dir / "names_moves.tsv"
        self.assertTrue(ch_path.is_file(), f"Missing {ch_path}")
        self.assertTrue(names_path.is_file(), f"Missing {names_path}")

        name_to_id: dict[str, int] = {}
        for line in names_path.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            mid_s, mname = line.split("\t", 1)
            name_to_id.setdefault(mname, int(mid_s))

        raw_lines = [ln for ln in ch_path.read_text(encoding="utf-8").splitlines() if ln.strip()]
        self.assertEqual(len(raw_lines), len(mdg.CHAMPIONS_MOVE_DETAIL_DELTAS))
        self.assertEqual(len(raw_lines), 27)

        rows_by_id: dict[int, tuple[str, str, str, str, str]] = {}
        for raw_line in raw_lines:
            self.assertLess(len(raw_line.encode("utf-8")), 1536, f"Line >= 1536B: {raw_line[:80]}")
            cols = raw_line.split("\t")
            self.assertEqual(len(cols), 6, f"Expected 6 columns: {raw_line!r}")
            mid = int(cols[0])
            tags = cols[3]
            effect = cols[4]
            notes = cols[5]
            self.assertTrue(bool(effect.strip()), f"Empty effect on Champions move {mid}")
            self.assertLess(len(tags.encode("utf-8")), 128, f"tags >= 128B on move {mid}")
            if notes:
                self.assertLess(len(notes.encode("utf-8")), 512, f"notes >= 512B on move {mid}")
                bullets = notes.split("|")
                self.assertEqual(len(bullets), len(set(bullets)), f"Duplicate bullet on move {mid}")
                for bullet in bullets:
                    self.assertLessEqual(len(bullet.encode("utf-8")), 250, f"Bullet > 250B on move {mid}")
            rows_by_id[mid] = (cols[1], cols[2], tags, effect, notes)

        def row_for(ja_name: str) -> tuple[str, str, str, str, str]:
            self.assertIn(ja_name, name_to_id, f"Move name not found: {ja_name}")
            mid = name_to_id[ja_name]
            self.assertIn(mid, rows_by_id, f"Missing Champions detail row for {ja_name} ({mid})")
            return rows_by_id[mid]

        # Phase 1 secondary-effect & stat-stage overrides
        self.assertIn("20%", row_for("いわなだれ")[3])
        self.assertIn("20%", row_for("アイアンヘッド")[3])
        self.assertIn("10%", row_for("ムーンフォース")[3])
        self.assertIn("30%", row_for("フェイタルクロー")[3])
        self.assertIn("斬撃", row_for("フェイタルクロー")[2])
        self.assertIn("2段階下げ", row_for("どくのいと")[3])
        self.assertIn("2段階下がる", row_for("ゴールドラッシュ")[3])
        self.assertIn("追加効果なし", row_for("フリーズドライ")[3])
        self.assertEqual(row_for("フリーズドライ")[4], "")

        # Phase 2 target & move-flag overrides
        self.assertEqual(row_for("ミルクのみ")[0], "自分か味方")
        for claw in ("メタルクロー", "ブレイククロー", "ドラゴンクロー", "シャドークロー"):
            self.assertIn("斬撃", row_for(claw)[2], claw)
            self.assertIn("きれあじ", row_for(claw)[4], claw)
        self.assertIn("パンチ", row_for("でんこうそうげき")[2])
        self.assertIn("音", row_for("ドラゴンエール")[2])
        self.assertIn("みがわり貫通", row_for("とおぼえ")[2])

        # Phase 2 battle-engine move behavior overrides
        self.assertIn("1/16", row_for("しおづけ")[3])
        self.assertIn("1/8", row_for("しおづけ")[3])
        self.assertIn("リセット", row_for("ふんどのこぶし")[3])
        self.assertIn("優先度", row_for("アンコール")[4])
        self.assertIn("選択不可", row_for("ねこだまし")[4])
        self.assertIn("選択不可", row_for("であいがしら")[4])
        self.assertIn("選択不可", row_for("はきだす")[4])
        self.assertIn("選択不可", row_for("もえつきる")[4])
        self.assertIn("選択自体は可能", row_for("ゲップ")[3])
        self.assertIn("技を選択でき", row_for("ほおばる")[4])
        self.assertIn("別のポケモンの専用装備は落とせる", row_for("はたきおとす")[4])
        self.assertIn("加熱が発生", row_for("くちばしキャノン")[4])

    def test_nintendo_face_button_layout_across_sdl_and_xinput(self) -> None:
        """Verify SDL GameController and XInput paths both use Nintendo face-button positions.

        Args:
          None.
        Returns:
          None.
        Preconditions:
          Repository sources exist at src/platform/{sdl/sdl-events.c,qt/InputController.cpp,qt/input/PoketopiaXInputBridge.cpp}.
        Postconditions:
          Asserts East->A, South->B, North->virtual X (bit 16), and West->virtual Y (bit 17)
          across both SDL GameController and XInput bridge code paths so Windows builds cannot
          silently regress to Xbox face-button labels.
        Edge cases:
          Checks both expected bindings and explicit absence of the reversed Xbox defaults.
        """
        repo_root = Path(__file__).resolve().parents[2]
        sdl_events = (repo_root / "src" / "platform" / "sdl" / "sdl-events.c").read_text(encoding="utf-8")
        input_ctrl = (repo_root / "src" / "platform" / "qt" / "InputController.cpp").read_text(encoding="utf-8")
        xinput_bridge = (repo_root / "src" / "platform" / "qt" / "input" / "PoketopiaXInputBridge.cpp").read_text(encoding="utf-8")

        # SDL GameController default GBA face buttons: East (SDL B) -> GBA A, South (SDL A) -> GBA B.
        self.assertIn("mInputBindKey(inputMap, SDL_BINDING_CONTROLLER, SDL_CONTROLLER_BUTTON_B, GBA_KEY_A);", sdl_events)
        self.assertIn("mInputBindKey(inputMap, SDL_BINDING_CONTROLLER, SDL_CONTROLLER_BUTTON_A, GBA_KEY_B);", sdl_events)
        self.assertNotIn("mInputBindKey(inputMap, SDL_BINDING_CONTROLLER, SDL_CONTROLLER_BUTTON_A, GBA_KEY_A);", sdl_events)
        self.assertNotIn("mInputBindKey(inputMap, SDL_BINDING_CONTROLLER, SDL_CONTROLLER_BUTTON_B, GBA_KEY_B);", sdl_events)

        # Qt SDL virtual Poketopia buttons: North (SDL Y) -> bit 16 (X), West (SDL X) -> bit 17 (Y).
        self.assertIn("buttons[SDL_CONTROLLER_BUTTON_Y] && im.mapKey(SDL_CONTROLLER_BUTTON_Y) == -1) {\n\t\t\t\tactiveButtons |= 1 << 16;", input_ctrl)
        self.assertIn("buttons[SDL_CONTROLLER_BUTTON_X] && im.mapKey(SDL_CONTROLLER_BUTTON_X) == -1) {\n\t\t\t\tactiveButtons |= 1 << 17;", input_ctrl)

        # WSL XInput bridge parity: East (XInput B) -> A, South (XInput A) -> B, North (XInput Y) -> X, West (XInput X) -> Y.
        self.assertIn("if (btns & kXInputB)             mask |= (1u << GBA_KEY_A);", xinput_bridge)
        self.assertIn("if (btns & kXInputA)             mask |= (1u << GBA_KEY_B);", xinput_bridge)
        self.assertIn("if (btns & kXInputY)             mask |= (1u << 16);", xinput_bridge)
        self.assertIn("if (btns & kXInputX)             mask |= (1u << 17);", xinput_bridge)


if __name__ == "__main__":
    unittest.main()
