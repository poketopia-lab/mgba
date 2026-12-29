#!/usr/bin/env python3
"""Verification suite for Poketopia battle AI metadata TSVs and weights.

Supports ``--meta-only`` to validate the 3-layer set knowledge base TSVs
(Layer 1 NPC sets, Layer 2 archetypes & partner combos, Layer 3 species
auto-builds & learnsets) plus the Singles/Doubles weight configs against
real compiled ROM enum IDs from emerald-poketopia.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from ai_meta_gen import find_cpp, parse_enum_values, run_cpp

NPC_SETS_HEADER = (
    "species_id\tpool_id\tformat_mask\tability_id\titem_id\tnature_id\t"
    "tera_type\tev_preset\tmove1\tmove2\tmove3\tmove4\tgimmick_flags\tweight"
)
ARCHETYPES_HEADER = (
    "kind\tspecies_id\tpartner_species_id\tformat_mask\tability_id\titem_id\t"
    "tera_type\treq_moves_csv\tflex_moves_csv\tpartner_item_id\tprior_weight"
)
SPECIES_BUILDS_HEADER = (
    "species_id\tformat_mask\tability_id\titem_id\ttera_type\t"
    "move1\tmove2\tmove3\tmove4\tlearnset_csv"
)

EXPECTED_WEIGHT_KEYS = (
    # Material & KO
    "ko_value",
    "hp_pct_diff",
    "expected_damage_weight",
    "kill_threat_bonus",
    "faint_risk_penalty",
    "speed_advantage_bonus",
    "type_matchup_weight",
    # Switching & Anti-loop
    "switch_base_cost",
    "switch_streak_penalty",
    "switch_safe_resist_bonus",
    "hazard_switch_penalty",
    "turn_decay_penalty",
    "draw_avoid_penalty",
    # Status & Boosts
    "boost_offense_weight",
    "boost_defense_weight",
    "boost_speed_weight",
    "burn_physical_bonus",
    "para_speed_bonus",
    "sleep_freeze_bonus",
    "toxic_stall_bonus",
    # Field & Screens
    "weather_synergy_bonus",
    "terrain_synergy_bonus",
    "trick_room_synergy_bonus",
    "tailwind_synergy_bonus",
    "screen_active_bonus",
    "hazard_set_bonus",
    # Gimmicks
    "gimmick_save_bonus",
    "mega_tempo_bonus",
    "zmove_ko_bonus",
    "dynamax_hp_tempo_bonus",
    "tera_defensive_flip_bonus",
    "tera_stab_burst_bonus",
    # Doubles & Tactics
    "protect_read_bonus",
    "protect_waste_penalty",
    "fakeout_respect_weight",
    "spread_pressure_weight",
    "redirect_support_bonus",
    "partner_combo_bonus",
)


def _read_data_lines(path: Path) -> tuple[str, list[str]]:
    """Read a TSV file, returning its header line and non-empty data lines.

    Args:
        path: Path to the TSV file.

    Returns:
        Tuple of ``(header_line, data_lines)`` with comment lines (``#``) skipped.

    Raises:
        FileNotFoundError: If ``path`` does not exist.
        ValueError: If the file contains no header line.
    """
    if not path.is_file():
        raise FileNotFoundError(f"missing required TSV: {path}")
    header: str | None = None
    rows: list[str] = []
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if header is None:
            header = line
        else:
            rows.append(line)
    if header is None:
        raise ValueError(f"TSV has no header line: {path}")
    return header, rows


def _parse_int_csv(cell: str, allow_empty: bool = False) -> list[int]:
    """Parse a comma-separated list of non-negative integer IDs.

    Args:
        cell: Raw CSV cell text.
        allow_empty: Whether an empty cell or ``-`` is permitted.

    Returns:
        Parsed list of integer IDs.

    Raises:
        ValueError: If the cell is unexpectedly empty or holds non-integers.
    """
    stripped = cell.strip()
    if not stripped or stripped == "-":
        if allow_empty:
            return []
        raise ValueError(f"expected non-empty integer CSV, got {cell!r}")
    out: list[int] = []
    for token in stripped.split(","):
        tok = token.strip()
        val = int(tok)
        if val <= 0:
            raise ValueError(f"expected positive move ID in CSV, got {tok!r}")
        out.append(val)
    return out


def _parse_weights_tsv(path: Path) -> dict[str, int]:
    """Parse a ``key<TAB>int`` weight config TSV file.

    Args:
        path: Path to the weights TSV file.

    Returns:
        Mapping of key name to integer weight value.

    Raises:
        FileNotFoundError: If ``path`` does not exist.
        ValueError: On malformed lines, duplicate keys, or non-integer values.
    """
    if not path.is_file():
        raise FileNotFoundError(f"missing required weights TSV: {path}")
    weights: dict[str, int] = {}
    for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) != 2:
            raise ValueError(f"{path}:{lineno}: expected 2 TAB columns, got {len(parts)}")
        key, val_s = parts[0].strip(), parts[1].strip()
        if key in weights:
            raise ValueError(f"{path}:{lineno}: duplicate key {key!r}")
        weights[key] = int(val_s)
    return weights


def _load_rom_enums(emerald_root: Path) -> dict[str, dict[str, int]]:
    """Resolve compiled ROM enum IDs from emerald-poketopia headers.

    Args:
        emerald_root: Root path of emerald-poketopia repository.

    Returns:
        Dict with keys ``species``, ``items``, ``abilities``, ``moves``, ``types``.
    """
    cpp = find_cpp()
    pp = run_cpp(
        cpp,
        emerald_root,
        """
        #include "constants/species.h"
        #include "constants/items.h"
        #include "constants/abilities.h"
        #include "constants/moves.h"
        #include "constants/pokemon.h"
        """,
    )
    return {
        "species": parse_enum_values(pp, "SPECIES_"),
        "items": parse_enum_values(pp, "ITEM_"),
        "abilities": parse_enum_values(pp, "ABILITY_"),
        "moves": parse_enum_values(pp, "MOVE_"),
        "types": parse_enum_values(pp, "TYPE_"),
    }


def verify_meta(emerald_root: Path, assets_dir: Path) -> int:
    """Validate all generated 3-layer battle AI TSVs and weight configs.

    Args:
        emerald_root: Root path of emerald-poketopia repository.
        assets_dir: Directory containing generated assets (e.g. build/poketopia_assets).

    Returns:
        Process exit code (0 on full pass, 1 on any failure).
    """
    passed = 0
    failed = 0

    def check(name: str, ok: bool, detail: str = "") -> None:
        nonlocal passed, failed
        if ok:
            passed += 1
            print(f"[PASS] {name}" + (f" ({detail})" if detail else ""))
        else:
            failed += 1
            print(f"[FAIL] {name}" + (f" ({detail})" if detail else ""))

    enums: dict[str, dict[str, int]] | None = None
    try:
        enums = _load_rom_enums(emerald_root)
    except Exception as exc:
        check("0. Load ROM enums from emerald-poketopia", False, str(exc))
        return 1

    sp_ids = enums["species"]
    it_ids = enums["items"]
    ab_ids = enums["abilities"]
    mv_ids = enums["moves"]
    ty_ids = enums["types"]
    max_sp = max(sp_ids.values())
    max_it = max(it_ids.values())
    max_ab = max(ab_ids.values())
    max_mv = max(mv_ids.values())
    max_ty = max(ty_ids.values())

    # 1. Layer 1: ai_battle_npc_sets.tsv
    npc_path = assets_dir / "ai_battle_npc_sets.tsv"
    try:
        hdr, rows = _read_data_lines(npc_path)
        bad_cols = 0
        bad_vals = 0
        formats_seen: set[int] = set()
        pools_seen: set[int] = set()
        for line in rows:
            parts = line.split("\t")
            if len(parts) != 14:
                bad_cols += 1
                continue
            vals = [int(p) for p in parts]
            sid, pid, fmt, ab, it, nat, tera, evp, m1, m2, m3, m4, gflags, wt = vals
            formats_seen.add(fmt)
            pools_seen.add(pid)
            if not (
                0 < sid <= max_sp
                and pid > 0
                and fmt in (1, 2, 3)
                and 0 <= ab <= max_ab
                and 0 <= it <= max_it
                and 0 <= nat <= 24
                and 0 <= tera <= max_ty
                and evp >= 0
                and all(0 <= m <= max_mv for m in (m1, m2, m3, m4))
                and any(m > 0 for m in (m1, m2, m3, m4))
                and gflags >= 0
                and wt > 0
            ):
                bad_vals += 1
        ok = (
            hdr == NPC_SETS_HEADER
            and len(rows) >= 5000
            and bad_cols == 0
            and bad_vals == 0
            and {1, 2}.issubset(formats_seen)
        )
        check(
            "1. ai_battle_npc_sets.tsv (Layer 1)",
            ok,
            f"rows={len(rows)} pools={len(pools_seen)} formats={sorted(formats_seen)} "
            f"bad_cols={bad_cols} bad_vals={bad_vals}",
        )
    except Exception as exc:
        check("1. ai_battle_npc_sets.tsv (Layer 1)", False, str(exc))

    # 2. Layer 2: ai_battle_archetypes.tsv
    arch_path = assets_dir / "ai_battle_archetypes.tsv"
    try:
        hdr, rows = _read_data_lines(arch_path)
        bad_cols = 0
        bad_vals = 0
        arch_species: set[int] = set()
        combo_count = 0
        incin_ok = False
        hitmonchan_combo_ok = False

        incin_id = sp_ids["SPECIES_INCINEROAR"]
        hitmon_id = sp_ids["SPECIES_HITMONCHAN"]
        terapagos_id = sp_ids["SPECIES_TERAPAGOS"]
        wp_id = it_ids["ITEM_WEAKNESS_POLICY"]
        req_incin = {mv_ids["MOVE_FAKE_OUT"], mv_ids["MOVE_PARTING_SHOT"], mv_ids["MOVE_KNOCK_OFF"]}
        flex_incin = {mv_ids["MOVE_PROTECT"], mv_ids["MOVE_HELPING_HAND"]}
        vac_wave_id = mv_ids["MOVE_VACUUM_WAVE"]

        for line in rows:
            parts = line.split("\t")
            if len(parts) != 11:
                bad_cols += 1
                continue
            kind = parts[0]
            sid = int(parts[1])
            psid = int(parts[2])
            fmt = int(parts[3])
            ab = int(parts[4])
            it = int(parts[5])
            tera = int(parts[6])
            req_mvs = _parse_int_csv(parts[7], allow_empty=False)
            flex_mvs = _parse_int_csv(parts[8], allow_empty=True)
            pit = int(parts[9])
            wt = int(parts[10])

            valid_row = (
                kind in ("ARCHETYPE", "PARTNER_COMBO")
                and 0 < sid <= max_sp
                and fmt in (1, 2, 3)
                and 0 <= ab <= max_ab
                and 0 <= it <= max_it
                and 0 <= tera <= max_ty
                and all(0 < m <= max_mv for m in req_mvs)
                and all(0 < m <= max_mv for m in flex_mvs)
                and 0 <= pit <= max_it
                and wt > 0
                and ((kind == "ARCHETYPE" and psid == 0) or (kind == "PARTNER_COMBO" and 0 < psid <= max_sp))
            )
            if not valid_row:
                bad_vals += 1
                continue
            if kind == "ARCHETYPE":
                arch_species.add(sid)
                if sid == incin_id and req_incin.issubset(req_mvs) and flex_incin.issubset(flex_mvs):
                    incin_ok = True
            else:
                combo_count += 1
                if sid == hitmon_id and psid == terapagos_id and vac_wave_id in req_mvs and pit == wp_id:
                    hitmonchan_combo_ok = True

        ok = (
            hdr == ARCHETYPES_HEADER
            and bad_cols == 0
            and bad_vals == 0
            and len(arch_species) >= 25
            and combo_count >= 10
            and incin_ok
            and hitmonchan_combo_ok
        )
        check(
            "2. ai_battle_archetypes.tsv (Layer 2)",
            ok,
            f"rows={len(rows)} arch_species={len(arch_species)} combos={combo_count} "
            f"incin_ok={incin_ok} hitmonchan_terapagos_ok={hitmonchan_combo_ok} "
            f"bad_cols={bad_cols} bad_vals={bad_vals}",
        )
    except Exception as exc:
        check("2. ai_battle_archetypes.tsv (Layer 2)", False, str(exc))

    # 3. Layer 3: ai_battle_species_builds.tsv
    builds_path = assets_dir / "ai_battle_species_builds.tsv"
    try:
        hdr, rows = _read_data_lines(builds_path)
        bad_cols = 0
        bad_vals = 0
        species_formats: dict[int, set[int]] = {}
        for line in rows:
            parts = line.split("\t")
            if len(parts) != 10:
                bad_cols += 1
                continue
            sid = int(parts[0])
            fmt = int(parts[1])
            ab = int(parts[2])
            it = int(parts[3])
            tera = int(parts[4])
            mvs = [int(parts[i]) for i in range(5, 9)]
            learnset = _parse_int_csv(parts[9], allow_empty=False)
            ls_set = set(learnset)
            nonzero_mvs = [m for m in mvs if m > 0]
            valid_row = (
                0 < sid <= max_sp
                and fmt in (1, 2)
                and 0 <= ab <= max_ab
                and 0 <= it <= max_it
                and 0 <= tera <= max_ty
                and len(learnset) == len(ls_set)
                and all(0 < m <= max_mv for m in learnset)
                and len(nonzero_mvs) >= 1
                and len(nonzero_mvs) == len(set(nonzero_mvs))
                and all(m in ls_set for m in nonzero_mvs)
            )
            if not valid_row:
                bad_vals += 1
                continue
            species_formats.setdefault(sid, set()).add(fmt)

        both_fmts = sum(1 for fmts in species_formats.values() if fmts == {1, 2})
        ok = (
            hdr == SPECIES_BUILDS_HEADER
            and bad_cols == 0
            and bad_vals == 0
            and len(species_formats) >= 1500
            and both_fmts == len(species_formats)
        )
        check(
            "3. ai_battle_species_builds.tsv (Layer 3)",
            ok,
            f"rows={len(rows)} species={len(species_formats)} both_fmts={both_fmts} "
            f"bad_cols={bad_cols} bad_vals={bad_vals}",
        )

        # Cross-check: every Layer 2 archetype/combo move is legal in Layer 3 learnset.
        learnset_by_sp: dict[int, set[int]] = {}
        for line in rows:
            parts = line.split("\t")
            if len(parts) == 10:
                sid = int(parts[0])
                if sid not in learnset_by_sp:
                    learnset_by_sp[sid] = set(_parse_int_csv(parts[9], allow_empty=False))
        _, arch_rows = _read_data_lines(arch_path)
        illegal_l2 = 0
        for line in arch_rows:
            parts = line.split("\t")
            if len(parts) != 11:
                continue
            ls = learnset_by_sp.get(int(parts[1]), set())
            mvs = _parse_int_csv(parts[7], allow_empty=False) + _parse_int_csv(parts[8], allow_empty=True)
            illegal_l2 += sum(1 for m in mvs if m not in ls)
        check(
            "3b. Layer 2 archetype/combo moves legal in Layer 3 learnsets",
            illegal_l2 == 0,
            f"illegal={illegal_l2}",
        )
    except Exception as exc:
        check("3. ai_battle_species_builds.tsv (Layer 3)", False, str(exc))

    # 4. battle_weights_singles.tsv & battle_weights_doubles.tsv
    expected_key_set = set(EXPECTED_WEIGHT_KEYS)
    try:
        ws = _parse_weights_tsv(assets_dir / "battle_weights_singles.tsv")
        wd = _parse_weights_tsv(assets_dir / "battle_weights_doubles.tsv")
        keys_match = (set(ws.keys()) == expected_key_set) and (set(wd.keys()) == expected_key_set)
        diff_keys = [k for k in EXPECTED_WEIGHT_KEYS if ws.get(k) != wd.get(k)]
        ok = (
            len(EXPECTED_WEIGHT_KEYS) == 38
            and keys_match
            and len(ws) == 38
            and len(wd) == 38
            and len(diff_keys) >= 10
        )
        check(
            "4. battle_weights_{singles,doubles}.tsv",
            ok,
            f"singles_keys={len(ws)} doubles_keys={len(wd)} "
            f"keys_match={keys_match} diff_keys={len(diff_keys)}",
        )
    except Exception as exc:
        check("4. battle_weights_{singles,doubles}.tsv", False, str(exc))

    print(f"SUMMARY: {passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


def main() -> int:
    """CLI entrypoint for Poketopia battle AI verification."""
    repo_root = Path(__file__).resolve().parents[2]
    default_emerald = repo_root.parent / "emerald-poketopia-wt-battle-ai-timer"
    if not default_emerald.is_dir():
        default_emerald = repo_root.parent / "emerald-poketopia"

    parser = argparse.ArgumentParser(description="Verify Poketopia battle AI assets and behavior.")
    parser.add_argument(
        "--emerald",
        type=Path,
        default=default_emerald,
        help="Path to emerald-poketopia repository root.",
    )
    parser.add_argument(
        "--assets",
        type=Path,
        default=repo_root / "build" / "poketopia_assets",
        help="Path to generated poketopia_assets directory.",
    )
    parser.add_argument(
        "--meta-only",
        action="store_true",
        help="Verify only generated 3-layer metadata TSVs and weight configs.",
    )
    args = parser.parse_args()

    if args.meta_only:
        return verify_meta(args.emerald.resolve(), args.assets.resolve())
    return verify_meta(args.emerald.resolve(), args.assets.resolve())


if __name__ == "__main__":
    raise SystemExit(main())
