#!/usr/bin/env python3
"""Verification suite for Poketopia battle AI metadata TSVs and weights.

Supports ``--meta-only`` to validate the 3-layer set knowledge base TSVs
(Layer 1 NPC sets, Layer 2 archetypes & partner combos, Layer 3 species
auto-builds & learnsets) plus the Singles/Doubles weight configs against
real compiled ROM enum IDs from emerald-poketopia.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from ai_meta_gen import (
    TYPE_CHART_IMMUNE,
    TYPE_CHART_RESIST,
    TYPE_CHART_WEAKNESS,
    eval_c_expr,
    extract_designated_entries,
    find_cpp,
    parse_enum_values,
    run_cpp,
)

NPC_SETS_HEADER = (
    "species_id\tpool_id\tformat_mask\tability_id\titem_id\tnature_id\t"
    "tera_type\tev_preset\tmove1\tmove2\tmove3\tmove4\tgimmick_flags\tweight\t"
    "slot_id\treq_mode_mask\tpriority\trule_bucket"
)
ARCHETYPES_HEADER = (
    "kind\tspecies_id\tpartner_species_id\tformat_mask\tability_id\titem_id\t"
    "tera_type\treq_moves_csv\tflex_moves_csv\tpartner_item_id\tprior_weight\t"
    "req_mode_mask"
)
SPECIES_BUILDS_HEADER = (
    "species_id\tformat_mask\tability_id\titem_id\ttera_type\t"
    "move1\tmove2\tmove3\tmove4\tlearnset_csv"
)
BONUS_MOVES_HEADER = "species_id\tcount\tmove1\tmove2\tmove3\tmove4"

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


def _type_mult(atk_type: str, def_types: tuple[str, str]) -> float:
    """Compute attacking type effectiveness multiplier against a defending type pair.

    Args:
        atk_type: Attacking ``TYPE_*`` symbol.
        def_types: Defending ``(type1, type2)`` symbols.

    Returns:
        Multiplier in ``{0.0, 0.25, 0.5, 1.0, 2.0, 4.0}``.
    """
    mult = 1.0
    seen: set[str] = set()
    for dt in def_types:
        if dt in seen:
            continue
        seen.add(dt)
        if atk_type in TYPE_CHART_IMMUNE.get(dt, ()):
            return 0.0
        if atk_type in TYPE_CHART_WEAKNESS.get(dt, ()):
            mult *= 2.0
        elif atk_type in TYPE_CHART_RESIST.get(dt, ()):
            mult *= 0.5
    return mult


def _load_rom_types_and_moves(
    emerald_root: Path,
    sp_ids: dict[str, int],
    mv_ids: dict[str, int],
    ty_ids: dict[str, int],
) -> tuple[dict[int, tuple[str, str]], dict[int, tuple[str, int]]]:
    """Load species base types and damaging move (type, power) from ROM headers.

    Args:
        emerald_root: Root path of emerald-poketopia repository.
        sp_ids: Resolved ``SPECIES_*`` enum map.
        mv_ids: Resolved ``MOVE_*`` enum map.
        ty_ids: Resolved ``TYPE_*`` enum map.

    Returns:
        Tuple ``(species_types_by_id, move_type_power_by_id)`` where
        ``move_type_power_by_id`` stores ``(type_sym, power)`` for non-status moves.
    """
    cpp = find_cpp()
    str_defs = ["-D_(x)=__STR__(x)", "-DCOMPOUND_STRING(x)=__STR__(x)", "-DITEM_NAME(x)=__STR__(x)"]
    sp_pp = run_cpp(
        cpp,
        emerald_root,
        """
        #include "config/general.h"
        #include "config/pokemon.h"
        #include "config/battle.h"
        #include "config/overworld.h"
        #include "constants/global.h"
        #include "constants/pokemon.h"
        #include "constants/species.h"
        #include "constants/pokedex.h"
        #include "constants/items.h"
        #include "constants/moves.h"
        #include "constants/abilities.h"
        #include "constants/cries.h"
        #include "data/pokemon/species_info.h"
        """,
        extra_defs=str_defs,
    )
    sp_types: dict[int, tuple[str, str]] = {}
    for sp_sym, block in extract_designated_entries(sp_pp, "SPECIES_"):
        sid = sp_ids.get(sp_sym, 0)
        if sid <= 0:
            continue
        tm = re.search(r"\.types\s*=\s*\{([^}]*)\}", block)
        t_names = re.findall(r"\b(TYPE_[A-Z0-9_]+)\b", tm.group(1)) if tm else []
        if len(t_names) == 1:
            sp_types[sid] = (t_names[0], t_names[0])
        elif len(t_names) >= 2:
            sp_types[sid] = (t_names[0], t_names[1])

    mv_pp = run_cpp(
        cpp,
        emerald_root,
        """
        #include "config/general.h"
        #include "config/battle.h"
        #include "config/pokemon.h"
        #include "constants/moves.h"
        #include "constants/battle.h"
        #include "constants/pokemon.h"
        #include "data/moves_info.h"
        """,
        extra_defs=str_defs,
    )
    mv_info: dict[int, tuple[str, int]] = {}
    for mv_sym, block in extract_designated_entries(mv_pp, "MOVE_"):
        mid = mv_ids.get(mv_sym, 0)
        if mid <= 0:
            continue
        if "DAMAGE_CATEGORY_STATUS" in block:
            continue
        tm = re.search(r"\.type\s*=\s*(TYPE_[A-Z0-9_]+)", block)
        pm = re.search(r"\.power\s*=\s*([^,\n}]+)", block)
        if not tm or not pm:
            continue
        try:
            power = eval_c_expr(pm.group(1), ty_ids)
        except Exception:
            power = 0
        if power > 0:
            mv_info[mid] = (tm.group(1), power)
    return sp_types, mv_info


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
        req_masks_seen: set[int] = set()
        articuno_stacked_ok = False
        regice_stacked_ok = False
        raticate_bal_bonus_ok = False
        overlay_rows = 0

        articuno_id = sp_ids["SPECIES_ARTICUNO"]
        regice_id = sp_ids["SPECIES_REGICE"]
        raticate_id = sp_ids["SPECIES_RATICATE"]
        incin_id = sp_ids["SPECIES_INCINEROAR"]
        kingambit_id = sp_ids["SPECIES_KINGAMBIT"]
        incin_doubles_builds: set[tuple[int, int, int, int, int, int]] = set()
        kingambit_singles_builds: set[tuple[int, int, int, int, int, int]] = set()
        snow_warn_id = ab_ids["ABILITY_SNOW_WARNING"]
        filter_id = ab_ids["ABILITY_FILTER"]
        strong_jaw_id = ab_ids["ABILITY_STRONG_JAW"]
        chilly_id = mv_ids["MOVE_CHILLY_RECEPTION"]
        freeze_dry_id = mv_ids["MOVE_FREEZE_DRY"]
        recover_id = mv_ids["MOVE_RECOVER"]
        espeed_id = mv_ids["MOVE_EXTREME_SPEED"]

        for line in rows:
            parts = line.split("\t")
            if len(parts) != 18:
                bad_cols += 1
                continue
            vals = [int(p) for p in parts]
            (
                sid, pid, fmt, ab, it, nat, tera, evp,
                m1, m2, m3, m4, gflags, wt,
                slot_id, req_mask, prio, rule_bucket,
            ) = vals
            formats_seen.add(fmt)
            pools_seen.add(pid)
            req_masks_seen.add(req_mask)
            if req_mask != 0:
                overlay_rows += 1
            mset = {m1, m2, m3, m4}
            if sid == articuno_id and req_mask == 0x12 and prio == 30 and ab == snow_warn_id and chilly_id in mset:
                articuno_stacked_ok = True
            if sid == regice_id and req_mask == 0x12 and prio == 30 and ab == filter_id and {freeze_dry_id, recover_id}.issubset(mset):
                regice_stacked_ok = True
            if sid == raticate_id and req_mask == 0x13 and ab == strong_jaw_id and espeed_id in mset:
                raticate_bal_bonus_ok = True
            if sid == incin_id and fmt == 2 and req_mask == 0:
                incin_doubles_builds.add((it, tera, m1, m2, m3, m4))
            if sid == kingambit_id and fmt == 1 and req_mask == 0:
                kingambit_singles_builds.add((it, tera, m1, m2, m3, m4))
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
                and 0 <= slot_id <= 255
                and 0 <= req_mask <= 0x7F
                and 0 <= prio <= 255
                and 1 <= rule_bucket <= 6
            ):
                bad_vals += 1
        expected_masks = {0x00, 0x02, 0x03, 0x10, 0x12, 0x13, 0x20, 0x30, 0x40}
        # Expect base sets + 140 source overlay rows + 60 stacked multi-overlay rows = >=200 overlay rows.
        ok = (
            hdr == NPC_SETS_HEADER
            and len(rows) >= 6000
            and overlay_rows >= 200
            and len(incin_doubles_builds) >= 3
            and len(kingambit_singles_builds) >= 3
            and bad_cols == 0
            and bad_vals == 0
            and {1, 2}.issubset(formats_seen)
            and expected_masks.issubset(req_masks_seen)
            and articuno_stacked_ok
            and regice_stacked_ok
            and raticate_bal_bonus_ok
        )
        check(
            "1. ai_battle_npc_sets.tsv (Layer 1)",
            ok,
            f"rows={len(rows)} overlay_rows={overlay_rows} pools={len(pools_seen)} "
            f"incin_d={len(incin_doubles_builds)} kingambit_s={len(kingambit_singles_builds)} "
            f"formats={sorted(formats_seen)} masks={[hex(m) for m in sorted(req_masks_seen)]} "
            f"articuno={articuno_stacked_ok} regice={regice_stacked_ok} raticate={raticate_bal_bonus_ok} "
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
        mode_gated_count = 0
        passive_species_seen: set[int] = set()
        bal_bonus_species_seen: set[int] = set()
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
            if len(parts) != 12:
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
            req_mask = int(parts[11])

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
                and 0 <= req_mask <= 0x7F
                and ((kind == "ARCHETYPE" and psid == 0) or (kind == "PARTNER_COMBO" and 0 < psid <= max_sp))
            )
            if not valid_row:
                bad_vals += 1
                continue
            if req_mask != 0:
                mode_gated_count += 1
                if req_mask & 0x20:
                    passive_species_seen.add(sid)
                if req_mask & 0x13:
                    bal_bonus_species_seen.add(sid)
            if kind == "ARCHETYPE":
                arch_species.add(sid)
                if sid == incin_id and req_mask == 0 and req_incin.issubset(req_mvs) and flex_incin.issubset(flex_mvs):
                    incin_ok = True
            else:
                combo_count += 1
                if sid == hitmon_id and psid == terapagos_id and vac_wave_id in req_mvs and pit == wp_id:
                    hitmonchan_combo_ok = True

        want_passive = {
            sp_ids["SPECIES_SUNKERN"],
            sp_ids["SPECIES_PIKACHU"],
            sp_ids["SPECIES_ALTARIA"],
            sp_ids["SPECIES_SWALOT"],
            sp_ids["SPECIES_BELLOSSOM"],
        }
        want_bal_bonus = {
            sp_ids["SPECIES_RATICATE"],
            sp_ids["SPECIES_ARTICUNO"],
            sp_ids["SPECIES_REGICE"],
        }
        ok = (
            hdr == ARCHETYPES_HEADER
            and bad_cols == 0
            and bad_vals == 0
            and len(arch_species) >= 25
            and combo_count >= 10
            and mode_gated_count >= 8
            and want_passive.issubset(passive_species_seen)
            and want_bal_bonus.issubset(bal_bonus_species_seen)
            and incin_ok
            and hitmonchan_combo_ok
        )
        check(
            "2. ai_battle_archetypes.tsv (Layer 2)",
            ok,
            f"rows={len(rows)} arch_species={len(arch_species)} combos={combo_count} "
            f"mode_gated={mode_gated_count} passive_ok={want_passive.issubset(passive_species_seen)} "
            f"bal_bonus_ok={want_bal_bonus.issubset(bal_bonus_species_seen)} "
            f"incin_ok={incin_ok} hitmonchan_terapagos_ok={hitmonchan_combo_ok} "
            f"bad_cols={bad_cols} bad_vals={bad_vals}",
        )
    except Exception as exc:
        check("2. ai_battle_archetypes.tsv (Layer 2)", False, str(exc))

    # 2b. Numeric bonus moves table: ai_battle_bonus_moves.tsv
    bonus_by_sp: dict[int, set[int]] = {}
    bonus_path = assets_dir / "ai_battle_bonus_moves.tsv"
    try:
        hdr, rows = _read_data_lines(bonus_path)
        bad_cols = 0
        bad_vals = 0
        bulba_ok = False
        bulba_id = sp_ids["SPECIES_BULBASAUR"]
        for line in rows:
            parts = line.split("\t")
            if len(parts) != 6:
                bad_cols += 1
                continue
            sid = int(parts[0])
            cnt = int(parts[1])
            mvs = [int(parts[i]) for i in range(2, 6)]
            nonzero = [m for m in mvs if m > 0]
            trailing_ok = all(m > 0 for m in mvs[:cnt]) and all(m == 0 for m in mvs[cnt:])
            valid_row = (
                0 < sid <= max_sp
                and 0 <= cnt <= 4
                and all(0 <= m <= max_mv for m in mvs)
                and trailing_ok
                and sid not in bonus_by_sp
            )
            if not valid_row:
                bad_vals += 1
                continue
            bonus_by_sp[sid] = set(nonzero)
            if sid == bulba_id and cnt == 4 and len(nonzero) == 4:
                bulba_ok = True
        art_bonus_ok = mv_ids["MOVE_CHILLY_RECEPTION"] in bonus_by_sp.get(sp_ids["SPECIES_ARTICUNO"], set())
        reg_bonus_ok = {mv_ids["MOVE_FREEZE_DRY"], mv_ids["MOVE_RECOVER"]}.issubset(
            bonus_by_sp.get(sp_ids["SPECIES_REGICE"], set())
        )
        ok = (
            hdr == BONUS_MOVES_HEADER
            and len(rows) >= 1300
            and bad_cols == 0
            and bad_vals == 0
            and bulba_ok
            and art_bonus_ok
            and reg_bonus_ok
        )
        check(
            "2b. ai_battle_bonus_moves.tsv",
            ok,
            f"rows={len(rows)} bulba={bulba_ok} articuno={art_bonus_ok} regice={reg_bonus_ok} "
            f"bad_cols={bad_cols} bad_vals={bad_vals}",
        )
    except Exception as exc:
        check("2b. ai_battle_bonus_moves.tsv", False, str(exc))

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

        # Cross-check: every Layer 2 archetype/combo move is legal in Layer 3 learnset (or bonus_moves when BONUS bit set).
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
            if len(parts) != 12:
                continue
            sid = int(parts[1])
            req_mask = int(parts[11])
            ls = set(learnset_by_sp.get(sid, set()))
            if req_mask & 0x10:
                ls |= bonus_by_sp.get(sid, set())
            mvs = _parse_int_csv(parts[7], allow_empty=False) + _parse_int_csv(parts[8], allow_empty=True)
            illegal_l2 += sum(1 for m in mvs if m not in ls)
        check(
            "3b. Layer 2 archetype/combo moves legal in Layer 3 learnsets",
            illegal_l2 == 0,
            f"illegal={illegal_l2}",
        )

        # 3c. Regression: non-Sun species must not pick 2-turn charging / Focus Punch spam moves.
        banned_spam_ids = {
            mv_ids[m]
            for m in ("MOVE_SKULL_BASH", "MOVE_SKY_ATTACK", "MOVE_FOCUS_PUNCH", "MOVE_SOLAR_BEAM")
            if m in mv_ids
        }
        spam_check_species = {
            sp_ids[s]: s
            for s in (
                "SPECIES_BULBASAUR",
                "SPECIES_CHARIZARD",
                "SPECIES_PIDGEOT",
                "SPECIES_PIKACHU",
                "SPECIES_SQUIRTLE",
            )
        }
        bad_spam: list[str] = []
        mv_rev = {v: k for k, v in mv_ids.items()}
        for line in rows:
            parts = line.split("\t")
            if len(parts) != 10:
                continue
            sid = int(parts[0])
            if sid in spam_check_species:
                chosen = [int(parts[i]) for i in range(5, 9)]
                hits = [mv_rev.get(m, str(m)) for m in chosen if m in banned_spam_ids]
                if hits:
                    bad_spam.append(f"{spam_check_species[sid]}(fmt={parts[1]}):{hits}")
        check(
            "3c. Layer 3 excludes charging/Focus Punch/non-Sun Solar Beam",
            not bad_spam,
            "ok" if not bad_spam else "; ".join(bad_spam),
        )

        # 3d. Regression: form-species learnset fallback uses closest existing parent form.
        ursh_gmax_ls = learnset_by_sp.get(sp_ids["SPECIES_URSHIFU_RAPID_STRIKE_GMAX"], set())
        ursh_gmax_ok = (
            mv_ids["MOVE_SURGING_STRIKES"] in ursh_gmax_ls
            and mv_ids["MOVE_WICKED_BLOW"] not in ursh_gmax_ls
        )
        marowak_totem_eq = (
            learnset_by_sp.get(sp_ids["SPECIES_MAROWAK_ALOLA_TOTEM"], set())
            == learnset_by_sp.get(sp_ids["SPECIES_MAROWAK_ALOLA"], set())
            and len(learnset_by_sp.get(sp_ids["SPECIES_MAROWAK_ALOLA"], set())) > 0
        )
        raticate_totem_eq = (
            learnset_by_sp.get(sp_ids["SPECIES_RATICATE_ALOLA_TOTEM"], set())
            == learnset_by_sp.get(sp_ids["SPECIES_RATICATE_ALOLA"], set())
        )
        tox_lowkey_eq = (
            learnset_by_sp.get(sp_ids["SPECIES_TOXTRICITY_LOW_KEY_GMAX"], set())
            == learnset_by_sp.get(sp_ids["SPECIES_TOXTRICITY_LOW_KEY"], set())
        )
        check(
            "3d. Layer 3 form learnset fallback resolves closest parent form",
            ursh_gmax_ok and marowak_totem_eq and raticate_totem_eq and tox_lowkey_eq,
            f"urshifu_rs_gmax={ursh_gmax_ok} marowak_a_totem={marowak_totem_eq} "
            f"raticate_a_totem={raticate_totem_eq} tox_lk_gmax={tox_lowkey_eq}",
        )

        # 3e. Regression: Layer 3 ability tie-breaking picks Layer 1 modal / higher aiRating abilities generically.
        l3_ab_by_key: dict[tuple[int, int], int] = {}
        for line in rows:
            p = line.split("\t")
            if len(p) == 10:
                l3_ab_by_key[(int(p[0]), int(p[1]))] = int(p[2])
        raichu_sid = sp_ids["SPECIES_RAICHU"]
        gastro_sid = sp_ids["SPECIES_GASTRODON"]
        lr_ab = ab_ids["ABILITY_LIGHTNING_ROD"]
        sd_ab = ab_ids["ABILITY_STORM_DRAIN"]
        ab_tie_ok = (
            l3_ab_by_key.get((raichu_sid, 1)) == lr_ab
            and l3_ab_by_key.get((raichu_sid, 2)) == lr_ab
            and l3_ab_by_key.get((gastro_sid, 1)) == sd_ab
            and l3_ab_by_key.get((gastro_sid, 2)) == sd_ab
        )
        check(
            "3e. Layer 3 picks Lightning Rod (Raichu) & Storm Drain (Gastrodon) via generic modal/aiRating tie-break",
            ab_tie_ok,
            f"raichu=({l3_ab_by_key.get((raichu_sid, 1))},{l3_ab_by_key.get((raichu_sid, 2))}) exp={lr_ab} "
            f"gastro=({l3_ab_by_key.get((gastro_sid, 1))},{l3_ab_by_key.get((gastro_sid, 2))}) exp={sd_ab}",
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

    # 5. Layer 2 Weakness Policy self-proc sanity against ROM type chart
    try:
        sp_types, mv_type_pow = _load_rom_types_and_moves(emerald_root, sp_ids, mv_ids, ty_ids)
        _, arch_rows = _read_data_lines(arch_path)
        sp_rev = {v: k for k, v in sp_ids.items() if v > 0}
        mv_rev = {v: k for k, v in mv_ids.items() if v > 0}
        wp_id = it_ids["ITEM_WEAKNESS_POLICY"]
        wp_checked = 0
        wp_bad: list[str] = []
        for line in arch_rows:
            parts = line.split("\t")
            if len(parts) != 12 or parts[0] != "PARTNER_COMBO":
                continue
            if int(parts[9]) != wp_id:
                continue
            wp_checked += 1
            sid, psid = int(parts[1]), int(parts[2])
            ptypes = sp_types.get(psid)
            if not ptypes:
                wp_bad.append(f"{sp_rev.get(sid)}+{sp_rev.get(psid)}: missing partner types")
                continue
            mvs = _parse_int_csv(parts[7], allow_empty=False) + _parse_int_csv(parts[8], allow_empty=True)
            best_mult = 0.0
            for m in mvs:
                info = mv_type_pow.get(m)
                if not info:
                    continue
                mult = _type_mult(info[0], ptypes)
                if mult > best_mult:
                    best_mult = mult
            if best_mult <= 1.0:
                mv_names = [mv_rev.get(m, str(m)) for m in mvs]
                wp_bad.append(f"{sp_rev.get(sid)}+{sp_rev.get(psid)}({ptypes}): max={best_mult}x moves={mv_names}")
        check(
            "5. Layer 2 WP partner combos have super-effective trigger move",
            wp_checked >= 1 and not wp_bad,
            f"checked={wp_checked}" + ("" if not wp_bad else f" bad={wp_bad}"),
        )
    except Exception as exc:
        check("5. Layer 2 WP partner combos have super-effective trigger move", False, str(exc))

    # 6. C11 shared mode resolvers, balance/bonus loaders, legacy TSV fallback & 0x40 isolation
    mgba_root = Path(__file__).resolve().parents[2]
    try:
        probe_c = f"""
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int Check(int cond, const char* msg) {{
    if (!cond) {{
        fprintf(stderr, "PROBE FAIL: %s\\n", msg);
        return 1;
    }}
    return 0;
}}

int main(int argc, char** argv) {{
    if (argc != 3) return 2;
    const char* fullDir = argv[1];
    const char* legacyDir = argv[2];
    int fails = 0;

    /* NULL-safety on exported shared helpers. */
    fails += Check(PoketopiaAiGetSpeciesMetaForMask(NULL, 0xFFu, {sp_ids['SPECIES_RATICATE']}) == NULL, "sp NULL db");
    fails += Check(PoketopiaAiGetMoveMetaForMask(NULL, 0xFFu, {mv_ids['MOVE_ROCK_SMASH']}) == NULL, "mv NULL db");
    fails += Check(PoketopiaAiGetPassiveForMask(NULL, 0xFFu, {sp_ids['SPECIES_SUNKERN']}, 0u) == 0u, "pas NULL db");

    struct PoketopiaAiDatabase db;
    memset(&db, 0, sizeof(db));
    fails += Check(PoketopiaAiDbInit(&db, fullDir, true), "PoketopiaAiDbInit fullDir");

    const struct PoketopiaAiSpeciesMeta* ratVan =
        PoketopiaAiGetSpeciesMetaForMask(&db, 0u, {sp_ids['SPECIES_RATICATE']});
    const struct PoketopiaAiSpeciesMeta* ratBal =
        PoketopiaAiGetSpeciesMetaForMask(&db, POKE_AI_BALANCE_MASK_STATS_TYPES | POKE_AI_BALANCE_MASK_ABILITIES, {sp_ids['SPECIES_RATICATE']});
    fails += Check(ratVan && ratBal, "Raticate species meta non-NULL");
    if (ratVan && ratBal) {{
        fails += Check(ratVan->baseStats[5] != 110u && ratBal->baseStats[5] == 110u, "Raticate balanced Spe=110");
        fails += Check(ratBal->abilities[0] == {ab_ids['ABILITY_STRONG_JAW']}u, "Raticate balanced Strong Jaw");
    }}

    const struct PoketopiaAiMoveMeta* rsVan =
        PoketopiaAiGetMoveMetaForMask(&db, 0u, {mv_ids['MOVE_ROCK_SMASH']});
    const struct PoketopiaAiMoveMeta* rsBal =
        PoketopiaAiGetMoveMetaForMask(&db, POKE_AI_BALANCE_MASK_MOVES, {mv_ids['MOVE_ROCK_SMASH']});
    const struct PoketopiaAiMoveMeta* abVan =
        PoketopiaAiGetMoveMetaForMask(&db, 0u, {mv_ids['MOVE_ASTRAL_BARRAGE']});
    const struct PoketopiaAiMoveMeta* abCh =
        PoketopiaAiGetMoveMetaForMask(&db, POKE_AI_BALANCE_MASK_CHAMPIONS, {mv_ids['MOVE_ASTRAL_BARRAGE']});
    fails += Check(rsVan && rsBal && rsBal->power == 60u && rsBal->priority == 1, "Rock Smash BAL_MOVES");
    fails += Check(abVan && abCh && abCh->power == 110u, "Astral Barrage CHAMPIONS");

    fails += Check(PoketopiaAiGetPassiveForMask(&db, 0u, {sp_ids['SPECIES_SUNKERN']}, 0u) == 0u, "passive off");
    fails += Check(PoketopiaAiGetPassiveForMask(&db, POKE_AI_BALANCE_MASK_PASSIVE, {sp_ids['SPECIES_SUNKERN']}, 0u) == {ab_ids['ABILITY_DROUGHT']}u, "Sunkern Drought passive");
    fails += Check(PoketopiaAiGetPassiveForMask(&db, POKE_AI_BALANCE_MASK_PASSIVE, {sp_ids['SPECIES_SUNKERN']}, {ab_ids['ABILITY_DROUGHT']}u) == 0u, "passive dup suppression");

    struct PoketopiaAiBattleDatabase bdb;
    memset(&bdb, 0, sizeof(bdb));
    fails += Check(PoketopiaAiBattleDbInit(&bdb, &db, fullDir), "PoketopiaAiBattleDbInit fullDir");
    fails += Check(bdb.balanceItems != NULL && bdb.balanceItemCount >= 30u, "balanceItems loaded");
    if (bdb.balanceItems) {{
        const struct PoketopiaAiBattleBalanceItem* mb = &bdb.balanceItems[{it_ids['ITEM_MUSCLE_BAND']}];
        fails += Check(mb->valid && mb->holdEffectParam == 12u && mb->flags == 2u, "Muscle Band balanceItem");
    }}
    fails += Check(bdb.bonusMoves != NULL && bdb.bonusMoveSpeciesCount >= 1300u, "bonusMoves loaded");
    if (bdb.bonusMoves) {{
        const struct PoketopiaAiBattleBonusMoves* bb = &bdb.bonusMoves[{sp_ids['SPECIES_BULBASAUR']}];
        fails += Check(bb->count == 4u && bb->moves[0] > 0u && bb->moves[3] > 0u, "Bulbasaur 4 bonus moves");
    }}

    int foundArtStacked = 0;
    for (uint32_t i = 0; i < bdb.npcSetCount; ++i) {{
        const struct PoketopiaAiNpcSetEntry* ns = &bdb.npcSets[i];
        if (ns->species == {sp_ids['SPECIES_ARTICUNO']}u && ns->reqModeMask == 0x12u && ns->overlayPriority == 30u
                && ns->ability == {ab_ids['ABILITY_SNOW_WARNING']}u) {{
            for (int m = 0; m < 4; ++m) {{
                if (ns->moves[m] == {mv_ids['MOVE_CHILLY_RECEPTION']}u) foundArtStacked = 1;
            }}
        }}
    }}
    fails += Check(foundArtStacked, "Layer1 stacked Articuno 0x12 p=30 loaded");

    int foundArchPassive = 0, foundArchBalBonus = 0;
    for (uint32_t i = 0; i < bdb.archetypeCount; ++i) {{
        const struct PoketopiaAiArchetypeEntry* ae = &bdb.archetypes[i];
        if (ae->reqModeMask == 0x20u && ae->species == {sp_ids['SPECIES_ALTARIA']}u) foundArchPassive = 1;
        if (ae->reqModeMask == 0x12u && ae->species == {sp_ids['SPECIES_ARTICUNO']}u) foundArchBalBonus = 1;
    }}
    fails += Check(foundArchPassive && foundArchBalBonus, "Layer2 reqModeMask loaded");

    /* Phase 1 Vanilla 0x40 isolation: mode-gated sets/archetypes must NOT leak in. */
    struct PoketopiaAiBattleInitReq req;
    struct PoketopiaAiBattleSession sess;
    memset(&req, 0, sizeof(req));
    req.battleSeed = 7u;
    req.format = POKE_AI_FORMAT_DOUBLES;
    req.oppCount = 3u;
    req.balanceModeMask = POKE_AI_BALANCE_MASK_CHAMPIONS;
    req.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    req.oppSpecies[0] = {sp_ids['SPECIES_ARTICUNO']}u;
    req.oppSpecies[1] = {sp_ids['SPECIES_RATICATE']}u;
    req.oppSpecies[2] = {sp_ids['SPECIES_REGICE']}u;
    PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
    for (uint8_t s = 0; s < 3u; ++s) {{
        for (uint8_t h = 0; h < sess.opp[s].hypCount; ++h) {{
            const struct PoketopiaAiSetHypothesis* hyp = &sess.opp[s].hyps[h];
            if (s == 0u) {{
                fails += Check(hyp->ability != {ab_ids['ABILITY_SNOW_WARNING']}u, "no Snow Warning Articuno in 0x40");
                for (int m = 0; m < 4; ++m)
                    fails += Check(hyp->moves[m] != {mv_ids['MOVE_CHILLY_RECEPTION']}u, "no Chilly Reception Articuno in 0x40");
            }} else if (s == 1u) {{
                fails += Check(hyp->ability != {ab_ids['ABILITY_STRONG_JAW']}u, "no Strong Jaw Raticate in 0x40");
            }} else {{
                fails += Check(hyp->ability != {ab_ids['ABILITY_FILTER']}u, "no Filter Regice in 0x40");
            }}
        }}
    }}
    PoketopiaAiBattleDbDeinit(&bdb);

    /* Graceful degradation on legacy 14/11-col TSVs and absent optional mode TSVs. */
    memset(&bdb, 0, sizeof(bdb));
    fails += Check(PoketopiaAiBattleDbInit(&bdb, &db, legacyDir), "PoketopiaAiBattleDbInit legacyDir");
    fails += Check(bdb.balanceItems == NULL && bdb.balanceItemCount == 0u, "absent balance_items NULL-safe");
    fails += Check(bdb.bonusMoves == NULL && bdb.bonusMoveSpeciesCount == 0u, "absent bonus_moves NULL-safe");
    fails += Check(bdb.npcSetCount == 1u && bdb.npcSets[0].slotId == 0u
            && bdb.npcSets[0].reqModeMask == 0u && bdb.npcSets[0].overlayPriority == 0u, "legacy 14-col NPC defaults");
    fails += Check(bdb.archetypeCount == 1u && bdb.archetypes[0].reqModeMask == 0u, "legacy 11-col arch default");
    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&db);
    return fails ? 1 : 0;
}}
"""
        with tempfile.TemporaryDirectory() as tmp_s:
            tmp = Path(tmp_s)
            probe_src = tmp / "probe_loader.c"
            probe_bin = tmp / "probe_loader"
            legacy_dir = tmp / "legacy_assets"
            legacy_dir.mkdir()
            (legacy_dir / "ai_battle_species_builds.tsv").write_text(
                (assets_dir / "ai_battle_species_builds.tsv").read_text(encoding="utf-8"),
                encoding="utf-8",
            )
            (legacy_dir / "ai_battle_npc_sets.tsv").write_text(
                "species_id\tpool_id\tformat_mask\tability_id\titem_id\tnature_id\t"
                "tera_type\tev_preset\tmove1\tmove2\tmove3\tmove4\tgimmick_flags\tweight\n"
                f"{sp_ids['SPECIES_BULBASAUR']}\t1\t3\t{ab_ids['ABILITY_OVERGROW']}\t0\t0\t13\t0\t"
                f"{mv_ids['MOVE_TACKLE']}\t0\t0\t0\t0\t100\n",
                encoding="utf-8",
            )
            (legacy_dir / "ai_battle_archetypes.tsv").write_text(
                "kind\tspecies_id\tpartner_species_id\tformat_mask\tability_id\titem_id\t"
                "tera_type\treq_moves_csv\tflex_moves_csv\tpartner_item_id\tprior_weight\n"
                f"ARCHETYPE\t{sp_ids['SPECIES_BULBASAUR']}\t0\t3\t{ab_ids['ABILITY_OVERGROW']}\t0\t13\t"
                f"{mv_ids['MOVE_TACKLE']}\t-\t0\t100\n",
                encoding="utf-8",
            )
            probe_src.write_text(probe_c, encoding="utf-8")
            cc = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(probe_src),
                    "-o", str(probe_bin),
                ],
                text=True, capture_output=True, check=False,
            )
            if cc.returncode != 0:
                check("6. C11 shared resolvers & mode-asset loader", False, f"compile failed: {cc.stderr.strip()[:400]}")
            else:
                run = subprocess.run(
                    [str(probe_bin), str(assets_dir), str(legacy_dir)],
                    text=True, capture_output=True, check=False,
                )
                check(
                    "6. C11 shared resolvers & mode-asset loader",
                    run.returncode == 0,
                    "ok" if run.returncode == 0 else run.stderr.strip()[:400],
                )
    except Exception as exc:
        check("6. C11 shared resolvers & mode-asset loader", False, str(exc))

    print(f"SUMMARY: {passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


def _build_battle_cli(mgba_root: Path) -> Path:
    """Compile standalone poketopia_battle_cli with strict C11 warning flags.

    Args:
        mgba_root: Root path of mgba-poketopia repository.

    Returns:
        Path to the compiled CLI binary under ``build/``.

    Raises:
        RuntimeError: If compilation fails.
    """
    out_bin = mgba_root / "build" / "poketopia_battle_cli"
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        "cc",
        "-std=c11",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        f"-I{mgba_root / 'include'}",
        str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
        str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
        str(mgba_root / "tools" / "poketopia_assets" / "poketopia_battle_cli.c"),
        "-o",
        str(out_bin),
    ]
    proc = subprocess.run(cmd, text=True, capture_output=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"battle CLI compile failed:\n{proc.stderr}")
    return out_bin


def _run_belief_dump(
    cli_bin: Path,
    assets_dir: Path,
    lines: list[str],
    mode_mask: int | str | None = None,
) -> dict:
    """Execute one belief-state scenario against ``poketopia_battle_cli``.

    Args:
        cli_bin: Compiled ``poketopia_battle_cli`` binary path.
        assets_dir: Directory containing generated TSV assets.
        lines: Scenario commands written to stdin.
        mode_mask: Optional ``--mode-mask`` integer or hex string (e.g. ``"0x12"``).

    Returns:
        Parsed JSON response emitted by ``--belief-dump``.

    Raises:
        RuntimeError: If the CLI returns a non-zero exit code.
    """
    cmd = [str(cli_bin), "--assets", str(assets_dir), "--belief-dump"]
    if mode_mask is not None:
        cmd.extend(["--mode-mask", str(mode_mask)])
    proc = subprocess.run(
        cmd,
        input="\n".join(lines) + "\n",
        text=True,
        capture_output=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"battle CLI failed ({proc.returncode}):\n{proc.stderr}")
    return json.loads(proc.stdout)


def _ability_prob(slot_obj: dict, ability_id: int) -> int:
    """Sum posterior permille across hypotheses using ``ability_id``."""
    return sum(
        h["posteriorPermille"]
        for h in slot_obj["hypotheses"]
        if h["ability"] == ability_id
    )


def _move_prob(slot_obj: dict, move_id: int) -> int:
    """Sum posterior permille across hypotheses containing ``move_id``."""
    return sum(
        h["posteriorPermille"]
        for h in slot_obj["hypotheses"]
        if move_id in h["moves"]
    )


def _item_prob(slot_obj: dict, item_id: int) -> int:
    """Sum posterior permille across hypotheses holding ``item_id``."""
    return sum(
        h["posteriorPermille"]
        for h in slot_obj["hypotheses"]
        if h["item"] == item_id
    )


def _slot_by_idx(data: dict, idx: int) -> dict:
    """Locate an opponent belief slot object by its party slot index."""
    for entry in data["oppSlots"]:
        if entry["slot"] == idx:
            return entry
    raise KeyError(f"opp slot {idx} not found in CLI response")


def _load_learnset_for_species(assets_dir: Path, species_id: int, fmt_mask: int) -> list[int]:
    """Read Layer 3 legal learnset CSV for ``(species_id, fmt_mask)``."""
    _, rows = _read_data_lines(assets_dir / "ai_battle_species_builds.tsv")
    for line in rows:
        parts = line.split("\t")
        if len(parts) == 10 and int(parts[0]) == species_id and int(parts[1]) == fmt_mask:
            return _parse_int_csv(parts[9], allow_empty=False)
    raise KeyError(f"learnset missing for species={species_id} fmt={fmt_mask}")


def verify_belief(mgba_root: Path, emerald_root: Path, assets_dir: Path) -> int:
    """Verify 3-layer set knowledge loader and Bayesian belief updates via CLI.

    Covers:
      1. Incineroar Doubles mandatory + flex prior & Protect Bayesian update.
      2. Partner-conditioned combo boost (Hitmonchan + Terapagos WP, Comfey + Moltres-Galar WP)
         and absence control.
      3. Out-of-distribution surprise move / ability / item Layer 3 fallback preserving reveals.
      4. ITEM_LOST, ABILITY_REVEALED, GIMMICK_USED, eventSeq deduplication, self-side filtering,
         and species == 0 holes in SessionInit & multi-chunk SessionSyncSelf.
      5. Determinized sampling legality, stat validity, item clearance, and posterior weighting.
      6. PoketopiaAiBattleLoadWeightsTsv & SetDefaultWeights across all 38 keys + bad-file rejection.

    Args:
        mgba_root: Root path of mgba-poketopia repository.
        emerald_root: Root path of emerald-poketopia repository.
        assets_dir: Directory containing generated assets.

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

    try:
        cli_bin = _build_battle_cli(mgba_root)
        check("0. Compile poketopia_battle_cli (-std=c11 -O2 -Wall -Wextra -Werror)", True, str(cli_bin))
    except Exception as exc:
        check("0. Compile poketopia_battle_cli (-std=c11 -O2 -Wall -Wextra -Werror)", False, str(exc))
        print(f"SUMMARY: {passed} passed, {failed} failed")
        return 1

    try:
        enums = _load_rom_enums(emerald_root)
    except Exception as exc:
        check("0b. Load ROM enums from emerald-poketopia", False, str(exc))
        print(f"SUMMARY: {passed} passed, {failed} failed")
        return 1

    sp = enums["species"]
    it = enums["items"]
    ab = enums["abilities"]
    mv = enums["moves"]
    ty = enums["types"]

    # 1. Incineroar mandatory + flex prior & Protect update
    try:
        incin = sp["SPECIES_INCINEROAR"]
        fake_out = mv["MOVE_FAKE_OUT"]
        parting = mv["MOVE_PARTING_SHOT"]
        knock_off = mv["MOVE_KNOCK_OFF"]
        protect = mv["MOVE_PROTECT"]
        helping_hand = mv["MOVE_HELPING_HAND"]
        flare_blitz = mv["MOVE_FLARE_BLITZ"]
        fire_t, dark_t = ty["TYPE_FIRE"], ty["TYPE_DARK"]

        prior = _run_belief_dump(cli_bin, assets_dir, [
            "FORMAT 1",
            "POOL_ID 65535",
            f"OPP 0 {incin} 50 {fire_t} {dark_t} 0",
        ])
        s0 = _slot_by_idx(prior, 0)
        p_fake = _move_prob(s0, fake_out)
        p_part = _move_prob(s0, parting)
        p_knock = _move_prob(s0, knock_off)
        p_prot = _move_prob(s0, protect)
        p_hh = _move_prob(s0, helping_hand)
        p_fb = _move_prob(s0, flare_blitz)
        prior_ok = (
            prior["ok"]
            and s0["posteriorSum"] == 1000
            and p_fake >= 650
            and p_part >= 650
            and p_knock >= 650
            and 120 <= p_prot <= 400
            and 100 <= p_hh <= 400
            and 100 <= p_fb <= 650
        )
        check(
            "1a. Incineroar Doubles prior favors core moves and splits flex slot",
            prior_ok,
            f"sum={s0['posteriorSum']} fake={p_fake} part={p_part} knock={p_knock} "
            f"prot={p_prot} hh={p_hh} fb={p_fb} hyps={len(s0['hypotheses'])}",
        )

        post = _run_belief_dump(cli_bin, assets_dir, [
            "FORMAT 1",
            "POOL_ID 65535",
            f"OPP 0 {incin} 50 {fire_t} {dark_t} 0",
            f"OBS 1 2 0 0 {protect} 0 0",
        ])
        ps0 = _slot_by_idx(post, 0)
        bad_surv = [h for h in ps0["hypotheses"] if h["posteriorPermille"] > 0 and protect not in h["moves"]]
        surv_cnt = sum(1 for h in ps0["hypotheses"] if h["posteriorPermille"] > 0)
        post_ok = (
            post["ok"]
            and ps0["posteriorSum"] == 1000
            and surv_cnt >= 1
            and not bad_surv
            and protect in ps0["revealedMoves"]
            and _move_prob(ps0, protect) == 1000
            and len(ps0["hypotheses"]) > surv_cnt
        )
        check(
            "1b. Incineroar Protect observation zeroes non-Protect hyps and renormalizes to 1000",
            post_ok,
            f"sum={ps0['posteriorSum']} surviving={surv_cnt}/{len(ps0['hypotheses'])} bad_surv={len(bad_surv)}",
        )
    except Exception as exc:
        check("1. Incineroar prior and Protect update", False, str(exc))

    # 2. Partner-conditioned combo prior (Hitmonchan + Terapagos, Comfey + Moltres-Galar)
    try:
        hitmon = sp["SPECIES_HITMONCHAN"]
        terapagos = sp["SPECIES_TERAPAGOS"]
        pikachu = sp["SPECIES_PIKACHU"]
        comfey = sp["SPECIES_COMFEY"]
        moltres_g = sp["SPECIES_MOLTRES_GALAR"]
        vac_wave = mv["MOVE_VACUUM_WAVE"]
        floral = mv["MOVE_FLORAL_HEALING"]
        wp = it["ITEM_WEAKNESS_POLICY"]

        with_tp = _run_belief_dump(cli_bin, assets_dir, [
            "FORMAT 1",
            "POOL_ID 65535",
            f"OPP 0 {hitmon} 50 {ty['TYPE_FIGHTING']} {ty['TYPE_FIGHTING']} 0",
            f"OPP 1 {terapagos} 50 {ty['TYPE_NORMAL']} {ty['TYPE_NORMAL']} 0",
        ])
        without_tp = _run_belief_dump(cli_bin, assets_dir, [
            "FORMAT 1",
            "POOL_ID 65535",
            f"OPP 0 {hitmon} 50 {ty['TYPE_FIGHTING']} {ty['TYPE_FIGHTING']} 0",
            f"OPP 1 {pikachu} 50 {ty['TYPE_ELECTRIC']} {ty['TYPE_ELECTRIC']} 0",
        ])
        solo_tp = _run_belief_dump(cli_bin, assets_dir, [
            "FORMAT 1",
            "POOL_ID 65535",
            f"OPP 0 {terapagos} 50 {ty['TYPE_NORMAL']} {ty['TYPE_NORMAL']} 0",
            f"OPP 1 {pikachu} 50 {ty['TYPE_ELECTRIC']} {ty['TYPE_ELECTRIC']} 0",
        ])

        vw_with = _move_prob(_slot_by_idx(with_tp, 0), vac_wave)
        vw_without = _move_prob(_slot_by_idx(without_tp, 0), vac_wave)
        tp_wp_with = _item_prob(_slot_by_idx(with_tp, 1), wp)
        tp_wp_without = _item_prob(_slot_by_idx(solo_tp, 0), wp)

        combo_ok = (
            _slot_by_idx(with_tp, 0)["posteriorSum"] == 1000
            and _slot_by_idx(with_tp, 1)["posteriorSum"] == 1000
            and vw_with >= 500
            and vw_with >= vw_without + 350
            and tp_wp_with >= 300
            and tp_wp_with > tp_wp_without + 200
        )
        check(
            "2a. Hitmonchan + Terapagos partner combo boosts Vacuum Wave and WP only when paired",
            combo_ok,
            f"vw_with={vw_with} vw_without={vw_without} tp_wp_with={tp_wp_with} tp_wp_without={tp_wp_without}",
        )

        with_mg = _run_belief_dump(cli_bin, assets_dir, [
            "FORMAT 1",
            "POOL_ID 65535",
            f"OPP 0 {comfey} 50 {ty['TYPE_FAIRY']} {ty['TYPE_FAIRY']} 0",
            f"OPP 1 {moltres_g} 50 {ty['TYPE_DARK']} {ty['TYPE_FLYING']} 0",
        ])
        solo_mg = _run_belief_dump(cli_bin, assets_dir, [
            "FORMAT 1",
            "POOL_ID 65535",
            f"OPP 0 {moltres_g} 50 {ty['TYPE_DARK']} {ty['TYPE_FLYING']} 0",
            f"OPP 1 {pikachu} 50 {ty['TYPE_ELECTRIC']} {ty['TYPE_ELECTRIC']} 0",
        ])
        comfey_fh = _move_prob(_slot_by_idx(with_mg, 0), floral)
        mg_wp_with = _item_prob(_slot_by_idx(with_mg, 1), wp)
        mg_wp_without = _item_prob(_slot_by_idx(solo_mg, 0), wp)
        check(
            "2b. Comfey + Moltres-Galar partner combo boosts Floral Healing and WP only when paired",
            comfey_fh >= 500 and mg_wp_with >= 300 and mg_wp_with > mg_wp_without + 200,
            f"comfey_fh={comfey_fh} mg_wp_with={mg_wp_with} mg_wp_without={mg_wp_without}",
        )
    except Exception as exc:
        check("2. Partner-conditioned combo prior", False, str(exc))

    # 3. Out-of-distribution surprise move / ability / item Layer 3 fallback
    try:
        incin = sp["SPECIES_INCINEROAR"]
        learnset = set(_load_learnset_for_species(assets_dir, incin, 2))
        prior = _run_belief_dump(cli_bin, assets_dir, [
            "FORMAT 1",
            "POOL_ID 65535",
            f"OPP 0 {incin} 50 {ty['TYPE_FIRE']} {ty['TYPE_DARK']} 0",
        ])
        prior_moves = {m for h in _slot_by_idx(prior, 0)["hypotheses"] for m in h["moves"]}
        ood_candidates = sorted(learnset - prior_moves)
        ood_move = ood_candidates[0]
        surprise_item = it["ITEM_CHOICE_BAND"]
        surprise_ability = ab["ABILITY_BLAZE"]

        ood = _run_belief_dump(cli_bin, assets_dir, [
            "FORMAT 1",
            "POOL_ID 65535",
            f"OPP 0 {incin} 50 {ty['TYPE_FIRE']} {ty['TYPE_DARK']} 0",
            f"OBS 1 2 0 0 {mv['MOVE_FAKE_OUT']} 0 0",
            f"OBS 2 2 0 0 {ood_move} 0 0",
            f"OBS 3 3 0 0 {surprise_ability} 0 0",
            f"OBS 4 4 0 0 {surprise_item} 0 0",
            "SAMPLE 42",
        ])
        os0 = _slot_by_idx(ood, 0)
        samp0 = ood["samples"][0]["opp"][0]
        ood_ok = (
            os0["fallbackTriggered"]
            and os0["posteriorSum"] == 1000
            and len(os0["hypotheses"]) >= 1
            and all(
                mv["MOVE_FAKE_OUT"] in h["moves"]
                and ood_move in h["moves"]
                and h["ability"] == surprise_ability
                and h["item"] == surprise_item
                for h in os0["hypotheses"]
                if h["posteriorPermille"] > 0
            )
            and mv["MOVE_FAKE_OUT"] in samp0["moves"]
            and ood_move in samp0["moves"]
            and samp0["ability"] == surprise_ability
            and samp0["item"] == surprise_item
            and len({m for m in samp0["moves"] if m > 0}) == 4
        )
        check(
            "3. Out-of-distribution move/ability/item triggers Layer 3 fallback preserving all reveals",
            ood_ok,
            f"ood_move={ood_move} fallback={os0['fallbackTriggered']} sum={os0['posteriorSum']} "
            f"hyps={len(os0['hypotheses'])}",
        )
    except Exception as exc:
        check("3. Out-of-distribution Layer 3 fallback", False, str(exc))

    # 4. ITEM_LOST, ABILITY_REVEALED, GIMMICK_USED, eventSeq dedup, self-side filter, species==0 hole
    try:
        incin = sp["SPECIES_INCINEROAR"]
        fake_out = mv["MOVE_FAKE_OUT"]
        intimidate = ab["ABILITY_INTIMIDATE"]
        sitrus = it["ITEM_SITRUS_BERRY"]
        gimmick_tera = 5  # ROM enum Gimmick::GIMMICK_TERA
        tera_ghost = ty["TYPE_GHOST"]

        ev_data = _run_belief_dump(cli_bin, assets_dir, [
            "FORMAT 1",
            "POOL_ID 65535",
            "ACTING_SIDE 1",
            f"OPP 0 0 50 0 0 0",
            f"OPP 1 {incin} 50 {ty['TYPE_FIRE']} {ty['TYPE_DARK']} 0",
            f"SELF_SYNC 0 2",
            f"SELF 0 0 0 0 0 0 0 50 0 0 0 0",
            f"SELF {sp['SPECIES_PIKACHU']} {it['ITEM_LIGHT_BALL']} {ab['ABILITY_STATIC']} "
            f"{mv['MOVE_THUNDERBOLT']} {mv['MOVE_FAKE_OUT']} {mv['MOVE_PROTECT']} {mv['MOVE_VOLT_SWITCH']} 50 14 10 0 1",
            f"SELF_SYNC 2 2",
            f"SELF {sp['SPECIES_RILLABOOM']} {it['ITEM_ASSAULT_VEST']} {ab['ABILITY_GRASSY_SURGE']} "
            f"{mv['MOVE_FAKE_OUT']} {mv['MOVE_GRASSY_GLIDE']} {mv['MOVE_WOOD_HAMMER']} {mv['MOVE_U_TURN']} 50 11 3 0 3",
            f"SELF 0 0 0 0 0 0 0 50 0 0 0 0",
            f"OBS 1 2 0 1 {fake_out} 0 0",
            f"OBS 2 3 0 1 {intimidate} 0 0",
            f"OBS 3 4 0 1 {sitrus} 0 0",
            f"OBS 4 5 0 1 0 0 0",
            # Duplicate and stale eventSeq must be ignored idempotently.
            f"OBS 4 2 0 1 {mv['MOVE_HYPER_BEAM']} 0 0",
            f"OBS 2 2 0 1 {mv['MOVE_FLAMETHROWER']} 0 0",
            # Self-side battler=1 event must NOT pollute opponent slot 1.
            f"OBS 5 2 1 1 {mv['MOVE_THUNDERBOLT']} 0 0",
            # Passive ability flag (flags=1) must NOT overwrite primary Intimidate.
            f"OBS 6 3 0 1 {ab['ABILITY_STATIC']} 0 0 1",
            # Tera gimmick event (arg0=GIMMICK_TERA, arg1=TYPE_GHOST).
            f"OBS 7 6 0 1 {gimmick_tera} {tera_ghost} 0",
            "SAMPLE 101",
            "SAMPLE 202",
        ])
        s1 = _slot_by_idx(ev_data, 1)
        samp = ev_data["samples"][0]["opp"]
        self_by_slot = {m["slot"]: m for m in ev_data["selfSlots"]}
        ev_ok = (
            ev_data["lastEventSeq"] == 7
            and not any(x["slot"] == 0 and x["species"] != 0 for x in ev_data["oppSlots"])
            and s1["itemKnockedOrLost"]
            and s1["revealedItem"] == 0
            and s1["revealedAbility"] == intimidate
            and s1["revealedTeraType"] == tera_ghost
            and (s1["revealedGimmickMask"] & (1 << 3)) != 0
            and fake_out in s1["revealedMoves"]
            and mv["MOVE_HYPER_BEAM"] not in s1["revealedMoves"]
            and mv["MOVE_FLAMETHROWER"] not in s1["revealedMoves"]
            and mv["MOVE_THUNDERBOLT"] not in s1["revealedMoves"]
            and s1["posteriorSum"] == 1000
            and samp[0]["species"] == 0
            and samp[1]["item"] == 0
            and samp[1]["ability"] == intimidate
            and samp[1]["teraType"] == tera_ghost
            and fake_out in samp[1]["moves"]
            and self_by_slot[0]["species"] == 0
            and self_by_slot[1]["species"] == sp["SPECIES_PIKACHU"]
            and self_by_slot[2]["species"] == sp["SPECIES_RILLABOOM"]
            and self_by_slot[3]["species"] == 0
        )
        check(
            "4. ITEM_LOST, ABILITY_REVEALED, GIMMICK_USED, eventSeq dedup, self filter, species==0 holes, multi-chunk SYNC_SELF",
            ev_ok,
            f"lastSeq={ev_data['lastEventSeq']} lost={s1['itemKnockedOrLost']} item={samp[1]['item']} "
            f"ab={samp[1]['ability']} tera={samp[1]['teraType']} gmask={s1['revealedGimmickMask']} "
            f"moves={s1['revealedMoves']}",
        )
    except Exception as exc:
        check("4. Events, dedup, holes, and multi-chunk SYNC_SELF", False, str(exc))

    # 5. Determinized sampling distribution, stats, and reveal invariants
    try:
        incin = sp["SPECIES_INCINEROAR"]
        fake_out = mv["MOVE_FAKE_OUT"]
        sample_cmds = [
            "FORMAT 1",
            "POOL_ID 65535",
            f"OPP 0 {incin} 50 {ty['TYPE_FIRE']} {ty['TYPE_DARK']} 0",
            f"OBS 1 2 0 0 {fake_out} 0 0",
        ] + [f"SAMPLE {seed}" for seed in range(1, 201)]
        sd = _run_belief_dump(cli_bin, assets_dir, sample_cmds)
        s0 = _slot_by_idx(sd, 0)
        expected_fb = _move_prob(s0, mv["MOVE_FLARE_BLITZ"])
        seen_moves: set[tuple[int, ...]] = set()
        fb_hits = 0
        stats_ok = True
        reveal_ok = True
        for sample in sd["samples"]:
            mon = sample["opp"][0]
            seen_moves.add(tuple(sorted(mon["moves"])))
            if mv["MOVE_FLARE_BLITZ"] in mon["moves"]:
                fb_hits += 1
            if fake_out not in mon["moves"] or mon["level"] != 50 or len(mon["stats"]) != 6:
                reveal_ok = False
            if any(st_val <= 0 for st_val in mon["stats"]) or mon["stats"][0] < 100:
                stats_ok = False
        # Observed frequency across 200 draws should track posterior permille within generous tolerance.
        obs_permille = fb_hits * 5
        dist_ok = (
            len(seen_moves) >= 3
            and 100 <= expected_fb <= 500
            and abs(obs_permille - expected_fb) <= 180
        )
        check(
            "5. Determinized sampling produces valid Lv50 stats, preserves reveals, and tracks posteriors",
            stats_ok and reveal_ok and dist_ok,
            f"unique_sets={len(seen_moves)} fb_obs={obs_permille}/1000 expected={expected_fb}/1000 "
            f"stats_ok={stats_ok} reveal_ok={reveal_ok}",
        )
    except Exception as exc:
        check("5. Determinized sampling invariants", False, str(exc))

    # 6. PoketopiaAiBattleLoadWeightsTsv & SetDefaultWeights across all 38 keys
    try:
        ws_path = assets_dir / "battle_weights_singles.tsv"
        wd_path = assets_dir / "battle_weights_doubles.tsv"
        exp_s = _parse_weights_tsv(ws_path)
        exp_d = _parse_weights_tsv(wd_path)

        def dump_weights(extra_args: list[str]) -> subprocess.CompletedProcess:
            return subprocess.run(
                [str(cli_bin), "--assets", str(assets_dir)] + extra_args,
                text=True,
                capture_output=True,
                check=False,
            )

        p_def_s = dump_weights(["--weights-dump", "default-singles"])
        p_def_d = dump_weights(["--weights-dump", "default-doubles"])
        p_tsv_s = dump_weights(["--weights-dump", str(ws_path)])
        p_tsv_d = dump_weights(["--weights-dump", str(wd_path)])
        p_miss = dump_weights(["--weights-dump", str(assets_dir / "does_not_exist.tsv")])

        def_s = json.loads(p_def_s.stdout) if p_def_s.returncode == 0 else {}
        def_d = json.loads(p_def_d.stdout) if p_def_d.returncode == 0 else {}
        tsv_s = json.loads(p_tsv_s.stdout) if p_tsv_s.returncode == 0 else {}
        tsv_d = json.loads(p_tsv_d.stdout) if p_tsv_d.returncode == 0 else {}

        with tempfile.NamedTemporaryFile("w", suffix=".tsv", delete=False, encoding="utf-8") as tf:
            tf.write("ko_value\t999\n")
            trunc_path = Path(tf.name)
        try:
            p_trunc = dump_weights(["--weights-dump", str(trunc_path)])
        finally:
            trunc_path.unlink(missing_ok=True)

        w_ok = (
            p_def_s.returncode == 0 and def_s == exp_s
            and p_def_d.returncode == 0 and def_d == exp_d
            and p_tsv_s.returncode == 0 and tsv_s == exp_s
            and p_tsv_d.returncode == 0 and tsv_d == exp_d
            and p_miss.returncode != 0
            and p_trunc.returncode != 0
        )
        check(
            "6. LoadWeightsTsv and SetDefaultWeights match all 38 Singles/Doubles keys and reject bad files",
            w_ok,
            f"def_s={def_s == exp_s} def_d={def_d == exp_d} tsv_s={tsv_s == exp_s} "
            f"tsv_d={tsv_d == exp_d} miss_rc={p_miss.returncode} trunc_rc={p_trunc.returncode}",
        )
    except Exception as exc:
        check("6. Weights loader and defaults", False, str(exc))

    # 7 & 8. C API regressions: unloaded non-NULL bdb safety & missing Layer 3 species fallback
    try:
        pikachu = sp["SPECIES_PIKACHU"]
        bulbasaur = sp["SPECIES_BULBASAUR"]
        static_ab = ab["ABILITY_STATIC"]
        lightning_ab = ab["ABILITY_LIGHTNING_ROD"]
        tbolt = mv["MOVE_THUNDERBOLT"]
        protect = mv["MOVE_PROTECT"]
        t_elec = ty["TYPE_ELECTRIC"]

        reg_src = f"""
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char** argv) {{
    if (argc < 3) return 2;
    const char* fullAssets = argv[1];
    const char* minimalAssets = argv[2];

    /* Regression 7: unloaded zero-initialized bdb must not NULL-deref on SessionObserve. */
    struct PoketopiaAiBattleDatabase unloaded;
    memset(&unloaded, 0, sizeof(unloaded));
    struct PoketopiaAiBattleInitReq req;
    memset(&req, 0, sizeof(req));
    req.format = POKE_AI_FORMAT_DOUBLES;
    req.actingSide = 1u;
    req.oppCount = 1u;
    req.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    req.oppSpecies[0] = {pikachu}u;
    req.oppLevel[0] = 50u;
    req.oppType1[0] = {t_elec}u;
    req.oppType2[0] = {t_elec}u;

    struct PoketopiaAiBattleSession sess;
    PoketopiaAiBattleSessionInit(&sess, &unloaded, &req);
    int unloaded_db_null = (sess.db == NULL);

    struct PoketopiaAiBattleObsEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.eventSeq = 1u;
    ev.eventType = POKE_AIB_EVT_MOVE_USED;
    ev.battler = 0u;
    ev.partySlot = 0u;
    ev.arg0 = {protect}u;
    PoketopiaAiBattleSessionObserve(&sess, &ev);

    ev.eventSeq = 2u;
    ev.eventType = POKE_AIB_EVT_ABILITY_REVEALED;
    ev.arg0 = {static_ab}u;
    PoketopiaAiBattleSessionObserve(&sess, &ev);

    uint32_t rng = 7u;
    struct PoketopiaSimOppMon sampled[POKE_AIB_MAX_PARTY];
    PoketopiaAiBattleBuildDeterminizedSample(&sess, &unloaded, &rng, sampled);

    int unloaded_sum = 0;
    for (uint8_t i = 0; i < sess.opp[0].hypCount; ++i) {{
        unloaded_sum += sess.opp[0].hyps[i].posteriorPermille;
    }}
    int reg7_ok = unloaded_db_null
        && sess.opp[0].hypCount >= 1u
        && unloaded_sum == 1000
        && sampled[0].species == {pikachu}u
        && sampled[0].ability == {static_ab}u
        && sampled[0].moves[0] == {protect}u;

    /* Regression 8: species missing from Layer 1/2/3 still gets 1 hypothesis summing to 1000. */
    struct PoketopiaAiDatabase baseDb;
    if (!PoketopiaAiDbInit(&baseDb, fullAssets, true)) return 3;
    struct PoketopiaAiBattleDatabase minDb;
    if (!PoketopiaAiBattleDbInit(&minDb, &baseDb, minimalAssets)) {{
        PoketopiaAiDbDeinit(&baseDb);
        return 4;
    }}
    struct PoketopiaAiBattleSession sess2;
    PoketopiaAiBattleSessionInit(&sess2, &minDb, &req);
    int miss_sum = 0;
    for (uint8_t i = 0; i < sess2.opp[0].hypCount; ++i) {{
        miss_sum += sess2.opp[0].hyps[i].posteriorPermille;
    }}
    uint16_t miss_ab = sess2.opp[0].hypCount > 0 ? sess2.opp[0].hyps[0].ability : 0u;
    int reg8_ok = sess2.opp[0].hypCount == 1u
        && miss_sum == 1000
        && (miss_ab == {static_ab}u || miss_ab == {lightning_ab}u)
        && sess2.opp[0].hyps[0].moves[0] == 0u;

    PoketopiaAiBattleDbDeinit(&minDb);
    PoketopiaAiDbDeinit(&baseDb);

    printf("{{\\"reg7\\":%s,\\"unloadedDbNull\\":%d,\\"unloadedHyps\\":%u,\\"unloadedSum\\":%d,"
           "\\"reg8\\":%s,\\"missHyps\\":%u,\\"missSum\\":%d,\\"missAb\\":%u}}\\n",
           reg7_ok ? "true" : "false", unloaded_db_null, sess.opp[0].hypCount, unloaded_sum,
           reg8_ok ? "true" : "false", sess2.opp[0].hypCount, miss_sum, miss_ab);
    return (reg7_ok && reg8_ok) ? 0 : 1;
}}
"""
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            reg_c = td_path / "reg_belief.c"
            reg_bin = td_path / "reg_belief"
            min_assets = td_path / "min_assets"
            min_assets.mkdir()
            # Minimal Layer 3 containing only Bulbasaur (no Pikachu, no Layer 1/2 files).
            (min_assets / "ai_battle_species_builds.tsv").write_text(
                f"{SPECIES_BUILDS_HEADER}\n"
                f"{bulbasaur}\t2\t{ab['ABILITY_OVERGROW']}\t0\t11\t{tbolt}\t{protect}\t0\t0\t{tbolt},{protect}\n",
                encoding="utf-8",
            )
            reg_c.write_text(reg_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(reg_c),
                    "-o", str(reg_bin),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("7. Compile unloaded-DB & missing-Layer-3 regression harness", False, comp.stderr)
            else:
                run_reg = subprocess.run(
                    [str(reg_bin), str(assets_dir), str(min_assets)],
                    text=True, capture_output=True, check=False,
                )
                if run_reg.stdout.strip().startswith("{"):
                    rdata = json.loads(run_reg.stdout)
                    check(
                        "7. Unloaded non-NULL bdb sets sess->db=NULL and safely handles SessionObserve",
                        bool(rdata["reg7"]),
                        f"rc={run_reg.returncode} db_null={rdata['unloadedDbNull']} "
                        f"hyps={rdata['unloadedHyps']} sum={rdata['unloadedSum']}",
                    )
                    check(
                        "8. Species missing from Layer 1/2/3 gets defensive hypothesis (hypCount=1, sum=1000)",
                        bool(rdata["reg8"]),
                        f"rc={run_reg.returncode} hyps={rdata['missHyps']} "
                        f"sum={rdata['missSum']} ability={rdata['missAb']}",
                    )
                else:
                    check(
                        "7. Unloaded non-NULL bdb safety (no crash/NULL deref)",
                        False,
                        f"rc={run_reg.returncode} stdout={run_reg.stdout!r} stderr={run_reg.stderr!r}",
                    )
                    check(
                        "8. Missing Layer 3 species fallback",
                        False,
                        "blocked by regression harness crash",
                    )
    except Exception as exc:
        check("7/8. Unloaded-DB and missing-Layer-3 regressions", False, str(exc))

    # 9. Mode-aware Layer 1 (pool_id, slot_id) overlay superseding (Articuno Doubles overlay pool).
    try:
        articuno = sp["SPECIES_ARTICUNO"]
        pressure = ab["ABILITY_PRESSURE"]
        snow_warn = ab["ABILITY_SNOW_WARNING"]
        blizzard = mv["MOVE_BLIZZARD"]
        freeze_dry = mv["MOVE_FREEZE_DRY"]
        tailwind = mv["MOVE_TAILWIND"]
        chilly = mv["MOVE_CHILLY_RECEPTION"]
        moonblast = mv["MOVE_MOONBLAST"]
        protect = mv["MOVE_PROTECT"]
        base_set_moves = sorted([blizzard, freeze_dry, tailwind, protect])

        art_pool_id = 358
        for ln in (assets_dir / "ai_battle_npc_sets.tsv").read_text(encoding="utf-8").splitlines():
            if not ln or ln.startswith("#") or ln.startswith("species_id"):
                continue
            cols = ln.split("\t")
            if int(cols[0]) == articuno and int(cols[2]) == 2 and int(cols[15]) == 0x12:
                art_pool_id = int(cols[1])
                break

        art_ov = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                f"POOL_ID {art_pool_id}",
                f"OPP 0 {articuno} 50 {ty['TYPE_ICE']} {ty['TYPE_FLYING']} 0",
            ],
            mode_mask="0x12",
        )
        as0 = _slot_by_idx(art_ov, 0)
        p_sw_ov = _ability_prob(as0, snow_warn)
        p_ch_ov = _move_prob(as0, chilly)
        p_mb_ov = _move_prob(as0, moonblast)
        base_row_leaked = any(
            h["ability"] == pressure and sorted(h["moves"]) == base_set_moves
            for h in as0["hypotheses"]
        )

        art_van = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                f"POOL_ID {art_pool_id}",
                f"OPP 0 {articuno} 50 {ty['TYPE_ICE']} {ty['TYPE_FLYING']} 0",
            ],
            mode_mask="0x40",
        )
        vs0 = _slot_by_idx(art_van, 0)
        p_pr_van = _ability_prob(vs0, pressure)
        p_sw_van = _ability_prob(vs0, snow_warn)
        p_ch_van = _move_prob(vs0, chilly)

        ov_map = as0["hypotheses"][0]
        ov_set_moves = sorted([blizzard, protect, moonblast, chilly])
        ov_ok = (
            art_ov.get("balanceModeMask") == 0x12
            and as0["posteriorSum"] == 1000
            and ov_map["ability"] == snow_warn
            and sorted(ov_map["moves"]) == ov_set_moves
            and p_sw_ov >= 950
            and p_ch_ov >= 500
            and p_mb_ov >= 350
            and not base_row_leaked
            and art_van.get("balanceModeMask") == 0x40
            and vs0["posteriorSum"] == 1000
            and p_pr_van == 1000
            and p_sw_van == 0
            and p_ch_van == 0
        )
        check(
            "9. Layer 1 overlay superseding selects Snow Warning+Chilly Reception under 0x12 without base dilution",
            ov_ok,
            f"0x12(sw={p_sw_ov} ch={p_ch_ov} mb={p_mb_ov} leaked={base_row_leaked}) "
            f"0x40(pr={p_pr_van} sw={p_sw_van} ch={p_ch_van})",
        )
    except Exception as exc:
        check("9. Layer 1 overlay superseding", False, str(exc))

    # 10. Layer 2 mode-gated passive and balance combos.
    try:
        sunkern = sp["SPECIES_SUNKERN"]
        venusaur = sp["SPECIES_VENUSAUR"]
        raticate = sp["SPECIES_RATICATE"]
        strong_jaw = ab["ABILITY_STRONG_JAW"]
        after_you = mv["MOVE_AFTER_YOU"]
        espeed = mv["MOVE_EXTREME_SPEED"]
        close_combat = mv["MOVE_CLOSE_COMBAT"]

        sk_on = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {sunkern} 50 {ty['TYPE_GRASS']} {ty['TYPE_GRASS']} 0",
                f"OPP 1 {venusaur} 50 {ty['TYPE_GRASS']} {ty['TYPE_POISON']} 0",
            ],
            mode_mask="0x20",
        )
        sk_off = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {sunkern} 50 {ty['TYPE_GRASS']} {ty['TYPE_GRASS']} 0",
                f"OPP 1 {venusaur} 50 {ty['TYPE_GRASS']} {ty['TYPE_POISON']} 0",
            ],
            mode_mask="0x40",
        )
        ay_on = _move_prob(_slot_by_idx(sk_on, 0), after_you)
        ay_off = _move_prob(_slot_by_idx(sk_off, 0), after_you)
        wb_on = _move_prob(_slot_by_idx(sk_on, 1), mv["MOVE_WEATHER_BALL"])
        wb_off = _move_prob(_slot_by_idx(sk_off, 1), mv["MOVE_WEATHER_BALL"])

        rat_on = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {raticate} 50 {ty['TYPE_NORMAL']} {ty['TYPE_NORMAL']} 0",
            ],
            mode_mask="0x13",
        )
        rat_half = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {raticate} 50 {ty['TYPE_NORMAL']} {ty['TYPE_NORMAL']} 0",
            ],
            mode_mask="0x03",
        )
        rat_off = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {raticate} 50 {ty['TYPE_NORMAL']} {ty['TYPE_NORMAL']} 0",
            ],
            mode_mask="0x40",
        )
        rat_sj_on = _ability_prob(_slot_by_idx(rat_on, 0), strong_jaw)
        rat_es_on = _move_prob(_slot_by_idx(rat_on, 0), espeed)
        rat_cc_on = _move_prob(_slot_by_idx(rat_on, 0), close_combat)
        rat_es_half = _move_prob(_slot_by_idx(rat_half, 0), espeed)
        rat_es_off = _move_prob(_slot_by_idx(rat_off, 0), espeed)
        rat_sj_off = _ability_prob(_slot_by_idx(rat_off, 0), strong_jaw)

        l2_ok = (
            ay_on >= 600
            and ay_off == 0
            and wb_on >= 600
            and wb_off < wb_on - 300
            and rat_sj_on >= 600
            and rat_es_on >= 600
            and rat_cc_on >= 600
            and rat_es_half == 0
            and rat_es_off == 0
            and rat_sj_off == 0
        )
        check(
            "10. Layer 2 mode-gated passive and balance combos activate only when reqModeMask matches",
            l2_ok,
            f"sunkern_ay(on={ay_on},off={ay_off}) venu_wb(on={wb_on},off={wb_off}) "
            f"rat_0x13(sj={rat_sj_on},es={rat_es_on},cc={rat_cc_on}) "
            f"rat_0x03(es={rat_es_half}) rat_0x40(sj={rat_sj_off},es={rat_es_off})",
        )
    except Exception as exc:
        check("10. Layer 2 mode-gated combos", False, str(exc))

    # 11. Layer 3 balanced species stats/types/abilities and bonus_moves fallback.
    try:
        ledian = sp["SPECIES_LEDIAN"]
        bulba = sp["SPECIES_BULBASAUR"]
        t_bug, t_fight, t_fly = ty["TYPE_BUG"], ty["TYPE_FIGHTING"], ty["TYPE_FLYING"]
        earth_power = mv["MOVE_EARTH_POWER"]
        calm_mind = mv["MOVE_CALM_MIND"]
        close_combat = mv["MOVE_CLOSE_COMBAT"]
        meteor_mash = mv["MOVE_METEOR_MASH"]
        swarm_ab = ab["ABILITY_SWARM"]
        iron_fist = ab["ABILITY_IRON_FIST"]
        early_bird = ab["ABILITY_EARLY_BIRD"]
        tinted_lens = ab["ABILITY_TINTED_LENS"]
        bal_led_abs = {iron_fist, early_bird, tinted_lens}

        # Public types passed as 0 0 so fallback resolves species types from balanceModeMask.
        led_on = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {ledian} 50 0 0 0",
                "SAMPLE 11",
            ],
            mode_mask="0x13",
        )
        led_ood_on = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {ledian} 50 0 0 0",
                f"OBS 1 2 0 0 {mv['MOVE_TACKLE']} 0 0",
            ],
            mode_mask="0x13",
        )
        led_off = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {ledian} 50 0 0 0",
                f"OBS 1 2 0 0 {mv['MOVE_TACKLE']} 0 0",
                "SAMPLE 11",
            ],
            mode_mask="0x40",
        )
        ls_on = _slot_by_idx(led_on, 0)
        ls_ood_on = _slot_by_idx(led_ood_on, 0)
        ls_off = _slot_by_idx(led_off, 0)
        led_samp_on = led_on["samples"][0]["opp"][0]
        led_samp_off = led_off["samples"][0]["opp"][0]

        led_bonus_in_ood = {
            m for h in ls_ood_on["hypotheses"] for m in h["moves"]
        } & {close_combat, meteor_mash}
        led_bonus_in_off = {
            m for h in ls_off["hypotheses"] for m in h["moves"]
        } & {close_combat, meteor_mash}

        bulba_on = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {bulba} 50 0 0 0",
                f"OBS 1 2 0 0 {mv['MOVE_TACKLE']} 0 0",
            ],
            mode_mask="0x13",
        )
        bulba_off = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {bulba} 50 0 0 0",
                f"OBS 1 2 0 0 {mv['MOVE_TACKLE']} 0 0",
            ],
            mode_mask="0x40",
        )
        bs_on = _slot_by_idx(bulba_on, 0)
        bs_off = _slot_by_idx(bulba_off, 0)
        bulba_bonus_on = {m for h in bs_on["hypotheses"] for m in h["moves"]} & {earth_power, calm_mind}
        bulba_bonus_off = {m for h in bs_off["hypotheses"] for m in h["moves"]} & {earth_power, calm_mind}

        l3_ok = (
            ls_on.get("effTypes") == [t_bug, t_fight]
            and ls_on.get("effStats") == [60, 82, 55, 55, 110, 98]
            and led_samp_on["type1"] == t_bug
            and led_samp_on["type2"] == t_fight
            and led_samp_on["ability"] in bal_led_abs
            and led_samp_on["ability"] != swarm_ab
            and led_samp_on["stats"][1] > led_samp_off["stats"][1]
            and led_samp_on["stats"][5] > led_samp_off["stats"][5]
            and ls_off.get("effTypes") == [t_bug, t_fly]
            and ls_off.get("effStats") == [55, 35, 50, 55, 110, 85]
            and led_samp_off["type1"] == t_bug
            and led_samp_off["type2"] == t_fly
            and bool(led_bonus_in_ood)
            and not led_bonus_in_off
            and bs_on.get("effStats") == [52, 55, 54, 74, 70, 53]
            and bs_off.get("effStats") == [45, 49, 49, 65, 65, 45]
            and bool(bulba_bonus_on)
            and not bulba_bonus_off
        )
        check(
            "11. Layer 3 fallback uses balanced stats/types/abilities and bonus moves only under 0x13",
            l3_ok,
            f"led_on(types={ls_on.get('effTypes')} stats={ls_on.get('effStats')} ab={led_samp_on['ability']} "
            f"atk={led_samp_on['stats'][1]} bonus={sorted(led_bonus_in_ood)}) "
            f"led_off(types={ls_off.get('effTypes')} stats={ls_off.get('effStats')} atk={led_samp_off['stats'][1]} "
            f"bonus={sorted(led_bonus_in_off)}) bulba_bonus(on={sorted(bulba_bonus_on)},off={sorted(bulba_bonus_off)})",
        )
    except Exception as exc:
        check("11. Layer 3 balanced metadata and bonus moves", False, str(exc))

    # 12. Passive Bayesian prior, sampling, reveal locking, dup suppression, and transformedFlag guard.
    try:
        sunkern = sp["SPECIES_SUNKERN"]
        drought = ab["ABILITY_DROUGHT"]
        chloro = ab["ABILITY_CHLOROPHYLL"]
        protect = mv["MOVE_PROTECT"]
        tackle = mv["MOVE_TACKLE"]
        t_grass = ty["TYPE_GRASS"]

        pas_prior = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {sunkern} 50 {t_grass} {t_grass} 0",
            ] + [f"SAMPLE {s}" for s in range(1, 201)],
            mode_mask="0x20",
        )
        ps_pr = _slot_by_idx(pas_prior, 0)
        drought_hits = sum(1 for sm in pas_prior["samples"] if sm["opp"][0].get("sampledPassive") == drought)
        drought_perm = drought_hits * 5

        pas_locked = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {sunkern} 50 {t_grass} {t_grass} 0",
                f"OBS 1 3 0 0 {drought} 0 0 1",
            ] + [f"SAMPLE {s}" for s in range(1, 41)],
            mode_mask="0x20",
        )
        ps_lk = _slot_by_idx(pas_locked, 0)
        lk_all_drought = all(sm["opp"][0].get("sampledPassive") == drought for sm in pas_locked["samples"])

        pas_off = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 65535",
                f"OPP 0 {sunkern} 50 {t_grass} {t_grass} 0",
                f"OBS 1 3 0 0 {drought} 0 0 1",
            ] + [f"SAMPLE {s}" for s in range(1, 41)],
            mode_mask="0x40",
        )
        ps_off = _slot_by_idx(pas_off, 0)
        off_all_zero = all(sm["opp"][0].get("sampledPassive", -1) == 0 for sm in pas_off["samples"])

        pas_cli_ok = (
            ps_pr.get("passivePriorPermille") == 750
            and ps_pr["revealedPassiveAbility"] == 0
            and 550 <= drought_perm <= 920
            and ps_lk.get("passivePriorPermille") == 1000
            and ps_lk["revealedPassiveAbility"] == drought
            and ps_lk["revealedAbility"] == 0
            and lk_all_drought
            and ps_off.get("passivePriorPermille") == 0
            and ps_off["revealedPassiveAbility"] == 0
            and off_all_zero
        )
        check(
            "12a. Passive Bayesian prior (750), 75/25 sampling, reveal lock (1000), and PASSIVE-off zeroing",
            pas_cli_ok,
            f"prior={ps_pr.get('passivePriorPermille')} obs={drought_perm}/1000 "
            f"locked={ps_lk.get('passivePriorPermille')}/{ps_lk['revealedPassiveAbility']}/all={lk_all_drought} "
            f"off={ps_off.get('passivePriorPermille')}/{ps_off['revealedPassiveAbility']}/zero={off_all_zero}",
        )

        # 12b: Duplicate-suppression hypothesis elimination & transformedFlag World-0 packet guard.
        pas_c_src = f"""
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <mgba/internal/gba/poketopia_ext.h>
#include <stdio.h>
#include <string.h>

static void WriteLE16(uint8_t* p, uint16_t v) {{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}}

int main(int argc, char** argv) {{
    if (argc < 3) return 2;
    struct PoketopiaAiDatabase baseDb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 3;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[2])) {{
        PoketopiaAiDbDeinit(&baseDb);
        return 4;
    }}

    struct PoketopiaAiBattleInitReq req;
    memset(&req, 0, sizeof(req));
    req.format = POKE_AI_FORMAT_SINGLES;
    req.actingSide = 1u;
    req.oppCount = 1u;
    req.balanceModeMask = POKE_AI_BALANCE_MASK_PASSIVE;
    req.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    req.oppSpecies[0] = {sunkern}u;
    req.oppLevel[0] = 50u;
    req.oppType1[0] = {t_grass}u;
    req.oppType2[0] = {t_grass}u;

    struct PoketopiaAiBattleSession sess;
    PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
    int init_prior = sess.opp[0].passivePriorPermille;

    /* World 0 before reveal assigns public species passive (Drought) because prior >= 500. */
    uint8_t pkt[sizeof(struct PoketopiaAiBattlePacket)];
    memset(pkt, 0, sizeof(pkt));
    uint8_t* tp = pkt + 0x010u;
    WriteLE16(tp + 0x00u, 1u); /* turn 1 */
    tp[0x05u] = 0x01u;         /* active pos 0 (opp) */
    uint8_t* ap = tp + 0x18u;
    WriteLE16(ap + 0x00u, {sunkern}u);
    ap[0x23u] = 0u; /* partySlot 0 */

    struct PoketopiaAiBattleThinkReq treq;
    PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &treq);
    int w0_unrev = treq.baseState.party[1][0].passiveAbility;

    /* Untransformed active packet with ab=Drought, passive_or_0=0 must suppress pre-filled passive Drought. */
    WriteLE16(ap + 0x02u, {drought}u);
    WriteLE16(ap + 0x06u, 0u);
    ap[0x2Cu] = 0u;
    PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &treq);
    int w0_dup_ov = treq.baseState.party[1][0].passiveAbility;

    /* Transformed active battler with passive_or_0=Chlorophyll must NOT corrupt persistent opp[0]. */
    WriteLE16(ap + 0x00u, {sp['SPECIES_VENUSAUR']}u);
    WriteLE16(ap + 0x02u, {ab['ABILITY_OVERGROW']}u);
    WriteLE16(ap + 0x06u, {chloro}u);
    ap[0x2Cu] = 1u; /* transformedFlag = 1 */
    PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &treq);
    PoketopiaAiBattleSessionRecordThinkState(&sess, (const struct PoketopiaAiBattlePacket*)pkt);
    int w0_trans = treq.baseState.party[1][0].passiveAbility;
    int sess_uncorrupted = (sess.opp[0].revealedPassiveAbility == 0u
        && sess.opp[0].revealedAbility == 0u
        && sess.opp[0].passivePriorPermille == 750u);

    /* Reveal passive Drought: h0 (normal ability Drought) must be eliminated, h1 (Chlorophyll) -> 1000. */
    struct PoketopiaAiBattleObsEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.eventSeq = 1u;
    ev.eventType = POKE_AIB_EVT_ABILITY_REVEALED;
    ev.battler = 0u;
    ev.partySlot = 0u;
    ev.flags = POKE_AIB_EVT_FLAG_PASSIVE;
    ev.arg0 = {drought}u;
    PoketopiaAiBattleSessionObserve(&sess, &ev);

    int dup_perm = 0;
    int valid_perm = 0;
    int total_perm = 0;
    for (uint8_t i = 0; i < sess.opp[0].hypCount; ++i) {{
        uint16_t p = sess.opp[0].hyps[i].posteriorPermille;
        total_perm += p;
        if (sess.opp[0].hyps[i].ability == {drought}u) dup_perm += p;
        if (sess.opp[0].hyps[i].ability == {chloro}u) valid_perm += p;
    }}

    /* PASSIVE OFF must yield passiveAbility == 0 even if packet sends passive_or_0. */
    req.balanceModeMask = POKE_AI_BALANCE_MASK_CHAMPIONS;
    struct PoketopiaAiBattleSession sessOff;
    PoketopiaAiBattleSessionInit(&sessOff, &bdb, &req);
    PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sessOff, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &treq);
    int w0_off = treq.baseState.party[1][0].passiveAbility;

    int ok = (init_prior == 750
        && w0_unrev == {drought}
        && w0_dup_ov == 0
        && w0_trans == {chloro}
        && sess_uncorrupted
        && sess.opp[0].revealedPassiveAbility == {drought}u
        && sess.opp[0].revealedAbility == 0u
        && sess.opp[0].passivePriorPermille == 1000u
        && dup_perm == 0
        && valid_perm == 1000
        && total_perm == 1000
        && w0_off == 0
        && sessOff.opp[0].passivePriorPermille == 0u);
    printf("{{\\"ok\\":%s,\\"initPrior\\":%d,\\"w0Unrev\\":%d,\\"w0DupOv\\":%d,\\"w0Trans\\":%d,\\"uncorrupt\\":%d,"
           "\\"dupPerm\\":%d,\\"validPerm\\":%d,\\"totalPerm\\":%d,\\"w0Off\\":%d}}\\n",
           ok ? "true" : "false", init_prior, w0_unrev, w0_dup_ov, w0_trans, sess_uncorrupted,
           dup_perm, valid_perm, total_perm, w0_off);
    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return ok ? 0 : 1;
}}
"""
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            syn = td_path / "syn_assets"
            syn.mkdir()
            (syn / "ai_battle_species_builds.tsv").write_text(
                f"{SPECIES_BUILDS_HEADER}\n"
                f"{sunkern}\t1\t{chloro}\t0\t{t_grass}\t{protect}\t{tackle}\t0\t0\t{protect},{tackle}\n",
                encoding="utf-8",
            )
            (syn / "ai_battle_npc_sets.tsv").write_text(
                f"{NPC_SETS_HEADER}\n"
                f"{sunkern}\t1\t1\t{drought}\t0\t0\t{t_grass}\t0\t{protect}\t{tackle}\t0\t0\t0\t100\t0\t0\t0\t2\n"
                f"{sunkern}\t2\t1\t{chloro}\t0\t0\t{t_grass}\t0\t{protect}\t{tackle}\t0\t0\t0\t100\t0\t0\t0\t2\n",
                encoding="utf-8",
            )
            c_file = td_path / "pas_reg.c"
            c_bin = td_path / "pas_reg"
            c_file.write_text(pas_c_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(c_file),
                    "-o", str(c_bin),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("12b. Passive dup-suppression & transformedFlag packet guard", False, comp.stderr)
            else:
                rr = subprocess.run([str(c_bin), str(assets_dir), str(syn)], text=True, capture_output=True, check=False)
                check(
                    "12b. Passive dup-suppression eliminates matching normal ability and transformedFlag stays transient",
                    rr.returncode == 0,
                    rr.stdout.strip() or rr.stderr.strip(),
                )

            # 12c: White-box PIMC test for passive-only uncertainty (hypCount==1) & reveal-suppressed zeroing.
            syn1 = td_path / "syn_single"
            syn1.mkdir()
            (syn1 / "ai_battle_species_builds.tsv").write_text(
                f"{SPECIES_BUILDS_HEADER}\n"
                f"{sunkern}\t1\t{chloro}\t0\t{t_grass}\t{protect}\t{tackle}\t0\t0\t{protect},{tackle}\n",
                encoding="utf-8",
            )
            pimc_src = f"""
#include "poketopia_ai_battle.c"
#include <mgba/internal/gba/poketopia_ext.h>
#include <stdio.h>

static void TestWriteLE16(uint8_t* p, uint16_t v) {{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}}

int main(int argc, char** argv) {{
    if (argc < 3) return 2;
    struct PoketopiaAiDatabase baseDb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 3;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[2])) {{
        PoketopiaAiDbDeinit(&baseDb);
        return 4;
    }}

    struct PoketopiaAiBattleInitReq req;
    memset(&req, 0, sizeof(req));
    req.format = POKE_AI_FORMAT_SINGLES;
    req.actingSide = 1u;
    req.oppCount = 1u;
    req.balanceModeMask = POKE_AI_BALANCE_MASK_PASSIVE;
    req.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    req.oppSpecies[0] = {sunkern}u;
    req.oppLevel[0] = 50u;
    req.oppType1[0] = {t_grass}u;
    req.oppType2[0] = {t_grass}u;

    struct PoketopiaAiBattleSession sess;
    PoketopiaAiBattleSessionInit(&sess, &bdb, &req);

    uint8_t pkt[sizeof(struct PoketopiaAiBattlePacket)];
    memset(pkt, 0, sizeof(pkt));
    uint8_t* tp = pkt + 0x010u;
    TestWriteLE16(tp + 0x00u, 1u);
    tp[0x05u] = 0x01u;
    uint8_t* ap = tp + 0x18u;
    TestWriteLE16(ap + 0x00u, {sunkern}u);
    ap[0x23u] = 0u;

    struct PoketopiaAiBattleThinkReq treq;
    PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &treq);

    int maxWorldsUnrev = 0;
    int sawActive = 0;
    int sawInactive = 0;
    for (uint32_t seed = 1u; seed <= 12u; ++seed) {{
        treq.searchSeed = seed;
        struct SearchPimcWorld worlds[SEARCH_MAX_PIMC_WORLDS];
        uint8_t wc = SearchBuildPimcWorlds(&bdb, &sess, &treq, 1000u, worlds);
        if ((int) wc > maxWorldsUnrev) maxWorldsUnrev = (int) wc;
        for (uint8_t w = 1u; w < wc; ++w) {{
            uint16_t p = worlds[w].st.party[1][0].passiveAbility;
            if (p == {drought}u) sawActive = 1;
            else if (p == 0u) sawInactive = 1;
        }}
    }}

    /* Reveal normal ability == species passive (Drought): passivePriorPermille must zero & collapse to 1 world. */
    struct PoketopiaAiBattleObsEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.eventSeq = 1u;
    ev.eventType = POKE_AIB_EVT_ABILITY_REVEALED;
    ev.battler = 0u;
    ev.partySlot = 0u;
    ev.arg0 = {drought}u;
    PoketopiaAiBattleSessionObserve(&sess, &ev);

    struct SearchPimcWorld worldsAfter[SEARCH_MAX_PIMC_WORLDS];
    uint8_t wcAfter = SearchBuildPimcWorlds(&bdb, &sess, &treq, 1000u, worldsAfter);

    int ok = (sess.opp[0].hypCount == 1u
        && maxWorldsUnrev > 1
        && sawActive
        && sawInactive
        && sess.opp[0].passivePriorPermille == 0u
        && wcAfter == 1u);
    printf("{{\\"ok\\":%s,\\"hypCount\\":%u,\\"maxWorldsUnrev\\":%d,\\"sawActive\\":%d,\\"sawInactive\\":%d,"
           "\\"priorAfter\\":%u,\\"wcAfter\\":%u}}\\n",
           ok ? "true" : "false", sess.opp[0].hypCount, maxWorldsUnrev, sawActive, sawInactive,
           sess.opp[0].passivePriorPermille, wcAfter);
    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return ok ? 0 : 1;
}}
"""
            pimc_file = td_path / "pimc_pas.c"
            pimc_bin = td_path / "pimc_pas"
            pimc_file.write_text(pimc_src, encoding="utf-8")
            comp2 = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    f"-I{mgba_root / 'src' / 'gba'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(pimc_file),
                    "-o", str(pimc_bin),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp2.returncode != 0:
                check("12c. PIMC passive-only uncertainty & reveal-suppressed collapse", False, comp2.stderr)
            else:
                rr2 = subprocess.run([str(pimc_bin), str(assets_dir), str(syn1)], text=True, capture_output=True, check=False)
                check(
                    "12c. SearchBuildPimcWorlds samples passive-only uncertainty (hypCount==1) and collapses when suppressed",
                    rr2.returncode == 0,
                    rr2.stdout.strip() or rr2.stderr.strip(),
                )
    except Exception as exc:
        check("12. Passive Bayesian prior and reveal locking", False, str(exc))

    # 13. Multi-set Layer 1 EV/nature/tera separation and unknown-pool (poolId=0) weighting.
    try:
        xerneas = sp["SPECIES_XERNEAS"]
        incin = sp["SPECIES_INCINEROAR"]
        power_herb = it["ITEM_POWER_HERB"]
        sitrus = it["ITEM_SITRUS_BERRY"]
        geomancy = mv["MOVE_GEOMANCY"]

        xern = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 0",
                f"OPP 0 {xerneas} 50 {ty['TYPE_FAIRY']} {ty['TYPE_FAIRY']} 0",
            ],
        )
        xs0 = _slot_by_idx(xern, 0)
        xern_geo_hyps = [
            h for h in xs0["hypotheses"]
            if h["item"] == power_herb and geomancy in h["moves"]
        ]
        xern_geo_prob = sum(h["posteriorPermille"] for h in xern_geo_hyps)
        xern_distinct_variants = len({
            (h["nature"], h["evPreset"], h["teraType"]) for h in xern_geo_hyps
        })

        incin_p0 = _run_belief_dump(
            cli_bin,
            assets_dir,
            [
                "FORMAT 1",
                "POOL_ID 0",
                f"OPP 0 {incin} 50 {ty['TYPE_FIRE']} {ty['TYPE_DARK']} 0",
            ],
        )
        is0 = _slot_by_idx(incin_p0, 0)
        non_sitrus_prob = sum(
            h["posteriorPermille"] for h in is0["hypotheses"] if h["item"] != sitrus
        )

        var_ok = (
            xs0["posteriorSum"] == 1000
            and xern_distinct_variants >= 3
            and xern_geo_prob >= 750
            and is0["posteriorSum"] == 1000
            and non_sitrus_prob >= 120
        )
        check(
            "13. Multi-set Layer 1 preserves distinct EV/nature/tera variants and non-Layer-2 prior mass (poolId=0)",
            var_ok,
            f"xern_variants={xern_distinct_variants} xern_geo={xern_geo_prob} "
            f"incin_non_sitrus={non_sitrus_prob}",
        )
    except Exception as exc:
        check("13. Multi-set Layer 1 variant separation & poolId=0 prior", False, str(exc))

    # 14. Slice 1: Regulation-aware rule_bucket prior weighting separates Tera, 4-Gimmick, and Inverse pools.
    try:
        with tempfile.TemporaryDirectory() as td:
            syn_dir = Path(td)
            for src_f in assets_dir.glob("*.tsv"):
                if src_f.name not in ("ai_battle_npc_sets.tsv", "ai_battle_archetypes.tsv"):
                    shutil.copy2(src_f, syn_dir / src_f.name)
            mamo = sp["SPECIES_MAMOSWINE"]
            ab_tf = ab["ABILITY_THICK_FAT"]
            it_sash = it["ITEM_FOCUS_SASH"]
            it_wp = it["ITEM_WEAKNESS_POLICY"]
            it_lo = it["ITEM_LIFE_ORB"]
            m_eq = mv["MOVE_EARTHQUAKE"]
            m_peck = mv["MOVE_PECK"]
            m_shard = mv["MOVE_ICE_SHARD"]
            m_crash = mv["MOVE_ICICLE_CRASH"]
            t_ice = ty["TYPE_ICE"]
            t_grd = ty["TYPE_GROUND"]
            (syn_dir / "ai_battle_npc_sets.tsv").write_text(
                f"{NPC_SETS_HEADER}\n"
                f"{mamo}\t10\t1\t{ab_tf}\t{it_sash}\t0\t{t_ice}\t1\t{m_eq}\t{m_crash}\t{m_shard}\t0\t32\t100\t0\t0\t0\t2\n"
                f"{mamo}\t20\t1\t{ab_tf}\t{it_wp}\t0\t{t_grd}\t1\t{m_eq}\t{m_crash}\t{m_peck}\t0\t4\t100\t0\t0\t0\t4\n"
                f"{mamo}\t30\t1\t{ab_tf}\t{it_lo}\t0\t{t_grd}\t1\t{m_eq}\t{m_shard}\t0\t0\t32\t100\t0\t0\t0\t6\n",
                encoding="utf-8",
            )
            tera_d = _run_belief_dump(cli_bin, syn_dir, [
                "FORMAT 0", "POOL_ID 0", f"ALLOWED_GIMMICK_MASK {1 << 5}", "INIT_FLAGS 0",
                f"OPP 0 {mamo} 50 {t_ice} {t_grd} 0",
            ])
            g4_d = _run_belief_dump(cli_bin, syn_dir, [
                "FORMAT 0", "POOL_ID 0", "ALLOWED_GIMMICK_MASK 62", "INIT_FLAGS 0",
                f"OPP 0 {mamo} 50 {t_ice} {t_grd} 0",
            ])
            inv_d = _run_belief_dump(cli_bin, syn_dir, [
                "FORMAT 0", "POOL_ID 0", f"ALLOWED_GIMMICK_MASK {1 << 5}", "INIT_FLAGS 2",
                f"OPP 0 {mamo} 50 {t_ice} {t_grd} 0",
            ])
            p_tera = {h["item"]: h["posteriorPermille"] for h in _slot_by_idx(tera_d, 0)["hypotheses"]}
            p_g4 = {h["item"]: h["posteriorPermille"] for h in _slot_by_idx(g4_d, 0)["hypotheses"]}
            p_inv = {h["item"]: h["posteriorPermille"] for h in _slot_by_idx(inv_d, 0)["hypotheses"]}
            rb_ok = (
                p_tera.get(it_sash, 0) > p_tera.get(it_wp, 0) * 2
                and p_tera.get(it_sash, 0) > p_tera.get(it_lo, 0) * 4
                and p_g4.get(it_wp, 0) > p_g4.get(it_sash, 0)
                and p_inv.get(it_lo, 0) > p_inv.get(it_sash, 0) * 2
                and p_inv.get(it_lo, 0) > p_inv.get(it_wp, 0) * 4
            )
            check(
                "14. Regulation-aware rule_bucket prior weighting separates Tera / 4-Gimmick / Inverse",
                rb_ok,
                f"tera={p_tera} g4={p_g4} inv={p_inv}",
            )
    except Exception as exc:
        check("14. Regulation-aware rule_bucket prior weighting", False, str(exc))

    # 15. Mode-gated weighted set variants (priority=0) coexist with baseline sets in Layer 1 belief,
    #     while explicit deterministic overlays (priority>=10) still supersede priority=0 rows.
    try:
        with tempfile.TemporaryDirectory() as td:
            syn_dir = Path(td)
            for src_f in assets_dir.glob("*.tsv"):
                if src_f.name not in ("ai_battle_npc_sets.tsv", "ai_battle_archetypes.tsv"):
                    shutil.copy2(src_f, syn_dir / src_f.name)
            mag = sp["SPECIES_MAGMORTAR"]
            ab_fb = ab["ABILITY_FLAME_BODY"]
            ab_ml = ab["ABILITY_MEGA_LAUNCHER"]
            it_lo = it["ITEM_LIFE_ORB"]
            it_hdb = it["ITEM_HEAVY_DUTY_BOOTS"]
            it_sitrus = it["ITEM_SITRUS_BERRY"]
            m_oh = mv["MOVE_OVERHEAT"]
            m_hv = mv["MOVE_HYPER_VOICE"]
            m_fb = mv["MOVE_FOCUS_BLAST"]
            m_as = mv["MOVE_AURA_SPHERE"]
            m_dp = mv["MOVE_DARK_PULSE"]
            m_ep = mv["MOVE_EARTH_POWER"]
            t_fire = ty["TYPE_FIRE"]
            t_fgt = ty["TYPE_FIGHTING"]
            (syn_dir / "ai_battle_npc_sets.tsv").write_text(
                f"{NPC_SETS_HEADER}\n"
                # pool 77 slot 0: baseline (req=0, prio=0, w=95) + mode variant (req=0x12, prio=0, w=220)
                f"{mag}\t77\t1\t{ab_fb}\t{it_hdb}\t0\t{t_fire}\t2\t{m_oh}\t{m_hv}\t{m_fb}\t0\t32\t95\t0\t0\t0\t2\n"
                f"{mag}\t77\t1\t{ab_ml}\t{it_hdb}\t0\t{t_fgt}\t2\t{m_oh}\t{m_as}\t{m_dp}\t{m_ep}\t32\t220\t0\t18\t0\t2\n"
                # pool 78 slot 0: baseline (req=0, prio=0, Sitrus) + explicit overlay (req=0x12, prio=10, Life Orb) -> must supersede!
                f"{mag}\t78\t1\t{ab_fb}\t{it_sitrus}\t0\t{t_fire}\t2\t{m_oh}\t{m_hv}\t{m_fb}\t0\t32\t100\t0\t0\t0\t2\n"
                f"{mag}\t78\t1\t{ab_ml}\t{it_lo}\t0\t{t_fgt}\t2\t{m_oh}\t{m_as}\t{m_dp}\t{m_ep}\t32\t120\t0\t18\t10\t2\n",
                encoding="utf-8",
            )
            # Vanilla OFF (balanceModeMask=0): only Flame Body baseline is eligible on pool 77.
            off_d = _run_belief_dump(cli_bin, syn_dir, [
                "FORMAT 0", "POOL_ID 77",
                f"OPP 0 {mag} 50 {t_fire} {t_fire} 0",
            ], mode_mask="0x00")
            off_hyps = _slot_by_idx(off_d, 0)["hypotheses"]
            off_ml = sum(h["posteriorPermille"] for h in off_hyps if h["ability"] == ab_ml)
            off_fb = sum(h["posteriorPermille"] for h in off_hyps if h["ability"] == ab_fb)

            # BAL_ABILITY|BONUS ON (0x12): BOTH Flame Body (prio=0) and Mega Launcher (prio=0) coexist!
            on_d = _run_belief_dump(cli_bin, syn_dir, [
                "FORMAT 0", "POOL_ID 77",
                f"OPP 0 {mag} 50 {t_fire} {t_fire} 0",
            ], mode_mask="0x12")
            on_hyps = _slot_by_idx(on_d, 0)["hypotheses"]
            p_ml = sum(h["posteriorPermille"] for h in on_hyps if h["ability"] == ab_ml and m_as in h["moves"])
            p_fb = sum(h["posteriorPermille"] for h in on_hyps if h["ability"] == ab_fb and m_hv in h["moves"])

            # Explicit overlay (prio=10) on pool 78 still supersedes prio=0 baseline (Sitrus) when mask=0x12.
            ovl_d = _run_belief_dump(cli_bin, syn_dir, [
                "FORMAT 0", "POOL_ID 78",
                f"OPP 0 {mag} 50 {t_fire} {t_fire} 0",
            ], mode_mask="0x12")
            ovl_hyps = _slot_by_idx(ovl_d, 0)["hypotheses"]
            ovl_ml = sum(h["posteriorPermille"] for h in ovl_hyps if h["ability"] == ab_ml and h["item"] == it_lo)
            ovl_base_sitrus = sum(h["posteriorPermille"] for h in ovl_hyps if h["ability"] == ab_fb and h["item"] == it_sitrus)

            coex_ok = (
                off_ml == 0
                and off_fb > 500
                and p_ml > p_fb > 100
                and ovl_ml > 700
                and ovl_base_sitrus == 0
            )
            check(
                "15. Mode-gated weighted set variants (prio=0) coexist in Layer 1 belief while prio>0 overlays still supersede",
                coex_ok,
                f"off=(ml={off_ml},fb={off_fb}) on=(ml={p_ml},fb={p_fb}) ovl=(ml={ovl_ml},base_sitrus={ovl_base_sitrus})",
            )
    except Exception as exc:
        check("15. Mode-gated weighted set coexistence in Layer 1 belief", False, str(exc))

    print(f"SUMMARY: {passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


def _run_sim_step(cli_bin: Path, assets_dir: Path, lines: list[str]) -> dict:
    """Execute one simulator scenario against ``poketopia_battle_cli --sim-step``.

    Args:
        cli_bin: Compiled ``poketopia_battle_cli`` binary path.
        assets_dir: Directory containing generated TSV assets.
        lines: Scenario commands written to stdin.

    Returns:
        Parsed JSON response emitted by ``--sim-step``.

    Raises:
        RuntimeError: If the CLI returns a non-zero exit code or invalid JSON.
    """
    cmd = [str(cli_bin), "--assets", str(assets_dir), "--sim-step"]
    proc = subprocess.run(
        cmd,
        input="\n".join(lines) + "\n",
        text=True,
        capture_output=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"battle CLI --sim-step failed (rc={proc.returncode}):\n{proc.stderr}")
    return json.loads(proc.stdout)


def _sim_mon_cmd(
    side: int,
    slot: int,
    species: int,
    ability: int,
    item: int,
    moves: tuple[int, int, int, int],
    level: int,
    hp: int,
    max_hp: int,
    stats: tuple[int, int, int, int, int],
    t1: int,
    t2: int,
    tera: int,
    dmax_lvl: int = 10,
    can_gimmick: int = 0x7F,
) -> str:
    """Format one ``MON`` scenario line for ``poketopia_battle_cli --sim-step``."""
    return (
        f"MON {side} {slot} {species} {ability} {item} "
        f"{moves[0]} {moves[1]} {moves[2]} {moves[3]} "
        f"{level} {hp} {max_hp} "
        f"{stats[0]} {stats[1]} {stats[2]} {stats[3]} {stats[4]} "
        f"{t1} {t2} {tera} {dmax_lvl} {can_gimmick}"
    )


def _find_party_mon(data: dict, side: int, slot: int) -> dict:
    """Return the party member dict for ``(side, slot)`` from a ``--sim-step`` dump."""
    for mon in data["party"][side]:
        if mon["slot"] == slot:
            return mon
    raise KeyError(f"missing party mon side={side} slot={slot}")


def verify_sim(mgba_root: Path, emerald_root: Path, assets_dir: Path) -> int:
    """Verify the 4-gimmick ROM-parity host C11 battle simulator.

    Args:
        mgba_root: Root path of mgba-poketopia repository.
        emerald_root: Root path of emerald-poketopia repository.
        assets_dir: Directory containing generated poketopia_assets TSVs.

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

    try:
        cli_bin = _build_battle_cli(mgba_root)
        check("0. Compile poketopia_battle_cli (-std=c11 -O2 -Wall -Wextra -Werror)", True, str(cli_bin))
    except Exception as exc:
        check("0. Compile poketopia_battle_cli (-std=c11 -O2 -Wall -Wextra -Werror)", False, str(exc))
        return 1

    try:
        enums = _load_rom_enums(emerald_root)
    except Exception as exc:
        check("0b. Load ROM enums from emerald-poketopia", False, str(exc))
        return 1

    sp = enums["species"]
    it = enums["items"]
    ab = enums["abilities"]
    mv = enums["moves"]
    ty = enums["types"]

    # Gimmick request IDs matching POKE_AIB_ROM_GIMMICK_*.
    G_NONE, G_MEGA, G_ULTRA, G_ZMOVE, G_DMAX, G_TERA = 0, 1, 2, 3, 4, 5
    # Action types matching POKE_SIM_ACT_*.
    A_MOVE, A_SWITCH, A_NONE = 0, 1, 2
    # Status1 bits matching POKE_SIM_STATUS1_*.
    STATUS_BURN = 1 << 4
    # Terrain / weather constants matching POKE_SIM_*.
    W_NONE, W_SUN, W_RAIN, W_SAND, W_SNOW = 0, 1, 2, 3, 4
    T_NONE, T_ELEC, T_GRASSY, T_PSYCHIC, T_MISTY = 0, 1, 2, 3, 4

    # 1. Mega Evolution same-turn Speed reorder + Z-Crystal blocks Mega
    try:
        res_mega = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 101",
            _sim_mon_cmd(0, 0, sp["SPECIES_BEEDRILL"], ab["ABILITY_SWARM"], it["ITEM_BEEDRILLITE"],
                         (mv["MOVE_IRON_HEAD"], 0, 0, 0), 50, 140, 140,
                         (110, 60, 65, 100, 127), ty["TYPE_BUG"], ty["TYPE_POISON"], ty["TYPE_BUG"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 160, 160,
                         (104, 98, 129, 105, 150), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_MEGA}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        beedrill = _find_party_mon(res_mega, 0, 0)
        order = res_mega["turnOrder"]
        mega_ok = (
            beedrill["species"] == sp["SPECIES_BEEDRILL_MEGA"]
            and beedrill["stats"][4] > 150
            and beedrill["activeGimmick"] == G_MEGA
            and (res_mega["gimmickUsedMask"][0] & 1) != 0
            and len(order) >= 2
            and order[0]["side"] == 0
            and order[1]["side"] == 1
        )
        # Holding a Z-Crystal must block Mega Evolution.
        res_block = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 101",
            _sim_mon_cmd(0, 0, sp["SPECIES_BEEDRILL"], ab["ABILITY_SWARM"], it["ITEM_ELECTRIUM_Z"],
                         (mv["MOVE_IRON_HEAD"], 0, 0, 0), 50, 140, 140,
                         (110, 60, 65, 100, 127), ty["TYPE_BUG"], ty["TYPE_POISON"], ty["TYPE_BUG"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 160, 160,
                         (104, 98, 129, 105, 150), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_MEGA}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        b_blk = _find_party_mon(res_block, 0, 0)
        block_ok = (
            b_blk["species"] == sp["SPECIES_BEEDRILL"]
            and b_blk["activeGimmick"] == G_NONE
            and (res_block["gimmickUsedMask"][0] & 1) == 0
            and res_block["turnOrder"][0]["side"] == 1
        )
        check(
            "1. Mega Evolution reorders Speed same-turn; Z-Crystal blocks Mega",
            mega_ok and block_ok,
            f"megaSp={beedrill['species']} spe={beedrill['stats'][4]} first={order[0]['side']} "
            f"zBlockSp={b_blk['species']} zFirst={res_block['turnOrder'][0]['side']}",
        )
    except Exception as exc:
        check("1. Mega Evolution same-turn Speed reorder & Z-Crystal block", False, str(exc))

    # 2. Z-Move power + Protect 0.25x bleed vs Max Guard 0x block + Encore/Choice bypass
    try:
        z_base = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 77",
            _sim_mon_cmd(0, 0, sp["SPECIES_PIKACHU"], ab["ABILITY_STATIC"], it["ITEM_ELECTRIUM_Z"],
                         (mv["MOVE_THUNDERBOLT"], mv["MOVE_QUICK_ATTACK"], 0, 0), 50, 120, 120,
                         (75, 60, 102, 70, 142), ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], mv["MOVE_TACKLE"], 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            f"MON_VOLATILE 0 0 1 0 2 {mv['MOVE_QUICK_ATTACK']} 0 0 {mv['MOVE_QUICK_ATTACK']} 0 0",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_THUNDERBOLT']} {G_ZMOVE}",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_ZMOVE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        z_maxg = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 77",
            _sim_mon_cmd(0, 0, sp["SPECIES_PIKACHU"], ab["ABILITY_STATIC"], it["ITEM_ELECTRIUM_Z"],
                         (mv["MOVE_THUNDERBOLT"], 0, 0, 0), 50, 120, 120,
                         (75, 60, 102, 70, 142), ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], mv["MOVE_TACKLE"], 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "MON_GIMMICK 1 0 4 3 400 4",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_ZMOVE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        calc_z = z_base["calcDamage"][0]
        dmg_prot = [d for d in z_base["damageLog"] if d["defSide"] == 1]
        dmg_mg = [d for d in z_maxg["damageLog"] if d["defSide"] == 1]
        opp_prot = _find_party_mon(z_base, 1, 0)
        opp_mg = _find_party_mon(z_maxg, 1, 0)
        z_ok = (
            calc_z["effectivePower"] == 175
            and len(dmg_prot) == 1
            and dmg_prot[0]["moveId"] == mv["MOVE_THUNDERBOLT"]
            and dmg_prot[0]["protectScale256"] == 64
            and 0 < dmg_prot[0]["damage"] <= (calc_z["maxDamage"] // 4) + 1
            and opp_prot["curHp"] == 400 - dmg_prot[0]["damage"]
            and (res_z_mg_blocked := (len(dmg_mg) == 0 or dmg_mg[0]["damage"] == 0))
            and opp_mg["curHp"] == 400
            and (z_base["gimmickUsedMask"][0] & 2) != 0
        )
        check(
            "2. Z-Move 90->175 BP, Protect 0.25x bleed, Max Guard 0x, Encore/Choice bypass",
            z_ok,
            f"effPow={calc_z['effectivePower']} protDmg={dmg_prot[0]['damage'] if dmg_prot else -1} "
            f"scale={dmg_prot[0]['protectScale256'] if dmg_prot else -1} mgHp={opp_mg['curHp']} "
            f"mgBlk={res_z_mg_blocked}",
        )
    except Exception as exc:
        check("2. Z-Move power, Protect bleed, Max Guard block, bypass", False, str(exc))

    # 3. Dynamax 3-turn HP lifecycle (2.0x at dynamaxLevel=10) + Shedinja 1 HP invariant
    try:
        dmax_t1 = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 11",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_FLAMETHROWER"], mv["MOVE_PROTECT"], 0, 0), 50, 120, 160,
                         (104, 98, 129, 105, 120), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10),
            _sim_mon_cmd(1, 0, sp["SPECIES_SHEDINJA"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 1, 1,
                         (110, 65, 50, 50, 60), ty["TYPE_BUG"], ty["TYPE_GHOST"], ty["TYPE_GHOST"], 10),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 1 0 0 0 {G_DMAX}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_DMAX}",
            "STEPS 1",
        ])
        dmax_t3 = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 11",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 120, 160,
                         (104, 98, 129, 105, 120), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10),
            _sim_mon_cmd(1, 0, sp["SPECIES_SHEDINJA"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 1, 1,
                         (110, 65, 50, 50, 60), ty["TYPE_BUG"], ty["TYPE_GHOST"], ty["TYPE_GHOST"], 10),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 0 0 0 {G_DMAX}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "NEXT_STEP",
            f"ACTION 0 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "NEXT_STEP",
            f"ACTION 0 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 3",
        ])
        c1 = _find_party_mon(dmax_t1, 0, 0)
        s1 = _find_party_mon(dmax_t1, 1, 0)
        c3 = _find_party_mon(dmax_t3, 0, 0)
        s3 = _find_party_mon(dmax_t3, 1, 0)
        dmax_hp_ok = (
            c1["maxHp"] == 320 and c1["curHp"] == 240 and c1["dynamaxTurns"] == 2 and c1["activeGimmick"] == G_DMAX
            and s1["maxHp"] == 1 and s1["curHp"] == 1
            and c3["maxHp"] == 160 and c3["curHp"] == 120 and c3["dynamaxTurns"] == 0 and c3["activeGimmick"] == G_NONE
            and s3["maxHp"] == 1 and s3["curHp"] == 1
        )
        check(
            "3. Dynamax 3-turn HP 2.0x lifecycle & Shedinja 1 HP invariant",
            dmax_hp_ok,
            f"t1={c1['curHp']}/{c1['maxHp']}(rem={c1['dynamaxTurns']}) "
            f"t3={c3['curHp']}/{c3['maxHp']}(g={c3['activeGimmick']}) shed={s1['curHp']}/{s1['maxHp']}",
        )
    except Exception as exc:
        check("3. Dynamax 3-turn HP lifecycle & Shedinja 1 HP", False, str(exc))

    # 4. Dynamax Choice Scarf disabled + Taunt / Assault Vest block Max Guard
    try:
        res_scarf = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 23",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], it["ITEM_CHOICE_SCARF"],
                         (mv["MOVE_FLAMETHROWER"], 0, 0, 0), 50, 200, 200,
                         (104, 98, 129, 105, 100), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (150, 100, 85, 105, 120), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], 10),
            "MON_GIMMICK 0 0 4 3 200 4",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # Have Gengar attack both Taunted Charizard and AV Machamp with spread Heat Wave
        # to prove MOVE_MAX_GUARD actually failed (not merely cleared at end-of-turn).
        res_taunt_av = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 23",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 300, 300,
                         (104, 98, 129, 105, 140), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10),
            _sim_mon_cmd(0, 1, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], it["ITEM_ASSAULT_VEST"],
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 130), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], 10),
            _sim_mon_cmd(1, 0, sp["SPECIES_GENGAR"], ab["ABILITY_LEVITATE"], 0,
                         (mv["MOVE_HEAT_WAVE"], 0, 0, 0), 50, 300, 300,
                         (85, 80, 150, 95, 100), ty["TYPE_GHOST"], ty["TYPE_POISON"], ty["TYPE_GHOST"], 10),
            "MON_GIMMICK 0 0 4 3 150 4",
            "MON_GIMMICK 0 1 4 3 150 4",
            "MON_VOLATILE 0 0 1 2 0 0 0 0 0 0 0",
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 0 1 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        zard_taunt = _find_party_mon(res_taunt_av, 0, 0)
        mach_av = _find_party_mon(res_taunt_av, 0, 1)
        scarf_ok = (
            res_scarf["turnOrder"][0]["side"] == 1
            and res_scarf["turnOrder"][1]["speed"] == 100
        )
        taunt_hit = [d for d in res_taunt_av["damageLog"] if d["defSide"] == 0 and d["defFlank"] == 0]
        av_hit = [d for d in res_taunt_av["damageLog"] if d["defSide"] == 0 and d["defFlank"] == 1]
        mg_block_ok = (
            len(taunt_hit) == 1 and not taunt_hit[0]["blocked"] and zard_taunt["curHp"] < 300
            and len(av_hit) == 1 and not av_hit[0]["blocked"] and mach_av["curHp"] < 300
        )
        check(
            "4. Dynamax disables Choice Scarf; Taunt & Assault Vest block Max Guard (real hits land)",
            scarf_ok and mg_block_ok,
            f"dmaxSpe={res_scarf['turnOrder'][1]['speed']} first={res_scarf['turnOrder'][0]['side']} "
            f"tauntHp={zard_taunt['curHp']} avHp={mach_av['curHp']}",
        )
    except Exception as exc:
        check("4. Dynamax Choice Scarf & Max Guard blocks", False, str(exc))

    # 5. Dynamax Prankster/Grassy Glide +1 disabled + Roar immunity + Protect 0.25x vs Max Guard 0x
    try:
        res_prio_phaze = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            f"TERRAIN {T_GRASSY} 5",
            "SEED 31",
            _sim_mon_cmd(0, 0, sp["SPECIES_WHIMSICOTT"], ab["ABILITY_PRANKSTER"], 0,
                         (mv["MOVE_WILL_O_WISP"], 0, 0, 0), 50, 300, 300,
                         (80, 105, 97, 95, 90), ty["TYPE_GRASS"], ty["TYPE_FAIRY"], ty["TYPE_GRASS"], 10),
            _sim_mon_cmd(0, 1, sp["SPECIES_RILLABOOM"], ab["ABILITY_GRASSY_SURGE"], 0,
                         (mv["MOVE_GRASSY_GLIDE"], 0, 0, 0), 50, 350, 350,
                         (160, 110, 80, 90, 85), ty["TYPE_GRASS"], ty["TYPE_GRASS"], ty["TYPE_GRASS"], 10),
            # Living bench mon so Roar immunity is genuinely tested (not vacuous due to empty bench).
            _sim_mon_cmd(0, 2, sp["SPECIES_CORVIKNIGHT"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 180, 180,
                         (107, 125, 73, 105, 87), ty["TYPE_FLYING"], ty["TYPE_STEEL"], ty["TYPE_FLYING"], 10),
            _sim_mon_cmd(1, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_ROAR"], 0, 0, 0), 50, 300, 300,
                         (104, 98, 129, 105, 130), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10),
            _sim_mon_cmd(1, 1, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 70), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], 10),
            "MON_GIMMICK 0 0 4 3 150 4",
            "MON_GIMMICK 0 1 4 3 175 4",
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 1 1 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 1 0 {G_NONE}",
            f"ACTION 1 1 {A_MOVE} 0 1 1 0 {G_NONE}",
            "STEPS 1",
        ])
        # Verify Max Move hits single Protect for 0.25x and Max Guard for 0x.
        res_max_prot = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 31",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_FLAMETHROWER"], 0, 0, 0), 50, 300, 300,
                         (104, 98, 140, 105, 140), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 70), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], 10),
            "MON_GIMMICK 0 0 4 3 150 4",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        res_max_mg = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 31",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_FLAMETHROWER"], 0, 0, 0), 50, 300, 300,
                         (104, 98, 140, 105, 140), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 70), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], 10),
            "MON_GIMMICK 0 0 4 3 150 4",
            "MON_GIMMICK 1 0 4 3 200 4",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # Baseline non-Dynamax priorities (+1 Prankster, +1 Grassy Glide) vs Dynamax (+4 Max Guard, 0 Glide).
        res_prio_base = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            f"TERRAIN {T_GRASSY} 5",
            "SEED 31",
            _sim_mon_cmd(0, 0, sp["SPECIES_WHIMSICOTT"], ab["ABILITY_PRANKSTER"], 0,
                         (mv["MOVE_WILL_O_WISP"], 0, 0, 0), 50, 150, 150,
                         (80, 105, 97, 95, 90), ty["TYPE_GRASS"], ty["TYPE_FAIRY"], ty["TYPE_GRASS"], 10),
            _sim_mon_cmd(0, 1, sp["SPECIES_RILLABOOM"], ab["ABILITY_GRASSY_SURGE"], 0,
                         (mv["MOVE_GRASSY_GLIDE"], 0, 0, 0), 50, 175, 175,
                         (160, 110, 80, 90, 85), ty["TYPE_GRASS"], ty["TYPE_GRASS"], ty["TYPE_GRASS"], 10),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 70), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], 10),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # Non-Dynamax control proving Roar forces switch to bench slot 2.
        res_roar_ctrl = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 31",
            _sim_mon_cmd(0, 0, sp["SPECIES_WHIMSICOTT"], ab["ABILITY_PRANKSTER"], 0,
                         (mv["MOVE_WILL_O_WISP"], 0, 0, 0), 50, 150, 150,
                         (80, 105, 97, 95, 90), ty["TYPE_GRASS"], ty["TYPE_FAIRY"], ty["TYPE_GRASS"], 10),
            _sim_mon_cmd(0, 1, sp["SPECIES_RILLABOOM"], ab["ABILITY_GRASSY_SURGE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 175, 175,
                         (160, 110, 80, 90, 85), ty["TYPE_GRASS"], ty["TYPE_GRASS"], ty["TYPE_GRASS"], 10),
            _sim_mon_cmd(0, 2, sp["SPECIES_CORVIKNIGHT"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 180, 180,
                         (107, 125, 73, 105, 87), ty["TYPE_FLYING"], ty["TYPE_STEEL"], ty["TYPE_FLYING"], 10),
            _sim_mon_cmd(1, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_ROAR"], 0, 0, 0), 50, 300, 300,
                         (104, 98, 129, 105, 130), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 0 1 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 1 0 {G_NONE}",
            "STEPS 1",
        ])
        wb_ent = [e for e in res_prio_base["turnOrder"] if e["side"] == 0 and e["flank"] == 0][0]
        rb_ent = [e for e in res_prio_base["turnOrder"] if e["side"] == 0 and e["flank"] == 1][0]
        # Verify Dynamaxed Whimsicott status becomes Max Guard (+4, NOT +5 with Prankster) and Rillaboom Glide drops to 0.
        whim_ent = [e for e in res_prio_phaze["turnOrder"] if e["side"] == 0 and e["flank"] == 0][0]
        rilla_ent = [e for e in res_prio_phaze["turnOrder"] if e["side"] == 0 and e["flank"] == 1][0]
        mp_dmg = [d for d in res_max_prot["damageLog"] if d["defSide"] == 1]
        mmg_opp = _find_party_mon(res_max_mg, 1, 0)
        # Roar fails vs Dynamaxed slot 1 (stays 1), succeeds vs non-Dynamax control (becomes 2).
        dmax_rules_ok = (
            wb_ent["priority"] == 1
            and rb_ent["priority"] == 1
            and whim_ent["priority"] == 4
            and rilla_ent["priority"] == 0
            and res_prio_phaze["activeIdx"][0][1] == 1
            and res_roar_ctrl["activeIdx"][0][1] == 2
            and len(mp_dmg) == 1
            and mp_dmg[0]["protectScale256"] == 64
            and mp_dmg[0]["damage"] > 0
            and mmg_opp["curHp"] == 400
        )
        check(
            "5. Dynamax disables Prankster/Grassy Glide +1, blocks Roar (w/ bench control), 0.25x Protect / 0x Max Guard",
            dmax_rules_ok,
            f"base=({wb_ent['priority']},{rb_ent['priority']}) dmax=({whim_ent['priority']},{rilla_ent['priority']}) "
            f"activeRilla={res_prio_phaze['activeIdx'][0][1]} roarCtrl={res_roar_ctrl['activeIdx'][0][1]} "
            f"protScale={mp_dmg[0]['protectScale256'] if mp_dmg else -1} mgHp={mmg_opp['curHp']}",
        )
    except Exception as exc:
        check("5. Dynamax priority, phaze immunity, and Protect/Max Guard", False, str(exc))

    # 6. Normal Terastal defensive flip, STAB (2.0x / 2.25x Adaptability), <60 BP boost, item blocks
    try:
        res_tera = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 5",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_FLAME_CHARGE"], mv["MOVE_QUICK_ATTACK"], mv["MOVE_FLAMETHROWER"], 0),
                         50, 160, 160, (120, 98, 129, 105, 130),
                         ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_CHARIZARD"], ab["ABILITY_ADAPTABILITY"], 0,
                         (mv["MOVE_FLAME_CHARGE"], mv["MOVE_QUICK_ATTACK"], 0, 0),
                         50, 160, 160, (120, 98, 129, 105, 130),
                         ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_ROCK_SLIDE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_FLAME_CHARGE']} {G_NONE}",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_FLAME_CHARGE']} {G_TERA}",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_QUICK_ATTACK']} {G_TERA}",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_TERA}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        res_tera_adapt = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 5",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_ADAPTABILITY"], 0,
                         (mv["MOVE_FLAME_CHARGE"], mv["MOVE_TACKLE"], 0, 0),
                         50, 160, 160, (120, 98, 129, 105, 130),
                         ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_FLAME_CHARGE']} {G_TERA}",
            "STEPS 0",
        ])
        res_tera_blk = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 5",
            _sim_mon_cmd(0, 0, sp["SPECIES_BEEDRILL"], ab["ABILITY_SWARM"], it["ITEM_BEEDRILLITE"],
                         (mv["MOVE_IRON_HEAD"], 0, 0, 0), 50, 140, 140,
                         (110, 60, 65, 100, 127), ty["TYPE_BUG"], ty["TYPE_POISON"], ty["TYPE_BUG"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_PIKACHU"], ab["ABILITY_STATIC"], it["ITEM_ELECTRIUM_Z"],
                         (mv["MOVE_THUNDERBOLT"], 0, 0, 0), 50, 120, 120,
                         (75, 60, 102, 70, 142), ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_TERA}",
            f"ACTION 0 1 {A_MOVE} 0 1 0 0 {G_TERA}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        zard = _find_party_mon(res_tera, 0, 0)
        c_base, c_tera, c_qa = res_tera["calcDamage"]
        c_adapt = res_tera_adapt["calcDamage"][0]
        b0 = _find_party_mon(res_tera_blk, 0, 0)
        b1 = _find_party_mon(res_tera_blk, 0, 1)
        # Flame Charge 50 BP -> 60 BP with Tera Fire; 2.0x STAB vs 1.5x base -> ratio ~ (60*2.0)/(50*1.5) = 1.6x.
        # Adaptability Tera Fire gives 2.25x vs 2.0x -> ~1.125x higher than non-Adaptability.
        # Rock Slide vs Fire/Flying was 4x (16); vs Tera Fire single type it becomes 2x (8).
        rock_hit = [d for d in res_tera["damageLog"] if d["defSide"] == 0]
        tera_ok = (
            zard["type1"] == ty["TYPE_FIRE"] and zard["type2"] == ty["TYPE_FIRE"]
            and zard["baseType1"] == ty["TYPE_FIRE"] and zard["baseType2"] == ty["TYPE_FLYING"]
            and len(rock_hit) == 1 and rock_hit[0]["typeEffX4"] == 8
            and c_base["effectivePower"] == 50
            and c_tera["effectivePower"] == 60
            and c_qa["effectivePower"] == 40
            and c_tera["maxDamage"] > c_base["maxDamage"]
            and c_adapt["maxDamage"] > c_tera["maxDamage"]
            and b0["activeGimmick"] == G_NONE and b1["activeGimmick"] == G_NONE
        )
        check(
            "6. Normal Tera defensive flip, STAB 2.0x/2.25x, <60 BP boost, Mega/Z blocks Tera",
            tera_ok,
            f"types=({zard['type1']},{zard['type2']}) rockEff={rock_hit[0]['typeEffX4'] if rock_hit else -1} "
            f"bp=({c_base['effectivePower']},{c_tera['effectivePower']},qa={c_qa['effectivePower']}) "
            f"dmg=({c_base['maxDamage']},{c_tera['maxDamage']},adapt={c_adapt['maxDamage']})",
        )
    except Exception as exc:
        check("6. Normal Tera mechanics & item blocks", False, str(exc))

    # 7. Stellar Tera boost consumption, Terapagos Stellar exception, Tera Blast 100 BP SE vs Tera
    try:
        res_st1 = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 9",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_FLAMETHROWER"], mv["MOVE_TERA_BLAST"], 0, 0),
                         50, 200, 200, (104, 98, 130, 105, 130),
                         ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_STELLAR"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 600, 600,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_WATER"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_FLAMETHROWER']} {G_TERA}",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_TERA}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "NEXT_STEP",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 2",
        ])
        res_tpagos = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 9",
            _sim_mon_cmd(0, 0, sp["SPECIES_TERAPAGOS_STELLAR"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_FLAMETHROWER"], mv["MOVE_TERA_BLAST"], 0, 0),
                         50, 300, 300, (120, 130, 140, 130, 110),
                         ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_STELLAR"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 600, 600,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_WATER"]),
            "MON_GIMMICK 0 0 5 0 300 8",
            "MON_GIMMICK 1 0 5 0 600 8",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_TERA_BLAST']} {G_NONE}",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        zard_st = _find_party_mon(res_st1, 0, 0)
        # First Flamethrower uses 2.0x Stellar boost; second uses 1.5x base STAB.
        step0_ft = [d for d in res_st1["steps"][0]["damageLog"] if d["defSide"] == 1][0]["damage"]
        step1_ft = [d for d in res_st1["steps"][1]["damageLog"] if d["defSide"] == 1][0]["damage"]
        tb_calc = res_tpagos["calcDamage"][0]
        stellar_ok = (
            zard_st["type1"] == ty["TYPE_FIRE"] and zard_st["type2"] == ty["TYPE_FLYING"]
            and (res_st1["stellarUsedTypeMask"][0] & (1 << ty["TYPE_FIRE"])) != 0
            and step0_ft > step1_ft
            and res_tpagos["stellarUsedTypeMask"][0] == 0
            and tb_calc["effectivePower"] == 100
            and tb_calc["typeEffX4"] == 8
        )
        check(
            "7. Stellar Tera preserves defense, consumes once (except Terapagos), Tera Blast 100 BP 2x vs Tera",
            stellar_ok,
            f"ft1={step0_ft} ft2={step1_ft} mask={res_st1['stellarUsedTypeMask'][0]} "
            f"tpagosMask={res_tpagos['stellarUsedTypeMask'][0]} tbPow={tb_calc['effectivePower']} tbEff={tb_calc['typeEffX4']}",
        )
    except Exception as exc:
        check("7. Stellar Tera & Terapagos exception", False, str(exc))

    # 8. Champions Unseen Fist & Piercing Drill: 0.25x through Protect, 0x through Max Guard
    try:
        res_uf = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 42",
            _sim_mon_cmd(0, 0, sp["SPECIES_URSHIFU"], ab["ABILITY_UNSEEN_FIST"], 0,
                         (mv["MOVE_CLOSE_COMBAT"], 0, 0, 0), 50, 180, 180,
                         (160, 120, 80, 80, 140), ty["TYPE_FIGHTING"], ty["TYPE_DARK"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_URSHIFU"], ab["ABILITY_PIERCING_DRILL"], 0,
                         (mv["MOVE_CLOSE_COMBAT"], 0, 0, 0), 50, 180, 180,
                         (160, 120, 80, 80, 130), ty["TYPE_FIGHTING"], ty["TYPE_DARK"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "MON_GIMMICK 1 1 4 3 200 4",
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 1 1 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 1 {A_MOVE} 0 1 1 0 {G_NONE}",
            "STEPS 1",
        ])
        res_pd_prot = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 42",
            _sim_mon_cmd(0, 0, sp["SPECIES_URSHIFU"], ab["ABILITY_PIERCING_DRILL"], 0,
                         (mv["MOVE_CLOSE_COMBAT"], 0, 0, 0), 50, 180, 180,
                         (160, 120, 80, 80, 140), ty["TYPE_FIGHTING"], ty["TYPE_DARK"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        hit_prot = [d for d in res_uf["damageLog"] if d["defFlank"] == 0]
        hit_mg = [d for d in res_uf["damageLog"] if d["defFlank"] == 1]
        hit_pd = [d for d in res_pd_prot["damageLog"] if d["defSide"] == 1]
        uf_ok = (
            len(hit_prot) == 1 and hit_prot[0]["protectScale256"] == 64 and hit_prot[0]["damage"] > 0
            and (len(hit_mg) == 0 or hit_mg[0]["damage"] == 0)
            and _find_party_mon(res_uf, 1, 1)["curHp"] == 400
            and len(hit_pd) == 1 and hit_pd[0]["protectScale256"] == 64 and hit_pd[0]["damage"] > 0
        )
        check(
            "8. Champions Unseen Fist & Piercing Drill: 0.25x Protect, 0x Max Guard",
            uf_ok,
            f"ufProt={hit_prot[0]['damage'] if hit_prot else -1} "
            f"ufMgHp={_find_party_mon(res_uf, 1, 1)['curHp']} "
            f"pdProt={hit_pd[0]['damage'] if hit_pd else -1}",
        )
    except Exception as exc:
        check("8. Champions Unseen Fist & Piercing Drill", False, str(exc))

    # 9. Doubles Fake Out rules: flinch T0, fail on Ghost, fail T1+, blocked by Protect
    try:
        res_fo = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 19",
            _sim_mon_cmd(0, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_FAKE_OUT"], 0, 0, 0), 50, 200, 200,
                         (135, 110, 90, 110, 90), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_HITMONCHAN"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_FAKE_OUT"], 0, 0, 0), 50, 160, 160,
                         (125, 99, 55, 130, 100), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_GENGAR"], ab["ABILITY_LEVITATE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (85, 80, 150, 95, 130), ty["TYPE_GHOST"], ty["TYPE_POISON"], ty["TYPE_GHOST"]),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 1 1 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_MOVE} 0 0 1 0 {G_NONE}",
            "STEPS 1",
        ])
        res_fo_t1 = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 19",
            _sim_mon_cmd(0, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_FAKE_OUT"], 0, 0, 0), 50, 200, 200,
                         (135, 110, 90, 110, 120), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "MON_VOLATILE 0 0 1 0 0 0 0 0 0 0 0",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        res_fo_prot = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 19",
            _sim_mon_cmd(0, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_FAKE_OUT"], 0, 0, 0), 50, 200, 200,
                         (135, 110, 90, 110, 120), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # Machamp (flank 0) should be flinched -> Incineroar took 0 damage. Gengar (Ghost) untouched and retaliated.
        incin = _find_party_mon(res_fo, 0, 0)
        gengar = _find_party_mon(res_fo, 1, 1)
        mach_t1 = _find_party_mon(res_fo_t1, 1, 0)
        mach_pr = _find_party_mon(res_fo_prot, 1, 0)
        fo_ok = (
            incin["curHp"] == 200
            and gengar["curHp"] == 300
            and mach_t1["curHp"] == 300
            and mach_pr["curHp"] == 300
        )
        check(
            "9. Doubles Fake Out flinches turn 0, fails on Ghost / turn 1+ / Protect",
            fo_ok,
            f"incinHp={incin['curHp']} gengarHp={gengar['curHp']} t1Hp={mach_t1['curHp']} protHp={mach_pr['curHp']}",
        )
    except Exception as exc:
        check("9. Doubles Fake Out rules", False, str(exc))

    # 10. Ally Hitmonchan Vacuum Wave -> Terapagos Weakness Policy (+2/+2, consumed)
    try:
        res_wp = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 13",
            _sim_mon_cmd(0, 0, sp["SPECIES_HITMONCHAN"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_VACUUM_WAVE"], 0, 0, 0), 50, 140, 140,
                         (125, 99, 55, 130, 120), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_TERAPAGOS_NORMAL"], ab["ABILITY_STATIC"], it["ITEM_WEAKNESS_POLICY"],
                         (mv["MOVE_TERA_BLAST"], 0, 0, 0), 50, 200, 200,
                         (85, 105, 120, 105, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_STELLAR"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 0 1 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        tpag = _find_party_mon(res_wp, 0, 1)
        wp_ok = (
            tpag["curHp"] < 200
            and tpag["statStages"][0] == 2
            and tpag["statStages"][2] == 2
            and tpag["item"] == 0
        )
        check(
            "10. Doubles Ally Vacuum Wave -> Terapagos triggers Weakness Policy (+2/+2, consumed)",
            wp_ok,
            f"hp={tpag['curHp']} stages=({tpag['statStages'][0]},{tpag['statStages'][2]}) item={tpag['item']}",
        )
    except Exception as exc:
        check("10. Ally Vacuum Wave Weakness Policy", False, str(exc))

    # 11. Switch streak tracking + Entry hazards (Stealth Rock, Spikes) + Doubles spread 0.75x
    try:
        sw_base_lines = [
            "FORMAT 0",
            "SEED 17",
            "SIDE_HAZARD 0 1 1 0 0",
            _sim_mon_cmd(0, 0, sp["SPECIES_PIKACHU"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_THUNDERBOLT"], 0, 0, 0), 50, 120, 120,
                         (75, 60, 102, 70, 142), ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 160, 160,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(0, 2, sp["SPECIES_CORVIKNIGHT"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 160, 160,
                         (107, 125, 73, 105, 87), ty["TYPE_FLYING"], ty["TYPE_STEEL"], ty["TYPE_FLYING"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_EEVEE"], ab["ABILITY_ADAPTABILITY"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 200, 200,
                         (75, 70, 65, 85, 75), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_SWITCH} 0 0 0 1 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "NEXT_STEP",
            f"ACTION 0 0 {A_SWITCH} 0 0 0 2 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "NEXT_STEP",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
        ]
        res_sw1 = _run_sim_step(cli_bin, assets_dir, sw_base_lines + ["STEPS 1"])
        res_sw2 = _run_sim_step(cli_bin, assets_dir, sw_base_lines + ["STEPS 2"])
        res_sw = _run_sim_step(cli_bin, assets_dir, sw_base_lines + ["STEPS 3"])
        res_spread = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 29",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_HEAT_WAVE"], 0, 0, 0), 50, 200, 200,
                         (104, 98, 130, 105, 130), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_HEAT_WAVE']} {G_NONE}",
            "STEPS 0",
        ])
        res_spread_one = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 29",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_HEAT_WAVE"], 0, 0, 0), 50, 200, 200,
                         (104, 98, 130, 105, 130), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_HEAT_WAVE']} {G_NONE}",
            "STEPS 0",
        ])
        mach_hz = _find_party_mon(res_sw, 0, 1)
        corv_hz = _find_party_mon(res_sw, 0, 2)
        # Machamp resists Rock (1/16 = 10) + 1 layer Spikes (1/8 = 20) -> 160 - 30 = 130.
        # Corviknight neutral Rock (1/8 = 20) + Flying ignores Spikes -> 160 - 20 = 140.
        dmg2 = res_spread["calcDamage"][0]["maxDamage"]
        dmg1 = res_spread_one["calcDamage"][0]["maxDamage"]
        sw_ok = (
            res_sw1["consecutiveSwitches"][0] == 1
            and res_sw2["consecutiveSwitches"][0] == 2
            and res_sw["consecutiveSwitches"][0] == 0
            and res_sw["totalSwitches"][0] == 2
            and mach_hz["curHp"] == 130
            and corv_hz["curHp"] == 140
            and dmg2 < dmg1
            and abs((dmg2 / dmg1) - 0.75) <= 0.04
        )
        check(
            "11. Switch streak (1->2->0), SR+Spikes hazards, Doubles spread 0.75x modifier",
            sw_ok,
            f"seq=({res_sw1['consecutiveSwitches'][0]},{res_sw2['consecutiveSwitches'][0]},{res_sw['consecutiveSwitches'][0]}) "
            f"total={res_sw['totalSwitches'][0]} machHp={mach_hz['curHp']} corvHp={corv_hz['curHp']} spread={dmg2}/{dmg1}",
        )
    except Exception as exc:
        check("11. Switch streak, hazards, and spread modifier", False, str(exc))

    # 12. Independent side gimmicks + Ultra Burst/Z co-use + Primal free + Core items/effects
    try:
        # Mega on slot 0 and Tera on slot 1 same side in same battle.
        res_indep = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 61",
            _sim_mon_cmd(0, 0, sp["SPECIES_BEEDRILL"], ab["ABILITY_SWARM"], it["ITEM_BEEDRILLITE"],
                         (mv["MOVE_IRON_HEAD"], 0, 0, 0), 50, 140, 140,
                         (110, 60, 65, 100, 127), ty["TYPE_BUG"], ty["TYPE_POISON"], ty["TYPE_BUG"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], it["ITEM_LIFE_ORB"],
                         (mv["MOVE_FLAMETHROWER"], 0, 0, 0), 50, 160, 160,
                         (104, 98, 129, 105, 120), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], it["ITEM_FOCUS_SASH"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 50, 50,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], it["ITEM_SITRUS_BERRY"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 140, 200,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_MEGA}",
            f"ACTION 0 1 {A_MOVE} 0 1 1 0 {G_TERA}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_MOVE} 0 0 1 0 {G_NONE}",
            "STEPS 1",
        ])
        # Ultra Burst -> Z-Move co-use on Necrozma Dusk Mane, plus Primal Groudon switch-in free.
        res_ub_z = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 61",
            _sim_mon_cmd(0, 0, sp["SPECIES_NECROZMA_DUSK_MANE"], ab["ABILITY_STATIC"], it["ITEM_ULTRANECROZIUM_Z"],
                         (mv["MOVE_PHOTON_GEYSER"], 0, 0, 0), 50, 180, 180,
                         (177, 147, 133, 129, 97), ty["TYPE_PSYCHIC"], ty["TYPE_STEEL"], ty["TYPE_PSYCHIC"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_PIKACHU"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 120, 120,
                         (75, 60, 102, 70, 142), ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"]),
            _sim_mon_cmd(0, 2, sp["SPECIES_GROUDON"], ab["ABILITY_STATIC"], it["ITEM_RED_ORB"],
                         (mv["MOVE_EARTHQUAKE"], 0, 0, 0), 50, 200, 200,
                         (170, 160, 120, 110, 110), ty["TYPE_GROUND"], ty["TYPE_GROUND"], ty["TYPE_GROUND"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], it["ITEM_LEFTOVERS"],
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "MON_STATUS 1 0 " + str(STATUS_BURN),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_ULTRA}",
            f"ACTION 0 1 {A_SWITCH} 0 0 0 2 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "NEXT_STEP",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_ZMOVE}",
            f"ACTION 0 1 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 2",
        ])
        nec = _find_party_mon(res_ub_z, 0, 0)
        grd = _find_party_mon(res_ub_z, 0, 2)
        zard_lo = _find_party_mon(res_indep, 0, 1)
        m_sash = _find_party_mon(res_indep, 1, 0)
        m_sitrus = _find_party_mon(res_indep, 1, 1)
        # Side gimmick independence + exact Focus Sash (1 HP, consumed) + Life Orb recoil + Sitrus Berry consumed.
        indep_ok = (
            (res_indep["gimmickUsedMask"][0] & 1) != 0
            and (res_indep["gimmickUsedMask"][0] & 8) != 0
            and zard_lo["curHp"] < 160
            and m_sash["curHp"] == 1 and m_sash["item"] == 0
            and m_sitrus["item"] == 0
        )
        # Ultra Burst transformed Necrozma AND Z-Move still fired on step 2. Primal Groudon transformed cleanly.
        ub_z_ok = (
            nec["species"] == sp["SPECIES_NECROZMA_ULTRA"]
            and (res_ub_z["gimmickUsedMask"][0] & 2) != 0
            and grd["species"] == sp["SPECIES_GROUDON_PRIMAL"]
            and grd["type1"] == ty["TYPE_GROUND"] and grd["type2"] == ty["TYPE_FIRE"]
            and (res_ub_z["gimmickUsedMask"][0] & 1) == 0
        )
        # Check Doubles vs Singles screens + Burn 0.5x physical.
        res_scr_s = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SIDE_SCREEN 1 5 5 0 0",
            _sim_mon_cmd(0, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_CLOSE_COMBAT"], 0, 0, 0), 50, 200, 200,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_CLOSE_COMBAT']} {G_NONE}",
            "STEPS 0",
        ])
        res_scr_d = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SIDE_SCREEN 1 5 5 0 0",
            _sim_mon_cmd(0, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_CLOSE_COMBAT"], 0, 0, 0), 50, 200, 200,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_CLOSE_COMBAT']} {G_NONE}",
            "STEPS 0",
        ])
        ds = res_scr_s["calcDamage"][0]["maxDamage"]
        dd = res_scr_d["calcDamage"][0]["maxDamage"]
        scr_ok = dd > ds
        check(
            "12. Independent side gimmicks, Ultra Burst+Z, Primal free, Life Orb/Sash/Sitrus, Screens S vs D",
            indep_ok and ub_z_ok and scr_ok,
            f"gMask={res_indep['gimmickUsedMask'][0]} nec={nec['species']} grd={grd['species']} "
            f"sash=({m_sash['curHp']},{m_sash['item']}) sitrusItem={m_sitrus['item']} "
            f"zardHp={zard_lo['curHp']} scrS={ds} scrD={dd}",
        )
    except Exception as exc:
        check("12. Side gimmicks, Ultra Burst+Z, Primal, items, screens", False, str(exc))

    # 13. Direct C11 API parity: Z/Max power tables, B_MEGA_EVO_SPEED_SWAP, Leftovers/Burn, zero-heap check
    try:
        src_text = (mgba_root / "src" / "gba" / "poketopia_ai_battle.c").read_text(encoding="utf-8")
        sim_section = src_text[src_text.index("4-Gimmick ROM-Parity Battle Simulator"):]
        zero_heap = not re.search(r"\b(?:malloc|calloc|realloc)\s*\(", sim_section)

        api_src = f"""
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char** argv) {{
    if (argc < 2) return 2;
    struct PoketopiaAiDatabase baseDb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 3;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) {{
        PoketopiaAiDbDeinit(&baseDb);
        return 4;
    }}

    int z_ok =
        PoketopiaSimGetZMovePower(0, false) == 100 &&
        PoketopiaSimGetZMovePower(55, false) == 100 &&
        PoketopiaSimGetZMovePower(60, false) == 120 &&
        PoketopiaSimGetZMovePower(65, false) == 120 &&
        PoketopiaSimGetZMovePower(70, false) == 140 &&
        PoketopiaSimGetZMovePower(75, false) == 140 &&
        PoketopiaSimGetZMovePower(80, false) == 160 &&
        PoketopiaSimGetZMovePower(85, false) == 160 &&
        PoketopiaSimGetZMovePower(90, false) == 175 &&
        PoketopiaSimGetZMovePower(95, false) == 175 &&
        PoketopiaSimGetZMovePower(100, false) == 180 &&
        PoketopiaSimGetZMovePower(110, false) == 185 &&
        PoketopiaSimGetZMovePower(120, false) == 190 &&
        PoketopiaSimGetZMovePower(125, false) == 190 &&
        PoketopiaSimGetZMovePower(130, false) == 195 &&
        PoketopiaSimGetZMovePower(140, false) == 200 &&
        PoketopiaSimGetZMovePower(200, false) == 200 &&
        PoketopiaSimGetZMovePower(0, true) == 180;

    int m_ok =
        PoketopiaSimGetMaxMovePower(40, {ty['TYPE_FIGHTING']}) == 70 &&
        PoketopiaSimGetMaxMovePower(50, {ty['TYPE_POISON']}) == 75 &&
        PoketopiaSimGetMaxMovePower(60, {ty['TYPE_FIGHTING']}) == 80 &&
        PoketopiaSimGetMaxMovePower(70, {ty['TYPE_FIGHTING']}) == 85 &&
        PoketopiaSimGetMaxMovePower(90, {ty['TYPE_FIGHTING']}) == 90 &&
        PoketopiaSimGetMaxMovePower(120, {ty['TYPE_POISON']}) == 95 &&
        PoketopiaSimGetMaxMovePower(150, {ty['TYPE_FIGHTING']}) == 100 &&
        PoketopiaSimGetMaxMovePower(40, {ty['TYPE_FIRE']}) == 90 &&
        PoketopiaSimGetMaxMovePower(50, {ty['TYPE_FIRE']}) == 100 &&
        PoketopiaSimGetMaxMovePower(60, {ty['TYPE_FIRE']}) == 110 &&
        PoketopiaSimGetMaxMovePower(70, {ty['TYPE_FIRE']}) == 120 &&
        PoketopiaSimGetMaxMovePower(90, {ty['TYPE_FIRE']}) == 130 &&
        PoketopiaSimGetMaxMovePower(120, {ty['TYPE_FIRE']}) == 140 &&
        PoketopiaSimGetMaxMovePower(150, {ty['TYPE_FIRE']}) == 150;

    /* B_MEGA_EVO_SPEED_SWAP: speedSwapped preserves Speed across Mega Evolution. */
    struct PoketopiaSimState st;
    memset(&st, 0, sizeof(st));
    st.format = POKE_AI_FORMAT_SINGLES;
    st.activeIdx[0][0] = 0; st.activeIdx[0][1] = POKE_SIM_SLOT_NONE;
    st.activeIdx[1][0] = 0; st.activeIdx[1][1] = POKE_SIM_SLOT_NONE;
    st.party[0][0].species = {sp['SPECIES_BEEDRILL']}u;
    st.party[0][0].baseSpecies = {sp['SPECIES_BEEDRILL']}u;
    st.party[0][0].item = {it['ITEM_BEEDRILLITE']}u;
    st.party[0][0].moves[0] = {mv['MOVE_IRON_HEAD']}u;
    st.party[0][0].level = 50; st.party[0][0].curHp = 140; st.party[0][0].maxHp = 140; st.party[0][0].baseMaxHp = 140;
    st.party[0][0].stats[0] = 110; st.party[0][0].stats[1] = 60; st.party[0][0].stats[2] = 65; st.party[0][0].stats[3] = 100; st.party[0][0].stats[4] = 88;
    st.party[0][0].type1 = {ty['TYPE_BUG']}u; st.party[0][0].type2 = {ty['TYPE_POISON']}u;
    st.party[0][0].canGimmickMask = 0x7F; st.party[0][0].speedSwapped = 1;
    st.party[1][0].species = {sp['SPECIES_MACHAMP']}u;
    st.party[1][0].baseSpecies = {sp['SPECIES_MACHAMP']}u;
    st.party[1][0].item = {it['ITEM_LEFTOVERS']}u;
    st.party[1][0].moves[0] = {mv['MOVE_CLOSE_COMBAT']}u;
    st.party[1][0].level = 50; st.party[1][0].curHp = 160; st.party[1][0].maxHp = 160; st.party[1][0].baseMaxHp = 160;
    st.party[1][0].stats[0] = 150; st.party[1][0].stats[1] = 100; st.party[1][0].stats[2] = 85; st.party[1][0].stats[3] = 105; st.party[1][0].stats[4] = 75;
    st.party[1][0].type1 = {ty['TYPE_FIGHTING']}u; st.party[1][0].type2 = {ty['TYPE_FIGHTING']}u;

    /* Check Burn 0.5x physical reduction before stepping. */
    struct PoketopiaSimDamageResult dNorm, dBurn;
    PoketopiaSimCalcDamage(&bdb, &st, 1, 0, 0, 0, {mv['MOVE_CLOSE_COMBAT']}u, POKE_AIB_ROM_GIMMICK_NONE, &dNorm);
    st.party[1][0].status1 = POKE_SIM_STATUS1_BURN;
    PoketopiaSimCalcDamage(&bdb, &st, 1, 0, 0, 0, {mv['MOVE_CLOSE_COMBAT']}u, POKE_AIB_ROM_GIMMICK_NONE, &dBurn);

    struct PoketopiaSimJointAction act;
    memset(&act, 0, sizeof(act));
    act.actions[0][0].actionType = POKE_SIM_ACT_MOVE;
    act.actions[0][0].targetSide = 1;
    act.actions[0][0].gimmickReq = POKE_AIB_ROM_GIMMICK_MEGA;
    act.actions[1][0].actionType = POKE_SIM_ACT_NONE;
    uint32_t rng = 123u;
    bool stepOk = PoketopiaSimStepTurn(&bdb, &st, &act, &rng);
    /* Leftovers (+10) and Burn (-10) cancel on Machamp after taking Iron Head (if alive). */
    int swap_ok = stepOk && st.party[0][0].species == {sp['SPECIES_BEEDRILL_MEGA']}u && st.party[0][0].stats[4] == 88;
    int burn_ok = dBurn.maxDamage > 0 && dBurn.maxDamage <= (dNorm.maxDamage / 2) + 1;

    /* Isolate Leftovers +10 vs Burn -10 exact EoT arithmetic. */
    st.party[1][0].curHp = 100;
    st.party[1][0].status1 = 0;
    act.actions[0][0].actionType = POKE_SIM_ACT_NONE;
    PoketopiaSimStepTurn(&bdb, &st, &act, &rng);
    int left_ok = (st.party[1][0].curHp == 110);
    st.party[1][0].item = 0;
    st.party[1][0].status1 = POKE_SIM_STATUS1_BURN;
    PoketopiaSimStepTurn(&bdb, &st, &act, &rng);
    int burn_chip_ok = (st.party[1][0].curHp == 100);

    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    printf("{{\\"z\\":%d,\\"m\\":%d,\\"swap\\":%d,\\"burn\\":%d,\\"left\\":%d,\\"chip\\":%d}}\\n",
           z_ok, m_ok, swap_ok, burn_ok, left_ok, burn_chip_ok);
    return (z_ok && m_ok && swap_ok && burn_ok && left_ok && burn_chip_ok) ? 0 : 1;
}}
"""
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "sim_api.c"
            bpath = Path(td) / "sim_api"
            cpath.write_text(api_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(cpath), "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("13. C API Z/Max tables, Speed Swap, Leftovers/Burn, zero-heap", False, comp.stderr)
            else:
                run_api = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, check=False)
                adata = json.loads(run_api.stdout)
                check(
                    "13. C API Z/Max tables, Speed Swap, Leftovers/Burn, zero-heap",
                    zero_heap and run_api.returncode == 0,
                    f"zeroHeap={zero_heap} {adata}",
                )
    except Exception as exc:
        check("13. C API Z/Max tables, Speed Swap, Leftovers/Burn, zero-heap", False, str(exc))

    # 14. Critical #1: Dynamax residual Burn/Leftovers/Life Orb/Sitrus use baseMaxHp (not inflated maxHp)
    try:
        res_dmax_res = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 71",
            # Slot 0: Dynamaxed (160 baseMaxHp -> 320 maxHp) w/ Burn + Life Orb attacking slot 0 of side 1.
            # Expect: LO recoil = 16 (not 32), Burn chip = 10 (not 20) -> 320 - 16 - 10 = 294.
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], it["ITEM_LIFE_ORB"],
                         (mv["MOVE_FLAMETHROWER"], 0, 0, 0), 50, 320, 320,
                         (104, 98, 129, 105, 130), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10, 0x6F),
            # Slot 1: Dynamaxed (160 baseMaxHp -> 320 maxHp) w/ Leftovers at 200/320.
            # Expect: Leftovers heal = +10 (not +20) -> 210.
            _sim_mon_cmd(0, 1, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], it["ITEM_LEFTOVERS"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 320,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], 10),
            # Side 1 slot 1: Dynamaxed (160 baseMaxHp -> 320 maxHp) w/ Sitrus Berry at 160/320 (50% threshold)
            # Hit by non-KO tackle? Better: test Sitrus directly via Charizard hitting 170/320 down below 160/320.
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], it["ITEM_SITRUS_BERRY"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 240, 320,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], 10),
            "MON_GIMMICK 0 0 4 3 160 4",
            "MON_GIMMICK 0 1 4 3 160 4",
            "MON_GIMMICK 1 0 4 3 160 4",
            f"MON_STATUS 0 0 {STATUS_BURN}",
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 0 1 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        z_r = _find_party_mon(res_dmax_res, 0, 0)
        m_left = _find_party_mon(res_dmax_res, 0, 1)
        m_sit = _find_party_mon(res_dmax_res, 1, 0)
        hit_sit = [d for d in res_dmax_res["damageLog"] if d["defSide"] == 1][0]["damage"]
        expected_sit_hp = 240 - hit_sit + 40  # baseMaxHp=160 -> heal 40 (not 80)
        c1_ok = (
            z_r["curHp"] == 294
            and m_left["curHp"] == 210
            and m_sit["item"] == 0
            and m_sit["curHp"] == expected_sit_hp
        )
        check(
            "14. Dynamax LO/Burn/Leftovers/Sitrus use baseMaxHp (16/10/10/40, not doubled)",
            c1_ok,
            f"zardHp={z_r['curHp']}(exp=294) leftHp={m_left['curHp']}(exp=210) "
            f"sitrusHp={m_sit['curHp']}(exp={expected_sit_hp},hit={hit_sit},item={m_sit['item']})",
        )
    except Exception as exc:
        check("14. Dynamax baseMaxHp residual math", False, str(exc))

    # 15. Critical #2: Unseen Fist & Piercing Drill require CONTACT (not just POKE_AI_CAT_PHYSICAL)
    try:
        res_contact = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 55",
            _sim_mon_cmd(0, 0, sp["SPECIES_URSHIFU"], ab["ABILITY_UNSEEN_FIST"], 0,
                         (mv["MOVE_CLOSE_COMBAT"], mv["MOVE_ROCK_SLIDE"], 0, 0), 50, 180, 180,
                         (160, 120, 80, 80, 140), ty["TYPE_FIGHTING"], ty["TYPE_DARK"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_URSHIFU"], ab["ABILITY_PIERCING_DRILL"], 0,
                         (mv["MOVE_CLOSE_COMBAT"], mv["MOVE_EARTHQUAKE"], 0, 0), 50, 180, 180,
                         (160, 120, 80, 80, 130), ty["TYPE_FIGHTING"], ty["TYPE_DARK"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 1 1 0 0 {G_NONE}",  # Rock Slide (non-contact physical) -> 0x!
            f"ACTION 0 1 {A_MOVE} 1 1 0 0 {G_NONE}",  # Earthquake (non-contact physical) -> 0x!
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        nc_hits = [d for d in res_contact["damageLog"] if d["defSide"] == 1]
        # Verify cpp-folded contact/sound flags in moves_ai_meta.tsv (e.g. Fake Out "8 >= 3", Howl "8 >= 7").
        mflags_map = {}
        for ln in (assets_dir / "moves_ai_meta.tsv").read_text(encoding="utf-8").splitlines():
            ps = ln.strip().split("\t")
            if len(ps) >= 8 and ps[0].isdigit():
                mflags_map[int(ps[0])] = int(ps[7], 16)
        folded_ok = (
            bool(mflags_map.get(mv["MOVE_FAKE_OUT"], 0) & (1 << 44))
            and not bool(mflags_map.get(mv["MOVE_ROCK_SLIDE"], 0) & (1 << 44))
            and not bool(mflags_map.get(mv["MOVE_EARTHQUAKE"], 0) & (1 << 44))
            and bool(mflags_map.get(mv["MOVE_CLOSE_COMBAT"], 0) & (1 << 44))
            and bool(mflags_map.get(mv["MOVE_HYPER_VOICE"], 0) & (1 << 45))
        )
        c2_ok = (
            _find_party_mon(res_contact, 1, 0)["curHp"] == 400
            and len(nc_hits) == 2
            and all(h["protectScale256"] == 0 and h["damage"] == 0 and h["blocked"] for h in nc_hits)
            and folded_ok
        )
        check(
            "15. Unseen Fist & Piercing Drill block non-contact physical moves (Rock Slide/EQ -> 0x)",
            c2_ok,
            f"machHp={_find_party_mon(res_contact, 1, 0)['curHp']} hits={[(h['moveId'], h['protectScale256'], h['damage']) for h in nc_hits]} folded={folded_ok}",
        )
    except Exception as exc:
        check("15. Unseen Fist & Piercing Drill contact gating", False, str(exc))

    # 16. Critical #3: Doubles spread snapshots target count on KO & applies Life Orb recoil once
    try:
        # Target 0 has 1 HP (KOs on hit 1); target 1 has 300 HP and must STILL take 0.75x spread dmg.
        res_sp_lo = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 29",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], it["ITEM_LIFE_ORB"],
                         (mv["MOVE_HEAT_WAVE"], 0, 0, 0), 50, 200, 200,
                         (104, 98, 130, 105, 130), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 1, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
            f"CALC_DMG 0 0 1 1 {mv['MOVE_HEAT_WAVE']} {G_NONE}",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        z_sp = _find_party_mon(res_sp_lo, 0, 0)
        calc_t1 = res_sp_lo["calcDamage"][0]
        t1_log = [d for d in res_sp_lo["damageLog"] if d["defSide"] == 1 and d["defFlank"] == 1]
        c3_ok = (
            z_sp["curHp"] == 180  # LO recoil = 200/10 = 20 ONCE (not 40 -> 160)!
            and len(t1_log) == 1
            and calc_t1["minDamage"] <= t1_log[0]["damage"] <= calc_t1["maxDamage"]
        )
        check(
            "16. Doubles spread snapshots 0.75x after 1st KO & applies Life Orb recoil once",
            c3_ok,
            f"zardHp={z_sp['curHp']}(exp=180) t1Dmg={t1_log[0]['damage'] if t1_log else -1} "
            f"range=[{calc_t1['minDamage']},{calc_t1['maxDamage']}]",
        )
    except Exception as exc:
        check("16. Spread target snapshot and single Life Orb recoil", False, str(exc))

    # 17. Important #4: Flinched mon keeps Z-Move; Throat Chop sound block vs Z bypass; AV blocks status Z-Move
    try:
        res_z_flinch = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 77",
            _sim_mon_cmd(0, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_FAKE_OUT"], 0, 0, 0), 50, 200, 200,
                         (135, 110, 90, 110, 90), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_PIKACHU"], ab["ABILITY_STATIC"], it["ITEM_ELECTRIUM_Z"],
                         (mv["MOVE_THUNDERBOLT"], 0, 0, 0), 50, 200, 200,
                         (75, 60, 102, 70, 142), ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_ZMOVE}",
            "STEPS 1",
        ])
        res_tc_av = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 77",
            # Side 0 slot 0: Throat Chop active, normal Hyper Voice (sound) must be blocked.
            _sim_mon_cmd(0, 0, sp["SPECIES_PIKACHU"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_HYPER_VOICE"], 0, 0, 0), 50, 150, 150,
                         (75, 60, 102, 70, 142), ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"]),
            # Side 0 slot 1: Throat Chop active, Z-Move Hyper Voice MUST bypass Throat Chop.
            _sim_mon_cmd(0, 1, sp["SPECIES_PIKACHU"], ab["ABILITY_STATIC"], it["ITEM_NORMALIUM_Z"],
                         (mv["MOVE_HYPER_VOICE"], 0, 0, 0), 50, 150, 150,
                         (75, 60, 102, 70, 130), ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            f"MON_VOLATILE 0 0 1 0 0 0 0 0 0 0 0 2",
            f"MON_VOLATILE 0 1 1 0 0 0 0 0 0 0 0 2",
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 1 0 0 {G_ZMOVE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        res_av_z = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 77",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], it["ITEM_ASSAULT_VEST"],
                         (mv["MOVE_WILL_O_WISP"], 0, 0, 0), 50, 160, 160,
                         (104, 98, 129, 105, 130), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_ZMOVE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        pika_fl = _find_party_mon(res_z_flinch, 1, 0)
        tc_hits = [d for d in res_tc_av["damageLog"] if d["defSide"] == 1]
        av_opp = _find_party_mon(res_av_z, 1, 0)
        i4_ok = (
            (res_z_flinch["gimmickUsedMask"][1] & 2) == 0
            and (pika_fl["hasUsedGimmick"] & 2) == 0
            and len(tc_hits) == 1 and tc_hits[0]["atkFlank"] == 1 and tc_hits[0]["damage"] > 0
            and av_opp["status1"] == 0
        )
        check(
            "17. Flinched mon retains Z-Move; Throat Chop blocks sound / Z bypasses; AV blocks status Z-Move",
            i4_ok,
            f"flinchZMask={res_z_flinch['gimmickUsedMask'][1]} tcHits={[(h['atkFlank'], h['damage']) for h in tc_hits]} avOppStatus={av_opp['status1']}",
        )
    except Exception as exc:
        check("17. Z-Move deferral, Throat Chop, and AV status Z-Move", False, str(exc))

    # 18. Important #5: Stellar boost NOT consumed on Protect block or Ghost immunity
    try:
        res_st_blk = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 9",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_FLAMETHROWER"], 0, 0, 0),
                         50, 200, 200, (104, 98, 130, 105, 130),
                         ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_STELLAR"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_CLOSE_COMBAT"], 0, 0, 0),
                         50, 200, 200, (150, 100, 85, 105, 120),
                         ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_STELLAR"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 400, 400,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_GENGAR"], ab["ABILITY_LEVITATE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (85, 80, 150, 95, 70), ty["TYPE_GHOST"], ty["TYPE_POISON"], ty["TYPE_GHOST"]),
            "MON_GIMMICK 0 0 5 0 200 8",
            "MON_GIMMICK 0 1 5 0 200 8",
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",  # Blocked by Protect -> no Stellar consume
            f"ACTION 0 1 {A_MOVE} 0 1 1 0 {G_NONE}",  # Ghost immunity -> no Stellar consume
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 1 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        check(
            "18. Stellar Tera boost NOT consumed on Protect block or Ghost immunity",
            res_st_blk["stellarUsedTypeMask"][0] == 0,
            f"stellarMask={res_st_blk['stellarUsedTypeMask'][0]}",
        )
    except Exception as exc:
        check("18. Stellar boost non-consumption on block/immunity", False, str(exc))

    # 19. Important #8 & #9: Fainted ally does not retarget foe; Dynamax flinch immunity & Disable bypass
    try:
        res_ally_dead = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1",
            "SEED 13",
            _sim_mon_cmd(0, 0, sp["SPECIES_HITMONCHAN"], ab["ABILITY_STATIC"], 0,
                         (mv["MOVE_VACUUM_WAVE"], 0, 0, 0), 50, 140, 140,
                         (125, 99, 55, 130, 120), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_TERAPAGOS_NORMAL"], ab["ABILITY_STATIC"], it["ITEM_WEAKNESS_POLICY"],
                         (mv["MOVE_TERA_BLAST"], 0, 0, 0), 50, 0, 200,
                         (85, 105, 120, 105, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_STELLAR"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MACHAMP"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (150, 100, 85, 105, 75), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"]),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 0 1 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        res_dmax_flinch_dis = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0",
            "SEED 19",
            _sim_mon_cmd(0, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_FAKE_OUT"], 0, 0, 0), 50, 300, 300,
                         (135, 110, 90, 110, 120), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_FLAMETHROWER"], 0, 0, 0), 50, 320, 320,
                         (104, 98, 129, 105, 100), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10),
            "MON_GIMMICK 1 0 4 3 160 4",
            f"MON_VOLATILE 1 0 1 0 0 0 3 {mv['MOVE_FLAMETHROWER']} 0 0 0",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        opp_ally = _find_party_mon(res_ally_dead, 1, 0)
        incin_df = _find_party_mon(res_dmax_flinch_dis, 0, 0)
        i89_ok = opp_ally["curHp"] == 300 and incin_df["curHp"] < 300
        check(
            "19. Fainted ally does not retarget foe; Dynamax resists Fake Out flinch & bypasses Disable",
            i89_ok,
            f"oppAllyHp={opp_ally['curHp']}(exp=300) incinAfterDmaxHp={incin_df['curHp']}(<300)",
        )
    except Exception as exc:
        check("19. Fainted ally target & Dynamax flinch/Disable", False, str(exc))

    # 20. Important #7: Automated parity check for every SIM_MOVE_*/SIM_ITEM_*/SIM_SPECIES_* ID vs ROM headers
    try:
        src_text = (mgba_root / "src" / "gba" / "poketopia_ai_battle.c").read_text(encoding="utf-8")
        mismatches: list[str] = []
        checked_ids = 0
        for kind, prefix, table in (
            ("MOVE", "MOVE_", mv),
            ("ITEM", "ITEM_", it),
            ("SPECIES", "SPECIES_", sp),
        ):
            for match in re.finditer(rf"^#define\s+SIM_({kind}_[A-Z0-9_]+)\s+(\d+)u\b", src_text, re.MULTILINE):
                sym, val = match.group(1), int(match.group(2))
                checked_ids += 1
                exp = table.get(sym)
                if exp != val:
                    mismatches.append(f"{sym}: c={val} rom={exp}")
        check(
            "20. All SIM_MOVE_*/SIM_ITEM_*/SIM_SPECIES_* macros match emerald-poketopia headers",
            checked_ids >= 50 and not mismatches,
            f"checked={checked_ids} mismatches={mismatches[:5]}",
        )
    except Exception as exc:
        check("20. SIM_* ID parity vs ROM headers", False, str(exc))

    # Balance mode mask bits matching POKE_AI_BALANCE_MASK_*.
    BM_STATS_TYPES = 1 << 0
    BM_ABILITIES = 1 << 1
    BM_ITEMS = 1 << 2
    BM_MOVES = 1 << 3
    BM_PASSIVE = 1 << 5
    BM_CHAMPIONS = 1 << 6

    # 21. Dual-ability stacking, Pass 0 -> Pass 1 switch-in order, duplicate suppression, NG & Mold Breaker
    try:
        # 21a. Burned Guts (normal) + Huge Power (passive) stacks to 3.0x without burn penalty;
        #      duplicate Frost Aura + Frost Aura must NOT double-stack; PASSIVE off ignores passive.
        r_stack = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_PASSIVE}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_AZUMARILL"], ab["ABILITY_GUTS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            f"MON_PASSIVE 0 0 {ab['ABILITY_HUGE_POWER']}",
            f"MON_STATUS 0 0 {STATUS_BURN}",
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_TACKLE']} {G_NONE}",
            "STEPS 0",
        ])
        r_guts_only = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_AZUMARILL"], ab["ABILITY_GUTS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            f"MON_PASSIVE 0 0 {ab['ABILITY_HUGE_POWER']}",
            f"MON_STATUS 0 0 {STATUS_BURN}",
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_TACKLE']} {G_NONE}",
            "STEPS 0",
        ])
        # Duplicate Frost Aura must match single Frost Aura exactly.
        r_fa_one = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_PASSIVE}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_FROST_AURA"], 0,
                         (mv["MOVE_ICE_BEAM"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_ICE_BEAM']} {G_NONE}",
            "STEPS 0",
        ])
        r_fa_dup = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_PASSIVE}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_FROST_AURA"], 0,
                         (mv["MOVE_ICE_BEAM"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            f"MON_PASSIVE 0 0 {ab['ABILITY_CUSTOM_FROST_AURA']}",
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_ICE_BEAM']} {G_NONE}",
            "STEPS 0",
        ])
        # Switch-in Pass 0 Drizzle + Pass 1 Drought -> ends Sun; Intimidate + Drought both fire.
        r_sw_order = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_PASSIVE}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_TYRANITAR"], ab["ABILITY_DRIZZLE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            f"MON_PASSIVE 0 0 {ab['ABILITY_DROUGHT']}",
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            "SWITCH_IN 0 0 0",
            "STEPS 0",
        ])
        r_sw_both = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_PASSIVE}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            f"MON_PASSIVE 0 0 {ab['ABILITY_DROUGHT']}",
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            "SWITCH_IN 0 0 0",
            "STEPS 0",
        ])
        # Neutralizing Gas (on foe's passive slot) suppresses incoming Intimidate + Drought.
        r_ng = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_PASSIVE}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            f"MON_PASSIVE 0 0 {ab['ABILITY_DROUGHT']}",
            _sim_mon_cmd(1, 0, sp["SPECIES_WEEZING_GALAR"], ab["ABILITY_LEVITATE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_POISON"], ty["TYPE_FAIRY"], ty["TYPE_POISON"]),
            f"MON_PASSIVE 1 0 {ab['ABILITY_NEUTRALIZING_GAS']}",
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            "SWITCH_IN 0 0 0",
            "STEPS 0",
        ])
        # Mold Breaker bypasses breakable passive Tempest Veil & passive Last Spark Sturdy.
        r_mb = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_PASSIVE}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_EXCADRILL"], ab["ABILITY_MOLD_BREAKER"], 0,
                         (mv["MOVE_EARTHQUAKE"], 0, 0, 0), 50, 200, 200,
                         (200, 100, 100, 100, 120), ty["TYPE_GROUND"], ty["TYPE_STEEL"], ty["TYPE_GROUND"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 100, 100,
                         (100, 80, 100, 80, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            f"MON_PASSIVE 1 0 {ab['ABILITY_CUSTOM_TEMPEST_VEIL']}",
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_EARTHQUAKE']} {G_NONE}",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_mb_ls = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_PASSIVE}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_EXCADRILL"], ab["ABILITY_MOLD_BREAKER"], 0,
                         (mv["MOVE_EARTHQUAKE"], 0, 0, 0), 50, 200, 200,
                         (200, 100, 100, 100, 120), ty["TYPE_GROUND"], ty["TYPE_STEEL"], ty["TYPE_GROUND"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 100, 100,
                         (100, 80, 100, 80, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            f"MON_PASSIVE 1 0 {ab['ABILITY_CUSTOM_LAST_SPARK']}",
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        d_stack = r_stack["calcDamage"][0]["expectedDamage"]
        d_guts = r_guts_only["calcDamage"][0]["expectedDamage"]
        foe_both = _find_party_mon(r_sw_both, 1, 0)
        foe_ng = _find_party_mon(r_ng, 1, 0)
        mb_def = _find_party_mon(r_mb, 1, 0)
        mb_ls_def = _find_party_mon(r_mb_ls, 1, 0)
        dual_ok = (
            d_stack > d_guts * 1.8
            and r_fa_one["calcDamage"][0]["expectedDamage"] == r_fa_dup["calcDamage"][0]["expectedDamage"]
            and r_sw_order["weather"] == W_SUN
            and r_sw_both["weather"] == W_SUN and foe_both["statStages"][0] == -1
            and r_ng["weather"] == W_NONE and foe_ng["statStages"][0] == 0
            and r_mb["calcDamage"][0]["typeEffX4"] == 4 and mb_def["fainted"]
            and mb_ls_def["fainted"] and mb_ls_def["curHp"] == 0
        )
        check(
            "21. Dual-ability stacking, dup suppression, PASSIVE OFF, Pass0->1 overwrite, NG & Mold Breaker",
            dual_ok,
            f"stack={d_stack} gutsOnly={d_guts} swW={r_sw_order['weather']} both=({r_sw_both['weather']},{foe_both['statStages'][0]}) ng=({r_ng['weather']},{foe_ng['statStages'][0]}) mbEff={r_mb['calcDamage'][0]['typeEffX4']}",
        )
    except Exception as exc:
        check("21. Dual-ability engine", False, str(exc))

    # 22. Custom abilities offensive: FROST_AURA, IRON_WILL, ARCANE_LENS, LAST_SPARK
    try:
        # Neutral baseline: Lv50, 100 atk/spa vs 100 def/spd, non-STAB Normal mon.
        def _base_dmg_case(atk_ab, move_id, atk_hp=200, atk_max=200, def_ab=None, def_max=300, mask=0):
            lines = [
                "FORMAT 0", f"BALANCE_MASK {mask}", "SEED 7",
                _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], atk_ab, 0,
                             (move_id, 0, 0, 0), 50, atk_hp, atk_max,
                             (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
                _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], def_ab if def_ab is not None else ab["ABILITY_IMMUNITY"], 0,
                             (mv["MOVE_TACKLE"], 0, 0, 0), 50, def_max, def_max,
                             (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
                "ACTIVE 0 0 0", "ACTIVE 1 0 0",
                f"CALC_DMG 0 0 1 0 {move_id} {G_NONE}",
                f"CALC_ACC 0 0 1 0 {move_id}",
                "STEPS 0",
            ]
            return _run_sim_step(cli_bin, assets_dir, lines)

        ice_base = _base_dmg_case(ab["ABILITY_IMMUNITY"], mv["MOVE_ICE_BEAM"])["calcDamage"][0]["expectedDamage"]
        ice_fa = _base_dmg_case(ab["ABILITY_CUSTOM_FROST_AURA"], mv["MOVE_ICE_BEAM"])["calcDamage"][0]["expectedDamage"]
        steel_base = _base_dmg_case(ab["ABILITY_IMMUNITY"], mv["MOVE_IRON_HEAD"])["calcDamage"][0]["expectedDamage"]
        steel_iw = _base_dmg_case(ab["ABILITY_CUSTOM_IRON_WILL"], mv["MOVE_IRON_HEAD"])["calcDamage"][0]["expectedDamage"]
        # Iron Will blocks Fake Out flinch AND Intimidate, but NOT Parting Shot.
        r_iw_flinch = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_FAKE_OUT"], mv["MOVE_PARTING_SHOT"], 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 150), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_BASTIODON"], ab["ABILITY_CUSTOM_IRON_WILL"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            "SWITCH_IN 0 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_iw_ps = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_PARTING_SHOT"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 150), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_BASTIODON"], ab["ABILITY_CUSTOM_IRON_WILL"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        sp_base = _base_dmg_case(ab["ABILITY_IMMUNITY"], mv["MOVE_FOCUS_BLAST"])
        sp_al = _base_dmg_case(ab["ABILITY_CUSTOM_ARCANE_LENS"], mv["MOVE_FOCUS_BLAST"])
        ph_al = _base_dmg_case(ab["ABILITY_CUSTOM_ARCANE_LENS"], mv["MOVE_TACKLE"])["calcDamage"][0]["expectedDamage"]
        ph_base = _base_dmg_case(ab["ABILITY_IMMUNITY"], mv["MOVE_TACKLE"])["calcDamage"][0]["expectedDamage"]
        # Last Spark: 1.5x Electric at hp == maxHp // 3, 1.0x at maxHp // 3 + 1, Sturdy 1 HP survival.
        el_base = _base_dmg_case(ab["ABILITY_IMMUNITY"], mv["MOVE_THUNDERBOLT"], 100, 300)["calcDamage"][0]["expectedDamage"]
        el_ls_on = _base_dmg_case(ab["ABILITY_CUSTOM_LAST_SPARK"], mv["MOVE_THUNDERBOLT"], 100, 300)["calcDamage"][0]["expectedDamage"]
        el_ls_off = _base_dmg_case(ab["ABILITY_CUSTOM_LAST_SPARK"], mv["MOVE_THUNDERBOLT"], 101, 300)["calcDamage"][0]["expectedDamage"]
        r_ls_sturdy = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_EARTHQUAKE"], 0, 0, 0), 50, 200, 200,
                         (250, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_MAGNEZONE"], ab["ABILITY_CUSTOM_LAST_SPARK"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 100, 100,
                         (100, 80, 100, 80, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        iw_incin = _find_party_mon(r_iw_flinch, 0, 0)
        iw_bast = _find_party_mon(r_iw_flinch, 1, 0)
        iw_ps_bast = _find_party_mon(r_iw_ps, 1, 0)
        ls_def = _find_party_mon(r_ls_sturdy, 1, 0)
        off_ok = (
            abs(ice_fa / ice_base - 1.30) < 0.05
            and abs(steel_iw / steel_base - 1.30) < 0.05
            and iw_bast["statStages"][0] == 0 and iw_incin["curHp"] < 200
            and iw_ps_bast["statStages"][0] == -1
            and abs(sp_al["calcDamage"][0]["expectedDamage"] / sp_base["calcDamage"][0]["expectedDamage"] - 1.15) < 0.05
            and sp_al["calcAccuracy"][0] == 84 and sp_base["calcAccuracy"][0] == 70
            and ph_al == ph_base
            and abs(el_ls_on / el_base - 1.50) < 0.05 and el_ls_off == el_base
            and ls_def["curHp"] == 1 and not ls_def["fainted"]
        )
        check(
            "22. Custom offensive abilities: FROST_AURA, IRON_WILL, ARCANE_LENS, LAST_SPARK",
            off_ok,
            f"ice={ice_fa}/{ice_base} steel={steel_iw}/{steel_base} iw=({iw_bast['statStages'][0]},{iw_incin['curHp']},{iw_ps_bast['statStages'][0]}) al=({sp_al['calcDamage'][0]['expectedDamage']}/{sp_base['calcDamage'][0]['expectedDamage']},acc={sp_al['calcAccuracy'][0]}) ls=({el_ls_on}/{el_base},off={el_ls_off},hp={ls_def['curHp']})",
        )
    except Exception as exc:
        check("22. Custom offensive abilities", False, str(exc))

    # 23. Custom defensive & speed abilities: TEMPEST_VEIL, LUNAR_GUARD, CHRONO_STEP
    try:
        r_tv = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_EARTHQUAKE"], mv["MOVE_BRAVE_BIRD"], mv["MOVE_TACKLE"], 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_TEMPEST_VEIL"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_EARTHQUAKE']} {G_NONE}",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_BRAVE_BIRD']} {G_NONE}",
            "STEPS 0",
        ])
        r_tv_base = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_BRAVE_BIRD"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_BRAVE_BIRD']} {G_NONE}",
            "STEPS 0",
        ])
        r_lg = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_CRUNCH"], mv["MOVE_SHADOW_BALL"], mv["MOVE_WICKED_BLOW"], mv["MOVE_TACKLE"]), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_LUNAR_GUARD"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_WATER"], ty["TYPE_WATER"], ty["TYPE_WATER"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_CRUNCH']} {G_NONE}",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_SHADOW_BALL']} {G_NONE}",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_WICKED_BLOW']} {G_NONE}",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_TACKLE']} {G_NONE}",
            "STEPS 0",
        ])
        r_lg_base = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_CRUNCH"], mv["MOVE_SHADOW_BALL"], mv["MOVE_TACKLE"], 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_WATER"], ty["TYPE_WATER"], ty["TYPE_WATER"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_CRUNCH']} {G_NONE}",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_SHADOW_BALL']} {G_NONE}",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_TACKLE']} {G_NONE}",
            "STEPS 0",
        ])
        r_cs_on = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_CHRONO_STEP"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 100, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_cs_off = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_CHRONO_STEP"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 101, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        def_ok = (
            r_tv["calcDamage"][0]["typeEffX4"] == 0
            and abs(r_tv["calcDamage"][1]["expectedDamage"] / r_tv_base["calcDamage"][0]["expectedDamage"] - 0.50) < 0.05
            and abs(r_lg["calcDamage"][0]["expectedDamage"] / r_lg_base["calcDamage"][0]["expectedDamage"] - 0.65) < 0.05
            and abs(r_lg["calcDamage"][1]["expectedDamage"] / r_lg_base["calcDamage"][1]["expectedDamage"] - 0.65) < 0.05
            and r_lg["calcDamage"][2]["isCrit"] == 0
            and r_lg["calcDamage"][3]["expectedDamage"] == r_lg_base["calcDamage"][2]["expectedDamage"]
            and r_cs_on["turnOrder"][0]["side"] == 0 and r_cs_on["turnOrder"][0]["speed"] == 150
            and r_cs_off["turnOrder"][0]["side"] == 1
        )
        check(
            "23. Custom defensive/speed abilities: TEMPEST_VEIL, LUNAR_GUARD, CHRONO_STEP",
            def_ok,
            f"tv=({r_tv['calcDamage'][0]['typeEffX4']},{r_tv['calcDamage'][1]['expectedDamage']}/{r_tv_base['calcDamage'][0]['expectedDamage']}) lg=({r_lg['calcDamage'][0]['expectedDamage']}/{r_lg_base['calcDamage'][0]['expectedDamage']},crit={r_lg['calcDamage'][2]['isCrit']}) cs=({r_cs_on['turnOrder'][0]['side']},{r_cs_on['turnOrder'][0]['speed']},{r_cs_off['turnOrder'][0]['side']})",
        )
    except Exception as exc:
        check("23. Custom defensive/speed abilities", False, str(exc))

    # 24. Custom sustain & team abilities: SOLAR_BLOOM, VENOM_CLOAK, MYSTIC_CHORUS
    try:
        r_sb_base = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"WEATHER {W_SUN} 5", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_ENERGY_BALL"], mv["MOVE_FLAMETHROWER"], 0, 0), 50, 100, 160,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_ENERGY_BALL']} {G_NONE}",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_FLAMETHROWER']} {G_NONE}",
            "STEPS 0",
        ])
        r_sb_on = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"WEATHER {W_SUN} 5", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_SOLAR_BLOOM"], 0,
                         (mv["MOVE_ENERGY_BALL"], mv["MOVE_FLAMETHROWER"], 0, 0), 50, 100, 160,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_ENERGY_BALL']} {G_NONE}",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_FLAMETHROWER']} {G_NONE}",
            "STEPS 1",
        ])
        r_sb_umb = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"WEATHER {W_SUN} 5", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_SOLAR_BLOOM"], it["ITEM_UTILITY_UMBRELLA"],
                         (mv["MOVE_ENERGY_BALL"], 0, 0, 0), 50, 100, 160,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_ENERGY_BALL']} {G_NONE}",
            "STEPS 1",
        ])
        # Venom Cloak absorbs Poison (heals 1/4) and blocks Toxic & Toxic Spikes.
        r_vc = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SLUDGE_BOMB"], mv["MOVE_TOXIC"], 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_VENOM_CLOAK"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 100, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "SIDE_HAZARD 1 0 0 2 0",
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            "SWITCH_IN 1 0 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_vc_tox = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TOXIC"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_VENOM_CLOAK"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # Mystic Chorus: 1/3/6 alive allies -> 1.1x / 1.3x / 1.5x (cap at 5) for SpA, Def, SpD (NOT Phys Atk).
        def _mc_case(alive_count, atk_ab, def_ab, move_id):
            lines = [
                "FORMAT 0", "SEED 7",
                _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], atk_ab, 0,
                             (move_id, 0, 0, 0), 50, 200, 200,
                             (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
                _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], def_ab, 0,
                             (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                             (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            ]
            for extra in range(1, alive_count):
                lines.append(_sim_mon_cmd(0, extra, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                                          (mv["MOVE_TACKLE"], 0, 0, 0), 50, 100, 100,
                                          (80, 80, 80, 80, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]))
                lines.append(_sim_mon_cmd(1, extra, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                                          (mv["MOVE_TACKLE"], 0, 0, 0), 50, 100, 100,
                                          (80, 80, 80, 80, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]))
            lines += ["ACTIVE 0 0 0", "ACTIVE 1 0 0", f"CALC_DMG 0 0 1 0 {move_id} {G_NONE}", "STEPS 0"]
            return _run_sim_step(cli_bin, assets_dir, lines)["calcDamage"][0]["expectedDamage"]

        mc_sp_base = _mc_case(1, ab["ABILITY_IMMUNITY"], ab["ABILITY_IMMUNITY"], mv["MOVE_ICE_BEAM"])
        mc_sp_1 = _mc_case(1, ab["ABILITY_CUSTOM_MYSTIC_CHORUS"], ab["ABILITY_IMMUNITY"], mv["MOVE_ICE_BEAM"])
        mc_sp_3 = _mc_case(3, ab["ABILITY_CUSTOM_MYSTIC_CHORUS"], ab["ABILITY_IMMUNITY"], mv["MOVE_ICE_BEAM"])
        mc_sp_5 = _mc_case(5, ab["ABILITY_CUSTOM_MYSTIC_CHORUS"], ab["ABILITY_IMMUNITY"], mv["MOVE_ICE_BEAM"])
        mc_sp_6 = _mc_case(6, ab["ABILITY_CUSTOM_MYSTIC_CHORUS"], ab["ABILITY_IMMUNITY"], mv["MOVE_ICE_BEAM"])
        mc_ph_base = _mc_case(6, ab["ABILITY_IMMUNITY"], ab["ABILITY_IMMUNITY"], mv["MOVE_IRON_HEAD"])
        mc_ph_atk = _mc_case(6, ab["ABILITY_CUSTOM_MYSTIC_CHORUS"], ab["ABILITY_IMMUNITY"], mv["MOVE_IRON_HEAD"])
        mc_ph_def = _mc_case(5, ab["ABILITY_IMMUNITY"], ab["ABILITY_CUSTOM_MYSTIC_CHORUS"], mv["MOVE_IRON_HEAD"])
        mc_sp_def = _mc_case(5, ab["ABILITY_IMMUNITY"], ab["ABILITY_CUSTOM_MYSTIC_CHORUS"], mv["MOVE_ICE_BEAM"])

        sb_mon = _find_party_mon(r_sb_on, 0, 0)
        sb_umb_mon = _find_party_mon(r_sb_umb, 0, 0)
        vc_mon = _find_party_mon(r_vc, 1, 0)
        vc_tox_mon = _find_party_mon(r_vc_tox, 1, 0)
        sustain_ok = (
            abs(r_sb_on["calcDamage"][0]["expectedDamage"] / r_sb_base["calcDamage"][0]["expectedDamage"] - 1.25) < 0.05
            and abs(r_sb_on["calcDamage"][1]["expectedDamage"] / r_sb_base["calcDamage"][1]["expectedDamage"] - 1.25) < 0.05
            and sb_mon["curHp"] == 110
            and r_sb_umb["calcDamage"][0]["expectedDamage"] == r_sb_base["calcDamage"][0]["expectedDamage"]
            and sb_umb_mon["curHp"] == 100
            and vc_mon["curHp"] == 150 and vc_mon["status1"] == 0 and vc_tox_mon["status1"] == 0
            and abs(mc_sp_1 / mc_sp_base - 1.10) < 0.05
            and abs(mc_sp_3 / mc_sp_base - 1.30) < 0.05
            and abs(mc_sp_5 / mc_sp_base - 1.50) < 0.05
            and mc_sp_6 == mc_sp_5
            and mc_ph_atk == mc_ph_base
            and abs(mc_ph_def / mc_ph_base - (1.0 / 1.5)) < 0.05
            and abs(mc_sp_def / mc_sp_base - (1.0 / 1.5)) < 0.05
        )
        check(
            "24. Custom sustain/team abilities: SOLAR_BLOOM, VENOM_CLOAK, MYSTIC_CHORUS",
            sustain_ok,
            f"sb=({r_sb_on['calcDamage'][0]['expectedDamage']}/{r_sb_base['calcDamage'][0]['expectedDamage']},hp={sb_mon['curHp']},umbHp={sb_umb_mon['curHp']}) vc=({vc_mon['curHp']},{vc_mon['status1']},{vc_tox_mon['status1']}) mc=({mc_sp_1},{mc_sp_3},{mc_sp_5},{mc_sp_6},phAtk={mc_ph_atk}/{mc_ph_base},def={mc_ph_def}/{mc_sp_def})",
        )
    except Exception as exc:
        check("24. Custom sustain/team abilities", False, str(exc))

    # 25. FAST_EATER switch-in berry consumption (Sitrus, Salac+Ripen, Custap, Jaboca, Klutz/Unnerve)
    try:
        r_fe_sit = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_FAST_EATER"], it["ITEM_SITRUS_BERRY"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 120, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0", "STEPS 0",
        ])
        r_fe_salac = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_PASSIVE}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_FAST_EATER"], it["ITEM_SALAC_BERRY"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            f"MON_PASSIVE 0 0 {ab['ABILITY_RIPEN']}",
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0", "STEPS 0",
        ])
        r_fe_custap = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_FAST_EATER"], it["ITEM_CUSTAP_BERRY"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 200), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_fe_jab = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_FAST_EATER"], it["ITEM_JABOCA_BERRY"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0", "STEPS 0",
        ])
        r_fe_un = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_FAST_EATER"], it["ITEM_SITRUS_BERRY"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 120, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_TYRANITAR"], ab["ABILITY_UNNERVE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0", "STEPS 0",
        ])
        m_sit = _find_party_mon(r_fe_sit, 0, 0)
        m_sal = _find_party_mon(r_fe_salac, 0, 0)
        m_cus = _find_party_mon(r_fe_custap, 0, 0)
        m_jab_foe = _find_party_mon(r_fe_jab, 1, 0)
        m_un = _find_party_mon(r_fe_un, 0, 0)
        fe_ok = (
            m_sit["curHp"] == 170 and m_sit["item"] == 0
            and m_sal["statStages"][4] == 2 and m_sal["item"] == 0
            and r_fe_custap["turnOrder"][0]["side"] == 0 and m_cus["item"] == 0 and m_cus["fastEaterCustap"] == 0
            and m_jab_foe["curHp"] == 175 and _find_party_mon(r_fe_jab, 0, 0)["item"] == 0
            and m_un["curHp"] == 120 and m_un["item"] == it["ITEM_SITRUS_BERRY"]
        )
        check(
            "25. FAST_EATER switch-in Sitrus, Salac+Ripen, Custap, Jaboca, and Unnerve block",
            fe_ok,
            f"sit=({m_sit['curHp']},{m_sit['item']}) sal=({m_sal['statStages'][4]},{m_sal['item']}) cus=({r_fe_custap['turnOrder'][0]['side']},{m_cus['fastEaterCustap']}) jab={m_jab_foe['curHp']} un=({m_un['curHp']},{m_un['item']})",
        )
    except Exception as exc:
        check("25. FAST_EATER switch-in berries", False, str(exc))

    # 26. Balance Modes 0..1 (STATS_TYPES + ABILITIES): Slow Start 4T vs 5T, Victory Star 1.2x acc & +1 crit, Mega overlay
    try:
        r_ss_bal = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_ABILITIES}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_REGIGIGAS"], ab["ABILITY_SLOW_START"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0",
            "STEPS 4",
        ])
        r_ss_van = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_REGIGIGAS"], ab["ABILITY_SLOW_START"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0",
            "STEPS 4",
        ])
        r_vs_bal = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_ABILITIES}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_VICTINI"], ab["ABILITY_VICTORY_STAR"], 0,
                         (mv["MOVE_FOCUS_BLAST"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_FOCUS_BLAST']} {G_NONE}",
            f"CALC_ACC 0 0 1 0 {mv['MOVE_FOCUS_BLAST']}",
            "STEPS 0",
        ])
        r_vs_van = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_VICTINI"], ab["ABILITY_VICTORY_STAR"], 0,
                         (mv["MOVE_FOCUS_BLAST"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_FOCUS_BLAST']} {G_NONE}",
            f"CALC_ACC 0 0 1 0 {mv['MOVE_FOCUS_BLAST']}",
            "STEPS 0",
        ])
        # Balance STATS_TYPES Mega Beedrill/Pidgeot check: Beedrill (15) has overridden stats & abilities in balance_species.tsv.
        r_mega_bal = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_STATS_TYPES | BM_ABILITIES}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_BEEDRILL"], ab["ABILITY_SWARM"], it["ITEM_BEEDRILLITE"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (110, 60, 50, 90, 95), ty["TYPE_BUG"], ty["TYPE_POISON"], ty["TYPE_BUG"], 0, 1),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_MEGA}",
            "STEPS 1",
        ])
        r_mega_van = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_BEEDRILL"], ab["ABILITY_SWARM"], it["ITEM_BEEDRILLITE"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (110, 60, 50, 90, 95), ty["TYPE_BUG"], ty["TYPE_POISON"], ty["TYPE_BUG"], 0, 1),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_MEGA}",
            "STEPS 1",
        ])
        ss_bal_t = _find_party_mon(r_ss_bal, 0, 0)["slowStartTurns"]
        ss_van_t = _find_party_mon(r_ss_van, 0, 0)["slowStartTurns"]
        mb_bal_atk = _find_party_mon(r_mega_bal, 0, 0)["stats"][0]
        mb_van_atk = _find_party_mon(r_mega_van, 0, 0)["stats"][0]
        b01_ok = (
            ss_bal_t == 0 and ss_van_t == 1
            and r_vs_bal["calcAccuracy"][0] == 84 and r_vs_van["calcAccuracy"][0] == 77
            and r_vs_bal["calcDamage"][0]["expectedDamage"] > r_vs_van["calcDamage"][0]["expectedDamage"]
            and mb_bal_atk != mb_van_atk
        )
        check(
            "26. Balance 0..1: Slow Start 4T vs 5T, Victory Star 1.2x acc & +1 crit, Mega overlay",
            b01_ok,
            f"ss=({ss_bal_t},{ss_van_t}) vsAcc=({r_vs_bal['calcAccuracy'][0]},{r_vs_van['calcAccuracy'][0]}) vsDmg=({r_vs_bal['calcDamage'][0]['expectedDamage']},{r_vs_van['calcDamage'][0]['expectedDamage']}) megaAtk=({mb_bal_atk},{mb_van_atk})",
        )
    except Exception as exc:
        check("26. Balance Modes 0..1", False, str(exc))

    # 27. Balance Mode 2 (ITEMS 0x04)
    try:
        def _item_dmg(atk_sp, atk_item, move_id, def_sp=None, def_item=0, mask=0, atk_t1=None, def_t1=None):
            t_a = ty["TYPE_NORMAL"] if atk_t1 is None else atk_t1
            t_d = ty["TYPE_NORMAL"] if def_t1 is None else def_t1
            return _run_sim_step(cli_bin, assets_dir, [
                "FORMAT 0", f"BALANCE_MASK {mask}", "SEED 7",
                _sim_mon_cmd(0, 0, atk_sp, ab["ABILITY_IMMUNITY"], atk_item,
                             (move_id, 0, 0, 0), 50, 200, 200,
                             (120, 100, 120, 100, 100), t_a, t_a, t_a),
                _sim_mon_cmd(1, 0, def_sp if def_sp else sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], def_item,
                             (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                             (100, 100, 100, 100, 100), t_d, t_d, t_d),
                "ACTIVE 0 0 0", "ACTIVE 1 0 0",
                f"CALC_DMG 0 0 1 0 {move_id} {G_NONE}",
                f"CALC_ACC 0 0 1 0 {move_id}",
                "STEPS 0",
            ])

        mb_van_r = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_MUSCLE_BAND"], mv["MOVE_EARTHQUAKE"], mask=0)["calcDamage"][0]
        mb_bal_r = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_MUSCLE_BAND"], mv["MOVE_EARTHQUAKE"], mask=BM_ITEMS)["calcDamage"][0]
        wg_van_r = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_WISE_GLASSES"], mv["MOVE_THUNDERBOLT"], mask=0)["calcDamage"][0]
        wg_bal_r = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_WISE_GLASSES"], mv["MOVE_THUNDERBOLT"], mask=BM_ITEMS)["calcDamage"][0]
        mb_van, mb_bal = mb_van_r["maxDamage"], mb_bal_r["maxDamage"]
        pg_van = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_PUNCHING_GLOVE"], mv["MOVE_MACH_PUNCH"], mask=0)["calcDamage"][0]["expectedDamage"]
        pg_bal = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_PUNCHING_GLOVE"], mv["MOVE_MACH_PUNCH"], mask=BM_ITEMS)["calcDamage"][0]["expectedDamage"]
        sd_van = _item_dmg(sp["SPECIES_LATIOS"], it["ITEM_SOUL_DEW"], mv["MOVE_PSYCHIC"], mask=0)["calcDamage"][0]["expectedDamage"]
        sd_bal = _item_dmg(sp["SPECIES_LATIOS"], it["ITEM_SOUL_DEW"], mv["MOVE_PSYCHIC"], mask=BM_ITEMS)["calcDamage"][0]["expectedDamage"]
        dst_van = _item_dmg(sp["SPECIES_HUNTAIL"], it["ITEM_DEEP_SEA_TOOTH"], mv["MOVE_WATERFALL"], mask=0)["calcDamage"][0]["expectedDamage"]
        dst_bal = _item_dmg(sp["SPECIES_HUNTAIL"], it["ITEM_DEEP_SEA_TOOTH"], mv["MOVE_WATERFALL"], mask=BM_ITEMS)["calcDamage"][0]["expectedDamage"]
        dss_van = _item_dmg(sp["SPECIES_SNORLAX"], 0, mv["MOVE_ICE_BEAM"], def_sp=sp["SPECIES_GOREBYSS"], def_item=it["ITEM_DEEP_SEA_SCALE"], mask=0)["calcDamage"][0]["expectedDamage"]
        dss_bal = _item_dmg(sp["SPECIES_SNORLAX"], 0, mv["MOVE_ICE_BEAM"], def_sp=sp["SPECIES_GOREBYSS"], def_item=it["ITEM_DEEP_SEA_SCALE"], mask=BM_ITEMS)["calcDamage"][0]["expectedDamage"]
        wl_van = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_WIDE_LENS"], mv["MOVE_FOCUS_BLAST"], mask=0)["calcAccuracy"][0]
        wl_bal = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_WIDE_LENS"], mv["MOVE_FOCUS_BLAST"], mask=BM_ITEMS)["calcAccuracy"][0]
        rt_van = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_RING_TARGET"], mv["MOVE_TACKLE"], mask=0, def_t1=ty["TYPE_GHOST"])["calcDamage"][0]["typeEffX4"]
        rt_bal = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_RING_TARGET"], mv["MOVE_TACKLE"], mask=BM_ITEMS, def_t1=ty["TYPE_GHOST"])["calcDamage"][0]["typeEffX4"]
        rt_fly = _item_dmg(sp["SPECIES_SNORLAX"], it["ITEM_RING_TARGET"], mv["MOVE_EARTHQUAKE"], mask=BM_ITEMS, def_t1=ty["TYPE_FLYING"])["calcDamage"][0]["typeEffX4"]
        # Shell Bell 1/6 vs 1/8 + Absorb Bulb +2 vs +1 + Berserk Gene switch-in +2 Atk
        def _sb_heal(mask):
            return _run_sim_step(cli_bin, assets_dir, [
                "FORMAT 0", f"BALANCE_MASK {mask}", "SEED 7",
                _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_SHELL_BELL"],
                             (mv["MOVE_EARTHQUAKE"], 0, 0, 0), 50, 100, 300,
                             (160, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
                _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                             (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                             (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
                "ACTIVE 0 0 0", "ACTIVE 1 0 0",
                f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
                "STEPS 1",
            ])
        r_sb6 = _sb_heal(BM_ITEMS)
        r_sb8 = _sb_heal(0)
        h_sb6 = _find_party_mon(r_sb6, 0, 0)["curHp"] - 100
        h_sb8 = _find_party_mon(r_sb8, 0, 0)["curHp"] - 100
        dmg_sb6 = 300 - _find_party_mon(r_sb6, 1, 0)["curHp"]
        dmg_sb8 = 300 - _find_party_mon(r_sb8, 1, 0)["curHp"]
        r_ab2 = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_ITEMS}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SURF"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 80, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_ABSORB_BULB"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_ab1 = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SURF"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 80, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_ABSORB_BULB"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_bg = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_ITEMS}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_BERSERK_GENE"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0", "STEPS 0",
        ])
        items_ok = (
            mb_bal > mb_van and mb_bal_r["effectivePower"] == 112 and mb_van_r["effectivePower"] == 110
            and wg_bal_r["maxDamage"] > wg_van_r["maxDamage"]
            and pg_bal > pg_van and sd_bal > sd_van
            and abs(dst_bal / dst_van - 1.30) < 0.05
            and abs(dss_bal / dss_van - (1.0 / 1.5)) < 0.05
            and wl_bal == 78 and wl_van == 77
            and rt_van == 0 and rt_bal == 4 and rt_fly == 4
            and h_sb6 == dmg_sb6 // 6 and h_sb8 == dmg_sb8 // 8
            and _find_party_mon(r_ab2, 1, 0)["statStages"][2] == 2
            and _find_party_mon(r_ab1, 1, 0)["statStages"][2] == 1
            and _find_party_mon(r_bg, 0, 0)["statStages"][0] == 2
            and _find_party_mon(r_bg, 0, 0)["item"] == 0
        )
        check(
            "27. Balance Mode 2 (ITEMS): Muscle Band, Punching Glove, Soul Dew, Deep Sea, Wide Lens, Ring Target, Shell Bell, Absorb Bulb, Berserk Gene",
            items_ok,
            f"mb=({mb_bal},{mb_van}) pg=({pg_bal},{pg_van}) sd=({sd_bal},{sd_van}) dst=({dst_bal}/{dst_van}) dss=({dss_bal}/{dss_van}) wl=({wl_bal},{wl_van}) rt=({rt_bal},{rt_van}) sb=({h_sb6}/{dmg_sb6},{h_sb8}/{dmg_sb8})",
        )
    except Exception as exc:
        check("27. Balance Mode 2 (ITEMS)", False, str(exc))

    # 28. Balance Mode 3 (MOVES 0x08) & Isolation check (0x40 Vanilla + Champions)
    try:
        def _mv_case(atk_sp, move_id, mask, def_t1=None, def_t2=None):
            t1 = ty["TYPE_NORMAL"] if def_t1 is None else def_t1
            t2 = t1 if def_t2 is None else def_t2
            return _run_sim_step(cli_bin, assets_dir, [
                "FORMAT 0", f"BALANCE_MASK {mask}", "SEED 7",
                _sim_mon_cmd(0, 0, atk_sp, ab["ABILITY_IMMUNITY"], 0,
                             (move_id, 0, 0, 0), 50, 200, 200,
                             (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
                _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                             (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                             (100, 100, 100, 100, 150), t1, t2, t1),
                "ACTIVE 0 0 0", "ACTIVE 1 0 0",
                f"CALC_DMG 0 0 1 0 {move_id} {G_NONE}",
                f"CALC_ACC 0 0 1 0 {move_id}",
                f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
                f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
                "STEPS 1",
            ])

        cut_bal = _mv_case(sp["SPECIES_SNORLAX"], mv["MOVE_CUT"], BM_MOVES, ty["TYPE_WATER"])
        cut_van = _mv_case(sp["SPECIES_SNORLAX"], mv["MOVE_CUT"], 0, ty["TYPE_WATER"])
        rs_bal = _mv_case(sp["SPECIES_SNORLAX"], mv["MOVE_ROCK_SMASH"], BM_MOVES)
        rs_ch = _mv_case(sp["SPECIES_SNORLAX"], mv["MOVE_ROCK_SMASH"], BM_CHAMPIONS)
        pg_mv_bal = _mv_case(sp["SPECIES_SNORLAX"], mv["MOVE_POWER_GEM"], BM_MOVES)
        pg_mv_ch = _mv_case(sp["SPECIES_SNORLAX"], mv["MOVE_POWER_GEM"], BM_CHAMPIONS)
        fb_mv_bal = _mv_case(sp["SPECIES_SNORLAX"], mv["MOVE_FOCUS_BLAST"], BM_MOVES)
        fb_mv_ch = _mv_case(sp["SPECIES_SNORLAX"], mv["MOVE_FOCUS_BLAST"], BM_CHAMPIONS)
        hp_unown_bal = _mv_case(sp["SPECIES_UNOWN"], mv["MOVE_HIDDEN_POWER"], BM_MOVES)
        hp_unown_van = _mv_case(sp["SPECIES_UNOWN"], mv["MOVE_HIDDEN_POWER"], BM_CHAMPIONS)
        slash_ch = _mv_case(sp["SPECIES_SNORLAX"], mv["MOVE_SLASH"], BM_CHAMPIONS)
        slash_van = _mv_case(sp["SPECIES_SNORLAX"], mv["MOVE_SLASH"], 0)
        # Isolation check: 0x40 (Champions ONLY) leaves Balance ITEMS + Passive + Slow Start OFF.
        r_iso = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_CHAMPIONS}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_REGIGIGAS"], ab["ABILITY_SLOW_START"], it["ITEM_MUSCLE_BAND"],
                         (mv["MOVE_CUT"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            f"MON_PASSIVE 0 0 {ab['ABILITY_HUGE_POWER']}",
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_WATER"], ty["TYPE_WATER"], ty["TYPE_WATER"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_CUT']} {G_NONE}",
            "STEPS 4",
        ])
        r_iso_0 = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_REGIGIGAS"], ab["ABILITY_SLOW_START"], it["ITEM_MUSCLE_BAND"],
                         (mv["MOVE_CUT"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 100), ty["TYPE_WATER"], ty["TYPE_WATER"], ty["TYPE_WATER"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_CUT']} {G_NONE}",
            "STEPS 4",
        ])
        b3_ok = (
            cut_bal["calcDamage"][0]["effectivePower"] == 70
            and cut_bal["calcDamage"][0]["typeEffX4"] == 8
            and cut_bal["calcAccuracy"][0] == 100
            and cut_van["calcDamage"][0]["effectivePower"] == 50
            and cut_van["calcDamage"][0]["typeEffX4"] == 4
            and rs_bal["turnOrder"][0]["side"] == 0 and rs_bal["turnOrder"][0]["priority"] == 1
            and rs_ch["turnOrder"][0]["side"] == 1 and rs_ch["turnOrder"][0]["priority"] == 0
            and pg_mv_bal["calcDamage"][0]["effectivePower"] == 90 and pg_mv_ch["calcDamage"][0]["effectivePower"] == 80
            and fb_mv_bal["calcAccuracy"][0] == 80 and fb_mv_ch["calcAccuracy"][0] == 70
            and hp_unown_bal["calcDamage"][0]["effectivePower"] == 85 and hp_unown_van["calcDamage"][0]["effectivePower"] == 60
            and slash_ch["calcDamage"][0]["effectivePower"] == 80 and slash_van["calcDamage"][0]["effectivePower"] == 70
            and r_iso["calcDamage"][0]["expectedDamage"] == r_iso_0["calcDamage"][0]["expectedDamage"]
            and _find_party_mon(r_iso, 0, 0)["slowStartTurns"] == 1
        )
        check(
            "28. Balance Mode 3 (MOVES), Unown HP 85 BP, Champions slash 80 BP, and 0x40 isolation",
            b3_ok,
            f"cut=({cut_bal['calcDamage'][0]['effectivePower']},{cut_bal['calcDamage'][0]['typeEffX4']}) rsPrio=({rs_bal['turnOrder'][0]['priority']},{rs_ch['turnOrder'][0]['priority']}) pg=({pg_mv_bal['calcDamage'][0]['effectivePower']},{pg_mv_ch['calcDamage'][0]['effectivePower']}) fbAcc=({fb_mv_bal['calcAccuracy'][0]},{fb_mv_ch['calcAccuracy'][0]}) unown=({hp_unown_bal['calcDamage'][0]['effectivePower']},{hp_unown_van['calcDamage'][0]['effectivePower']}) slash=({slash_ch['calcDamage'][0]['effectivePower']},{slash_van['calcDamage'][0]['effectivePower']}) iso=({r_iso['calcDamage'][0]['expectedDamage']},{r_iso_0['calcDamage'][0]['expectedDamage']},ss={_find_party_mon(r_iso, 0, 0)['slowStartTurns']})",
        )
    except Exception as exc:
        check("28. Balance Mode 3 (MOVES) & 0x40 isolation", False, str(exc))

    # 29. Fix Round 1 regressions: Earth Eater vs Gravity/Iron Ball & Venom Cloak vs Protect/Wide Guard
    try:
        def _ground_case(def_ab, def_item=0, gravity=0):
            lines = ["FORMAT 0", "BALANCE_MASK 0", "SEED 7"]
            if gravity > 0:
                lines.append(f"GRAVITY {gravity}")
            lines += [
                _sim_mon_cmd(0, 0, sp["SPECIES_EXCADRILL"], ab["ABILITY_IMMUNITY"], 0,
                             (mv["MOVE_EARTHQUAKE"], 0, 0, 0), 50, 200, 200,
                             (120, 100, 100, 100, 120), ty["TYPE_GROUND"], ty["TYPE_GROUND"], ty["TYPE_GROUND"]),
                _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], def_ab, def_item,
                             (mv["MOVE_TACKLE"], 0, 0, 0), 50, 300, 300,
                             (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
                "ACTIVE 0 0 0", "ACTIVE 1 0 0",
                f"CALC_DMG 0 0 1 0 {mv['MOVE_EARTHQUAKE']} {G_NONE}",
                "STEPS 0",
            ]
            return _run_sim_step(cli_bin, assets_dir, lines)["calcDamage"][0]["typeEffX4"]

        ee_grav = _ground_case(ab["ABILITY_EARTH_EATER"], gravity=5)
        ee_ib = _ground_case(ab["ABILITY_EARTH_EATER"], def_item=it["ITEM_IRON_BALL"])
        lev_grav = _ground_case(ab["ABILITY_LEVITATE"], gravity=5)
        lev_ib = _ground_case(ab["ABILITY_LEVITATE"], def_item=it["ITEM_IRON_BALL"])
        tv_grav = _ground_case(ab["ABILITY_CUSTOM_TEMPEST_VEIL"], gravity=5)
        tv_ib = _ground_case(ab["ABILITY_CUSTOM_TEMPEST_VEIL"], def_item=it["ITEM_IRON_BALL"])

        # Venom Cloak behind Protect (Singles) must NOT heal from Sludge Bomb.
        r_vc_prot = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SLUDGE_BOMB"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_VENOM_CLOAK"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 100, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # Venom Cloak behind Wide Guard (Doubles) must NOT heal from Sludge Wave.
        r_vc_wg = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SLUDGE_WAVE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_VENOM_CLOAK"], 0,
                         (mv["MOVE_WIDE_GUARD"], 0, 0, 0), 50, 100, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # Control: Venom Cloak NOT protecting heals 1/4 baseMaxHp (100 -> 150).
        r_vc_open = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SLUDGE_BOMB"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_CUSTOM_VENOM_CLOAK"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 100, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        vc_prot_hp = _find_party_mon(r_vc_prot, 1, 0)["curHp"]
        vc_wg_hp = _find_party_mon(r_vc_wg, 1, 0)["curHp"]
        vc_open_hp = _find_party_mon(r_vc_open, 1, 0)["curHp"]
        vc_prot_log = r_vc_prot["damageLog"][0] if r_vc_prot["damageLog"] else {}
        vc_wg_log = next((d for d in r_vc_wg["damageLog"] if d["defSide"] == 1 and d["defFlank"] == 0), {})
        fr1_ok = (
            ee_grav == 0 and ee_ib == 0
            and lev_grav == 4 and lev_ib == 4
            and tv_grav == 4 and tv_ib == 4
            and vc_prot_hp == 100 and vc_prot_log.get("protectScale256") == 0 and vc_prot_log.get("blocked") is True
            and vc_wg_hp == 100 and vc_wg_log.get("protectScale256") == 0 and vc_wg_log.get("blocked") is True
            and vc_open_hp == 150
        )
        check(
            "29. Earth Eater stays immune under Gravity/Iron Ball; Venom Cloak blocked by Protect/Wide Guard",
            fr1_ok,
            f"ee=({ee_grav},{ee_ib}) lev=({lev_grav},{lev_ib}) tv=({tv_grav},{tv_ib}) vcHp=(prot={vc_prot_hp},wg={vc_wg_hp},open={vc_open_hp}) scales=({vc_prot_log.get('protectScale256')},{vc_wg_log.get('protectScale256')})",
        )
    except Exception as exc:
        check("29. Fix Round 1 regressions", False, str(exc))

    # 30. Phase 3: G-Max multi-slot 4-FIFO residual queue & Priority A+B G-Max moves
    try:
        # 30a. Wildfire + Vine Lash stack in FIFO order (do NOT set Sun/Grassy Terrain) & tick 1/6 each.
        r_gmax_q = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_FLAMETHROWER"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 80, 100, 150), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10, 0x7F),
            _sim_mon_cmd(0, 1, sp["SPECIES_VENUSAUR"], ab["ABILITY_OVERGROW"], 0,
                         (mv["MOVE_GIGA_DRAIN"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 80, 100, 120), ty["TYPE_GRASS"], ty["TYPE_POISON"], ty["TYPE_GRASS"], 10, 0x7F),
            _sim_mon_cmd(1, 0, sp["SPECIES_WOBBUFFET"], ab["ABILITY_SHADOW_TAG"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 600, 600,
                         (50, 150, 50, 150, 40), ty["TYPE_PSYCHIC"], ty["TYPE_PSYCHIC"], ty["TYPE_PSYCHIC"], 10, 0x6F),
            _sim_mon_cmd(1, 1, sp["SPECIES_CHARIZARD"], ab["ABILITY_BLAZE"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 600, 600,
                         (50, 150, 50, 150, 30), ty["TYPE_FIRE"], ty["TYPE_FLYING"], ty["TYPE_FIRE"], 10, 0x6F),
            "MON_GIMMICK 0 0 4 3 200 4",
            "MON_GIMMICK 0 1 4 3 200 4",
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        wob_after = _find_party_mon(r_gmax_q, 1, 0)
        zard_opp = _find_party_mon(r_gmax_q, 1, 1)
        direct_sum = sum(d["damage"] for d in r_gmax_q["damageLog"] if d["defSide"] == 1 and d["defFlank"] == 0)
        # Wobbuffet takes direct_sum + 100 (Wildfire) + 100 (Vine Lash); opp Charizard skips Fire -> takes 100 (Vine Lash only).
        q_ok = (
            r_gmax_q["weather"] == 0 and r_gmax_q["terrain"] == 0
            and r_gmax_q["sideGmaxNonTypeCount"][1] == 2
            and r_gmax_q["sideGmaxNonTypeType"][1][:2] == [ty["TYPE_FIRE"], ty["TYPE_GRASS"]]
            and r_gmax_q["sideGmaxNonTypeTimer"][1][:2] == [4, 4]
            and wob_after["curHp"] == 600 - direct_sum - 200
            and zard_opp["curHp"] == 500
        )

        # 30b. G-Max Resonance (Aurora Veil without Snow), One Blow (bypasses Max Guard), Steelsurge, Drum Solo (160 BP + ignores Multiscale).
        r_res = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_LAPRAS"], ab["ABILITY_WATER_ABSORB"], it["ITEM_LIGHT_CLAY"],
                         (mv["MOVE_ICE_BEAM"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 100), ty["TYPE_WATER"], ty["TYPE_ICE"], ty["TYPE_ICE"], 10, 0x7F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 400, 400,
                         (80, 100, 80, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "MON_GIMMICK 0 0 4 3 200 4",
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_oneblow = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_URSHIFU_SINGLE_STRIKE"], ab["ABILITY_UNSEEN_FIST"], 0,
                         (mv["MOVE_WICKED_BLOW"], 0, 0, 0), 50, 200, 200,
                         (150, 100, 80, 80, 100), ty["TYPE_FIGHTING"], ty["TYPE_DARK"], ty["TYPE_DARK"], 10, 0x7F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 400, 400,
                         (80, 100, 80, 100, 150), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "MON_GIMMICK 0 0 4 3 200 4",
            "MON_GIMMICK 1 0 4 3 200 4",
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_drum = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_RILLABOOM"], ab["ABILITY_OVERGROW"], 0,
                         (mv["MOVE_GRASSY_GLIDE"], 0, 0, 0), 50, 200, 200,
                         (150, 100, 80, 80, 100), ty["TYPE_GRASS"], ty["TYPE_GRASS"], ty["TYPE_GRASS"], 10, 0x7F),
            _sim_mon_cmd(1, 0, sp["SPECIES_DRAGONITE"], ab["ABILITY_MULTISCALE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "MON_GIMMICK 0 0 4 3 200 4",
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_GRASSY_GLIDE']} {G_NONE}",
            "STEPS 0",
        ])
        r_drum_nomax = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_RILLABOOM"], ab["ABILITY_OVERGROW"], 0,
                         (mv["MOVE_GRASSY_GLIDE"], 0, 0, 0), 50, 200, 200,
                         (150, 100, 80, 80, 100), ty["TYPE_GRASS"], ty["TYPE_GRASS"], ty["TYPE_GRASS"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_DRAGONITE"], ab["ABILITY_MULTISCALE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "MON_GIMMICK 0 0 4 3 200 4",
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_GRASSY_GLIDE']} {G_NONE}",
            "STEPS 0",
        ])
        r_steel = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_COPPERAJAH"], ab["ABILITY_SHEER_FORCE"], 0,
                         (mv["MOVE_IRON_HEAD"], 0, 0, 0), 50, 200, 200,
                         (120, 100, 80, 80, 100), ty["TYPE_STEEL"], ty["TYPE_STEEL"], ty["TYPE_STEEL"], 10, 0x7F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 400, 400,
                         (80, 100, 80, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 1, sp["SPECIES_GLALIE"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 160, 160,
                         (80, 80, 80, 80, 80), ty["TYPE_ICE"], ty["TYPE_ICE"], ty["TYPE_ICE"], 10, 0x6F),
            "MON_GIMMICK 0 0 4 3 200 4",
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        gmax_ok = (
            q_ok
            and r_res["weather"] == 0 and r_res["sideAuroraVeil"][0] == 7
            and r_oneblow["damageLog"][0]["protectScale256"] == 256 and r_oneblow["damageLog"][0]["damage"] > 0
            and r_drum["calcDamage"][0]["effectivePower"] == 160
            and r_drum["calcDamage"][0]["expectedDamage"] > r_drum_nomax["calcDamage"][0]["expectedDamage"] * 2
            and r_steel["sideSteelsurge"][1] == 1
        )
        check(
            "30. Phase 3 G-Max 4-slot FIFO queue, Resonance, One Blow Max Guard bypass, Drum Solo 160+Mold, Steelsurge",
            gmax_ok,
            f"q={q_ok} veil={r_res['sideAuroraVeil'][0]} obScale={r_oneblow['damageLog'][0]['protectScale256']} drum=({r_drum['calcDamage'][0]['effectivePower']},{r_drum['calcDamage'][0]['expectedDamage']}/{r_drum_nomax['calcDamage'][0]['expectedDamage']}) ss={r_steel['sideSteelsurge'][1]}",
        )
    except Exception as exc:
        check("30. Phase 3 G-Max FIFO & Priority A+B", False, str(exc))

    # 31. Phase 3: Dead-flag items (Rocky Helmet, Booster Energy, Covert Cloak, Power Herb, Terrain Seed, Safety Goggles, Mental Herb, Big Root) + Type Boost/Resist Berry
    try:
        # 31a. Rocky Helmet 1/6 contact damage, Covert Cloak blocks Fake Out flinch & Icy Wind Spe drop, Mental Herb cures Taunt, Power Herb Geomancy +2/+2/+2.
        r_it1 = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_BLAZE"], it["ITEM_MENTAL_HERB"],
                         (mv["MOVE_FAKE_OUT"], mv["MOVE_ICY_WIND"], 0, 0), 50, 180, 180,
                         (120, 100, 100, 100, 120), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"], 10, 0x6F),
            _sim_mon_cmd(0, 1, sp["SPECIES_XERNEAS"], ab["ABILITY_FAIRY_AURA"], it["ITEM_POWER_HERB"],
                         (mv["MOVE_GEOMANCY"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 150, 100, 110), ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_AMOONGUSS"], ab["ABILITY_EFFECT_SPORE"], it["ITEM_ROCKY_HELMET"],
                         (mv["MOVE_TAUNT"], 0, 0, 0), 50, 240, 240,
                         (80, 120, 80, 120, 130), ty["TYPE_GRASS"], ty["TYPE_POISON"], ty["TYPE_WATER"], 10, 0x6F),
            _sim_mon_cmd(1, 1, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_COVERT_CLOAK"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 240, 240,
                         (80, 120, 80, 120, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 0 1 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        incin_rh = _find_party_mon(r_it1, 0, 0)
        xern_ph = _find_party_mon(r_it1, 0, 1)
        # 31b. Booster Energy + Protosynthesis, Electric Seed, Safety Goggles vs Spore, Covert Cloak vs Icy Wind, Big Root (1.3x vs 1.5x Balance).
        r_it2 = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7", "TERRAIN 1 5",
            _sim_mon_cmd(0, 0, sp["SPECIES_FLUTTER_MANE"], ab["ABILITY_PROTOSYNTHESIS"], it["ITEM_BOOSTER_ENERGY"],
                         (mv["MOVE_ICY_WIND"], 0, 0, 0), 50, 160, 160,
                         (70, 70, 180, 130, 190), ty["TYPE_GHOST"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_COVERT_CLOAK"],
                         (mv["MOVE_SPORE"], 0, 0, 0), 50, 300, 300,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        fm_be = _find_party_mon(r_it2, 0, 0)
        snor_cc = _find_party_mon(r_it2, 1, 0)
        r_sg = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7", "TERRAIN 1 5",
            _sim_mon_cmd(0, 0, sp["SPECIES_AMOONGUSS"], ab["ABILITY_EFFECT_SPORE"], it["ITEM_ELECTRIC_SEED"],
                         (mv["MOVE_SPORE"], 0, 0, 0), 50, 200, 200,
                         (80, 100, 80, 100, 120), ty["TYPE_GRASS"], ty["TYPE_POISON"], ty["TYPE_WATER"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_SAFETY_GOGGLES"],
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (80, 100, 80, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0", "SWITCH_IN 0 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        amoo_es = _find_party_mon(r_sg, 0, 0)
        snor_sg = _find_party_mon(r_sg, 1, 0)
        r_br_van = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "BALANCE_MASK 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_BIG_ROOT"],
                         (mv["MOVE_DRAIN_PUNCH"], 0, 0, 0), 50, 100, 300,
                         (150, 100, 80, 100, 120), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 400, 400,
                         (80, 100, 80, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_br_bal = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", f"BALANCE_MASK {BM_ITEMS}", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_BIG_ROOT"],
                         (mv["MOVE_DRAIN_PUNCH"], 0, 0, 0), 50, 100, 300,
                         (150, 100, 80, 100, 120), ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], ty["TYPE_FIGHTING"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 400, 400,
                         (80, 100, 80, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        it_ok = (
            incin_rh["curHp"] <= 150  # Rocky Helmet -30 (180/6) plus Tackle chip
            and xern_ph["item"] == 0 and xern_ph["statStages"][2] == 2 and xern_ph["statStages"][3] == 2 and xern_ph["statStages"][4] == 2
            and fm_be["paradoxBoostStat"] == 5 and fm_be["item"] == 0
            and snor_cc["statStages"][4] == 0  # Covert Cloak blocked Icy Wind Spe drop
            and amoo_es["item"] == 0 and amoo_es["statStages"][1] == 1  # Electric Seed +1 Def
            and snor_sg["status1"] == 0  # Safety Goggles blocked Spore
            and _find_party_mon(r_br_bal, 0, 0)["curHp"] > _find_party_mon(r_br_van, 0, 0)["curHp"] > 100
        )
        check(
            "31. Phase 3 dead-flag items: Rocky Helmet, Power Herb, Booster Energy, Covert Cloak, Electric Seed, Safety Goggles, Big Root",
            it_ok,
            f"rhHp={incin_rh['curHp']} xern={xern_ph['statStages'][2:5]} proto={fm_be['paradoxBoostStat']} ccSpe={snor_cc['statStages'][4]} seedDef={amoo_es['statStages'][1]} sgSt={snor_sg['status1']} br=({_find_party_mon(r_br_van,0,0)['curHp']},{_find_party_mon(r_br_bal,0,0)['curHp']})",
        )
    except Exception as exc:
        check("31. Phase 3 dead-flag items", False, str(exc))

    # 32. Phase 3: Orb x Ability synergies (Toxic Orb+Poison Heal, Toxic Boost 2.0x Champions/1.5x vanilla, Guts non-burn) & dead-flag abilities
    try:
        # 32a. Gliscor Toxic Orb + Poison Heal heals +1/8 HP on turn 2 after EoT 1 toxic trigger.
        r_ph = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_GLISCOR"], ab["ABILITY_POISON_HEAL"], it["ITEM_TOXIC_ORB"],
                         (mv["MOVE_PROTECT"], 0, 0, 0), 50, 120, 160,
                         (100, 120, 60, 90, 100), ty["TYPE_GROUND"], ty["TYPE_FLYING"], ty["TYPE_WATER"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 200, 200,
                         (80, 100, 80, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 2",
        ])
        glis = _find_party_mon(r_ph, 0, 0)
        # 32b. Zangoose Toxic Boost: Champions 0x40 (2.0x) > Vanilla 0x00 (1.5x) > unpoisoned (1.0x).
        def _tb_dmg(mask, poisoned):
            lines = [
                "FORMAT 0", f"BALANCE_MASK {mask}", "SEED 7",
                _sim_mon_cmd(0, 0, sp["SPECIES_ZANGOOSE"], ab["ABILITY_TOXIC_BOOST"], 0,
                             (mv["MOVE_FACADE"], mv["MOVE_QUICK_ATTACK"], 0, 0), 50, 160, 160,
                             (140, 80, 60, 80, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
                _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                             (mv["MOVE_SPLASH"], 0, 0, 0), 50, 300, 300,
                             (80, 100, 80, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
                "ACTIVE 0 0 0", "ACTIVE 1 0 0",
                f"CALC_DMG 0 0 1 0 {mv['MOVE_QUICK_ATTACK']} {G_NONE}",
                f"CALC_DMG 0 0 1 0 {mv['MOVE_FACADE']} {G_NONE}",
                "STEPS 0",
            ]
            if poisoned:
                lines.insert(4, "MON_STATUS 0 0 128")
            return _run_sim_step(cli_bin, assets_dir, lines)["calcDamage"]
        tb_base = _tb_dmg(0, False)
        tb_van = _tb_dmg(0, True)
        tb_ch = _tb_dmg(BM_CHAMPIONS, True)

        # 32c. Guts activates under Poison (not burn-only!), Sword of Ruin lowers foe Def, Armor Tail blocks Quick Attack, Good as Gold blocks Will-O-Wisp, Regenerator heals 1/3 on switch-out.
        r_guts_psn = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_URSALUNA"], ab["ABILITY_GUTS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (150, 100, 60, 80, 80), ty["TYPE_GROUND"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 300, 300,
                         (80, 100, 80, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "MON_STATUS 0 0 8",
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_TACKLE']} {G_NONE}",
            "STEPS 0",
        ])
        r_guts_clean = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_URSALUNA"], ab["ABILITY_GUTS"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (150, 100, 60, 80, 80), ty["TYPE_GROUND"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 300, 300,
                         (80, 100, 80, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_TACKLE']} {G_NONE}",
            "STEPS 0",
        ])
        r_ab_def = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_REGENERATOR"], 0,
                         (mv["MOVE_QUICK_ATTACK"], mv["MOVE_WILL_O_WISP"], 0, 0), 50, 90, 180,
                         (120, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(0, 1, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_WILL_O_WISP"], mv["MOVE_QUICK_ATTACK"], 0, 0), 50, 200, 200,
                         (120, 100, 100, 100, 110), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(0, 2, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_GHOLDENGO"], ab["ABILITY_GOOD_AS_GOLD"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 200, 200,
                         (80, 100, 120, 100, 80), ty["TYPE_STEEL"], ty["TYPE_GHOST"], ty["TYPE_STEEL"], 10, 0x6F),
            _sim_mon_cmd(1, 1, sp["SPECIES_FARIGIRAF"], ab["ABILITY_ARMOR_TAIL"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 200, 200,
                         (80, 100, 120, 100, 70), ty["TYPE_NORMAL"], ty["TYPE_PSYCHIC"], ty["TYPE_FAIRY"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_SWITCH} 0 0 0 2 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_ab_prio = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_QUICK_ATTACK"], 0, 0, 0), 50, 200, 200,
                         (120, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_FARIGIRAF"], ab["ABILITY_ARMOR_TAIL"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 200, 200,
                         (80, 100, 120, 100, 70), ty["TYPE_NORMAL"], ty["TYPE_PSYCHIC"], ty["TYPE_FAIRY"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        ab_ok = (
            glis["status1"] == 128 and glis["curHp"] == 140  # 120 + 20 (160/8) on turn 2
            and tb_ch[0]["expectedDamage"] > tb_van[0]["expectedDamage"] > tb_base[0]["expectedDamage"]
            and tb_ch[1]["effectivePower"] == 140  # Facade doubled to 140 BP when poisoned
            and r_guts_psn["calcDamage"][0]["expectedDamage"] > r_guts_clean["calcDamage"][0]["expectedDamage"]
            and _find_party_mon(r_ab_def, 0, 0)["curHp"] == 150  # Regenerator 90 + 60 = 150
            and _find_party_mon(r_ab_def, 1, 0)["status1"] == 0  # Good as Gold blocked Will-O-Wisp
            and _find_party_mon(r_ab_prio, 1, 0)["curHp"] == 200  # Armor Tail blocked Quick Attack
        )
        check(
            "32. Phase 3 Orbs x Poison Heal / Toxic Boost (2.0x Ch / 1.5x van) / Guts-Poison / Regenerator / Good as Gold / Armor Tail",
            ab_ok,
            f"glis=({glis['status1']},{glis['curHp']}) tb=({tb_base[0]['expectedDamage']},{tb_van[0]['expectedDamage']},{tb_ch[0]['expectedDamage']},fac={tb_ch[1]['effectivePower']}) guts=({r_guts_clean['calcDamage'][0]['expectedDamage']},{r_guts_psn['calcDamage'][0]['expectedDamage']}) reg={_find_party_mon(r_ab_def,0,0)['curHp']} gag={_find_party_mon(r_ab_def,1,0)['status1']} at={_find_party_mon(r_ab_prio,1,0)['curHp']}",
        )
    except Exception as exc:
        check("32. Phase 3 Orbs & dead-flag abilities", False, str(exc))

    # 33. Phase 3: Real multi-hit (Sash breaking, Loaded Dice, Skill Link), Recoil, Stat Drops (Make It Rain Champions -2 vs -1), Freeze-Dry, Psychic Noise, Salt Cure
    try:
        # 33a. Surging Strikes (3 hits) breaks Focus Sash and KOs; Loaded Dice gives 4 hits in calcDamage; Skill Link gives 5 hits.
        r_mh = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_URSHIFU_RAPID_STRIKE"], ab["ABILITY_UNSEEN_FIST"], 0,
                         (mv["MOVE_SURGING_STRIKES"], 0, 0, 0), 50, 200, 200,
                         (180, 100, 80, 80, 140), ty["TYPE_FIGHTING"], ty["TYPE_WATER"], ty["TYPE_WATER"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_CHARMANDER"], ab["ABILITY_BLAZE"], it["ITEM_FOCUS_SASH"],
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 100, 100,
                         (60, 60, 60, 60, 60), ty["TYPE_FIRE"], ty["TYPE_FIRE"], ty["TYPE_FIRE"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_SURGING_STRIKES']} {G_NONE}",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_ld = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_BAXCALIBUR"], ab["ABILITY_THERMAL_EXCHANGE"], it["ITEM_LOADED_DICE"],
                         (mv["MOVE_ICICLE_SPEAR"], 0, 0, 0), 50, 200, 200,
                         (150, 100, 80, 80, 100), ty["TYPE_DRAGON"], ty["TYPE_ICE"], ty["TYPE_ICE"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 300, 300,
                         (80, 100, 80, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_ICICLE_SPEAR']} {G_NONE}",
            "STEPS 0",
        ])
        # 33b. Make It Rain (-2 SpA Champions vs -1 vanilla), Flare Blitz recoil vs Rock Head, Freeze-Dry 2x vs Water, Psychic Noise blocks Recover.
        def _mir_drop(mask):
            r = _run_sim_step(cli_bin, assets_dir, [
                "FORMAT 0", f"BALANCE_MASK {mask}", "SEED 7",
                _sim_mon_cmd(0, 0, sp["SPECIES_GHOLDENGO"], ab["ABILITY_GOOD_AS_GOLD"], 0,
                             (mv["MOVE_MAKE_IT_RAIN"], 0, 0, 0), 50, 200, 200,
                             (80, 100, 140, 100, 120), ty["TYPE_STEEL"], ty["TYPE_GHOST"], ty["TYPE_STEEL"], 10, 0x6F),
                _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                             (mv["MOVE_SPLASH"], 0, 0, 0), 50, 400, 400,
                             (80, 100, 80, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
                "ACTIVE 0 0 0", "ACTIVE 1 0 0",
                f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
                f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
                "STEPS 1",
            ])
            return _find_party_mon(r, 0, 0)["statStages"][2]
        r_pn = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_FARIGIRAF"], ab["ABILITY_ARMOR_TAIL"], it["ITEM_THROAT_SPRAY"],
                         (mv["MOVE_PSYCHIC_NOISE"], mv["MOVE_FREEZE_DRY"], 0, 0), 50, 200, 200,
                         (80, 100, 120, 100, 140), ty["TYPE_NORMAL"], ty["TYPE_PSYCHIC"], ty["TYPE_FAIRY"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_GASTRODON"], ab["ABILITY_STORM_DRAIN"], 0,
                         (mv["MOVE_RECOVER"], 0, 0, 0), 50, 300, 300,
                         (80, 100, 80, 100, 50), ty["TYPE_WATER"], ty["TYPE_WATER"], ty["TYPE_WATER"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_FREEZE_DRY']} {G_NONE}",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            "STEPS 1",
        ])
        mh_ok = (
            r_mh["calcDamage"][0]["hits"] == 3
            and _find_party_mon(r_mh, 1, 0)["fainted"] is True
            and r_ld["calcDamage"][0]["hits"] == 4
            and _mir_drop(0) == -1 and _mir_drop(BM_CHAMPIONS) == -2
            and r_pn["calcDamage"][0]["typeEffX4"] == 8  # Freeze-Dry 2x vs Water
            and _find_party_mon(r_pn, 0, 0)["statStages"][2] == 1 and _find_party_mon(r_pn, 0, 0)["item"] == 0  # Throat Spray
            and _find_party_mon(r_pn, 1, 0)["healBlockTurns"] == 1  # 2 applied -> 1 after EoT; blocked Recover!
            and _find_party_mon(r_pn, 1, 0)["curHp"] < 300
        )
        check(
            "33. Phase 3 multi-hit Sash break, Loaded Dice, Make It Rain (-2 Ch/-1 van), Freeze-Dry 2x, Throat Spray & Psychic Noise",
            mh_ok,
            f"ssHits={r_mh['calcDamage'][0]['hits']} sashKO={_find_party_mon(r_mh,1,0)['fainted']} ldHits={r_ld['calcDamage'][0]['hits']} mir=({_mir_drop(0)},{_mir_drop(BM_CHAMPIONS)}) fdEff={r_pn['calcDamage'][0]['typeEffX4']} pnHb={_find_party_mon(r_pn,1,0)['healBlockTurns']}",
        )
    except Exception as exc:
        check("33. Phase 3 multi-hit & special attacking moves", False, str(exc))

    # 34. Phase 3: Priority A+B status moves (Helping Hand, Follow Me, Yawn, Trick, Leech Seed, Wish, Chilly Reception)
    try:
        # 34a. Helping Hand boosts ally damage ~1.5x; Follow Me redirects foe single-target attack.
        r_hh_fm = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_CLEFAIRY"], ab["ABILITY_FRIEND_GUARD"], 0,
                         (mv["MOVE_HELPING_HAND"], mv["MOVE_FOLLOW_ME"], 0, 0), 50, 200, 200,
                         (60, 100, 60, 100, 120), ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], 10, 0x6F),
            _sim_mon_cmd(0, 1, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (120, 100, 80, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_CLEFAIRY"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_FOLLOW_ME"], 0, 0, 0), 50, 200, 200,
                         (60, 100, 60, 100, 110), ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], 10, 0x6F),
            _sim_mon_cmd(1, 1, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (120, 100, 80, 100, 90), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 0 1 0 {G_NONE}",  # Helping Hand on ally
            f"ACTION 0 1 {A_MOVE} 0 1 1 0 {G_NONE}",  # Tackle aimed at side 1 flank 1 -> redirected to flank 0!
            f"ACTION 1 0 {A_MOVE} 0 1 0 0 {G_NONE}",  # Follow Me
            f"ACTION 1 1 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # 34b. Yawn sleeps on turn +1; Leech Seed drains 1/8; Trick swaps Choice Scarf cleanly.
        r_st = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_CHOICE_SCARF"],
                         (mv["MOVE_YAWN"], mv["MOVE_TRICK"], mv["MOVE_LEECH_SEED"], 0), 50, 160, 200,
                         (100, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_LEFTOVERS"],
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"STEP_ACTION 1 0 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"STEP_ACTION 1 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 2",
        ])
        r_trick = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 7",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_CHOICE_SCARF"],
                         (mv["MOVE_TRICK"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"], it["ITEM_LEFTOVERS"],
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 200, 200,
                         (100, 100, 100, 100, 80), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        st_ok = (
            _find_party_mon(r_hh_fm, 1, 0)["curHp"] < 200  # Follow Me redirected Tackle to Clefairy
            and _find_party_mon(r_hh_fm, 1, 1)["curHp"] == 200  # Snorlax flank 1 untouched
            and (_find_party_mon(r_st, 1, 0)["status1"] & 0x7) > 0  # Yawn put target to sleep on turn 2
            and _find_party_mon(r_trick, 0, 0)["item"] == it["ITEM_LEFTOVERS"]
            and _find_party_mon(r_trick, 1, 0)["item"] == it["ITEM_CHOICE_SCARF"]
        )
        check(
            "34. Phase 3 status moves: Helping Hand, Follow Me redirect, Yawn sleep countdown, Trick swap",
            st_ok,
            f"fmClefHp={_find_party_mon(r_hh_fm,1,0)['curHp']} fmSnorHp={_find_party_mon(r_hh_fm,1,1)['curHp']} yawnSt={_find_party_mon(r_st,1,0)['status1']} trick=({_find_party_mon(r_trick,0,0)['item']},{_find_party_mon(r_trick,1,0)['item']})",
        )
    except Exception as exc:
        check("34. Phase 3 status moves", False, str(exc))

    # 35. Phase 3 Priority C: G-Max C (Sweetness cure w/o Grassy Terrain, Malodor poison, Centiferno w/o Sun) + After You + Instruct + Lunar Blessing + Sunny Day/Rain Dance
    try:
        # 35a. G-Max Sweetness (Appletun Grass G-Max): cures own burn and does NOT set Grassy Terrain.
        r_sw = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 701",
            _sim_mon_cmd(0, 0, sp["SPECIES_APPLETUN"], ab["ABILITY_THICK_FAT"], 0,
                         (mv["MOVE_ENERGY_BALL"], 0, 0, 0), 50, 180, 180,
                         (100, 100, 120, 100, 90), ty["TYPE_GRASS"], ty["TYPE_DRAGON"], ty["TYPE_GRASS"], 10, 0x7F),
            "STATUS 0 0 16",
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 260, 260,
                         (100, 100, 65, 100, 40), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_DMAX}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # 35b. G-Max Malodor (Garbodor Poison G-Max): poisons foe and does NOT boost user SpA.
        r_mal = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 702",
            _sim_mon_cmd(0, 0, sp["SPECIES_GARBODOR"], ab["ABILITY_STENCH"], 0,
                         (mv["MOVE_SLUDGE_BOMB"], 0, 0, 0), 50, 180, 180,
                         (100, 100, 100, 100, 100), ty["TYPE_POISON"], ty["TYPE_POISON"], ty["TYPE_POISON"], 10, 0x7F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 260, 260,
                         (100, 100, 65, 100, 40), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_DMAX}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # 35c. G-Max Centiferno (Centiskorch Fire G-Max): does NOT set Sun.
        r_cf = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 703",
            _sim_mon_cmd(0, 0, sp["SPECIES_CENTISKORCH"], ab["ABILITY_FLASH_FIRE"], 0,
                         (mv["MOVE_FLAMETHROWER"], 0, 0, 0), 50, 180, 180,
                         (115, 85, 110, 100, 90), ty["TYPE_FIRE"], ty["TYPE_BUG"], ty["TYPE_FIRE"], 10, 0x7F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 260, 260,
                         (100, 100, 65, 100, 40), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_DMAX}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # 35d. After You (Doubles): fast Lilligant (Spe 150) uses After You -> slow Torkoal (Spe 20) acts BEFORE mid-speed foe (Spe 100)!
        r_ay = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 704",
            _sim_mon_cmd(0, 0, sp["SPECIES_LILLIGANT"], ab["ABILITY_CHLOROPHYLL"], 0,
                         (mv["MOVE_AFTER_YOU"], 0, 0, 0), 50, 150, 150,
                         (70, 80, 120, 80, 150), ty["TYPE_GRASS"], ty["TYPE_GRASS"], ty["TYPE_GRASS"], 10, 0x6F),
            _sim_mon_cmd(0, 1, sp["SPECIES_TORKOAL"], ab["ABILITY_WHITE_SMOKE"], 0,
                         (mv["MOVE_HEAT_WAVE"], 0, 0, 0), 50, 170, 170,
                         (90, 140, 120, 90, 20), ty["TYPE_FIRE"], ty["TYPE_FIRE"], ty["TYPE_FIRE"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 260, 260,
                         (100, 100, 65, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 1, sp["SPECIES_CLEFAIRY"], ab["ABILITY_MAGIC_GUARD"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (60, 80, 80, 80, 80), ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 0 1 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 1 0 {G_NONE}",
            f"ACTION 1 1 {A_MOVE} 0 0 1 0 {G_NONE}",
            "STEPS 1",
        ])
        ay_order = [(e["side"], e["flank"]) for e in r_ay["turnOrder"]]
        # 35e. Instruct (Doubles): fast Torkoal uses Heat Wave (turn order 0), slower Oranguru uses Instruct -> second Heat Wave fires!
        r_ins = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 705",
            _sim_mon_cmd(0, 0, sp["SPECIES_TORKOAL"], ab["ABILITY_WHITE_SMOKE"], 0,
                         (mv["MOVE_HEAT_WAVE"], 0, 0, 0), 50, 170, 170,
                         (90, 140, 120, 90, 110), ty["TYPE_FIRE"], ty["TYPE_FIRE"], ty["TYPE_FIRE"], 10, 0x6F),
            _sim_mon_cmd(0, 1, sp["SPECIES_ORANGURU"], ab["ABILITY_INNER_FOCUS"], 0,
                         (mv["MOVE_INSTRUCT"], 0, 0, 0), 50, 180, 180,
                         (70, 100, 100, 110, 90), ty["TYPE_NORMAL"], ty["TYPE_PSYCHIC"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 260, 260,
                         (100, 100, 65, 100, 40), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            _sim_mon_cmd(1, 1, sp["SPECIES_CLEFAIRY"], ab["ABILITY_MAGIC_GUARD"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (60, 80, 80, 80, 30), ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        ins_hw_hits = [e for e in r_ins["damageLog"] if e["moveId"] == mv["MOVE_HEAT_WAVE"]]
        # 35f. Lunar Blessing (team heal + cure status) & Sunny Day + Heat Rock (8T Sun -> 7 after EoT).
        r_lb = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 706",
            _sim_mon_cmd(0, 0, sp["SPECIES_CRESSELIA"], ab["ABILITY_LEVITATE"], it["ITEM_HEAT_ROCK"],
                         (mv["MOVE_LUNAR_BLESSING"], mv["MOVE_SUNNY_DAY"], 0, 0), 50, 120, 200,
                         (80, 120, 90, 130, 100), ty["TYPE_PSYCHIC"], ty["TYPE_PSYCHIC"], ty["TYPE_PSYCHIC"], 10, 0x6F),
            "STATUS 0 0 64",
            _sim_mon_cmd(0, 1, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], it["ITEM_HEAT_ROCK"],
                         (mv["MOVE_SUNNY_DAY"], 0, 0, 0), 50, 120, 240,
                         (100, 100, 65, 100, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], 10, 0x6F),
            "STATUS 0 1 8",
            _sim_mon_cmd(1, 0, sp["SPECIES_CLEFAIRY"], ab["ABILITY_MAGIC_GUARD"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (60, 80, 80, 80, 30), ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], 10, 0x6F),
            _sim_mon_cmd(1, 1, sp["SPECIES_CLEFAIRY"], ab["ABILITY_MAGIC_GUARD"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (60, 80, 80, 80, 30), ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], 10, 0x6F),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            f"ACTION 0 1 {A_MOVE} 0 0 1 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        pc_ok = (
            _find_party_mon(r_sw, 0, 0)["status1"] == 0
            and r_sw["terrain"] == 0
            and _find_party_mon(r_mal, 1, 0)["status1"] == 0x08
            and _find_party_mon(r_mal, 0, 0)["statStages"][2] == 0
            and r_cf["weather"] == 0
            and ay_order[:2] == [(0, 0), (0, 1)]
            and len(ins_hw_hits) == 4  # 2 foes x 2 Heat Waves (original + Instruct)
            and _find_party_mon(r_lb, 0, 0)["curHp"] == 170
            and _find_party_mon(r_lb, 0, 0)["status1"] == 0
            and _find_party_mon(r_lb, 0, 1)["curHp"] == 180
            and _find_party_mon(r_lb, 0, 1)["status1"] == 0
            and r_lb["weather"] == 1
            and r_lb["weatherTurns"] == 7
        )
        check(
            "35. Phase 3 Priority C: G-Max C (Sweetness/Malodor/Centiferno) + After You + Instruct + Lunar Blessing + Sunny Day",
            pc_ok,
            f"sw=({_find_party_mon(r_sw,0,0)['status1']},{r_sw['terrain']}) mal=({_find_party_mon(r_mal,1,0)['status1']},{_find_party_mon(r_mal,0,0)['statStages'][2]}) cfW={r_cf['weather']} ay={ay_order} insHits={len(ins_hw_hits)} lb=({_find_party_mon(r_lb,0,0)['curHp']},{_find_party_mon(r_lb,0,1)['curHp']},{r_lb['weather']}/{r_lb['weatherTurns']})",
        )
    except Exception as exc:
        check("35. Phase 3 Priority C", False, str(exc))

    # 36. Slice 1: Status Z-Moves, Exclusive Z-Moves, crystal mismatch rejection, and new items/moves
    try:
        # 36a. Z-Splash (+3 Atk) vs mismatched Firium Z + Splash (rejected, +0 Atk).
        r_zsp = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 801",
            _sim_mon_cmd(0, 0, sp["SPECIES_MIMIKYU_DISGUISED"], ab["ABILITY_DISGUISE"], it["ITEM_NORMALIUM_Z"],
                         (mv["MOVE_SPLASH"], mv["MOVE_PLAY_ROUGH"], 0, 0), 50, 130, 130,
                         (110, 100, 70, 125, 116), ty["TYPE_GHOST"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], it["ITEM_FIRIUM_Z"],
                         (mv["MOVE_SPLASH"], 0, 0, 0), 50, 240, 240,
                         (130, 85, 85, 130, 50), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_ZMOVE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_ZMOVE}",
            "STEPS 1",
        ])
        # 36b. Z-Belly Drum (full heal pre-move -> half HP +6 Atk) & Z-Parting Shot (heals replacement).
        r_zbd = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 802",
            _sim_mon_cmd(0, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], it["ITEM_NORMALIUM_Z"],
                         (mv["MOVE_BELLY_DRUM"], 0, 0, 0), 50, 40, 240,
                         (130, 85, 85, 130, 120), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], it["ITEM_DARKINIUM_Z"],
                         (mv["MOVE_PARTING_SHOT"], 0, 0, 0), 50, 200, 200,
                         (135, 110, 90, 110, 80), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_DARK"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_CLEFAIRY"], ab["ABILITY_MAGIC_GUARD"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 50, 200,
                         (60, 80, 80, 80, 30), ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_ZMOVE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_ZMOVE}",
            "STEPS 1",
        ])
        # 36c. Exclusive Z-Moves: Extreme Evoboost (+2 all 5), Clangorous Soulblaze (spread +1 all 5), Guardian of Alola (75% HP).
        r_exz = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 803",
            _sim_mon_cmd(0, 0, sp["SPECIES_EEVEE"], ab["ABILITY_ADAPTABILITY"], it["ITEM_EEVIUM_Z"],
                         (mv["MOVE_LAST_RESORT"], mv["MOVE_BATON_PASS"], 0, 0), 50, 140, 140,
                         (75, 70, 65, 85, 115), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_TAPU_KOKO"], ab["ABILITY_ELECTRIC_SURGE"], it["ITEM_TAPUNIUM_Z"],
                         (mv["MOVE_NATURES_MADNESS"], 0, 0, 0), 50, 150, 150,
                         (135, 105, 115, 95, 180), ty["TYPE_ELECTRIC"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_KOMMO_O"], ab["ABILITY_SOUNDPROOF"], it["ITEM_KOMMONIUM_Z"],
                         (mv["MOVE_CLANGING_SCALES"], 0, 0, 0), 50, 200, 200,
                         (130, 145, 120, 125, 105), ty["TYPE_DRAGON"], ty["TYPE_FIGHTING"], ty["TYPE_DRAGON"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 400, 400,
                         (130, 85, 85, 130, 40), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_ZMOVE}",
            f"ACTION 0 1 {A_MOVE} 0 1 1 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_ZMOVE}",
            f"ACTION 1 1 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_tapu = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 804",
            _sim_mon_cmd(0, 0, sp["SPECIES_TAPU_KOKO"], ab["ABILITY_ELECTRIC_SURGE"], it["ITEM_TAPUNIUM_Z"],
                         (mv["MOVE_NATURES_MADNESS"], 0, 0, 0), 50, 150, 150,
                         (135, 105, 115, 95, 180), ty["TYPE_ELECTRIC"], ty["TYPE_FAIRY"], ty["TYPE_FAIRY"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 400, 400,
                         (130, 85, 85, 130, 40), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_NATURES_MADNESS']} {G_ZMOVE}",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_ZMOVE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        # 36d. White Herb + Shell Smash + Mirror Herb; Room Service + Trick Room; Unburden + Acrobatics; Perish Song.
        r_items = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 805",
            _sim_mon_cmd(0, 0, sp["SPECIES_CLOYSTER"], ab["ABILITY_SKILL_LINK"], it["ITEM_WHITE_HERB"],
                         (mv["MOVE_SHELL_SMASH"], 0, 0, 0), 50, 200, 200,
                         (115, 200, 105, 65, 100), ty["TYPE_WATER"], ty["TYPE_ICE"], ty["TYPE_WATER"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_HAWLUCHA"], ab["ABILITY_UNBURDEN"], it["ITEM_MIRROR_HERB"],
                         (mv["MOVE_ACROBATICS"], 0, 0, 0), 50, 150, 150,
                         (112, 95, 94, 83, 138), ty["TYPE_FIGHTING"], ty["TYPE_FLYING"], ty["TYPE_FLYING"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "NEXT_STEP",
            f"ACTION 0 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 0 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 2",
        ])
        r_tr_ps = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 806",
            _sim_mon_cmd(0, 0, sp["SPECIES_CRESSELIA"], ab["ABILITY_LEVITATE"], it["ITEM_ROOM_SERVICE"],
                         (mv["MOVE_TRICK_ROOM"], mv["MOVE_PERISH_SONG"], 0, 0), 50, 200, 200,
                         (80, 120, 90, 130, 85), ty["TYPE_PSYCHIC"], ty["TYPE_PSYCHIC"], ty["TYPE_PSYCHIC"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_KOMMO_O"], ab["ABILITY_SOUNDPROOF"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (130, 145, 120, 125, 105), ty["TYPE_DRAGON"], ty["TYPE_FIGHTING"], ty["TYPE_DRAGON"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "NEXT_STEP",
            f"ACTION 0 0 {A_MOVE} 1 1 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 5",
        ])
        m_mim = _find_party_mon(r_zsp, 0, 0)
        m_snor_bad = _find_party_mon(r_zsp, 1, 0)
        m_snor_bd = _find_party_mon(r_zbd, 0, 0)
        m_clef_heal = _find_party_mon(r_zbd, 1, 1)
        m_eevee = _find_party_mon(r_exz, 0, 0)
        m_kommo = _find_party_mon(r_exz, 1, 0)
        m_tapu_tgt = _find_party_mon(r_tapu, 1, 0)
        m_cloy = _find_party_mon(r_items, 0, 0)
        m_hawl = _find_party_mon(r_items, 1, 0)
        m_cres_ps = _find_party_mon(r_tr_ps, 0, 0)
        m_kommo_sp = _find_party_mon(r_tr_ps, 1, 0)
        acro_logs = [d for d in r_items["damageLog"] if d["moveId"] == mv["MOVE_ACROBATICS"]]
        acro_bp = acro_logs[0]["effectivePower"] if acro_logs else 0
        hawl_spe = r_items["turnOrder"][0]["speed"] if r_items["turnOrder"] else 0
        s1_ok = (
            m_mim["statStages"][0] == 3
            and (r_zsp["gimmickUsedMask"][0] & 2) != 0
            and m_snor_bad["statStages"][0] == 0
            and (r_zsp["gimmickUsedMask"][1] & 2) == 0
            and m_snor_bd["curHp"] == 120
            and m_snor_bd["statStages"][0] == 5  # +6 Belly Drum then -1 Parting Shot
            and m_clef_heal["curHp"] == 200
            and m_eevee["statStages"][:5] == [2, 2, 2, 2, 2]
            and m_kommo["statStages"][:5] == [1, 1, 1, 1, 1]
            and r_tapu["calcDamage"][0]["expectedDamage"] == 300
            and m_tapu_tgt["curHp"] == 100
            and m_cloy["item"] == 0 and m_cloy["statStages"][:5] == [2, 0, 2, 0, 2]
            and m_hawl["item"] == 0 and m_hawl["statStages"][:5] == [2, 0, 2, 0, 2]
            and acro_bp == 110 and hawl_spe == 552  # 138 * 2 (+2 stage) * 2 (Unburden)
            and m_cres_ps["item"] == 0 and m_cres_ps["statStages"][4] == -1
            and m_cres_ps["fainted"] is True
            and m_kommo_sp["fainted"] is False
        )
        check(
            "36. Slice 1: Status Z, Exclusive Z, crystal mismatch guard, White/Mirror Herb, Room Service, Unburden Acrobatics, Perish Song",
            s1_ok,
            f"mimA={m_mim['statStages'][0]} badZ={r_zsp['gimmickUsedMask'][1]} bd=({m_snor_bd['curHp']},{m_snor_bd['statStages'][0]}) "
            f"clefHp={m_clef_heal['curHp']} eevee={m_eevee['statStages'][:5]} kommo={m_kommo['statStages'][:5]} "
            f"tapuHp={m_tapu_tgt['curHp']} cloy={m_cloy['statStages'][:5]} hawl={m_hawl['statStages'][:5]} "
            f"acroBP={acro_bp} hawlSpe={hawl_spe} ps=({m_cres_ps['fainted']},{m_kommo_sp['fainted']})",
        )
    except Exception as exc:
        check("36. Slice 1 Status Z / Exclusive Z / new items & moves", False, str(exc))

    # 37. Doubles redirection: Lightning Rod / Storm Drain +1 SpA, Follow Me status redirect, Snipe Shot bypass.
    try:
        r_redir = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 901",
            _sim_mon_cmd(0, 0, sp["SPECIES_TAPU_KOKO"], ab["ABILITY_ELECTRIC_SURGE"], 0,
                         (mv["MOVE_THUNDERBOLT"], mv["MOVE_THUNDER_WAVE"], 0, 0), 50, 150, 150,
                         (135, 105, 150, 95, 190), ty["TYPE_ELECTRIC"], ty["TYPE_FAIRY"], ty["TYPE_ELECTRIC"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_KYOGRE"], ab["ABILITY_DRIZZLE"], 0,
                         (mv["MOVE_SCALD"], mv["MOVE_SNIPE_SHOT"], 0, 0), 50, 175, 175,
                         (108, 110, 180, 160, 150), ty["TYPE_WATER"], ty["TYPE_WATER"], ty["TYPE_WATER"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_GYARADOS"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (145, 99, 80, 120, 101), ty["TYPE_WATER"], ty["TYPE_FLYING"], ty["TYPE_WATER"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_RAICHU"], ab["ABILITY_LIGHTNING_ROD"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 150, 150,
                         (110, 75, 110, 100, 120), ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"], ty["TYPE_ELECTRIC"]),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",  # Thunderbolt aimed at Gyarados -> redirected to Raichu (+1 SpA)
            f"ACTION 0 1 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_NONE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        r_sd_fm = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 902",
            _sim_mon_cmd(0, 0, sp["SPECIES_KYOGRE"], ab["ABILITY_DRIZZLE"], 0,
                         (mv["MOVE_SCALD"], mv["MOVE_SNIPE_SHOT"], 0, 0), 50, 175, 175,
                         (108, 110, 180, 160, 150), ty["TYPE_WATER"], ty["TYPE_WATER"], ty["TYPE_WATER"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_GENGAR"], ab["ABILITY_CURSED_BODY"], 0,
                         (mv["MOVE_WILL_O_WISP"], 0, 0, 0), 50, 135, 135,
                         (85, 80, 150, 95, 160), ty["TYPE_GHOST"], ty["TYPE_POISON"], ty["TYPE_GHOST"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (135, 110, 100, 110, 80), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_GASTRODON"], ab["ABILITY_STORM_DRAIN"], 0,
                         (mv["MOVE_FOLLOW_ME"], 0, 0, 0), 50, 210, 210,
                         (103, 88, 112, 102, 59), ty["TYPE_WATER"], ty["TYPE_GROUND"], ty["TYPE_WATER"]),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",  # Scald aimed at Incineroar -> Storm Drain Gastrodon (+1 SpA)
            f"ACTION 0 1 {A_MOVE} 0 1 0 0 {G_NONE}",  # Will-O-Wisp aimed at Incineroar -> Follow Me Gastrodon (burned!)
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_MOVE} 0 0 0 0 {G_NONE}",  # Follow Me (+2 priority)
            "STEPS 1",
        ])
        r_snipe = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 1", "SEED 903",
            _sim_mon_cmd(0, 0, sp["SPECIES_KYOGRE"], ab["ABILITY_DRIZZLE"], 0,
                         (mv["MOVE_SNIPE_SHOT"], 0, 0, 0), 50, 175, 175,
                         (108, 110, 180, 160, 150), ty["TYPE_WATER"], ty["TYPE_WATER"], ty["TYPE_WATER"]),
            _sim_mon_cmd(0, 1, sp["SPECIES_TAPU_KOKO"], ab["ABILITY_ELECTRIC_SURGE"], 0,
                         (mv["MOVE_THUNDER_WAVE"], 0, 0, 0), 50, 150, 150,
                         (135, 105, 150, 95, 190), ty["TYPE_ELECTRIC"], ty["TYPE_FAIRY"], ty["TYPE_ELECTRIC"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_INCINEROAR"], ab["ABILITY_INTIMIDATE"], 0,
                         (mv["MOVE_TACKLE"], 0, 0, 0), 50, 200, 200,
                         (135, 110, 100, 110, 80), ty["TYPE_FIRE"], ty["TYPE_DARK"], ty["TYPE_FIRE"]),
            _sim_mon_cmd(1, 1, sp["SPECIES_GASTRODON"], ab["ABILITY_STORM_DRAIN"], 0,
                         (mv["MOVE_FOLLOW_ME"], 0, 0, 0), 50, 210, 210,
                         (103, 88, 112, 102, 59), ty["TYPE_WATER"], ty["TYPE_GROUND"], ty["TYPE_WATER"]),
            "ACTIVE 0 0 0", "ACTIVE 0 1 1", "ACTIVE 1 0 0", "ACTIVE 1 1 1",
            f"ACTION 0 0 {A_MOVE} 0 1 0 0 {G_NONE}",  # Snipe Shot bypasses Storm Drain & Follow Me -> hits Incineroar!
            f"ACTION 0 1 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 0 {A_NONE} 0 0 0 0 {G_NONE}",
            f"ACTION 1 1 {A_MOVE} 0 0 0 0 {G_NONE}",
            "STEPS 1",
        ])
        m_gyar = _find_party_mon(r_redir, 1, 0)
        m_raichu = _find_party_mon(r_redir, 1, 1)
        m_inc_sd = _find_party_mon(r_sd_fm, 1, 0)
        m_gas_sd = _find_party_mon(r_sd_fm, 1, 1)
        m_inc_sn = _find_party_mon(r_snipe, 1, 0)
        m_gas_sn = _find_party_mon(r_snipe, 1, 1)
        redir_ok = (
            m_gyar["curHp"] == 200
            and m_raichu["curHp"] == 150
            and m_raichu["statStages"][2] == 1
            and m_inc_sd["curHp"] == 200
            and m_gas_sd["curHp"] < 210  # burned by redirected Will-O-Wisp EoT chip
            and (m_gas_sd["status1"] & 0x10) != 0
            and m_gas_sd["statStages"][2] == 1
            and m_inc_sn["curHp"] < 200  # Snipe Shot bypassed Storm Drain + Follow Me
            and m_gas_sn["statStages"][2] == 0
        )
        check(
            "37. Doubles Lightning Rod / Storm Drain redirect (+1 SpA), Follow Me status redirect, and Snipe Shot bypass",
            redir_ok,
            f"gyarHp={m_gyar['curHp']} raichu=(hp={m_raichu['curHp']},spa={m_raichu['statStages'][2]}) "
            f"incSdHp={m_inc_sd['curHp']} gasSd=(st={m_gas_sd['status1']},spa={m_gas_sd['statStages'][2]}) "
            f"incSnHp={m_inc_sn['curHp']} gasSnSpa={m_gas_sn['statStages'][2]}",
        )
    except Exception as exc:
        check("37. Doubles redirect abilities & status redirection", False, str(exc))

    # 38. Mode-aware offensive/defensive ability parity (Mega Launcher, Punk Rock, Tinted Lens,
    #     Sharpness Leaf Blade, Pixilate/Galvanize -ate conversion+boost, Reckless, Merciless+Sniper).
    try:
        # 38a. Mega Launcher 1.5x Aura Sphere vs Flame Body baseline on Magmortar.
        def _dmg_pair(sp_atk: int, ab_a: int, ab_b: int, move_id: int, sp_def: int, ab_def: int,
                      t_a1: int, t_a2: int, t_d1: int, t_d2: int, extra_cmds: list[str] | None = None) -> tuple[int, int]:
            out_vals: list[int] = []
            for ab_cur in (ab_a, ab_b):
                cmds = [
                    "FORMAT 0", "SEED 950",
                    _sim_mon_cmd(0, 0, sp_atk, ab_cur, 0, (move_id, 0, 0, 0), 50, 160, 160,
                                 (140, 100, 150, 100, 110), t_a1, t_a2, t_a1),
                    _sim_mon_cmd(1, 0, sp_def, ab_def, 0, (mv["MOVE_TACKLE"], 0, 0, 0), 50, 220, 220,
                                 (100, 110, 100, 110, 90), t_d1, t_d2, t_d1),
                    "ACTIVE 0 0 0", "ACTIVE 1 0 0",
                ]
                if extra_cmds:
                    cmds.extend(extra_cmds)
                cmds.append(f"CALC_DMG 0 0 1 0 {move_id} {G_NONE}")
                res = _run_sim_step(cli_bin, assets_dir, cmds)
                out_vals.append(res["calcDamage"][0]["expectedDamage"])
            return out_vals[0], out_vals[1]

        d_ml_base, d_ml_on = _dmg_pair(
            sp["SPECIES_MAGMORTAR"], ab["ABILITY_FLAME_BODY"], ab["ABILITY_MEGA_LAUNCHER"],
            mv["MOVE_AURA_SPHERE"], sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"],
            ty["TYPE_FIRE"], ty["TYPE_FIRE"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"],
        )
        d_pr_base, d_pr_on = _dmg_pair(
            sp["SPECIES_EXPLOUD"], ab["ABILITY_SOUNDPROOF"], ab["ABILITY_PUNK_ROCK"],
            mv["MOVE_HYPER_VOICE"], sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"],
            ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"],
        )
        # Punk Rock defender halves incoming Hyper Voice (0.5x).
        d_pr_def_off = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 951",
            _sim_mon_cmd(0, 0, sp["SPECIES_EXPLOUD"], ab["ABILITY_SOUNDPROOF"], 0, (mv["MOVE_HYPER_VOICE"], 0, 0, 0),
                         50, 160, 160, (100, 100, 150, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_ALTARIA"], ab["ABILITY_NATURAL_CURE"], 0, (mv["MOVE_TACKLE"], 0, 0, 0),
                         50, 200, 200, (100, 110, 100, 110, 90), ty["TYPE_DRAGON"], ty["TYPE_FLYING"], ty["TYPE_DRAGON"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_HYPER_VOICE']} {G_NONE}",
        ])["calcDamage"][0]["expectedDamage"]
        d_pr_def_on = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 951",
            _sim_mon_cmd(0, 0, sp["SPECIES_EXPLOUD"], ab["ABILITY_SOUNDPROOF"], 0, (mv["MOVE_HYPER_VOICE"], 0, 0, 0),
                         50, 160, 160, (100, 100, 150, 100, 100), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_ALTARIA"], ab["ABILITY_PUNK_ROCK"], 0, (mv["MOVE_TACKLE"], 0, 0, 0),
                         50, 200, 200, (100, 110, 100, 110, 90), ty["TYPE_DRAGON"], ty["TYPE_FLYING"], ty["TYPE_DRAGON"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_HYPER_VOICE']} {G_NONE}",
        ])["calcDamage"][0]["expectedDamage"]
        # Tinted Lens 2.0x on resisted Bug Buzz into Steel.
        d_tl_base, d_tl_on = _dmg_pair(
            sp["SPECIES_MASQUERAIN"], ab["ABILITY_INTIMIDATE"], ab["ABILITY_TINTED_LENS"],
            mv["MOVE_BUG_BUZZ"], sp["SPECIES_CORVIKNIGHT"], ab["ABILITY_MIRROR_ARMOR"],
            ty["TYPE_BUG"], ty["TYPE_FLYING"], ty["TYPE_STEEL"], ty["TYPE_STEEL"],
        )
        # Sharpness 1.5x Leaf Blade on Sceptile.
        d_sh_base, d_sh_on = _dmg_pair(
            sp["SPECIES_SCEPTILE"], ab["ABILITY_OVERGROW"], ab["ABILITY_SHARPNESS"],
            mv["MOVE_LEAF_BLADE"], sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"],
            ty["TYPE_GRASS"], ty["TYPE_GRASS"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"],
        )
        # Pixilate converts Normal Hyper Voice -> Fairy (super-effective vs Dragon + 1.2x).
        d_px_base, d_px_on = _dmg_pair(
            sp["SPECIES_FLORGES_RED"], ab["ABILITY_FLOWER_VEIL"], ab["ABILITY_PIXILATE"],
            mv["MOVE_HYPER_VOICE"], sp["SPECIES_DRAGONITE"], ab["ABILITY_INNER_FOCUS"],
            ty["TYPE_FAIRY"], ty["TYPE_FAIRY"], ty["TYPE_DRAGON"], ty["TYPE_DRAGON"],
        )
        # Reckless 1.2x Flare Blitz on Blaziken.
        d_rk_base, d_rk_on = _dmg_pair(
            sp["SPECIES_BLAZIKEN"], ab["ABILITY_BLAZE"], ab["ABILITY_RECKLESS"],
            mv["MOVE_FLARE_BLITZ"], sp["SPECIES_SNORLAX"], ab["ABILITY_IMMUNITY"],
            ty["TYPE_FIRE"], ty["TYPE_FIGHTING"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"],
        )
        # Merciless guaranteed crit against poisoned target (~1.5x vs non-poisoned).
        d_mc_clean = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 952",
            _sim_mon_cmd(0, 0, sp["SPECIES_CROBAT"], ab["ABILITY_MERCILESS"], 0, (mv["MOVE_SLUDGE_BOMB"], 0, 0, 0),
                         50, 160, 160, (100, 100, 140, 100, 150), ty["TYPE_POISON"], ty["TYPE_FLYING"], ty["TYPE_POISON"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], 0, (mv["MOVE_TACKLE"], 0, 0, 0),
                         50, 220, 220, (100, 110, 100, 110, 90), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_SLUDGE_BOMB']} {G_NONE}",
        ])["calcDamage"][0]["expectedDamage"]
        d_mc_psn = _run_sim_step(cli_bin, assets_dir, [
            "FORMAT 0", "SEED 952",
            _sim_mon_cmd(0, 0, sp["SPECIES_CROBAT"], ab["ABILITY_MERCILESS"], 0, (mv["MOVE_SLUDGE_BOMB"], 0, 0, 0),
                         50, 160, 160, (100, 100, 140, 100, 150), ty["TYPE_POISON"], ty["TYPE_FLYING"], ty["TYPE_POISON"]),
            _sim_mon_cmd(1, 0, sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"], 0, (mv["MOVE_TACKLE"], 0, 0, 0),
                         50, 220, 220, (100, 110, 100, 110, 90), ty["TYPE_NORMAL"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"]),
            "ACTIVE 0 0 0", "ACTIVE 1 0 0",
            "MON_STATUS 1 0 8",
            f"CALC_DMG 0 0 1 0 {mv['MOVE_SLUDGE_BOMB']} {G_NONE}",
        ])["calcDamage"][0]["expectedDamage"]
        # Sniper boosts always-crit Wicked Blow by 1.5x (2.25x total crit).
        d_sn_base, d_sn_on = _dmg_pair(
            sp["SPECIES_DECIDUEYE"], ab["ABILITY_OVERGROW"], ab["ABILITY_SNIPER"],
            mv["MOVE_WICKED_BLOW"], sp["SPECIES_SNORLAX"], ab["ABILITY_THICK_FAT"],
            ty["TYPE_GRASS"], ty["TYPE_GHOST"], ty["TYPE_NORMAL"], ty["TYPE_NORMAL"],
        )

        ab38_ok = (
            1.45 <= (d_ml_on / max(1, d_ml_base)) <= 1.55
            and 1.25 <= (d_pr_on / max(1, d_pr_base)) <= 1.35
            and 0.45 <= (d_pr_def_on / max(1, d_pr_def_off)) <= 0.55
            and 1.90 <= (d_tl_on / max(1, d_tl_base)) <= 2.10
            and 1.45 <= (d_sh_on / max(1, d_sh_base)) <= 1.55
            and (d_px_on / max(1, d_px_base)) >= 3.2  # 1.5 STAB * 2.0 SE * 1.2 Pixilate = 3.6x
            and 1.15 <= (d_rk_on / max(1, d_rk_base)) <= 1.25
            and 1.45 <= (d_mc_psn / max(1, d_mc_clean)) <= 1.55
            and 1.45 <= (d_sn_on / max(1, d_sn_base)) <= 1.55
        )
        check(
            "38. Mode-aware ability simulation (Mega Launcher, Punk Rock, Tinted Lens, Sharpness Leaf Blade, Pixilate, Reckless, Merciless, Sniper)",
            ab38_ok,
            f"ml={d_ml_base}->{d_ml_on} pr={d_pr_base}->{d_pr_on} prDef={d_pr_def_off}->{d_pr_def_on} "
            f"tl={d_tl_base}->{d_tl_on} sh={d_sh_base}->{d_sh_on} px={d_px_base}->{d_px_on} "
            f"rk={d_rk_base}->{d_rk_on} mc={d_mc_clean}->{d_mc_psn} sn={d_sn_base}->{d_sn_on}",
        )
    except Exception as exc:
        check("38. Mode-aware ability simulation parity", False, str(exc))

    print(f"SUMMARY: {passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


def _run_think(
    cli_bin: Path,
    assets_dir: Path,
    lines: list[str],
    weights_path: Path | None = None,
    timeout_s: float = 15.0,
) -> dict:
    """Execute one search scenario against ``poketopia_battle_cli --think``.

    Args:
        cli_bin: Compiled ``poketopia_battle_cli`` binary path.
        assets_dir: Directory containing generated TSV assets.
        lines: Scenario commands written to stdin.
        weights_path: Optional override weights TSV path passed via ``--weights``.
        timeout_s: Subprocess wall-clock safety timeout in seconds.

    Returns:
        Parsed JSON response emitted by ``--think``.

    Raises:
        RuntimeError: If the CLI returns a non-zero exit code or invalid JSON.
    """
    cmd = [str(cli_bin), "--assets", str(assets_dir), "--think"]
    if weights_path is not None:
        cmd.extend(["--weights", str(weights_path)])
    proc = subprocess.run(
        cmd,
        input="\n".join(lines) + "\n",
        text=True,
        capture_output=True,
        timeout=timeout_s,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"battle CLI --think failed (rc={proc.returncode}):\n{proc.stderr}")
    return json.loads(proc.stdout)


def verify_search(mgba_root: Path, emerald_root: Path, assets_dir: Path) -> int:
    """Verify the interpretable 38-weight evaluator, Singles/Doubles search, and HPTL integration.

    Args:
        mgba_root: Root path of mgba-poketopia repository.
        emerald_root: Root path of emerald-poketopia repository (unused; kept for signature parity).
        assets_dir: Directory containing generated poketopia_assets TSVs.

    Returns:
        Process exit code (0 on full pass, 1 on any failure).
    """
    del emerald_root
    passed = 0
    failed = 0

    def check(name: str, ok: bool, detail: str = "") -> None:
        nonlocal passed, failed
        if ok:
            passed += 1
            print(f"PASS: {name}")
        else:
            failed += 1
            suffix = f" ({detail})" if detail else ""
            print(f"FAIL: {name}{suffix}")

    try:
        cli_bin = _build_battle_cli(mgba_root)
        check("search_cli_compiles_strict_c11", True)
    except Exception as exc:
        check("search_cli_compiles_strict_c11", False, str(exc))
        print(f"SUMMARY: {passed} passed, {failed} failed")
        return 1

    # Verified ROM constants.
    SP_GENGAR = 94
    SP_HITMONCHAN = 107
    SP_METAGROSS = 376
    SP_GARCHOMP = 445
    SP_LUCARIO = 448
    SP_HEATRAN = 485
    SP_AMOONGUSS = 591
    SP_FERROTHORN = 598
    SP_INCINEROAR = 727
    SP_RILLABOOM = 812
    SP_CORVIKNIGHT = 823
    SP_FLUTTER_MANE = 1379
    SP_TERAPAGOS = 1431

    MV_ICE_PUNCH = 8
    MV_SWORDS_DANCE = 14
    MV_TACKLE = 33
    MV_FLAMETHROWER = 53
    MV_ICE_BEAM = 58
    MV_EARTHQUAKE = 89
    MV_FIRE_BLAST = 126
    MV_SPLASH = 150
    MV_ROCK_SLIDE = 157
    MV_PROTECT = 182
    MV_SLUDGE_BOMB = 188
    MV_SHADOW_BALL = 247
    MV_FAKE_OUT = 252
    MV_HEAT_WAVE = 257
    MV_KNOCK_OFF = 282
    MV_METEOR_MASH = 309
    MV_DRAGON_CLAW = 337
    MV_CLOSE_COMBAT = 370
    MV_FLARE_BLITZ = 394
    MV_AURA_SPHERE = 396
    MV_VACUUM_WAVE = 410
    MV_EARTH_POWER = 414
    MV_BULLET_PUNCH = 418
    MV_FLASH_CANNON = 430
    MV_WOOD_HAMMER = 452
    MV_PARTING_SHOT = 575
    MV_MOONBLAST = 585
    MV_DAZZLING_GLEAM = 605
    MV_GRASSY_GLIDE = 731
    MV_TERA_STARSTORM = 834

    IT_METAGROSSITE = 329
    IT_FIRIUM_Z = 358
    IT_CHOICE_SCARF = 444
    IT_LEFTOVERS = 472
    IT_LIFE_ORB = 479
    IT_WEAKNESS_POLICY = 502

    AB_FLASH_FIRE = 18
    AB_INTIMIDATE = 22
    AB_CLEAR_BODY = 29
    AB_GRASSY_SURGE = 229
    AB_PROTOSYNTHESIS = 281
    AB_TERA_SHELL = 308

    T_NONE = 0
    T_NORMAL = 1
    T_FIGHTING = 2
    T_FLYING = 3
    T_POISON = 4
    T_GROUND = 5
    T_GHOST = 8
    T_STEEL = 9
    T_FIRE = 11
    T_GRASS = 13
    T_PSYCHIC = 15
    T_DRAGON = 17
    T_DARK = 18
    T_FAIRY = 19

    # 1. Singles lethal KO: faster Garchomp cleanly takes Earthquake KO without wasting gimmick or switching.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 101",
            _sim_mon_cmd(0, 0, SP_GARCHOMP, 0, 0, (MV_EARTHQUAKE, MV_DRAGON_CLAW, MV_SWORDS_DANCE, MV_PROTECT), 50, 183, 183, (182, 115, 100, 105, 169), T_DRAGON, T_GROUND, T_GROUND, 10, 0x0F),
            _sim_mon_cmd(0, 1, SP_CORVIKNIGHT, 0, IT_LEFTOVERS, (MV_PROTECT, MV_TACKLE, 0, 0), 50, 205, 205, (107, 150, 65, 105, 87), T_FLYING, T_STEEL, T_STEEL, 10, 0),
            _sim_mon_cmd(1, 0, SP_HEATRAN, AB_FLASH_FIRE, IT_LEFTOVERS, (MV_FIRE_BLAST, MV_EARTH_POWER, MV_FLASH_CANNON, 0), 50, 20, 198, (99, 126, 180, 126, 97), T_FIRE, T_STEEL, T_GRASS, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d0 = res["decisions"][0]
        check(
            "singles_lethal_ko",
            res["ok"] and d0["actionType"] == 0 and d0["moveSlot"] == 0 and d0["gimmickFlags"] == 0 and res["nodesEvaluated"] > 0,
            str(res),
        )
    except Exception as exc:
        check("singles_lethal_ko", False, str(exc))

    # 2. Singles safe switch (consecutiveSwitches == 0): switch out of faster OHKO to resisting Heatran.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 102",
            "CONSEC_SWITCH 0 0",
            _sim_mon_cmd(0, 0, SP_GARCHOMP, 0, 0, (MV_EARTHQUAKE, MV_DRAGON_CLAW, MV_TACKLE, 0), 50, 50, 183, (150, 100, 90, 95, 120), T_DRAGON, T_GROUND, T_NONE, 10, 0),
            _sim_mon_cmd(0, 1, SP_HEATRAN, AB_FLASH_FIRE, IT_LEFTOVERS, (MV_FLASH_CANNON, MV_EARTH_POWER, MV_FLAMETHROWER, MV_PROTECT), 50, 198, 198, (99, 126, 180, 145, 97), T_FIRE, T_STEEL, T_NONE, 10, 0),
            _sim_mon_cmd(1, 0, SP_FLUTTER_MANE, AB_PROTOSYNTHESIS, IT_CHOICE_SCARF, (MV_MOONBLAST, 0, 0, 0), 50, 131, 131, (67, 75, 187, 155, 205), T_GHOST, T_FAIRY, T_NONE, 10, 0),
            _sim_mon_cmd(1, 1, SP_CORVIKNIGHT, 0, 0, (MV_TACKLE, 0, 0, 0), 50, 205, 205, (107, 150, 65, 105, 87), T_FLYING, T_STEEL, T_NONE, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d0 = res["decisions"][0]
        check(
            "singles_safe_switch",
            res["ok"] and d0["actionType"] == 1 and d0["switchPartySlot"] == 1,
            str(res),
        )
    except Exception as exc:
        check("singles_safe_switch", False, str(exc))

    # 3. Anti-loop: identical unfavorable matchup with consecutiveSwitches == 2 forces attacking instead of looping.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 103",
            "CONSEC_SWITCH 0 2",
            _sim_mon_cmd(0, 0, SP_GARCHOMP, 0, 0, (MV_EARTHQUAKE, MV_DRAGON_CLAW, MV_TACKLE, 0), 50, 50, 183, (150, 100, 90, 95, 120), T_DRAGON, T_GROUND, T_NONE, 10, 0),
            _sim_mon_cmd(0, 1, SP_HEATRAN, AB_FLASH_FIRE, IT_LEFTOVERS, (MV_FLASH_CANNON, MV_EARTH_POWER, MV_FLAMETHROWER, MV_PROTECT), 50, 198, 198, (99, 126, 180, 145, 97), T_FIRE, T_STEEL, T_NONE, 10, 0),
            _sim_mon_cmd(1, 0, SP_FLUTTER_MANE, AB_PROTOSYNTHESIS, IT_CHOICE_SCARF, (MV_MOONBLAST, 0, 0, 0), 50, 131, 131, (67, 75, 187, 155, 205), T_GHOST, T_FAIRY, T_NONE, 10, 0),
            _sim_mon_cmd(1, 1, SP_CORVIKNIGHT, 0, 0, (MV_TACKLE, 0, 0, 0), 50, 205, 205, (107, 150, 65, 105, 87), T_FLYING, T_STEEL, T_NONE, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d0 = res["decisions"][0]
        check(
            "singles_anti_loop_consecutive_switches",
            res["ok"] and d0["actionType"] == 0,
            str(res),
        )
    except Exception as exc:
        check("singles_anti_loop_consecutive_switches", False, str(exc))

    # 4. Doubles Fake Out respect: facing turn-0 Incineroar + Flutter Mane, frail Lucario uses Protect / Ghost Tera / switch.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 1",
            "PROMPT 0",
            "BUDGET_MS 1500",
            "SEED 104",
            _sim_mon_cmd(0, 0, SP_LUCARIO, 0, IT_LIFE_ORB, (MV_AURA_SPHERE, MV_FLASH_CANNON, MV_PROTECT, MV_BULLET_PUNCH), 50, 145, 145, (130, 90, 167, 90, 156), T_FIGHTING, T_STEEL, T_GHOST, 10, 0x08),
            _sim_mon_cmd(0, 1, SP_RILLABOOM, AB_GRASSY_SURGE, 0, (MV_WOOD_HAMMER, MV_GRASSY_GLIDE, MV_PROTECT, MV_KNOCK_OFF), 50, 195, 195, (175, 110, 72, 90, 105), T_GRASS, T_GRASS, T_NONE, 10, 0),
            _sim_mon_cmd(0, 2, SP_HEATRAN, AB_FLASH_FIRE, IT_LEFTOVERS, (MV_HEAT_WAVE, MV_EARTH_POWER, MV_PROTECT, MV_FLASH_CANNON), 50, 198, 198, (99, 126, 180, 126, 97), T_FIRE, T_STEEL, T_NONE, 10, 0),
            _sim_mon_cmd(1, 0, SP_INCINEROAR, AB_INTIMIDATE, 0, (MV_FAKE_OUT, MV_FLARE_BLITZ, MV_KNOCK_OFF, MV_PARTING_SHOT), 50, 202, 202, (135, 110, 90, 110, 80), T_FIRE, T_DARK, T_NONE, 10, 0),
            _sim_mon_cmd(1, 1, SP_FLUTTER_MANE, AB_PROTOSYNTHESIS, 0, (MV_MOONBLAST, MV_SHADOW_BALL, MV_DAZZLING_GLEAM, MV_PROTECT), 50, 131, 131, (67, 75, 187, 155, 205), T_GHOST, T_FAIRY, T_NONE, 10, 0),
            "MON_VOLATILE 1 0 0 0 0 0 0 0 0 0 0 0",
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
        ])
        d0 = res["decisions"][0]
        respected = (
            (d0["actionType"] == 0 and d0["moveSlot"] == 2)  # Protect
            or (d0["actionType"] == 0 and (d0["gimmickFlags"] & (1 << 5)) != 0)  # Ghost Tera
            or (d0["actionType"] == 1)  # Safe switch
        )
        check("doubles_fake_out_respect", res["ok"] and respected, str(res))
    except Exception as exc:
        check("doubles_fake_out_respect", False, str(exc))

    # 5. Doubles Hitmonchan Vacuum Wave + Terapagos Weakness Policy self-proc combo.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 1",
            "PROMPT 0",
            "BUDGET_MS 1500",
            "SEED 105",
            _sim_mon_cmd(0, 0, SP_HITMONCHAN, 0, 0, (MV_VACUUM_WAVE, MV_CLOSE_COMBAT, MV_PROTECT, MV_BULLET_PUNCH), 50, 157, 157, (125, 99, 45, 130, 140), T_FIGHTING, T_FIGHTING, T_NONE, 10, 0),
            _sim_mon_cmd(0, 1, SP_TERAPAGOS, AB_TERA_SHELL, IT_WEAKNESS_POLICY, (MV_TERA_STARSTORM, MV_EARTH_POWER, MV_ICE_BEAM, MV_PROTECT), 50, 195, 195, (85, 130, 172, 130, 105), T_NORMAL, T_NORMAL, T_NONE, 10, 0),
            _sim_mon_cmd(1, 0, SP_AMOONGUSS, 0, 0, (MV_SLUDGE_BOMB, MV_PROTECT, 0, 0), 50, 221, 221, (105, 134, 105, 145, 50), T_GRASS, T_POISON, T_NONE, 10, 0),
            _sim_mon_cmd(1, 1, SP_FERROTHORN, 0, 0, (MV_TACKLE, MV_PROTECT, 0, 0), 50, 181, 181, (114, 165, 74, 145, 40), T_GRASS, T_STEEL, T_NONE, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
        ])
        d0, d1 = res["decisions"][0], res["decisions"][1]
        wp_self_proc = (
            d0["actionType"] == 0
            and d0["moveSlot"] == 0
            and d0["targetBattler"] == 3  # AI flank 1 (Terapagos) in default actingSide=1 layout
            and d1["actionType"] == 0
            and d1["moveSlot"] != 2
        )
        check("doubles_partner_wp_combo", res["ok"] and wp_self_proc, str(res))
    except Exception as exc:
        check("doubles_partner_wp_combo", False, str(exc))

    # 6. Gimmick: Z-Move 0.25x bleed-through secures KO through Protect.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 106",
            _sim_mon_cmd(0, 0, SP_HEATRAN, AB_FLASH_FIRE, IT_FIRIUM_Z, (MV_FLAMETHROWER, MV_SPLASH, 0, 0), 50, 198, 198, (99, 126, 200, 126, 140), T_FIRE, T_STEEL, T_NONE, 10, 0x02),
            _sim_mon_cmd(1, 0, SP_FERROTHORN, 0, 0, (MV_PROTECT, MV_TACKLE, 0, 0), 50, 60, 181, (114, 151, 74, 136, 40), T_GRASS, T_STEEL, T_NONE, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d0 = res["decisions"][0]
        check(
            "gimmick_zmove_ko_through_protect",
            res["ok"] and d0["actionType"] == 0 and d0["moveSlot"] == 0 and d0["gimmickFlags"] == (1 << 3),
            str(res),
        )
    except Exception as exc:
        check("gimmick_zmove_ko_through_protect", False, str(exc))

    # 7. Gimmick: Dynamax Max Move 0.25x bleed-through secures KO through Protect.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 107",
            _sim_mon_cmd(0, 0, SP_HEATRAN, AB_FLASH_FIRE, 0, (MV_FLAMETHROWER, MV_SPLASH, 0, 0), 50, 198, 198, (99, 126, 200, 126, 140), T_FIRE, T_STEEL, T_NONE, 10, 0x04),
            _sim_mon_cmd(1, 0, SP_FERROTHORN, 0, 0, (MV_PROTECT, MV_TACKLE, 0, 0), 50, 55, 181, (114, 151, 74, 136, 40), T_GRASS, T_STEEL, T_NONE, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d0 = res["decisions"][0]
        check(
            "gimmick_dynamax_ko_through_protect",
            res["ok"] and d0["actionType"] == 0 and d0["moveSlot"] == 0 and d0["gimmickFlags"] == (1 << 4),
            str(res),
        )
    except Exception as exc:
        check("gimmick_dynamax_ko_through_protect", False, str(exc))

    # 8. Gimmick: Mega Evolution Speed boost flips losing OHKO into winning outspeed KO.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 108",
            _sim_mon_cmd(0, 0, SP_METAGROSS, AB_CLEAR_BODY, IT_METAGROSSITE, (MV_ICE_PUNCH, MV_METEOR_MASH, MV_PROTECT, 0), 50, 155, 155, (187, 150, 103, 110, 134), T_STEEL, T_PSYCHIC, T_NONE, 10, 0x01),
            _sim_mon_cmd(1, 0, SP_GARCHOMP, 0, 0, (MV_EARTHQUAKE, MV_DRAGON_CLAW, 0, 0), 50, 183, 183, (200, 115, 90, 105, 150), T_DRAGON, T_GROUND, T_NONE, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d0 = res["decisions"][0]
        check(
            "gimmick_mega_speed_flip",
            res["ok"] and d0["actionType"] == 0 and d0["moveSlot"] == 0 and d0["gimmickFlags"] == (1 << 1),
            str(res),
        )
    except Exception as exc:
        check("gimmick_mega_speed_flip", False, str(exc))

    # 9. Gimmick conservation: normal move cleanly OHKOs weakened non-Protect foe -> save gimmicks.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 109",
            _sim_mon_cmd(0, 0, SP_HEATRAN, AB_FLASH_FIRE, IT_FIRIUM_Z, (MV_FLAMETHROWER, MV_EARTH_POWER, 0, 0), 50, 198, 198, (99, 126, 200, 126, 150), T_FIRE, T_STEEL, T_FIRE, 10, 0x0F),
            _sim_mon_cmd(1, 0, SP_FERROTHORN, 0, 0, (MV_TACKLE, 0, 0, 0), 50, 5, 181, (114, 151, 74, 136, 40), T_GRASS, T_STEEL, T_NONE, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d0 = res["decisions"][0]
        check(
            "gimmick_conservation_on_easy_ko",
            res["ok"] and d0["actionType"] == 0 and d0["moveSlot"] == 0 and d0["gimmickFlags"] == 0,
            str(res),
        )
    except Exception as exc:
        check("gimmick_conservation_on_easy_ko", False, str(exc))

    # 10. Forced switch (Singles): picks best living resisting bench mon, never fainted/active.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 1",
            "FORCED_MASK 1",
            "BUDGET_MS 1000",
            "SEED 110",
            _sim_mon_cmd(0, 0, SP_GARCHOMP, 0, 0, (MV_EARTHQUAKE, 0, 0, 0), 50, 0, 183, (182, 115, 100, 105, 169), T_DRAGON, T_GROUND, T_NONE, 10, 0),
            _sim_mon_cmd(0, 1, SP_FERROTHORN, 0, 0, (MV_TACKLE, 0, 0, 0), 50, 181, 181, (114, 151, 74, 136, 40), T_GRASS, T_STEEL, T_NONE, 10, 0),
            _sim_mon_cmd(0, 2, SP_HEATRAN, AB_FLASH_FIRE, IT_LEFTOVERS, (MV_FLASH_CANNON, MV_EARTH_POWER, MV_FLAMETHROWER, 0), 50, 198, 198, (99, 126, 180, 145, 97), T_FIRE, T_STEEL, T_NONE, 10, 0),
            _sim_mon_cmd(0, 3, SP_GENGAR, 0, 0, (MV_SHADOW_BALL, 0, 0, 0), 50, 0, 135, (63, 80, 182, 95, 178), T_GHOST, T_POISON, T_NONE, 10, 0),
            _sim_mon_cmd(1, 0, SP_FLUTTER_MANE, AB_PROTOSYNTHESIS, 0, (MV_MOONBLAST, 0, 0, 0), 50, 131, 131, (67, 75, 187, 155, 185), T_GHOST, T_FAIRY, T_NONE, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d0 = res["decisions"][0]
        check(
            "forced_switch_singles_legal_best",
            res["ok"] and d0["actionType"] == 1 and d0["switchPartySlot"] == 2,
            str(res),
        )
    except Exception as exc:
        check("forced_switch_singles_legal_best", False, str(exc))

    # 11. Forced switch (Doubles double-faint): assigns two DISTINCT living bench slots.
    try:
        res = _run_think(cli_bin, assets_dir, [
            "FORMAT 1",
            "PROMPT 1",
            "FORCED_MASK 3",
            "SLOT_NEEDED 3",
            "BUDGET_MS 1000",
            "SEED 111",
            _sim_mon_cmd(0, 0, SP_GARCHOMP, 0, 0, (MV_EARTHQUAKE, 0, 0, 0), 50, 0, 183, (182, 115, 100, 105, 169), T_DRAGON, T_GROUND, T_NONE, 10, 0),
            _sim_mon_cmd(0, 1, SP_LUCARIO, 0, 0, (MV_AURA_SPHERE, 0, 0, 0), 50, 0, 145, (130, 90, 167, 90, 156), T_FIGHTING, T_STEEL, T_NONE, 10, 0),
            _sim_mon_cmd(0, 2, SP_HEATRAN, AB_FLASH_FIRE, 0, (MV_HEAT_WAVE, MV_EARTH_POWER, 0, 0), 50, 198, 198, (99, 126, 180, 126, 97), T_FIRE, T_STEEL, T_NONE, 10, 0),
            _sim_mon_cmd(0, 3, SP_RILLABOOM, AB_GRASSY_SURGE, 0, (MV_WOOD_HAMMER, MV_GRASSY_GLIDE, 0, 0), 50, 195, 195, (175, 110, 72, 90, 105), T_GRASS, T_GRASS, T_NONE, 10, 0),
            _sim_mon_cmd(0, 4, SP_CORVIKNIGHT, 0, 0, (MV_TACKLE, 0, 0, 0), 50, 205, 205, (107, 150, 65, 105, 87), T_FLYING, T_STEEL, T_NONE, 10, 0),
            _sim_mon_cmd(0, 5, SP_GENGAR, 0, 0, (MV_SHADOW_BALL, 0, 0, 0), 50, 0, 135, (63, 80, 182, 95, 178), T_GHOST, T_POISON, T_NONE, 10, 0),
            _sim_mon_cmd(1, 0, SP_FLUTTER_MANE, 0, 0, (MV_MOONBLAST, MV_DAZZLING_GLEAM, 0, 0), 50, 131, 131, (67, 75, 187, 155, 185), T_GHOST, T_FAIRY, T_NONE, 10, 0),
            _sim_mon_cmd(1, 1, SP_INCINEROAR, 0, 0, (MV_FLARE_BLITZ, MV_KNOCK_OFF, 0, 0), 50, 202, 202, (135, 110, 90, 110, 80), T_FIRE, T_DARK, T_NONE, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
        ])
        d0, d1 = res["decisions"][0], res["decisions"][1]
        legal = {2, 3, 4}
        check(
            "forced_switch_doubles_no_duplicates",
            res["ok"]
            and d0["actionType"] == 1
            and d1["actionType"] == 1
            and d0["switchPartySlot"] in legal
            and d1["switchPartySlot"] in legal
            and d0["switchPartySlot"] != d1["switchPartySlot"],
            str(res),
        )
    except Exception as exc:
        check("forced_switch_doubles_no_duplicates", False, str(exc))

    # 12. CLI --weights override (valid custom TSV accepted, bad TSV rejected).
    try:
        with tempfile.TemporaryDirectory() as td:
            custom_w = Path(td) / "custom_singles.tsv"
            src_w = assets_dir / "battle_weights_singles.tsv"
            custom_w.write_text(src_w.read_text(encoding="utf-8"), encoding="utf-8")
            res = _run_think(
                cli_bin,
                assets_dir,
                [
                    "FORMAT 0",
                    "PROMPT 0",
                    "BUDGET_MS 300",
                    _sim_mon_cmd(0, 0, SP_GARCHOMP, 0, 0, (MV_EARTHQUAKE, MV_DRAGON_CLAW, 0, 0), 50, 183, 183, (182, 115, 100, 105, 169), T_DRAGON, T_GROUND, T_NONE, 10, 0),
                    _sim_mon_cmd(1, 0, SP_HEATRAN, 0, 0, (MV_FIRE_BLAST, 0, 0, 0), 50, 198, 198, (99, 126, 180, 126, 97), T_FIRE, T_STEEL, T_NONE, 10, 0),
                    "ACTIVE 0 0 0",
                    "ACTIVE 1 0 0",
                ],
                weights_path=custom_w,
            )
            bad = subprocess.run(
                [str(cli_bin), "--assets", str(assets_dir), "--think", "--weights", str(Path(td) / "missing.tsv")],
                input="FORMAT 0\n",
                text=True,
                capture_output=True,
                check=False,
            )
            check("cli_weights_override_and_error", res["ok"] and bad.returncode != 0, f"ok={res.get('ok')} bad_rc={bad.returncode}")
    except Exception as exc:
        check("cli_weights_override_and_error", False, str(exc))

    # 13. Direct C11 API test: full 6v6 Doubles hard timeBudgetMs=150 & prompt cancelRequested abort.
    budget_src = f"""
#define _POSIX_C_SOURCE 200809L
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static uint64_t NowMs(void) {{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}}

struct CancelArg {{
    volatile bool* flag;
    uint32_t delayMs;
}};

static void* CancelThread(void* p) {{
    struct CancelArg* a = (struct CancelArg*)p;
    struct timespec ts = {{0, (long)a->delayMs * 1000000L}};
    nanosleep(&ts, NULL);
    *a->flag = true;
    return NULL;
}}

static void FillMon(struct PoketopiaSimMon* m, uint16_t sp, uint16_t it, uint16_t m0, uint16_t m1, uint16_t m2, uint16_t m3,
                    uint8_t t1, uint8_t t2, uint8_t tera, uint16_t spe) {{
    memset(m, 0, sizeof(*m));
    m->species = sp; m->baseSpecies = sp; m->item = it;
    m->moves[0] = m0; m->moves[1] = m1; m->moves[2] = m2; m->moves[3] = m3;
    for (int k = 0; k < 4; ++k) m->pp[k] = m->moves[k] ? 10 : 0;
    m->type1 = t1; m->type2 = t2; m->baseType1 = t1; m->baseType2 = t2; m->teraType = tera;
    m->level = 50; m->curHp = 180; m->maxHp = 180; m->baseMaxHp = 180;
    m->stats[0] = 150; m->stats[1] = 120; m->stats[2] = 150; m->stats[3] = 120; m->stats[4] = spe;
    m->dynamaxLevel = 10; m->canGimmickMask = 0x0F;
}}

int main(int argc, char** argv) {{
    if (argc < 2) return 2;
    struct PoketopiaAiDatabase baseDb;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 3;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) return 4;

    struct PoketopiaAiBattleThinkReq req;
    memset(&req, 0, sizeof(req));
    req.format = POKE_AI_FORMAT_DOUBLES;
    req.promptType = POKE_AIB_PROMPT_ACTION;
    req.timeBudgetMs = 150;
    req.slotOrderNeeded = 0x03;
    req.searchSeed = 777;
    req.baseState.format = POKE_AI_FORMAT_DOUBLES;
    req.baseState.partyCount[0] = 6;
    req.baseState.partyCount[1] = 6;
    req.baseState.activeIdx[0][0] = 0; req.baseState.activeIdx[0][1] = 1;
    req.baseState.activeIdx[1][0] = 0; req.baseState.activeIdx[1][1] = 1;

    uint16_t sp[6] = {{ {SP_GARCHOMP}, {SP_HEATRAN}, {SP_RILLABOOM}, {SP_FLUTTER_MANE}, {SP_INCINEROAR}, {SP_CORVIKNIGHT} }};
    for (int s = 0; s < 2; ++s) {{
        for (int i = 0; i < 6; ++i) {{
            FillMon(&req.baseState.party[s][i], sp[i], 0, {MV_EARTHQUAKE}, {MV_HEAT_WAVE}, {MV_PROTECT}, {MV_ROCK_SLIDE},
                    {T_DRAGON}, {T_GROUND}, {T_FIRE}, (uint16_t)(100 + i * 15));
        }}
    }}

    struct PoketopiaAiBattleThinkResult res;
    uint64_t t0 = NowMs();
    bool ok = PoketopiaAiBattleDecide(&bdb, NULL, &req, &res);
    uint64_t wall1 = NowMs() - t0;
    if (!ok || !res.ok || res.elapsedMs > 200 || wall1 > 250) {{
        fprintf(stderr, "budget fail ok=%d res.ok=%d elapsed=%u wall=%llu\\n", ok, res.ok, res.elapsedMs, (unsigned long long)wall1);
        return 5;
    }}
    if (res.decisions[0].actionType == 1 && res.decisions[1].actionType == 1
        && res.decisions[0].switchPartySlot == res.decisions[1].switchPartySlot) {{
        fprintf(stderr, "dup switch fail\\n");
        return 6;
    }}

    volatile bool cancelFlag = false;
    req.timeBudgetMs = 50000;
    req.cancelRequested = &cancelFlag;
    pthread_t th;
    struct CancelArg carg = {{ &cancelFlag, 20 }};
    pthread_create(&th, NULL, CancelThread, &carg);
    uint64_t t1 = NowMs();
    PoketopiaAiBattleDecide(&bdb, NULL, &req, &res);
    uint64_t wall2 = NowMs() - t1;
    pthread_join(th, NULL);
    if (wall2 > 500) {{
        fprintf(stderr, "cancel too slow wall=%llu\\n", (unsigned long long)wall2);
        return 7;
    }}

    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return 0;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "search_budget.c"
            bpath = Path(td) / "search_budget"
            cpath.write_text(budget_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(cpath), "-lpthread", "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("time_budget_and_cancel_c_api", False, comp.stderr.strip())
            else:
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=10, check=False)
                check("time_budget_and_cancel_c_api", run.returncode == 0, run.stderr.strip())
    except Exception as exc:
        check("time_budget_and_cancel_c_api", False, str(exc))

    # 14. Host HPTL end-to-end integration test against build/libmgba.so.
    hptl_src = f"""
#define _POSIX_C_SOURCE 200809L
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/memory.h>
#include <mgba/internal/gba/poketopia_ext.h>
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t NowMs(void) {{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}}

static void SendHptl(struct GBA* gba, uint32_t ewramAddr, struct PoketopiaAiBattlePacket* pkt) {{
    uint32_t off = ewramAddr - GBA_BASE_EWRAM;
    memcpy((uint8_t*)gba->memory.wram + off, pkt, sizeof(*pkt));
    GBAPoketopiaIOWrite16(gba, POKE_EXT_REG_PTR_LO, (uint16_t)(ewramAddr & 0xFFFFu));
    GBAPoketopiaIOWrite16(gba, POKE_EXT_REG_PTR_HI, (uint16_t)(ewramAddr >> 16));
    GBAPoketopiaIOWrite16(gba, POKE_EXT_REG_CTRL, POKE_EXT_CMD_AI_BATTLE_V1);
    memcpy(pkt, (uint8_t*)gba->memory.wram + off, sizeof(*pkt));
}}

static void InitPkt(struct PoketopiaAiBattlePacket* pkt, uint8_t op, uint8_t mode, uint32_t seq) {{
    memset(pkt, 0, sizeof(*pkt));
    pkt->magic = POKE_EXT_AI_BATTLE_MAGIC;
    pkt->version = POKE_EXT_ABI_VERSION;
    pkt->commandId = POKE_EXT_CMD_AI_BATTLE_V1;
    pkt->sequence = seq;
    pkt->opCode = op;
    pkt->reqMode = mode;
}}

int main(int argc, char** argv) {{
    if (argc < 2) return 2;
    setenv("POKE_HD_ASSETS", argv[1], 1);

    struct GBA* gba = calloc(1, sizeof(*gba));
    if (!gba) return 3;
    gba->memory.wram = calloc(1, GBA_SIZE_EWRAM);
    if (!gba->memory.wram) return 3;
    GBAPoketopiaInit(&gba->poketopia);

    const uint32_t addr = GBA_BASE_EWRAM + 0x1000u;
    struct PoketopiaAiBattlePacket pkt;
    uint32_t seq = 1u;

    /* OP_INIT (Singles) with explicit ROM allowedGimmickMask (Mega/Z/Dmax/Tera = bits 1,3,4,5) */
    InitPkt(&pkt, POKE_AIB_OP_INIT, POKE_AIB_REQ_SYNC_BLOCKING, seq++);
    pkt.payload.init.battleSeed = 12345u;
    pkt.payload.init.format = POKE_AI_FORMAT_SINGLES;
    pkt.payload.init.selfCount = 2u;
    pkt.payload.init.oppCount = 1u;
    pkt.payload.init.actingSide = 1u;
    pkt.payload.init.allowedGimmickMask = (uint8_t)((1u << 1) | (1u << 3) | (1u << 4) | (1u << 5));
    pkt.payload.init.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    pkt.payload.init.oppSpecies[0] = {SP_HEATRAN};
    pkt.payload.init.oppLevel[0] = 50u;
    pkt.payload.init.oppType1[0] = {T_FIRE};
    pkt.payload.init.oppType2[0] = {T_STEEL};
    SendHptl(gba, addr, &pkt);
    if (pkt.outStatus != POKE_AIB_STATUS_OK) {{ fprintf(stderr, "INIT status=%u\\n", pkt.outStatus); return 10; }}

    /* OP_SYNC_SELF in two split chunks to verify merge semantics */
    InitPkt(&pkt, POKE_AIB_OP_SYNC_SELF, POKE_AIB_REQ_SYNC_BLOCKING, seq++);
    pkt.payload.syncSelf.slotOffset = 0u;
    pkt.payload.syncSelf.monCount = 1u;
    pkt.payload.syncSelf.mons[0].species = {SP_GARCHOMP};
    pkt.payload.syncSelf.mons[0].moves[0] = {MV_EARTHQUAKE};
    pkt.payload.syncSelf.mons[0].moves[1] = {MV_DRAGON_CLAW};
    pkt.payload.syncSelf.mons[0].pp[0] = 10u; pkt.payload.syncSelf.mons[0].pp[1] = 10u;
    pkt.payload.syncSelf.mons[0].curHp = 183u; pkt.payload.syncSelf.mons[0].maxHp = 183u;
    pkt.payload.syncSelf.mons[0].stats[0] = 182u; pkt.payload.syncSelf.mons[0].stats[1] = 115u;
    pkt.payload.syncSelf.mons[0].stats[2] = 100u; pkt.payload.syncSelf.mons[0].stats[3] = 105u;
    pkt.payload.syncSelf.mons[0].stats[4] = 169u;
    pkt.payload.syncSelf.mons[0].level = 50u; pkt.payload.syncSelf.mons[0].teraType = {T_GROUND};
    SendHptl(gba, addr, &pkt);
    if (pkt.outStatus != POKE_AIB_STATUS_OK) return 11;

    InitPkt(&pkt, POKE_AIB_OP_SYNC_SELF, POKE_AIB_REQ_SYNC_BLOCKING, seq++);
    pkt.payload.syncSelf.slotOffset = 1u;
    pkt.payload.syncSelf.monCount = 1u;
    pkt.payload.syncSelf.mons[0].species = {SP_CORVIKNIGHT};
    pkt.payload.syncSelf.mons[0].moves[0] = {MV_TACKLE};
    pkt.payload.syncSelf.mons[0].pp[0] = 10u;
    pkt.payload.syncSelf.mons[0].curHp = 205u; pkt.payload.syncSelf.mons[0].maxHp = 205u;
    pkt.payload.syncSelf.mons[0].stats[0] = 107u; pkt.payload.syncSelf.mons[0].stats[1] = 150u;
    pkt.payload.syncSelf.mons[0].stats[2] = 65u; pkt.payload.syncSelf.mons[0].stats[3] = 105u;
    pkt.payload.syncSelf.mons[0].stats[4] = 87u;
    pkt.payload.syncSelf.mons[0].level = 50u; pkt.payload.syncSelf.mons[0].teraType = {T_STEEL};
    SendHptl(gba, addr, &pkt);
    if (pkt.outStatus != POKE_AIB_STATUS_OK) return 12;

    /* OP_OBSERVE_EVENTS with eventSeq deduplication */
    InitPkt(&pkt, POKE_AIB_OP_OBSERVE_EVENTS, POKE_AIB_REQ_SYNC_BLOCKING, seq++);
    pkt.payload.observe.eventCount = 2u;
    pkt.payload.observe.events[0].eventSeq = 1u;
    pkt.payload.observe.events[0].eventType = POKE_AIB_EVT_MOVE_USED;
    pkt.payload.observe.events[0].battler = 0u;
    pkt.payload.observe.events[0].partySlot = 0u;
    pkt.payload.observe.events[0].arg0 = {MV_FLAMETHROWER};
    pkt.payload.observe.events[1] = pkt.payload.observe.events[0]; /* duplicate seq=1 */
    SendHptl(gba, addr, &pkt);
    if (pkt.outStatus != POKE_AIB_STATUS_OK) return 13;

    /* OP_THINK_START (REQ_SYNC_BLOCKING) */
    InitPkt(&pkt, POKE_AIB_OP_THINK_START, POKE_AIB_REQ_SYNC_BLOCKING, seq++);
    pkt.payload.think.turnNumber = 1u;
    pkt.payload.think.timeBudgetMs = 800u;
    pkt.payload.think.promptType = POKE_AIB_PROMPT_ACTION;
    pkt.payload.think.activeMask = 0x03u; /* pos 0 (player left) & pos 1 (AI left) */
    pkt.payload.think.slotOrderNeeded = 0x01u;
    pkt.payload.think.selfPartyAliveMask = 0x03u;
    pkt.payload.think.active[0].species = {SP_HEATRAN};
    pkt.payload.think.active[0].partySlot = 0u;
    pkt.payload.think.active[0].curHp = 15u; pkt.payload.think.active[0].maxHp = 100u;
    pkt.payload.think.active[0].hpPct = 15u; pkt.payload.think.active[0].hpScaled = 1u;
    pkt.payload.think.active[1].species = {SP_GARCHOMP};
    pkt.payload.think.active[1].partySlot = 0u;
    pkt.payload.think.active[1].curHp = 183u; pkt.payload.think.active[1].maxHp = 183u;
    pkt.payload.think.active[1].hpPct = 100u;
    SendHptl(gba, addr, &pkt);
    if (pkt.outStatus != POKE_AIB_STATUS_OK || pkt.outNodesEvaluated == 0u
        || pkt.outDecisions[0].actionType != 0u || pkt.outDecisions[0].moveSlot != 0u) {{
        fprintf(stderr, "SYNC THINK fail status=%u nodes=%u act=%u mv=%u\\n",
                pkt.outStatus, pkt.outNodesEvaluated, pkt.outDecisions[0].actionType, pkt.outDecisions[0].moveSlot);
        return 14;
    }}

    /* OP_THINK_START (REQ_ASYNC) + OP_THINK_POLL */
    InitPkt(&pkt, POKE_AIB_OP_THINK_START, POKE_AIB_REQ_ASYNC, seq++);
    pkt.payload.think.turnNumber = 2u;
    pkt.payload.think.timeBudgetMs = 800u;
    pkt.payload.think.promptType = POKE_AIB_PROMPT_ACTION;
    pkt.payload.think.activeMask = 0x03u;
    pkt.payload.think.slotOrderNeeded = 0x01u;
    pkt.payload.think.selfPartyAliveMask = 0x03u;
    pkt.payload.think.active[0].species = {SP_HEATRAN};
    pkt.payload.think.active[0].partySlot = 0u;
    pkt.payload.think.active[0].curHp = 15u; pkt.payload.think.active[0].maxHp = 100u;
    pkt.payload.think.active[0].hpPct = 15u; pkt.payload.think.active[0].hpScaled = 1u;
    pkt.payload.think.active[1].species = {SP_GARCHOMP};
    pkt.payload.think.active[1].partySlot = 0u;
    pkt.payload.think.active[1].curHp = 183u; pkt.payload.think.active[1].maxHp = 183u;
    pkt.payload.think.active[1].hpPct = 100u;
    SendHptl(gba, addr, &pkt);
    if (pkt.outStatus != POKE_AIB_STATUS_PENDING) {{
        fprintf(stderr, "ASYNC start expected PENDING got %u\\n", pkt.outStatus);
        return 15;
    }}
    bool gotAsync = false;
    for (int i = 0; i < 400; ++i) {{
        struct timespec ts = {{0, 5000000L}};
        nanosleep(&ts, NULL);
        InitPkt(&pkt, POKE_AIB_OP_THINK_POLL, POKE_AIB_REQ_ASYNC, seq++);
        SendHptl(gba, addr, &pkt);
        if (pkt.outStatus == POKE_AIB_STATUS_OK) {{
            gotAsync = (pkt.outNodesEvaluated > 0u && pkt.outDecisions[0].actionType == 0u);
            break;
        }}
        if (pkt.outStatus != POKE_AIB_STATUS_PENDING) {{
            fprintf(stderr, "ASYNC poll unexpected status=%u\\n", pkt.outStatus);
            return 16;
        }}
    }}
    if (!gotAsync) {{ fprintf(stderr, "ASYNC poll did not complete OK\\n"); return 17; }}

    /* Prompt worker cancel on GBAPoketopiaReset during long 50s async Doubles think */
    InitPkt(&pkt, POKE_AIB_OP_INIT, POKE_AIB_REQ_SYNC_BLOCKING, seq++);
    pkt.payload.init.format = POKE_AI_FORMAT_DOUBLES;
    pkt.payload.init.selfCount = 6u; pkt.payload.init.oppCount = 6u; pkt.payload.init.actingSide = 1u;
    pkt.payload.init.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    for (int i = 0; i < 6; ++i) {{
        pkt.payload.init.oppSpecies[i] = {SP_GARCHOMP};
        pkt.payload.init.oppLevel[i] = 50u;
    }}
    SendHptl(gba, addr, &pkt);

    InitPkt(&pkt, POKE_AIB_OP_SYNC_SELF, POKE_AIB_REQ_SYNC_BLOCKING, seq++);
    pkt.payload.syncSelf.slotOffset = 0u; pkt.payload.syncSelf.monCount = 6u;
    for (int i = 0; i < 6; ++i) {{
        pkt.payload.syncSelf.mons[i].species = {SP_GARCHOMP};
        pkt.payload.syncSelf.mons[i].moves[0] = {MV_EARTHQUAKE};
        pkt.payload.syncSelf.mons[i].moves[1] = {MV_ROCK_SLIDE};
        pkt.payload.syncSelf.mons[i].moves[2] = {MV_PROTECT};
        pkt.payload.syncSelf.mons[i].moves[3] = {MV_DRAGON_CLAW};
        for (int k = 0; k < 4; ++k) pkt.payload.syncSelf.mons[i].pp[k] = 10u;
        pkt.payload.syncSelf.mons[i].curHp = 183u; pkt.payload.syncSelf.mons[i].maxHp = 183u;
        pkt.payload.syncSelf.mons[i].stats[0] = 182u; pkt.payload.syncSelf.mons[i].stats[4] = (uint16_t)(120u + i * 10u);
        pkt.payload.syncSelf.mons[i].level = 50u; pkt.payload.syncSelf.mons[i].teraType = {T_FIRE};
    }}
    SendHptl(gba, addr, &pkt);

    InitPkt(&pkt, POKE_AIB_OP_THINK_START, POKE_AIB_REQ_ASYNC, seq++);
    pkt.payload.think.turnNumber = 1u;
    pkt.payload.think.timeBudgetMs = 50000u;
    pkt.payload.think.promptType = POKE_AIB_PROMPT_ACTION;
    pkt.payload.think.activeMask = 0x0Fu;
    pkt.payload.think.slotOrderNeeded = 0x03u;
    pkt.payload.think.selfPartyAliveMask = 0x3Fu;
    for (int p = 0; p < 4; ++p) {{
        pkt.payload.think.active[p].species = {SP_GARCHOMP};
        pkt.payload.think.active[p].partySlot = (uint8_t)(p >= 2 ? 1 : 0);
        pkt.payload.think.active[p].curHp = 183u; pkt.payload.think.active[p].maxHp = 183u;
        pkt.payload.think.active[p].hpPct = 100u;
    }}
    SendHptl(gba, addr, &pkt);
    if (pkt.outStatus != POKE_AIB_STATUS_PENDING) {{
        fprintf(stderr, "ASYNC doubles start expected PENDING got %u\\n", pkt.outStatus);
        return 21;
    }}
    struct timespec sleep5 = {{0, 5000000L}};
    nanosleep(&sleep5, NULL);

    /* Non-blocking OBSERVE_EVENTS must supersede the in-flight job without stalling or leaking PENDING. */
    uint64_t tobs0 = NowMs();
    InitPkt(&pkt, POKE_AIB_OP_OBSERVE_EVENTS, POKE_AIB_REQ_SYNC_BLOCKING, seq++);
    pkt.payload.observe.eventCount = 0u;
    SendHptl(gba, addr, &pkt);
    uint64_t obsMs = NowMs() - tobs0;
    if (pkt.outStatus != POKE_AIB_STATUS_OK || obsMs > 250u) {{
        fprintf(stderr, "OBSERVE_EVENTS non-blocking cancel failed status=%u ms=%llu\\n",
                pkt.outStatus, (unsigned long long)obsMs);
        return 22;
    }}
    InitPkt(&pkt, POKE_AIB_OP_THINK_POLL, POKE_AIB_REQ_ASYNC, seq++);
    SendHptl(gba, addr, &pkt);
    if (pkt.outStatus != POKE_AIB_STATUS_ERR_INVALID) {{
        fprintf(stderr, "POLL after non-blocking OBSERVE_EVENTS expected ERR_INVALID got %u\\n", pkt.outStatus);
        return 23;
    }}

    /* Superseding async THINK_START must cancel the prior job without cancelling itself. */
    InitPkt(&pkt, POKE_AIB_OP_THINK_START, POKE_AIB_REQ_ASYNC, seq++);
    pkt.payload.think.turnNumber = 2u;
    pkt.payload.think.timeBudgetMs = 50000u;
    pkt.payload.think.promptType = POKE_AIB_PROMPT_ACTION;
    pkt.payload.think.activeMask = 0x0Fu;
    pkt.payload.think.slotOrderNeeded = 0x03u;
    pkt.payload.think.selfPartyAliveMask = 0x3Fu;
    for (int p = 0; p < 4; ++p) {{
        pkt.payload.think.active[p].species = {SP_GARCHOMP};
        pkt.payload.think.active[p].partySlot = (uint8_t)(p >= 2 ? 1 : 0);
        pkt.payload.think.active[p].curHp = 183u; pkt.payload.think.active[p].maxHp = 183u;
        pkt.payload.think.active[p].hpPct = 100u;
    }}
    SendHptl(gba, addr, &pkt);
    nanosleep(&sleep5, NULL);

    uint64_t tsup0 = NowMs();
    InitPkt(&pkt, POKE_AIB_OP_THINK_START, POKE_AIB_REQ_ASYNC, seq++);
    pkt.payload.think.turnNumber = 3u;
    pkt.payload.think.timeBudgetMs = 800u;
    pkt.payload.think.promptType = POKE_AIB_PROMPT_ACTION;
    pkt.payload.think.activeMask = 0x0Fu;
    pkt.payload.think.slotOrderNeeded = 0x03u;
    pkt.payload.think.selfPartyAliveMask = 0x3Fu;
    for (int p = 0; p < 4; ++p) {{
        pkt.payload.think.active[p].species = {SP_GARCHOMP};
        pkt.payload.think.active[p].partySlot = (uint8_t)(p >= 2 ? 1 : 0);
        pkt.payload.think.active[p].curHp = 183u; pkt.payload.think.active[p].maxHp = 183u;
        pkt.payload.think.active[p].hpPct = 100u;
    }}
    SendHptl(gba, addr, &pkt);
    uint64_t supMs = NowMs() - tsup0;
    if (pkt.outStatus != POKE_AIB_STATUS_PENDING || supMs > 250u) {{
        fprintf(stderr, "Superseding THINK_START failed status=%u ms=%llu\\n",
                pkt.outStatus, (unsigned long long)supMs);
        return 24;
    }}
    bool gotSuperseded = false;
    for (int i = 0; i < 600; ++i) {{
        nanosleep(&sleep5, NULL);
        InitPkt(&pkt, POKE_AIB_OP_THINK_POLL, POKE_AIB_REQ_ASYNC, seq++);
        SendHptl(gba, addr, &pkt);
        if (pkt.outStatus == POKE_AIB_STATUS_OK || pkt.outStatus == POKE_AIB_STATUS_TIMEOUT_BEST) {{
            gotSuperseded = (pkt.outNodesEvaluated > 0u);
            break;
        }}
        if (pkt.outStatus != POKE_AIB_STATUS_PENDING) {{
            fprintf(stderr, "Superseding POLL unexpected status=%u\\n", pkt.outStatus);
            return 25;
        }}
    }}
    if (!gotSuperseded) {{ fprintf(stderr, "Superseding THINK_START did not complete\\n"); return 26; }}

    /* Start another 50s async Doubles think and verify prompt worker cancel on GBAPoketopiaReset. */
    InitPkt(&pkt, POKE_AIB_OP_THINK_START, POKE_AIB_REQ_ASYNC, seq++);
    pkt.payload.think.turnNumber = 4u;
    pkt.payload.think.timeBudgetMs = 50000u;
    pkt.payload.think.promptType = POKE_AIB_PROMPT_ACTION;
    pkt.payload.think.activeMask = 0x0Fu;
    pkt.payload.think.slotOrderNeeded = 0x03u;
    pkt.payload.think.selfPartyAliveMask = 0x3Fu;
    for (int p = 0; p < 4; ++p) {{
        pkt.payload.think.active[p].species = {SP_GARCHOMP};
        pkt.payload.think.active[p].partySlot = (uint8_t)(p >= 2 ? 1 : 0);
        pkt.payload.think.active[p].curHp = 183u; pkt.payload.think.active[p].maxHp = 183u;
        pkt.payload.think.active[p].hpPct = 100u;
    }}
    SendHptl(gba, addr, &pkt);
    struct timespec sleep20 = {{0, 20000000L}};
    nanosleep(&sleep20, NULL);
    uint64_t tr0 = NowMs();
    GBAPoketopiaReset(&gba->poketopia);
    uint64_t resetMs = NowMs() - tr0;
    if (resetMs > 500u) {{
        fprintf(stderr, "GBAPoketopiaReset cancel too slow: %llu ms\\n", (unsigned long long)resetMs);
        return 18;
    }}

    /* Weight reload API check */
    char wsPath[512], wdPath[512];
    snprintf(wsPath, sizeof(wsPath), "%s/battle_weights_singles.tsv", argv[1]);
    snprintf(wdPath, sizeof(wdPath), "%s/battle_weights_doubles.tsv", argv[1]);
    if (!GBAPoketopiaExtReloadBattleWeights(&gba->poketopia, wsPath, wdPath)) {{
        fprintf(stderr, "reload valid weights failed\\n");
        return 19;
    }}
    if (GBAPoketopiaExtReloadBattleWeights(&gba->poketopia, "/nonexistent/w.tsv", NULL)) {{
        fprintf(stderr, "reload invalid weights unexpectedly succeeded\\n");
        return 20;
    }}

    GBAPoketopiaDeinit(&gba->poketopia);
    free(gba->memory.wram);
    free(gba);
    return 0;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "host_hptl_e2e.c"
            bpath = Path(td) / "host_hptl_e2e"
            cpath.write_text(hptl_src, encoding="utf-8")
            build_dir = mgba_root / "build"
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    f"-I{build_dir / 'include'}",
                    f"-I{mgba_root / 'src'}",
                    str(cpath),
                    f"-L{build_dir}", "-lmgba",
                    f"-Wl,-rpath,{build_dir}",
                    "-lpthread",
                    "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("host_hptl_libmgba_e2e", False, comp.stderr.strip())
            else:
                log_path = Path(td) / "play_hptl.jsonl"
                env = dict(os.environ)
                env["POKE_PLAY_LOG_PATH"] = str(log_path)
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=15, env=env, check=False)
                log_ok = False
                log_detail = run.stderr.strip()
                if run.returncode == 0 and log_path.is_file():
                    think_events = [
                        json.loads(line)
                        for line in log_path.read_text(encoding="utf-8").splitlines()
                        if line.strip()
                    ]
                    ai_thinks = [e for e in think_events if e.get("event") == "ai_battle_think"]
                    modes = {e.get("mode") for e in ai_thinks}
                    log_ok = ("sync" in modes and "async" in modes and len(ai_thinks) >= 3)
                    if not log_ok:
                        log_detail = f"missing ai_battle_think modes={modes} count={len(ai_thinks)}"
                check("host_hptl_libmgba_e2e", run.returncode == 0 and log_ok, log_detail)
    except Exception as exc:
        check("host_hptl_libmgba_e2e", False, str(exc))

    # 15. Regression (Critical #1): Strict ROM allowedGimmickMask bit gating (no fallback, UltraBurst != Dynamax, Mega-move & UltraBurst supported).
    allowed_src = f"""
#define _POSIX_C_SOURCE 200809L
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <stdio.h>
#include <string.h>

static void SetThinkHeader(uint8_t pkt[464], uint16_t turn, uint16_t budgetMs, uint8_t activeMask) {{
    memset(pkt, 0, 464);
    pkt[0x010] = (uint8_t)(turn & 0xFFu); pkt[0x011] = (uint8_t)(turn >> 8);
    pkt[0x012] = (uint8_t)(budgetMs & 0xFFu); pkt[0x013] = (uint8_t)(budgetMs >> 8);
    pkt[0x015] = activeMask;
    pkt[0x016] = 0x01u;
    pkt[0x0EC] = 0x01u;
}}

static void SetActive(uint8_t pkt[464], uint8_t pos, uint16_t sp, uint8_t pslot, uint16_t curHp, uint16_t maxHp, uint8_t hpScaled, uint8_t hpPct) {{
    uint8_t* ap = pkt + 0x028u + pos * 48u;
    ap[0] = (uint8_t)(sp & 0xFFu); ap[1] = (uint8_t)(sp >> 8);
    ap[8] = (uint8_t)(curHp & 0xFFu); ap[9] = (uint8_t)(curHp >> 8);
    ap[10] = (uint8_t)(maxHp & 0xFFu); ap[11] = (uint8_t)(maxHp >> 8);
    ap[0x23] = pslot;
    ap[0x24] = hpPct;
    ap[0x2B] = hpScaled;
}}

int main(int argc, char** argv) {{
    if (argc < 2) return 2;
    struct PoketopiaAiDatabase baseDb;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 3;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) return 4;

    struct PoketopiaAiBattleInitReq ireq;
    memset(&ireq, 0, sizeof(ireq));
    ireq.format = POKE_AI_FORMAT_SINGLES;
    ireq.selfCount = 1; ireq.oppCount = 1; ireq.actingSide = 1; ireq.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    ireq.oppSpecies[0] = {SP_FERROTHORN}; ireq.oppLevel[0] = 50; ireq.oppType1[0] = {T_GRASS}; ireq.oppType2[0] = {T_STEEL};

    /* 15a: allowedGimmickMask == 0 must disable ALL gimmicks even with Firium Z + Tera Fire. */
    struct PoketopiaAiBattleSession sess;
    ireq.allowedGimmickMask = 0u;
    PoketopiaAiBattleSessionInit(&sess, &bdb, &ireq);
    struct PoketopiaAiBattleSelfSlot self0;
    memset(&self0, 0, sizeof(self0));
    self0.species = {SP_HEATRAN}; self0.item = {IT_FIRIUM_Z}; self0.ability = {AB_FLASH_FIRE};
    self0.moves[0] = {MV_FLAMETHROWER}; self0.moves[1] = {MV_SPLASH};
    self0.pp[0] = 10; self0.pp[1] = 10;
    self0.curHp = 198; self0.maxHp = 198; self0.level = 50; self0.teraType = {T_FIRE};
    self0.stats[0] = 99; self0.stats[1] = 126; self0.stats[2] = 200; self0.stats[3] = 126; self0.stats[4] = 140;
    PoketopiaAiBattleSessionSyncSelf(&sess, 0, 1, &self0);

    uint8_t pkt[464];
    SetThinkHeader(pkt, 0, 500, 0x03u);
    SetActive(pkt, 0, {SP_FERROTHORN}, 0, 30, 100, 1, 30);
    SetActive(pkt, 1, {SP_HEATRAN}, 0, 198, 198, 0, 100);
    struct PoketopiaAiBattleThinkReq req;
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) {{
        fprintf(stderr, "BuildThinkReqFromPacket failed\\n"); return 10;
    }}
    if (req.baseState.party[0][0].canGimmickMask != 0u) {{
        fprintf(stderr, "allowed=0 leaked self canGimmickMask=0x%x\\n", req.baseState.party[0][0].canGimmickMask);
        return 11;
    }}
    if (req.baseState.party[1][0].canGimmickMask != 0u) {{
        fprintf(stderr, "allowed=0 leaked opp canGimmickMask=0x%x\\n", req.baseState.party[1][0].canGimmickMask);
        return 12;
    }}

    /* 15b: UltraBurst-only (1u << 2) must NOT enable Dynamax! */
    ireq.allowedGimmickMask = (uint8_t)(1u << POKE_AIB_ROM_GIMMICK_ULTRA_BURST);
    PoketopiaAiBattleSessionInit(&sess, &bdb, &ireq);
    PoketopiaAiBattleSessionSyncSelf(&sess, 0, 1, &self0);
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 13;
    if ((req.baseState.party[0][0].canGimmickMask & POKE_AIB_GIMMICK_DYNAMAX) != 0u) {{
        fprintf(stderr, "UltraBurst bit falsely enabled Dynamax: 0x%x\\n", req.baseState.party[0][0].canGimmickMask);
        return 14;
    }}
    if (req.baseState.party[0][0].canGimmickMask != 0u) {{
        fprintf(stderr, "Heatran gained unexpected gimmick under UltraBurst-only: 0x%x\\n", req.baseState.party[0][0].canGimmickMask);
        return 15;
    }}

    /* 15c: Mega bit (1u << 1) enables POKE_AI_FORM_MEGA_MOVE (Rayquaza 384 + Dragon Ascent 620). */
    ireq.allowedGimmickMask = (uint8_t)(1u << POKE_AIB_ROM_GIMMICK_MEGA);
    PoketopiaAiBattleSessionInit(&sess, &bdb, &ireq);
    memset(&self0, 0, sizeof(self0));
    self0.species = 384; self0.item = 0; self0.moves[0] = 620; self0.pp[0] = 10;
    self0.curHp = 180; self0.maxHp = 180; self0.level = 50;
    self0.stats[0] = 180; self0.stats[1] = 110; self0.stats[2] = 170; self0.stats[3] = 110; self0.stats[4] = 140;
    PoketopiaAiBattleSessionSyncSelf(&sess, 0, 1, &self0);
    SetActive(pkt, 1, 384, 0, 180, 180, 0, 100);
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 16;
    if ((req.baseState.party[0][0].canGimmickMask & POKE_AIB_GIMMICK_MEGA) == 0u) {{
        fprintf(stderr, "Rayquaza+Dragon Ascent missing MEGA flag: 0x%x\\n", req.baseState.party[0][0].canGimmickMask);
        return 17;
    }}

    /* 15d: UltraBurst bit (1u << 2) enables Necrozma Dusk Mane (1207) + Ultranecrozium Z (391). */
    ireq.allowedGimmickMask = (uint8_t)(1u << POKE_AIB_ROM_GIMMICK_ULTRA_BURST);
    PoketopiaAiBattleSessionInit(&sess, &bdb, &ireq);
    memset(&self0, 0, sizeof(self0));
    self0.species = 1207; self0.item = 391; self0.moves[0] = {MV_TACKLE}; self0.pp[0] = 10;
    self0.curHp = 180; self0.maxHp = 180; self0.level = 50;
    self0.stats[0] = 180; self0.stats[1] = 140; self0.stats[2] = 130; self0.stats[3] = 120; self0.stats[4] = 110;
    PoketopiaAiBattleSessionSyncSelf(&sess, 0, 1, &self0);
    SetActive(pkt, 1, 1207, 0, 180, 180, 0, 100);
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 18;
    if ((req.baseState.party[0][0].canGimmickMask & POKE_AIB_GIMMICK_ULTRA_BURST) == 0u) {{
        fprintf(stderr, "Necrozma+Ultranecrozium Z missing ULTRA_BURST flag: 0x%x\\n", req.baseState.party[0][0].canGimmickMask);
        return 19;
    }}

    /* 15e: Dynamax bit (1u << 4) DOES enable Dynamax. */
    ireq.allowedGimmickMask = (uint8_t)(1u << POKE_AIB_ROM_GIMMICK_DYNAMAX);
    PoketopiaAiBattleSessionInit(&sess, &bdb, &ireq);
    PoketopiaAiBattleSessionSyncSelf(&sess, 0, 1, &self0);
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 20;
    if (req.baseState.party[0][0].canGimmickMask != POKE_AIB_GIMMICK_DYNAMAX) {{
        fprintf(stderr, "Expected DYNAMAX only, got 0x%x\\n", req.baseState.party[0][0].canGimmickMask);
        return 21;
    }}

    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return 0;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "allowed_mask_reg.c"
            bpath = Path(td) / "allowed_mask_reg"
            cpath.write_text(allowed_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(cpath), "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("allowed_gimmick_mask_strict_rom_bits", False, comp.stderr.strip())
            else:
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=10, check=False)
                check("allowed_gimmick_mask_strict_rom_bits", run.returncode == 0, run.stderr.strip())
    except Exception as exc:
        check("allowed_gimmick_mask_strict_rom_bits", False, str(exc))

    # 16. Regression (Important #2): Packet turnsOnField tracks across turns and disables stale Fake Out without fresh switch-in.
    turns_src = f"""
#define _POSIX_C_SOURCE 200809L
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <stdio.h>
#include <string.h>

static void SetThinkDoubles(uint8_t pkt[464], uint16_t turn, uint8_t incinSlot, uint8_t oppAliveSlot) {{
    memset(pkt, 0, 464);
    pkt[0x010] = (uint8_t)(turn & 0xFFu); pkt[0x011] = (uint8_t)(turn >> 8);
    pkt[0x012] = 0xE8u; pkt[0x013] = 0x03u; /* 1000 ms */
    pkt[0x015] = 0x0Fu; /* all 4 active */
    pkt[0x016] = 0x03u;
    pkt[0x0EC] = 0x03u;
    uint8_t* p0 = pkt + 0x028u;
    p0[0] = (uint8_t)({SP_INCINEROAR} & 0xFFu); p0[1] = (uint8_t)({SP_INCINEROAR} >> 8);
    p0[8] = 100; p0[10] = 100; p0[0x23] = incinSlot; p0[0x24] = 100; p0[0x2B] = 1;
    uint8_t* p2 = pkt + 0x028u + 2 * 48u;
    p2[0] = (uint8_t)({SP_FLUTTER_MANE} & 0xFFu); p2[1] = (uint8_t)({SP_FLUTTER_MANE} >> 8);
    p2[8] = 100; p2[10] = 100; p2[0x23] = oppAliveSlot; p2[0x24] = 100; p2[0x2B] = 1;
    uint8_t* p1 = pkt + 0x028u + 1 * 48u;
    p1[0] = (uint8_t)({SP_LUCARIO} & 0xFFu); p1[1] = (uint8_t)({SP_LUCARIO} >> 8);
    p1[8] = 145; p1[10] = 145; p1[0x23] = 0; p1[0x24] = 100; p1[0x2B] = 0;
    uint8_t* p3 = pkt + 0x028u + 3 * 48u;
    p3[0] = (uint8_t)({SP_RILLABOOM} & 0xFFu); p3[1] = (uint8_t)({SP_RILLABOOM} >> 8);
    p3[8] = 195; p3[10] = 195; p3[0x23] = 1; p3[0x24] = 100; p3[0x2B] = 0;
}}

int main(int argc, char** argv) {{
    if (argc < 2) return 2;
    struct PoketopiaAiDatabase baseDb;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 3;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) return 4;

    struct PoketopiaAiBattleInitReq ireq;
    memset(&ireq, 0, sizeof(ireq));
    ireq.format = POKE_AI_FORMAT_DOUBLES;
    ireq.selfCount = 2; ireq.oppCount = 2; ireq.actingSide = 1; ireq.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    ireq.oppSpecies[0] = {SP_INCINEROAR}; ireq.oppLevel[0] = 50; ireq.oppType1[0] = {T_FIRE}; ireq.oppType2[0] = {T_DARK};
    ireq.oppSpecies[1] = {SP_FLUTTER_MANE}; ireq.oppLevel[1] = 50; ireq.oppType1[1] = {T_GHOST}; ireq.oppType2[1] = {T_FAIRY};
    struct PoketopiaAiBattleSession sess;
    PoketopiaAiBattleSessionInit(&sess, &bdb, &ireq);

    struct PoketopiaAiBattleSelfSlot s[2];
    memset(s, 0, sizeof(s));
    s[0].species = {SP_LUCARIO}; s[0].moves[0] = {MV_AURA_SPHERE}; s[0].moves[1] = {MV_PROTECT}; s[0].pp[0] = 10; s[0].pp[1] = 10;
    s[0].curHp = 145; s[0].maxHp = 145; s[0].level = 50;
    s[0].stats[0] = 130; s[0].stats[1] = 90; s[0].stats[2] = 167; s[0].stats[3] = 90; s[0].stats[4] = 156;
    s[1].species = {SP_RILLABOOM}; s[1].moves[0] = {MV_WOOD_HAMMER}; s[1].pp[0] = 10;
    s[1].curHp = 195; s[1].maxHp = 195; s[1].level = 50;
    s[1].stats[0] = 175; s[1].stats[1] = 110; s[1].stats[2] = 72; s[1].stats[3] = 90; s[1].stats[4] = 105;
    PoketopiaAiBattleSessionSyncSelf(&sess, 0, 2, s);

    uint8_t pkt[464];
    struct PoketopiaAiBattleThinkReq req;
    SetThinkDoubles(pkt, 0, 0, 1);
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 10;
    if (req.baseState.party[1][0].turnsOnField != 0u || req.baseState.party[0][0].turnsOnField != 0u) {{
        fprintf(stderr, "turn 0 expected turnsOnField=0, got opp=%u self=%u\\n",
                req.baseState.party[1][0].turnsOnField, req.baseState.party[0][0].turnsOnField);
        return 11;
    }}
    PoketopiaAiBattleSessionRecordThinkState(&sess, (const struct PoketopiaAiBattlePacket*)pkt);

    SetThinkDoubles(pkt, 2, 0, 1);
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 12;
    if (req.baseState.party[1][0].turnsOnField < 1u || req.baseState.party[0][0].turnsOnField < 1u) {{
        fprintf(stderr, "turn 2 expected turnsOnField>=1, got opp=%u self=%u\\n",
                req.baseState.party[1][0].turnsOnField, req.baseState.party[0][0].turnsOnField);
        return 13;
    }}
    PoketopiaAiBattleSessionRecordThinkState(&sess, (const struct PoketopiaAiBattlePacket*)pkt);

    struct PoketopiaAiBattleObsEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.eventSeq = 10; ev.eventType = POKE_AIB_EVT_SWITCH_IN; ev.battler = 0; ev.partySlot = 0; ev.arg0 = {SP_INCINEROAR};
    PoketopiaAiBattleSessionObserve(&sess, &ev);
    SetThinkDoubles(pkt, 3, 0, 1);
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 14;
    if (req.baseState.party[1][0].turnsOnField != 0u) {{
        fprintf(stderr, "post-switch expected opp turnsOnField=0, got %u\\n", req.baseState.party[1][0].turnsOnField);
        return 15;
    }}
    if (req.baseState.party[0][0].turnsOnField < 2u) {{
        fprintf(stderr, "self stayed in expected turnsOnField>=2, got %u\\n", req.baseState.party[0][0].turnsOnField);
        return 16;
    }}

    PoketopiaAiBattleSessionInit(&sess, &bdb, &ireq);
    PoketopiaAiBattleSessionSyncSelf(&sess, 0, 2, s);
    SetThinkDoubles(pkt, 2, 0, 1);
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 17;
    if (req.baseState.party[1][0].turnsOnField < 1u) {{
        fprintf(stderr, "cold turn 2 expected opp turnsOnField>=1, got %u\\n", req.baseState.party[1][0].turnsOnField);
        return 18;
    }}

    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return 0;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "turns_reg.c"
            bpath = Path(td) / "turns_reg"
            cpath.write_text(turns_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(cpath), "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("packet_turns_on_field_disables_stale_fakeout", False, comp.stderr.strip())
            else:
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=10, check=False)
                check("packet_turns_on_field_disables_stale_fakeout", run.returncode == 0, run.stderr.strip())
    except Exception as exc:
        check("packet_turns_on_field_disables_stale_fakeout", False, str(exc))

    # 17. Regression (Important #3): Active Dynamax turns/HP scaling and SearchBuildPimcWorlds preservation.
    dmax_pimc_src = f"""
#define _POSIX_C_SOURCE 200809L
#include "{str(mgba_root / 'src' / 'gba' / 'poketopia_ai_battle.c')}"
#include <stdio.h>

static void SetDmaxPkt(uint8_t pkt[464], uint16_t turn, uint8_t hpPct) {{
    memset(pkt, 0, 464);
    pkt[0x010] = (uint8_t)(turn & 0xFFu); pkt[0x011] = (uint8_t)(turn >> 8);
    pkt[0x012] = 0xE8u; pkt[0x013] = 0x03u;
    pkt[0x015] = 0x03u;
    pkt[0x016] = 0x01u;
    pkt[0x0EC] = 0x01u;
    uint8_t* p0 = pkt + 0x028u;
    p0[0] = (uint8_t)({SP_GARCHOMP} & 0xFFu); p0[1] = (uint8_t)({SP_GARCHOMP} >> 8);
    p0[8] = hpPct; p0[10] = 100; p0[0x23] = 0; p0[0x24] = hpPct;
    p0[0x25] = POKE_AIB_ROM_GIMMICK_DYNAMAX;
    p0[0x2B] = 1;
    uint8_t* p1 = pkt + 0x028u + 48u;
    p1[0] = (uint8_t)({SP_HEATRAN} & 0xFFu); p1[1] = (uint8_t)({SP_HEATRAN} >> 8);
    p1[8] = 198; p1[10] = 198; p1[0x23] = 0; p1[0x24] = 100;
}}

int main(int argc, char** argv) {{
    if (argc < 2) return 2;
    struct PoketopiaAiDatabase baseDb;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 3;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) return 4;

    struct PoketopiaAiBattleInitReq ireq;
    memset(&ireq, 0, sizeof(ireq));
    ireq.format = POKE_AI_FORMAT_SINGLES;
    ireq.selfCount = 1; ireq.oppCount = 1; ireq.actingSide = 1;
    ireq.allowedGimmickMask = (uint8_t)((1u << POKE_AIB_ROM_GIMMICK_DYNAMAX) | (1u << POKE_AIB_ROM_GIMMICK_TERA));
    ireq.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    ireq.oppSpecies[0] = {SP_GARCHOMP}; ireq.oppLevel[0] = 50; ireq.oppType1[0] = {T_DRAGON}; ireq.oppType2[0] = {T_GROUND};
    struct PoketopiaAiBattleSession sess;
    PoketopiaAiBattleSessionInit(&sess, &bdb, &ireq);
    if (sess.opp[0].hypCount < 2u) {{
        sess.opp[0].hypCount = 2u;
        sess.opp[0].hyps[1] = sess.opp[0].hyps[0];
        sess.opp[0].hyps[0].posteriorPermille = 500u;
        sess.opp[0].hyps[1].posteriorPermille = 500u;
    }}
    for (uint8_t h = 0u; h < sess.opp[0].hypCount; ++h) {{
        sess.opp[0].hyps[h].gimmickFlags = (uint8_t)(POKE_AIB_GIMMICK_MEGA | POKE_AIB_GIMMICK_DYNAMAX | POKE_AIB_GIMMICK_TERA);
    }}

    struct PoketopiaAiBattleSelfSlot s0;
    memset(&s0, 0, sizeof(s0));
    s0.species = {SP_HEATRAN}; s0.moves[0] = {MV_FLAMETHROWER}; s0.pp[0] = 10;
    s0.curHp = 198; s0.maxHp = 198; s0.level = 50;
    s0.stats[0] = 99; s0.stats[1] = 126; s0.stats[2] = 180; s0.stats[3] = 126; s0.stats[4] = 97;
    PoketopiaAiBattleSessionSyncSelf(&sess, 0, 1, &s0);

    uint8_t pkt[464];
    SetDmaxPkt(pkt, 1, 50);
    struct PoketopiaAiBattleThinkReq req;
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 10;
    struct PoketopiaSimMon* om = &req.baseState.party[1][0];
    if (om->dynamaxTurns != 2u || om->baseMaxHp == 0u || om->maxHp != om->baseMaxHp * 2u || om->curHp != om->baseMaxHp) {{
        fprintf(stderr, "Dmax fallback fail turns=%u base=%u max=%u cur=%u\\n",
                om->dynamaxTurns, om->baseMaxHp, om->maxHp, om->curHp);
        return 11;
    }}

    struct SearchPimcWorld worlds[SEARCH_MAX_PIMC_WORLDS];
    uint8_t wc = SearchBuildPimcWorlds(&bdb, &sess, &req, 1000u, worlds);
    if (wc < 2u) {{ fprintf(stderr, "expected >=2 PIMC worlds, got %u\\n", wc); return 12; }}
    for (uint8_t k = 1u; k < wc; ++k) {{
        const struct PoketopiaSimMon* wm = &worlds[k].st.party[1][0];
        if (wm->baseMaxHp == 0u || wm->maxHp != wm->baseMaxHp * 2u || wm->dynamaxTurns != 2u) {{
            fprintf(stderr, "world %u lost Dmax scaling/turns: turns=%u base=%u max=%u\\n",
                    k, wm->dynamaxTurns, wm->baseMaxHp, wm->maxHp);
            return 13;
        }}
        if ((wm->canGimmickMask & POKE_AIB_GIMMICK_MEGA) != 0u) {{
            fprintf(stderr, "world %u leaked disallowed MEGA canGimmickMask=0x%x\\n", k, wm->canGimmickMask);
            return 14;
        }}
        if ((wm->canGimmickMask & POKE_AIB_GIMMICK_DYNAMAX) == 0u) {{
            fprintf(stderr, "world %u missing allowed DYNAMAX canGimmickMask=0x%x\\n", k, wm->canGimmickMask);
            return 15;
        }}
    }}

    struct PoketopiaAiBattleObsEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.eventSeq = 1; ev.eventType = POKE_AIB_EVT_GIMMICK_USED; ev.battler = 0; ev.partySlot = 0;
    ev.arg0 = POKE_AIB_ROM_GIMMICK_DYNAMAX;
    PoketopiaAiBattleSessionObserve(&sess, &ev);
    SetDmaxPkt(pkt, 0, 100);
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 16;
    if (req.baseState.party[1][0].dynamaxTurns != 3u) {{
        fprintf(stderr, "turn 0 Dmax expected 3, got %u\\n", req.baseState.party[1][0].dynamaxTurns);
        return 17;
    }}
    PoketopiaAiBattleSessionRecordThinkState(&sess, (const struct PoketopiaAiBattlePacket*)pkt);
    SetDmaxPkt(pkt, 1, 100);
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 18;
    if (req.baseState.party[1][0].dynamaxTurns != 2u) {{
        fprintf(stderr, "turn 1 Dmax expected 2, got %u\\n", req.baseState.party[1][0].dynamaxTurns);
        return 19;
    }}

    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return 0;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "dmax_pimc_reg.c"
            bpath = Path(td) / "dmax_pimc_reg"
            cpath.write_text(dmax_pimc_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(cpath), "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("packet_dynamax_turns_hp_and_pimc_preservation", False, comp.stderr.strip())
            else:
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=10, check=False)
                check("packet_dynamax_turns_hp_and_pimc_preservation", run.returncode == 0, run.stderr.strip())
    except Exception as exc:
        check("packet_dynamax_turns_hp_and_pimc_preservation", False, str(exc))

    # 18. Regression (Important #4): ReloadBattleWeights works before assets are configured & bad env weight warns on stderr.
    reload_src = f"""
#define _POSIX_C_SOURCE 200809L
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/memory.h>
#include <mgba/internal/gba/poketopia_ext.h>
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void SendHptl(struct GBA* gba, uint32_t ewramAddr, struct PoketopiaAiBattlePacket* pkt) {{
    uint32_t off = ewramAddr - GBA_BASE_EWRAM;
    memcpy((uint8_t*)gba->memory.wram + off, pkt, sizeof(*pkt));
    GBAPoketopiaIOWrite16(gba, POKE_EXT_REG_PTR_LO, (uint16_t)(ewramAddr & 0xFFFFu));
    GBAPoketopiaIOWrite16(gba, POKE_EXT_REG_PTR_HI, (uint16_t)(ewramAddr >> 16));
    GBAPoketopiaIOWrite16(gba, POKE_EXT_REG_CTRL, POKE_EXT_CMD_AI_BATTLE_V1);
    memcpy(pkt, (uint8_t*)gba->memory.wram + off, sizeof(*pkt));
}}

int main(int argc, char** argv) {{
    if (argc < 2) return 2;
    char wsPath[512];
    snprintf(wsPath, sizeof(wsPath), "%s/battle_weights_singles.tsv", argv[1]);

    /* 18a: Call reload BEFORE POKE_HD_ASSETS exists (isolated cwd / bad env). */
    unsetenv("POKE_HD_ASSETS");
    setenv("POKETOPIA_AI_WEIGHTS_SINGLES", "/nonexistent/startup_bad.tsv", 1);
    struct GBA* gba = calloc(1, sizeof(*gba));
    gba->memory.wram = calloc(1, GBA_SIZE_EWRAM);
    GBAPoketopiaInit(&gba->poketopia);

    if (!GBAPoketopiaExtReloadBattleWeights(&gba->poketopia, wsPath, NULL)) {{
        fprintf(stderr, "pre-asset valid reload failed\\n");
        return 10;
    }}
    if (GBAPoketopiaExtReloadBattleWeights(&gba->poketopia, "/nonexistent/reload_bad.tsv", NULL)) {{
        fprintf(stderr, "pre-asset bad reload unexpectedly succeeded\\n");
        return 11;
    }}

    /* 18b: Bad env override with valid assets emits stderr warning during EnsureAiBattleDb. */
    GBAPoketopiaDeinit(&gba->poketopia);
    setenv("POKE_HD_ASSETS", argv[1], 1);
    setenv("POKETOPIA_AI_WEIGHTS_SINGLES", "/nonexistent/startup_warn.tsv", 1);
    GBAPoketopiaInit(&gba->poketopia);
    struct PoketopiaAiBattlePacket pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.magic = POKE_EXT_AI_BATTLE_MAGIC; pkt.version = POKE_EXT_ABI_VERSION;
    pkt.commandId = POKE_EXT_CMD_AI_BATTLE_V1; pkt.sequence = 1; pkt.opCode = POKE_AIB_OP_INIT;
    pkt.payload.init.format = POKE_AI_FORMAT_SINGLES; pkt.payload.init.oppCount = 1; pkt.payload.init.selfCount = 1;
    pkt.payload.init.actingSide = 1; pkt.payload.init.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    pkt.payload.init.oppSpecies[0] = {SP_HEATRAN}; pkt.payload.init.oppLevel[0] = 50;
    SendHptl(gba, GBA_BASE_EWRAM + 0x1000u, &pkt);
    if (pkt.outStatus != POKE_AIB_STATUS_OK) return 12;

    GBAPoketopiaDeinit(&gba->poketopia);
    free(gba->memory.wram);
    free(gba);
    return 0;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "reload_warn_reg.c"
            bpath = Path(td) / "reload_warn_reg"
            cpath.write_text(reload_src, encoding="utf-8")
            build_dir = mgba_root / "build"
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    f"-I{build_dir / 'include'}",
                    f"-I{mgba_root / 'src'}",
                    str(cpath),
                    f"-L{build_dir}", "-lmgba",
                    f"-Wl,-rpath,{build_dir}",
                    "-lpthread",
                    "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("reload_weights_before_assets_and_stderr_warn", False, comp.stderr.strip())
            else:
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=10, check=False)
                warned = ("startup_warn.tsv" in run.stderr) and ("warning" in run.stderr.lower())
                check(
                    "reload_weights_before_assets_and_stderr_warn",
                    run.returncode == 0 and warned,
                    f"rc={run.returncode} stderr={run.stderr.strip()!r}",
                )
    except Exception as exc:
        check("reload_weights_before_assets_and_stderr_warn", False, str(exc))

    # 19. Final-review regressions (I1: World 0 SPEED_ZERO with allowedGimmickMask=0;
    # I2: SearchFillThinkDecision + Doubles 1-living-ally preserves POKE_SIM_ACT_NONE).
    i1_i2_src = f"""
#define _POSIX_C_SOURCE 200809L
#include "{str(mgba_root / 'src' / 'gba' / 'poketopia_ai_battle.c')}"
#include <stdio.h>

int main(int argc, char** argv) {{
    if (argc < 2) return 2;
    struct PoketopiaAiDatabase baseDb;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 3;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) return 4;

    /* I1: POKE_AIB_GIMMICK_SPEED_ZERO must yield IV=0 Speed even when allowedGimmickMask == 0. */
    struct PoketopiaAiBattleInitReq ireq;
    memset(&ireq, 0, sizeof(ireq));
    ireq.format = POKE_AI_FORMAT_SINGLES;
    ireq.selfCount = 1; ireq.oppCount = 1; ireq.actingSide = 1;
    ireq.allowedGimmickMask = 0u;
    ireq.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    ireq.oppSpecies[0] = {SP_GARCHOMP}; ireq.oppLevel[0] = 50; ireq.oppType1[0] = {T_DRAGON}; ireq.oppType2[0] = {T_GROUND};
    struct PoketopiaAiBattleSession sess;
    PoketopiaAiBattleSessionInit(&sess, &bdb, &ireq);
    sess.opp[0].hypCount = 1u;
    sess.opp[0].hyps[0].nature = 0u;
    sess.opp[0].hyps[0].evPreset = POKE_AIB_EV_BALANCED;
    sess.opp[0].hyps[0].gimmickFlags = (uint8_t)(POKE_AIB_GIMMICK_TERA | POKE_AIB_GIMMICK_SPEED_ZERO);
    sess.opp[0].hyps[0].posteriorPermille = 1000u;
    sess.opp[0].revealedGimmickMask = 0u;

    uint8_t pkt[464];
    memset(pkt, 0, sizeof(pkt));
    pkt[0x010] = 1u; pkt[0x012] = 0xE8u; pkt[0x013] = 0x03u; pkt[0x015] = 0x01u; pkt[0x016] = 0x01u;
    struct PoketopiaAiBattleThinkReq req;
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, (const struct PoketopiaAiBattlePacket*)pkt, NULL, &req)) return 10;
    const struct PoketopiaAiSpeciesMeta* sm = SimGetSpeciesMeta(&bdb, NULL, {SP_GARCHOMP});
    if (!sm) return 11;
    uint16_t expIv0[6];
    ComputeMonStats(sm->baseStats, 50u, 0u, POKE_AIB_EV_BALANCED, POKE_AIB_GIMMICK_SPEED_ZERO, expIv0);
    if (req.baseState.party[1][0].canGimmickMask != 0u) {{
        fprintf(stderr, "I1: expected canGimmickMask=0, got %u\\n", req.baseState.party[1][0].canGimmickMask);
        return 12;
    }}
    if (req.baseState.party[1][0].stats[4] != expIv0[5]) {{
        fprintf(stderr, "I1: expected Speed IV=0 (%u), got %u\\n", expIv0[5], req.baseState.party[1][0].stats[4]);
        return 13;
    }}

    /* I2A: Direct SearchFillThinkDecision(POKE_SIM_ACT_NONE) preserves NONE and zeroes fields. */
    struct PoketopiaSimSlotAction saNone;
    memset(&saNone, 0, sizeof(saNone));
    saNone.actionType = POKE_SIM_ACT_NONE;
    saNone.moveSlot = 3u; saNone.targetSide = 1u; saNone.targetFlank = 1u;
    saNone.switchPartySlot = 2u; saNone.gimmickReq = POKE_AIB_ROM_GIMMICK_TERA;
    struct PoketopiaAiBattleThinkDecision dec;
    SearchFillThinkDecision(&dec, 1u, &saNone, POKE_AIB_REASON_KO_KILL, 88u);
    if (dec.actionType != POKE_SIM_ACT_NONE || dec.moveSlot != 0u || dec.targetBattler != 0u
        || dec.switchPartySlot != POKE_SIM_SLOT_NONE || dec.gimmickFlags != 0u
        || dec.reasonCode != POKE_AIB_REASON_NONE || dec.confidence != 0u) {{
        fprintf(stderr, "I2A: bad NONE decision act=%u mv=%u tgt=%u sw=%u gim=%u rsn=%u conf=%u\\n",
            dec.actionType, dec.moveSlot, dec.targetBattler, dec.switchPartySlot,
            dec.gimmickFlags, dec.reasonCode, dec.confidence);
        return 20;
    }}

    /* I2B: Doubles with only 1 living ally outputs outDecisions[1].actionType == POKE_SIM_ACT_NONE. */
    struct PoketopiaAiBattleThinkReq dreq;
    memset(&dreq, 0, sizeof(dreq));
    dreq.format = POKE_AI_FORMAT_DOUBLES;
    dreq.promptType = POKE_AIB_PROMPT_ACTION;
    dreq.turnNumber = 1u; dreq.timeBudgetMs = 200u;
    dreq.activeMask = 0x07u; dreq.slotOrderNeeded = 0x01u; dreq.searchSeed = 99u;
    dreq.baseState.format = POKE_AI_FORMAT_DOUBLES;
    dreq.baseState.partyCount[0] = 2u; dreq.baseState.partyCount[1] = 2u;
    dreq.baseState.activeIdx[0][0] = 0u; dreq.baseState.activeIdx[0][1] = POKE_SIM_SLOT_NONE;
    dreq.baseState.activeIdx[1][0] = 0u; dreq.baseState.activeIdx[1][1] = 1u;
    for (uint8_t s = 0; s < 2u; ++s) {{
        for (uint8_t i = 0; i < 2u; ++i) {{
            struct PoketopiaSimMon* m = &dreq.baseState.party[s][i];
            m->species = (i == 0u) ? {SP_HEATRAN} : {SP_GARCHOMP};
            m->baseSpecies = m->species; m->level = 50u;
            m->moves[0] = {MV_FLAMETHROWER}; m->pp[0] = 10u;
            m->maxHp = 180u; m->baseMaxHp = 180u; m->curHp = (s == 0u && i == 1u) ? 0u : 180u;
            m->fainted = (s == 0u && i == 1u) ? 1u : 0u;
            m->stats[0] = 100u; m->stats[1] = 100u; m->stats[2] = 120u; m->stats[3] = 100u; m->stats[4] = 100u;
            m->type1 = {T_FIRE}; m->type2 = {T_STEEL}; m->baseType1 = {T_FIRE}; m->baseType2 = {T_STEEL};
        }}
    }}
    struct PoketopiaAiBattleThinkResult dres;
    if (!PoketopiaAiBattleDecide(&bdb, NULL, &dreq, &dres) || !dres.ok) {{
        fprintf(stderr, "I2B: Doubles decide failed\\n");
        return 21;
    }}
    if (dres.decisions[1].actionType != POKE_SIM_ACT_NONE) {{
        fprintf(stderr, "I2B: expected decisions[1].actionType=NONE(2), got %u\\n", dres.decisions[1].actionType);
        return 22;
    }}

    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return 0;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "final_fix_i1_i2.c"
            bpath = Path(td) / "final_fix_i1_i2"
            cpath.write_text(i1_i2_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(cpath), "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("final_fix_i1_i2_speed_zero_and_act_none", False, comp.stderr.strip())
            else:
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=15, check=False)
                check("final_fix_i1_i2_speed_zero_and_act_none", run.returncode == 0, run.stderr.strip())
    except Exception as exc:
        check("final_fix_i1_i2_speed_zero_and_act_none", False, str(exc))

    # 20. Phase 2 Task 6: 4-profile resolution, optional TSV loading, fallback chain & auto-selection.
    def _write_override_weights(src_path: Path, dst_path: Path, ko_val: int) -> None:
        out_lines = []
        for raw in src_path.read_text(encoding="utf-8").splitlines():
            if raw.startswith("ko_value\t"):
                out_lines.append(f"ko_value\t{ko_val}")
            else:
                out_lines.append(raw)
        dst_path.write_text("\n".join(out_lines) + "\n", encoding="utf-8")

    optional_override_names = {
        "battle_weights_singles_passive.tsv",
        "battle_weights_doubles_passive.tsv",
        "battle_weights_singles_balance.tsv",
        "battle_weights_doubles_balance.tsv",
        "battle_weights_singles_full.tsv",
        "battle_weights_doubles_full.tsv",
    }

    def _copy_minimal_assets(dst: Path) -> None:
        """Copy baseline assets without promoted optional profile overrides for hermetic fallback tests."""
        dst.mkdir(parents=True, exist_ok=True)
        for item in assets_dir.iterdir():
            if item.is_file() and item.name not in optional_override_names:
                shutil.copy2(item, dst / item.name)

    profiles_src = f"""
#define _POSIX_C_SOURCE 200809L
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ExpectProfile(uint8_t mask, enum PoketopiaAiBattleWeightProfile exp, const char* label) {{
    enum PoketopiaAiBattleWeightProfile got = PoketopiaAiBattleResolveWeightProfile(mask);
    if (got != exp) {{
        fprintf(stderr, "%s: mask=0x%02X got=%d exp=%d\\n", label, mask, (int)got, (int)exp);
        return 1;
    }}
    return 0;
}}

static int ExpectKo(
    const struct PoketopiaAiBattleDatabase* bdb,
    uint8_t fmt,
    uint8_t mask,
    int32_t expKo,
    const char* label) {{
    const struct PoketopiaAiBattleWeights* w = PoketopiaAiBattleGetWeightsForMode(bdb, fmt, mask);
    if (!w || w->koValue != expKo) {{
        fprintf(stderr, "%s: fmt=%u mask=0x%02X got=%d exp=%d\\n",
            label, fmt, mask, w ? w->koValue : -1, expKo);
        return 1;
    }}
    return 0;
}}

int main(int argc, char** argv) {{
    if (argc < 5) return 2;
    const char* baseDir = argv[1];
    const char* passiveDir = argv[2];
    const char* balDir = argv[3];
    const char* allDir = argv[4];
    int fails = 0;

    /* Exhaustively check all 128 7-bit mode mask combinations. */
    for (uint32_t m = 0; m < 128u; ++m) {{
        bool hasP = (m & POKE_AI_BALANCE_MASK_PASSIVE) != 0u;
        bool hasB = (m & (POKE_AI_BALANCE_MASK_BALANCE_ALL | POKE_AI_BALANCE_MASK_BONUS_MOVES)) != 0u;
        enum PoketopiaAiBattleWeightProfile exp = hasP && hasB ? POKE_AIB_PROFILE_FULL
            : (hasB ? POKE_AIB_PROFILE_BALANCE : (hasP ? POKE_AIB_PROFILE_PASSIVE : POKE_AIB_PROFILE_VANILLA));
        fails += ExpectProfile((uint8_t)m, exp, "all128");
    }}
    fails += ExpectProfile(0x00u, POKE_AIB_PROFILE_VANILLA, "0x00");
    fails += ExpectProfile(0x40u, POKE_AIB_PROFILE_VANILLA, "0x40");
    fails += ExpectProfile(0x20u, POKE_AIB_PROFILE_PASSIVE, "0x20");
    fails += ExpectProfile(0x60u, POKE_AIB_PROFILE_PASSIVE, "0x60");
    fails += ExpectProfile(0x01u, POKE_AIB_PROFILE_BALANCE, "0x01");
    fails += ExpectProfile(0x0Fu, POKE_AIB_PROFILE_BALANCE, "0x0F");
    fails += ExpectProfile(0x10u, POKE_AIB_PROFILE_BALANCE, "0x10");
    fails += ExpectProfile(0x5Fu, POKE_AIB_PROFILE_BALANCE, "0x5F");
    fails += ExpectProfile(0x21u, POKE_AIB_PROFILE_FULL, "0x21");
    fails += ExpectProfile(0x30u, POKE_AIB_PROFILE_FULL, "0x30");
    fails += ExpectProfile(0x7Fu, POKE_AIB_PROFILE_FULL, "0x7F");

    struct PoketopiaAiDatabase baseDb;
    if (!PoketopiaAiDbInit(&baseDb, baseDir, true)) return 10;

    /* 20a: Only VANILLA present -> every mode falls back to VANILLA. */
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, baseDir)) return 11;
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x00u, 1000, "base_s_v");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x60u, 1000, "base_s_p");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x4Fu, 1000, "base_s_b");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x7Fu, 1000, "base_s_f");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_DOUBLES, 0x7Fu, 2000, "base_d_f");
    if (bdb.weightsSingles.koValue != 1000 || bdb.weightsDoubles.koValue != 2000) return 12;
    PoketopiaAiBattleDbDeinit(&bdb);

    /* 20b: VANILLA + PASSIVE -> FULL falls back to PASSIVE, BALANCE falls back to VANILLA. */
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, passiveDir)) return 13;
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x40u, 1000, "p_s_v");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x60u, 1111, "p_s_p");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x4Fu, 1000, "p_s_b");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x7Fu, 1111, "p_s_f");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_DOUBLES, 0x60u, 2111, "p_d_p");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_DOUBLES, 0x7Fu, 2111, "p_d_f");
    PoketopiaAiBattleDbDeinit(&bdb);

    /* 20c: VANILLA + PASSIVE + BALANCE -> FULL falls back to BALANCE (higher priority than PASSIVE). */
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, balDir)) return 14;
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x40u, 1000, "b_s_v");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x60u, 1111, "b_s_p");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x4Fu, 1222, "b_s_b");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x7Fu, 1222, "b_s_f");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_DOUBLES, 0x7Fu, 2222, "b_d_f");
    PoketopiaAiBattleDbDeinit(&bdb);

    /* 20d: All 4 loaded -> exact match; EvalState & Decide pick mode weights automatically when weightsOverride == NULL. */
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, allDir)) return 15;
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x40u, 1000, "all_s_v");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x60u, 1111, "all_s_p");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x4Fu, 1222, "all_s_b");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_SINGLES, 0x7Fu, 1333, "all_s_f");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_DOUBLES, 0x40u, 2000, "all_d_v");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_DOUBLES, 0x60u, 2111, "all_d_p");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_DOUBLES, 0x4Fu, 2222, "all_d_b");
    fails += ExpectKo(&bdb, POKE_AI_FORMAT_DOUBLES, 0x7Fu, 2333, "all_d_f");

    struct PoketopiaSimState st;
    memset(&st, 0, sizeof(st));
    st.format = POKE_AI_FORMAT_SINGLES;
    st.activeIdx[0][0] = 0u; st.activeIdx[1][0] = 0u;
    st.partyCount[0] = 2u; st.partyCount[1] = 1u;
    for (uint8_t i = 0; i < 2u; ++i) {{
        st.party[0][i].species = {SP_HEATRAN}; st.party[0][i].baseSpecies = {SP_HEATRAN};
        st.party[0][i].level = 50u; st.party[0][i].curHp = 150u; st.party[0][i].maxHp = 150u;
        st.party[0][i].baseMaxHp = 150u; st.party[0][i].type1 = {T_FIRE}; st.party[0][i].type2 = {T_STEEL};
        st.party[0][i].moves[0] = {MV_FLAMETHROWER}; st.party[0][i].pp[0] = 10u;
        st.party[0][i].stats[0] = 100u; st.party[0][i].stats[1] = 100u;
        st.party[0][i].stats[2] = 100u; st.party[0][i].stats[3] = 100u; st.party[0][i].stats[4] = 100u;
    }}
    st.party[1][0] = st.party[0][0];
    st.balanceModeMask = 0x40u;
    int32_t scV = PoketopiaAiBattleEvalState(&bdb, NULL, &st, 0u);
    st.balanceModeMask = 0x7Fu;
    int32_t scF = PoketopiaAiBattleEvalState(&bdb, NULL, &st, 0u);
    if ((scF - scV) != 333) {{
        fprintf(stderr, "EvalState mode weight delta mismatch: scV=%d scF=%d diff=%d exp=333\\n", scV, scF, scF - scV);
        fails++;
    }}
    struct PoketopiaAiBattleThinkReq req;
    memset(&req, 0, sizeof(req));
    req.format = POKE_AI_FORMAT_SINGLES;
    req.timeBudgetMs = 200u;
    req.searchSeed = 7u;
    req.baseState = st;
    req.baseState.balanceModeMask = 0x40u;
    struct PoketopiaAiBattleThinkResult rV, rF;
    if (!PoketopiaAiBattleDecide(&bdb, NULL, &req, &rV) || !rV.ok) fails++;
    req.baseState.balanceModeMask = 0x7Fu;
    if (!PoketopiaAiBattleDecide(&bdb, NULL, &req, &rF) || !rF.ok) fails++;
    if (rF.bestScore - rV.bestScore < 200) {{
        fprintf(stderr, "Decide mode weight delta too small: rV=%d rF=%d\\n", rV.bestScore, rF.bestScore);
        fails++;
    }}
    PoketopiaAiBattleDbDeinit(&bdb);

    PoketopiaAiDbDeinit(&baseDb);
    return fails == 0 ? 0 : 1;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            d_base = tdp / "base"
            d_p = tdp / "passive"
            d_b = tdp / "bal"
            d_all = tdp / "all"
            d_bad = tdp / "bad"
            for d in (d_base, d_p, d_b, d_all, d_bad):
                _copy_minimal_assets(d)
                _write_override_weights(assets_dir / "battle_weights_singles.tsv", d / "battle_weights_singles.tsv", 1000)
                _write_override_weights(assets_dir / "battle_weights_doubles.tsv", d / "battle_weights_doubles.tsv", 2000)
            for d in (d_p, d_b, d_all):
                _write_override_weights(assets_dir / "battle_weights_singles.tsv", d / "battle_weights_singles_passive.tsv", 1111)
                _write_override_weights(assets_dir / "battle_weights_doubles.tsv", d / "battle_weights_doubles_passive.tsv", 2111)
            for d in (d_b, d_all):
                _write_override_weights(assets_dir / "battle_weights_singles.tsv", d / "battle_weights_singles_balance.tsv", 1222)
                _write_override_weights(assets_dir / "battle_weights_doubles.tsv", d / "battle_weights_doubles_balance.tsv", 2222)
            _write_override_weights(assets_dir / "battle_weights_singles.tsv", d_all / "battle_weights_singles_full.tsv", 1333)
            _write_override_weights(assets_dir / "battle_weights_doubles.tsv", d_all / "battle_weights_doubles_full.tsv", 2333)
            # Malformed optional file must warn cleanly and leave valid profiles uncorrupted.
            (d_bad / "battle_weights_singles_passive.tsv").write_text("ko_value\t999\n", encoding="utf-8")
            _write_override_weights(assets_dir / "battle_weights_singles.tsv", d_bad / "battle_weights_singles_balance.tsv", 1222)

            cpath = tdp / "test_profiles.c"
            bpath = tdp / "test_profiles"
            cpath.write_text(profiles_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(cpath), "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("task6_weight_profiles_and_fallback", False, comp.stderr.strip())
            else:
                run = subprocess.run(
                    [str(bpath), str(d_base), str(d_p), str(d_b), str(d_all)],
                    text=True, capture_output=True, timeout=15, check=False,
                )
                base_silent = (run.stderr.strip() == "")
                # Also verify malformed optional override warns and keeps PASSIVE falling back to VANILLA while BALANCE works.
                bad_src = f"""
#define _POSIX_C_SOURCE 200809L
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <stdio.h>
int main(int argc, char** argv) {{
    if (argc < 2) return 2;
    struct PoketopiaAiDatabase baseDb;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 10;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) return 11;
    const struct PoketopiaAiBattleWeights* wp = PoketopiaAiBattleGetWeightsForMode(&bdb, POKE_AI_FORMAT_SINGLES, 0x60u);
    const struct PoketopiaAiBattleWeights* wb = PoketopiaAiBattleGetWeightsForMode(&bdb, POKE_AI_FORMAT_SINGLES, 0x4Fu);
    int rc = (wp && wp->koValue == 1000 && wb && wb->koValue == 1222) ? 0 : 12;
    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return rc;
}}
"""
                bc = tdp / "test_bad_opt.c"
                bb = tdp / "test_bad_opt"
                bc.write_text(bad_src, encoding="utf-8")
                bcomp = subprocess.run(
                    [
                        "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        f"-I{mgba_root / 'include'}",
                        str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                        str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                        str(bc), "-o", str(bb),
                    ],
                    text=True, capture_output=True, check=False,
                )
                brun = subprocess.run([str(bb), str(d_bad)], text=True, capture_output=True, timeout=10, check=False) if bcomp.returncode == 0 else None
                bad_ok = bool(brun and brun.returncode == 0 and "warning" in brun.stderr.lower() and "battle_weights_singles_passive.tsv" in brun.stderr)
                check(
                    "task6_weight_profiles_and_fallback",
                    run.returncode == 0 and base_silent and bad_ok,
                    f"main={run.returncode} silent={base_silent} bad_ok={bad_ok} err={run.stderr.strip()!r} berr={brun.stderr.strip() if brun else bcomp.stderr.strip()!r}",
                )
    except Exception as exc:
        check("task6_weight_profiles_and_fallback", False, str(exc))

    # 21. Phase 2 Task 6: GBAPoketopiaExtReloadBattleWeightsProfile + env vars (libmgba.so).
    ext_prof_src = f"""
#define _POSIX_C_SOURCE 200809L
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/memory.h>
#include <mgba/internal/gba/poketopia_ext.h>
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void SendHptl(struct GBA* gba, uint32_t ewramAddr, struct PoketopiaAiBattlePacket* pkt) {{
    uint32_t off = ewramAddr - GBA_BASE_EWRAM;
    memcpy((uint8_t*)gba->memory.wram + off, pkt, sizeof(*pkt));
    GBAPoketopiaIOWrite16(gba, POKE_EXT_REG_PTR_LO, (uint16_t)(ewramAddr & 0xFFFFu));
    GBAPoketopiaIOWrite16(gba, POKE_EXT_REG_PTR_HI, (uint16_t)(ewramAddr >> 16));
    GBAPoketopiaIOWrite16(gba, POKE_EXT_REG_CTRL, POKE_EXT_CMD_AI_BATTLE_V1);
    memcpy(pkt, (uint8_t*)gba->memory.wram + off, sizeof(*pkt));
}}

int main(int argc, char** argv) {{
    if (argc < 8) return 2;
    const char* assetsDir = argv[1];
    const char* spPath = argv[2];
    const char* sbPath = argv[3];
    const char* sfPath = argv[4];
    const char* dpPath = argv[5];
    const char* svPath = argv[6];
    const char* badPath = argv[7];

    /* 21a: Pre-DB reload + env vars applied lazily on first EnsureAiBattleDb. */
    unsetenv("POKE_HD_ASSETS");
    setenv("POKETOPIA_AI_WEIGHTS_SINGLES_BALANCE", sbPath, 1);
    setenv("POKETOPIA_AI_WEIGHTS_SINGLES_FULL", sfPath, 1);
    setenv("POKETOPIA_AI_WEIGHTS_DOUBLES_PASSIVE", dpPath, 1);
    struct GBA* gba = calloc(1, sizeof(*gba));
    gba->memory.wram = calloc(1, GBA_SIZE_EWRAM);
    GBAPoketopiaInit(&gba->poketopia);

    if (GBAPoketopiaExtReloadBattleWeightsProfile(&gba->poketopia, 4u, spPath, NULL)) return 10;
    if (GBAPoketopiaExtReloadBattleWeightsProfile(&gba->poketopia, 255u, spPath, NULL)) return 11;
    if (GBAPoketopiaExtReloadBattleWeightsProfile(&gba->poketopia, POKE_AIB_PROFILE_PASSIVE, badPath, NULL)) return 12;
    if (!GBAPoketopiaExtReloadBattleWeightsProfile(&gba->poketopia, POKE_AIB_PROFILE_PASSIVE, spPath, NULL)) return 13;

    setenv("POKE_HD_ASSETS", assetsDir, 1);
    struct PoketopiaAiBattlePacket pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.magic = POKE_EXT_AI_BATTLE_MAGIC; pkt.version = POKE_EXT_ABI_VERSION;
    pkt.commandId = POKE_EXT_CMD_AI_BATTLE_V1; pkt.sequence = 1; pkt.opCode = POKE_AIB_OP_INIT;
    pkt.payload.init.format = POKE_AI_FORMAT_SINGLES; pkt.payload.init.oppCount = 1; pkt.payload.init.selfCount = 1;
    pkt.payload.init.actingSide = 1; pkt.payload.init.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    pkt.payload.init.oppSpecies[0] = {SP_HEATRAN}; pkt.payload.init.oppLevel[0] = 50;
    SendHptl(gba, GBA_BASE_EWRAM + 0x1000u, &pkt);
    if (pkt.outStatus != POKE_AIB_STATUS_OK || !gba->poketopia.aiBattleDb) return 14;

    const struct PoketopiaAiBattleDatabase* bdb = gba->poketopia.aiBattleDb;
    if (PoketopiaAiBattleGetWeightsForMode(bdb, POKE_AI_FORMAT_SINGLES, 0x60u)->koValue != 1111) return 15;
    if (PoketopiaAiBattleGetWeightsForMode(bdb, POKE_AI_FORMAT_SINGLES, 0x4Fu)->koValue != 1222) return 16;
    if (PoketopiaAiBattleGetWeightsForMode(bdb, POKE_AI_FORMAT_SINGLES, 0x7Fu)->koValue != 1333) return 17;
    if (PoketopiaAiBattleGetWeightsForMode(bdb, POKE_AI_FORMAT_DOUBLES, 0x60u)->koValue != 2111) return 18;

    /* 21b: Failed live reload leaves existing profile weights untouched. */
    if (GBAPoketopiaExtReloadBattleWeightsProfile(&gba->poketopia, POKE_AIB_PROFILE_PASSIVE, badPath, NULL)) return 19;
    if (PoketopiaAiBattleGetWeightsForMode(bdb, POKE_AI_FORMAT_SINGLES, 0x60u)->koValue != 1111) return 20;

    /* 21c: Legacy GBAPoketopiaExtReloadBattleWeights updates VANILLA without touching PASSIVE/BALANCE/FULL. */
    if (!GBAPoketopiaExtReloadBattleWeights(&gba->poketopia, svPath, NULL)) return 21;
    if (PoketopiaAiBattleGetWeightsForMode(bdb, POKE_AI_FORMAT_SINGLES, 0x40u)->koValue != 1055) return 22;
    if (bdb->weightsSingles.koValue != 1055) return 23;
    if (PoketopiaAiBattleGetWeightsForMode(bdb, POKE_AI_FORMAT_SINGLES, 0x60u)->koValue != 1111) return 24;

    GBAPoketopiaDeinit(&gba->poketopia);
    free(gba->memory.wram);
    free(gba);
    return 0;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            ws_src = assets_dir / "battle_weights_singles.tsv"
            wd_src = assets_dir / "battle_weights_doubles.tsv"
            sp_p = tdp / "sp.tsv"; _write_override_weights(ws_src, sp_p, 1111)
            sb_p = tdp / "sb.tsv"; _write_override_weights(ws_src, sb_p, 1222)
            sf_p = tdp / "sf.tsv"; _write_override_weights(ws_src, sf_p, 1333)
            dp_p = tdp / "dp.tsv"; _write_override_weights(wd_src, dp_p, 2111)
            sv_p = tdp / "sv.tsv"; _write_override_weights(ws_src, sv_p, 1055)
            bad_p = tdp / "bad.tsv"; bad_p.write_text("ko_value\t777\n", encoding="utf-8")

            cpath = tdp / "ext_prof_test.c"
            bpath = tdp / "ext_prof_test"
            cpath.write_text(ext_prof_src, encoding="utf-8")
            build_dir = mgba_root / "build"
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    f"-I{build_dir / 'include'}",
                    f"-I{mgba_root / 'src'}",
                    str(cpath),
                    f"-L{build_dir}", "-lmgba",
                    f"-Wl,-rpath,{build_dir}",
                    "-lpthread",
                    "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("task6_ext_reload_profile_and_env", False, comp.stderr.strip())
            else:
                run = subprocess.run(
                    [str(bpath), str(assets_dir), str(sp_p), str(sb_p), str(sf_p), str(dp_p), str(sv_p), str(bad_p)],
                    text=True, capture_output=True, timeout=15, check=False,
                )
                check("task6_ext_reload_profile_and_env", run.returncode == 0, f"rc={run.returncode} err={run.stderr.strip()!r}")
    except Exception as exc:
        check("task6_ext_reload_profile_and_env", False, str(exc))

    # 22. Phase 2 Task 6: Mode-aware tactical search decisions via CLI --think --mode-mask & --weights-dump.
    def _cli_think(scenario: str, mode_mask_arg: str) -> dict:
        proc = subprocess.run(
            [str(cli_bin), "--assets", str(assets_dir), "--think", "--mode-mask", mode_mask_arg],
            input=scenario,
            text=True,
            capture_output=True,
            timeout=15,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(f"cli_think rc={proc.returncode} err={proc.stderr.strip()}")
        return json.loads(proc.stdout)

    try:
        # 22a: Tempest Veil passive (0x60 vs 0x40): avoid Earthquake (slot 0) into Tempest Veil passive Heatran.
        tv_sc = "\n".join([
            "FORMAT 0",
            "BUDGET_MS 200",
            "SEED 11",
            "TURN 1",
            f"MON 0 0 {SP_GARCHOMP} 8 0 {MV_EARTHQUAKE} {MV_DRAGON_CLAW} 0 0 50 183 183 182 115 90 105 169 17 5 0 10 0",
            f"MON 1 0 {SP_HEATRAN} 18 0 {MV_FLAMETHROWER} 0 0 0 50 166 166 99 126 150 126 97 11 9 0 10 0",
            "MON_PASSIVE 1 0 321",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ]) + "\n"
        tv_off = _cli_think(tv_sc, "0x40")
        tv_on = _cli_think(tv_sc, "0x60")
        tv_ok = (tv_off["decisions"][0]["actionType"] == 0 and tv_off["decisions"][0]["moveSlot"] == 0
                 and not (tv_on["decisions"][0]["actionType"] == 0 and tv_on["decisions"][0]["moveSlot"] == 0))

        # 22b: Venom Cloak passive (0x60 vs 0x40): avoid Sludge Bomb (slot 0) into Venom Cloak passive Clefable.
        vc_sc = "\n".join([
            "FORMAT 0",
            "BUDGET_MS 200",
            "SEED 12",
            "TURN 1",
            f"MON 0 0 {SP_GENGAR} 130 0 {MV_SLUDGE_BOMB} {MV_SHADOW_BALL} 0 0 50 135 135 76 80 182 95 178 8 4 0 10 0",
            f"MON 1 0 36 98 0 {MV_TACKLE} 0 0 0 50 170 170 90 93 115 110 80 19 19 0 10 0",
            "MON_PASSIVE 1 0 327",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ]) + "\n"
        vc_off = _cli_think(vc_sc, "0x40")
        vc_on = _cli_think(vc_sc, "0x60")
        vc_ok = (vc_off["decisions"][0]["actionType"] == 0 and vc_off["decisions"][0]["moveSlot"] == 0
                 and not (vc_on["decisions"][0]["actionType"] == 0 and vc_on["decisions"][0]["moveSlot"] == 0))

        # 22c: Iron Will passive in Doubles (0x60 vs 0x40): do not waste Fake Out (slot 0) into Iron Will passive.
        iw_sc = "\n".join([
            "FORMAT 1",
            "BUDGET_MS 250",
            "SEED 13",
            "TURN 1",
            "SLOT_NEEDED 3",
            f"MON 0 0 {SP_INCINEROAR} 22 0 {MV_FAKE_OUT} {MV_DRAGON_CLAW} 0 0 50 202 202 135 110 100 110 80 11 18 0 10 0",
            f"MON 0 1 {SP_GARCHOMP} 8 0 {MV_DRAGON_CLAW} {MV_ROCK_SLIDE} 0 0 50 183 183 182 115 90 105 169 17 5 0 10 0",
            f"MON 1 0 260 67 0 {MV_EARTHQUAKE} 0 0 0 50 207 207 178 110 105 110 70 12 5 0 10 0",
            f"MON 1 1 {SP_FLUTTER_MANE} 281 0 {MV_SHADOW_BALL} 0 0 0 50 130 130 67 75 187 155 187 8 19 0 10 0",
            "MON_PASSIVE 1 0 324",
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
        ]) + "\n"
        iw_off = _cli_think(iw_sc, "0x40")
        iw_on = _cli_think(iw_sc, "0x60")
        iw_ok = (iw_off["decisions"][0]["actionType"] == 0 and iw_off["decisions"][0]["moveSlot"] == 0
                 and not (iw_on["decisions"][0]["actionType"] == 0 and iw_on["decisions"][0]["moveSlot"] == 0))

        # 22d: Balance Moves (0x48 vs 0x40): MOVE_CUT (15) Grass 70 BP vs Swampert (260, Water/Ground).
        cut_sc = "\n".join([
            "FORMAT 0",
            "BUDGET_MS 200",
            "SEED 14",
            "TURN 1",
            f"MON 0 0 {SP_LUCARIO} 39 0 15 163 0 0 50 145 145 162 90 120 90 156 2 9 0 10 0",
            f"MON 1 0 260 67 0 {MV_TACKLE} 0 0 0 50 207 207 130 110 105 110 80 12 5 0 10 0",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ]) + "\n"
        cut_off = _cli_think(cut_sc, "0x40")
        cut_on = _cli_think(cut_sc, "0x48")
        cut_ok = (cut_off["decisions"][0]["moveSlot"] == 1 and cut_on["decisions"][0]["moveSlot"] == 0)

        # 22e: Balance Moves (0x48 vs 0x40): MOVE_ROCK_SMASH (249) +1 priority KO vs faster low-HP foe.
        rs_sc = "\n".join([
            "FORMAT 0",
            "BUDGET_MS 200",
            "SEED 15",
            "TURN 1",
            f"MON 0 0 {SP_LUCARIO} 39 0 249 {MV_CLOSE_COMBAT} 0 0 50 100 145 162 90 120 90 100 2 9 0 10 0",
            f"MON 1 0 {SP_HEATRAN} 18 0 {MV_FIRE_BLAST} 0 0 0 50 20 166 99 126 190 126 180 11 9 0 10 0",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ]) + "\n"
        rs_off = _cli_think(rs_sc, "0x40")
        rs_on = _cli_think(rs_sc, "0x48")
        rs_ok = (rs_on["decisions"][0]["actionType"] == 0 and rs_on["decisions"][0]["moveSlot"] == 0
                 and rs_on["bestScore"] > rs_off["bestScore"])

        # 22f: CLI --weights-dump profile-singles --mode-mask 0x60 --assets <dir>.
        with tempfile.TemporaryDirectory() as wtd:
            wdir = Path(wtd)
            _copy_minimal_assets(wdir)
            _write_override_weights(assets_dir / "battle_weights_singles.tsv", wdir / "battle_weights_singles_passive.tsv", 1444)
            wd_proc = subprocess.run(
                [str(cli_bin), "--assets", str(wdir), "--weights-dump", "profile-singles", "--mode-mask", "0x60"],
                text=True, capture_output=True, timeout=10, check=False,
            )
            wd_def_proc = subprocess.run(
                [str(cli_bin), "--assets", str(wdir), "--weights-dump", "default-singles", "--mode-mask", "0x60"],
                text=True, capture_output=True, timeout=10, check=False,
            )
            wd_json = json.loads(wd_proc.stdout) if wd_proc.returncode == 0 else {}
            wd_def_json = json.loads(wd_def_proc.stdout) if wd_def_proc.returncode == 0 else {}
            wd_ok = (
                wd_proc.returncode == 0 and wd_json.get("ko_value") == 1444
                and wd_def_proc.returncode == 0 and wd_def_json.get("ko_value") == 1444
            )

        check(
            "task6_mode_aware_tactical_search",
            tv_ok and vc_ok and iw_ok and cut_ok and rs_ok and wd_ok,
            f"tv={tv_ok}({tv_off['decisions'][0]['moveSlot']}->{tv_on['decisions'][0]['moveSlot']}) "
            f"vc={vc_ok}({vc_off['decisions'][0]['moveSlot']}->{vc_on['decisions'][0]['moveSlot']}) "
            f"iw={iw_ok}({iw_off['decisions'][0]['moveSlot']}->{iw_on['decisions'][0]['moveSlot']}) "
            f"cut={cut_ok}({cut_off['decisions'][0]['moveSlot']}->{cut_on['decisions'][0]['moveSlot']}) "
            f"rs={rs_ok}({rs_off['bestScore']}->{rs_on['bestScore']},slot={rs_on['decisions'][0]['moveSlot']}) "
            f"wd={wd_ok}",
        )
    except Exception as exc:
        check("task6_mode_aware_tactical_search", False, str(exc))

    # 23. Phase 2 Task 6: CliBuildPerspectiveState SPEED_ZERO (allowedRomMask=0) + STATS_TYPES alignment.
    cli_persp_src = f"""
#define _POSIX_C_SOURCE 200809L
#define POKE_BATTLE_CLI_UNIT_TEST 1
#include "{str(mgba_root / 'tools' / 'poketopia_assets' / 'poketopia_battle_cli.c')}"
#include <stdio.h>
#include <string.h>

int main(int argc, char** argv) {{
    (void)CliApplyLeadSwitchIns;
    (void)CliEmitTurnEvents;
    (void)CliHandlePostKoSwitches;
    if (argc < 2) return 2;
    struct PoketopiaAiDatabase baseDb;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 10;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) return 11;

    struct PoketopiaSimState sim;
    memset(&sim, 0, sizeof(sim));
    sim.format = POKE_AI_FORMAT_SINGLES;
    sim.balanceModeMask = POKE_AI_BALANCE_MASK_STATS_TYPES;
    sim.partyCount[0] = 1u; sim.partyCount[1] = 1u;
    sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
    sim.party[0][0].species = {SP_HEATRAN}; sim.party[0][0].curHp = 160u; sim.party[0][0].maxHp = 160u;
    sim.party[1][0].species = 20u; sim.party[1][0].curHp = 145u; sim.party[1][0].maxHp = 145u;
    sim.party[1][0].type1 = 1u; sim.party[1][0].type2 = 1u;

    struct PoketopiaAiBattleSession sess;
    memset(&sess, 0, sizeof(sess));
    sess.opp[0].species = 20u; /* SPECIES_RATICATE: vanilla Spe 97, balanced Spe 110 */
    sess.opp[0].level = 50u;
    sess.opp[0].hypCount = 1u;
    sess.opp[0].hyps[0].posteriorPermille = 1000u;
    sess.opp[0].hyps[0].nature = 0u; /* Hardy */
    sess.opp[0].hyps[0].evPreset = POKE_AIB_EV_BALANCED;
    sess.opp[0].hyps[0].gimmickFlags = POKE_AIB_GIMMICK_SPEED_ZERO;

    struct PoketopiaSimState outSt;
    CliBuildPerspectiveState(&bdb, &sess, &sim, 0u, 0u, &outSt);
    if (outSt.balanceModeMask != POKE_AI_BALANCE_MASK_STATS_TYPES) {{
        fprintf(stderr, "balanceModeMask not propagated: %u\\n", outSt.balanceModeMask);
        return 12;
    }}
    const struct PoketopiaAiSpeciesMeta* balSm = PoketopiaAiGetSpeciesMetaForMask(
        &baseDb, POKE_AI_BALANCE_MASK_STATS_TYPES, 20u);
    uint16_t expStats[6];
    CliComputeMonStats(balSm->baseStats, 50u, 0u, POKE_AIB_EV_BALANCED, POKE_AIB_GIMMICK_SPEED_ZERO, expStats);
    if (outSt.party[1][0].baseMaxHp != expStats[0] || outSt.party[1][0].stats[4] != expStats[5]) {{
        fprintf(stderr, "stats mismatch: got hp=%u spe=%u exp hp=%u spe=%u\\n",
            outSt.party[1][0].baseMaxHp, outSt.party[1][0].stats[4], expStats[0], expStats[5]);
        return 13;
    }}
    uint16_t wrongVan[6], wrongIv31[6];
    CliComputeMonStats(baseDb.species[20u].baseStats, 50u, 0u, POKE_AIB_EV_BALANCED, POKE_AIB_GIMMICK_SPEED_ZERO, wrongVan);
    CliComputeMonStats(balSm->baseStats, 50u, 0u, POKE_AIB_EV_BALANCED, 0u, wrongIv31);
    if (outSt.party[1][0].stats[4] == wrongVan[5] || outSt.party[1][0].stats[4] == wrongIv31[5]) {{
        fprintf(stderr, "stats matched vanilla or IV31 unexpectedly: spe=%u\\n", outSt.party[1][0].stats[4]);
        return 14;
    }}

    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return 0;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "cli_persp_t6.c"
            bpath = Path(td) / "cli_persp_t6"
            cpath.write_text(cli_persp_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(cpath), "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("task6_cli_perspective_speed_zero_and_stats_types", False, comp.stderr.strip())
            else:
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=10, check=False)
                check("task6_cli_perspective_speed_zero_and_stats_types", run.returncode == 0, run.stderr.strip())
    except Exception as exc:
        check("task6_cli_perspective_speed_zero_and_stats_types", False, str(exc))

    # 24. Phase 2 Task 6: build_assets.py copies optional battle weight profile TSVs cleanly.
    try:
        import importlib.util
        spec = importlib.util.spec_from_file_location("poketopia_build_assets", str(mgba_root / "tools" / "poketopia_assets" / "build_assets.py"))
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            src_d = tdp / "src"
            out_d = tdp / "out"
            src_d.mkdir(); out_d.mkdir()
            (src_d / "battle_weights_singles_passive.tsv").write_text("ko_value\t1111\n", encoding="utf-8")
            (src_d / "battle_weights_doubles_full.tsv").write_text("ko_value\t2333\n", encoding="utf-8")
            copied = mod.copy_optional_battle_weight_profiles(src_d, out_d)
            ba_ok = (
                copied == 2
                and (out_d / "battle_weights_singles_passive.tsv").is_file()
                and (out_d / "battle_weights_doubles_full.tsv").is_file()
                and not (out_d / "battle_weights_singles_balance.tsv").exists()
            )
            check("task6_build_assets_optional_weight_profiles", ba_ok, f"copied={copied}")
    except Exception as exc:
        check("task6_build_assets_optional_weight_profiles", False, str(exc))

    # 25. Phase 3: HPTL policy tiers (0 == OPTIMAL exact parity, OPENING depth <= 1 & fast, STANDARD depth <= 2)
    try:
        base_lines = [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 300",
            "SEED 4242",
            "TURN 1",
            "SLOT_NEEDED 1",
            _sim_mon_cmd(0, 0, SP_HEATRAN, AB_FLASH_FIRE, IT_LEFTOVERS,
                         (MV_FLAMETHROWER, MV_EARTH_POWER, MV_FLASH_CANNON, MV_PROTECT),
                         50, 198, 198, (99, 126, 180, 126, 97), T_FIRE, T_STEEL, T_FIRE, 10, 0x7F),
            _sim_mon_cmd(0, 1, SP_CORVIKNIGHT, 0, IT_LEFTOVERS,
                         (MV_PROTECT, MV_TACKLE, 0, 0),
                         50, 205, 205, (107, 150, 65, 105, 87), T_FLYING, T_STEEL, T_STEEL, 10, 0x6F),
            _sim_mon_cmd(1, 0, SP_RILLABOOM, AB_GRASSY_SURGE, IT_LIFE_ORB,
                         (MV_WOOD_HAMMER, MV_GRASSY_GLIDE, MV_KNOCK_OFF, MV_PROTECT),
                         50, 190, 190, (175, 110, 72, 90, 105), T_GRASS, T_GRASS, T_GRASS, 10, 0x7F),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ]
        r_p0 = _run_think(cli_bin, assets_dir, base_lines + ["POLICY_TIER 0", "POLICY_FLAGS 0"])
        r_p3 = _run_think(cli_bin, assets_dir, base_lines + ["POLICY_TIER 3", "POLICY_FLAGS 0"])
        r_p2 = _run_think(cli_bin, assets_dir, base_lines + ["POLICY_TIER 2", "POLICY_FLAGS 0"])
        r_p1 = _run_think(cli_bin, assets_dir, base_lines + ["POLICY_TIER 1", "POLICY_FLAGS 0"])
        pol_ok = (
            r_p0.get("ok") is True and r_p3.get("ok") is True and r_p2.get("ok") is True and r_p1.get("ok") is True
            and r_p0["decisions"] == r_p3["decisions"]
            and r_p0["bestScore"] == r_p3["bestScore"]
            and r_p0["searchDepth"] == r_p3["searchDepth"]
            and r_p2["searchDepth"] <= 2
            and r_p1["searchDepth"] <= 1
            and r_p1["elapsedMs"] <= 300
        )
        check(
            "25. Phase 3 HPTL policy tiers (0==OPTIMAL exact match, STANDARD<=D2, OPENING<=D1 & fast)",
            pol_ok,
            f"d0={r_p0.get('searchDepth')} d3={r_p3.get('searchDepth')} d2={r_p2.get('searchDepth')} d1={r_p1.get('searchDepth')} ms1={r_p1.get('elapsedMs')} eq={r_p0.get('decisions') == r_p3.get('decisions')}",
        )
    except Exception as exc:
        check("25. Phase 3 HPTL policy tiers", False, str(exc))

    # 26. Phase 3: HPTL wire policyTier/aiStyleHint/policyFlags & G-Max factor bit propagation
    wire_p3_src = f"""
#define _POSIX_C_SOURCE 200809L
#include "mgba/internal/gba/poketopia_ai_battle.h"
#include "mgba/internal/gba/poketopia_ext.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char** argv) {{
    if (argc < 2) return 2;
    struct PoketopiaAiDatabase baseDb;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 10;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) return 11;

    struct PoketopiaAiBattleSession sess;
    memset(&sess, 0, sizeof(sess));
    sess.format = POKE_AI_FORMAT_SINGLES;
    sess.actingSide = 1u;
    sess.policyTier = POKE_AIB_POLICY_OPENING;
    sess.aiStyleHint = 0x05u;
    sess.policyFlags = 0u;
    sess.allowedGimmickMask = (1u << POKE_AIB_ROM_GIMMICK_DYNAMAX);

    /* self[0]: G-Max factor enabled; self[1]: vanilla Dynamax only. */
    sess.self[0].species = 6u; /* SPECIES_CHARIZARD */
    sess.self[0].level = 50u;
    sess.self[0].curHp = 180u; sess.self[0].maxHp = 180u;
    sess.self[0].moves[0] = {MV_FLAMETHROWER};
    sess.self[0].pp[0] = 15u;
    sess.self[0].monFlags = POKE_AIB_SELF_FLAG_GMAX_FACTOR;

    sess.self[1].species = 6u;
    sess.self[1].level = 50u;
    sess.self[1].curHp = 180u; sess.self[1].maxHp = 180u;
    sess.self[1].moves[0] = {MV_FLAMETHROWER};
    sess.self[1].pp[0] = 15u;
    sess.self[1].monFlags = 0u;

    /* opp[0]: hypothesis with G-Max bit set must survive WireConvertRomGimmickMask. */
    sess.opp[0].species = 3u; /* SPECIES_VENUSAUR */
    sess.opp[0].level = 50u;
    sess.opp[0].hypCount = 1u;
    sess.opp[0].hyps[0].posteriorPermille = 1000u;
    sess.opp[0].hyps[0].gimmickFlags = (uint8_t) (POKE_AIB_GIMMICK_DYNAMAX | POKE_AIB_GIMMICK_GMAX);

    struct PoketopiaAiBattlePacket pkt;
    memset(&pkt, 0, sizeof(pkt));
    struct PoketopiaAiBattleThinkReq req;
    if (!PoketopiaAiBattleBuildThinkReqFromPacket(&bdb, &sess, &pkt, NULL, &req)) {{
        fprintf(stderr, "BuildThinkReqFromPacket failed\\n");
        return 12;
    }}
    if (req.policyTier != POKE_AIB_POLICY_OPENING || req.aiStyleHint != 0x05u || req.policyFlags != 0u) {{
        fprintf(stderr, "policy mismatch: tier=%u style=%u flags=%u\\n",
            req.policyTier, req.aiStyleHint, req.policyFlags);
        return 13;
    }}
    uint8_t m0 = req.baseState.party[0][0].canGimmickMask;
    uint8_t m1 = req.baseState.party[0][1].canGimmickMask;
    uint8_t mo = req.baseState.party[1][0].canGimmickMask;
    if ((m0 & POKE_AIB_GIMMICK_DYNAMAX) == 0u || (m0 & POKE_AIB_GIMMICK_GMAX) == 0u) {{
        fprintf(stderr, "self[0] missing DYNAMAX|GMAX: 0x%02x\\n", m0);
        return 14;
    }}
    if ((m1 & POKE_AIB_GIMMICK_DYNAMAX) == 0u || (m1 & POKE_AIB_GIMMICK_GMAX) != 0u) {{
        fprintf(stderr, "self[1] unexpected GMAX mask: 0x%02x\\n", m1);
        return 15;
    }}
    if ((mo & POKE_AIB_GIMMICK_DYNAMAX) == 0u || (mo & POKE_AIB_GIMMICK_GMAX) == 0u) {{
        fprintf(stderr, "opp[0] lost GMAX bit in WireConvertRomGimmickMask: 0x%02x\\n", mo);
        return 16;
    }}

    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return 0;
}}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "wire_p3_test.c"
            bpath = Path(td) / "wire_p3_test"
            cpath.write_text(wire_p3_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(cpath), "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("26. Phase 3 HPTL wire policy & G-Max factor bit", False, comp.stderr.strip())
            else:
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=10, check=False)
                check("26. Phase 3 HPTL wire policy & G-Max factor bit", run.returncode == 0, run.stderr.strip())
    except Exception as exc:
        check("26. Phase 3 HPTL wire policy & G-Max factor bit", False, str(exc))

    # 27. Slice 1: Search selects Status Z-Move (Z-Splash) when beneficial & avoids suicidal Dynamax.
    try:
        SP_SNORLAX = 143
        SP_KYOGRE = 382
        SP_MAMOSWINE = 473
        SP_MIMIKYU_DISGUISED = 778
        IT_NORMALIUM_Z = 357
        MV_PECK = 64
        MV_WATER_SPOUT = 323
        MV_POWER_WHIP = 438
        MV_PLAY_ROUGH = 583
        AB_DRIZZLE = 2
        AB_THICK_FAT = 47
        AB_IRON_BARBS = 160
        AB_DISGUISE = 209
        T_WATER = 12
        T_ICE = 16
        # 27a. Normalium Z Mimikyu facing bulky Snorlax chooses Z-Splash (+3 Atk) over raw Splash.
        res_zsp = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 271",
            _sim_mon_cmd(0, 0, SP_MIMIKYU_DISGUISED, AB_DISGUISE, IT_NORMALIUM_Z,
                         (MV_SPLASH, MV_PLAY_ROUGH, 0, 0), 50, 130, 130,
                         (142, 100, 70, 125, 162), T_GHOST, T_FAIRY, T_FAIRY, 10, 0x02),
            _sim_mon_cmd(1, 0, SP_SNORLAX, AB_THICK_FAT, 0,
                         (MV_TACKLE, 0, 0, 0), 50, 350, 350,
                         (100, 130, 65, 130, 50), T_NORMAL, T_NORMAL, T_NORMAL, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d_zsp = res_zsp["decisions"][0]
        # 27b. Weakened Mamoswine (30 HP) facing faster OHKOing Kyogre with healthy resist bench: do NOT burn Dynamax to die immediately.
        res_nodmax = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 272",
            _sim_mon_cmd(0, 0, SP_MAMOSWINE, AB_THICK_FAT, 0,
                         (MV_PECK, MV_EARTHQUAKE, 0, 0), 50, 30, 185,
                         (182, 100, 81, 80, 132), T_ICE, T_GROUND, T_GROUND, 10, 0x04),
            _sim_mon_cmd(0, 1, SP_FERROTHORN, AB_IRON_BARBS, 0,
                         (MV_POWER_WHIP, MV_PROTECT, 0, 0), 50, 181, 181,
                         (146, 151, 74, 168, 40), T_GRASS, T_STEEL, T_GRASS, 10, 0x04),
            _sim_mon_cmd(1, 0, SP_KYOGRE, AB_DRIZZLE, 0,
                         (MV_WATER_SPOUT, 0, 0, 0), 50, 175, 175,
                         (108, 110, 222, 160, 156), T_WATER, T_WATER, T_WATER, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d_nodmax = res_nodmax["decisions"][0]
        s1_search_ok = (
            res_zsp["ok"]
            and d_zsp["actionType"] == 0
            and d_zsp["moveSlot"] == 0
            and d_zsp["gimmickFlags"] == (1 << 3)
            and res_nodmax["ok"]
            and d_nodmax["gimmickFlags"] != (1 << 4)
        )
        check(
            "27. Slice 1: Search uses Status Z-Move (Z-Splash) and avoids immediate-KO Dynamax",
            s1_search_ok,
            f"zsp={d_zsp} nodmax={d_nodmax}",
        )
    except Exception as exc:
        check("27. Slice 1 Status Z & situational Dynamax search", False, str(exc))

    # 28. Doubles Lightning Rod avoidance & justified vs pointless 2x Protect EV search.
    try:
        SP_TAPU_KOKO = 785
        SP_GYARADOS = 130
        SP_RAICHU = 26
        AB_ELECTRIC_SURGE = 226
        AB_LIGHTNING_ROD = 31
        AB_INTIMIDATE = 22
        MV_THUNDERBOLT = 85
        MV_DAZZLING_GLEAM = 605
        MV_WATERFALL = 127
        T_ELECTRIC = 14
        T_FLYING = 3
        T_WATER = 12

        # 28a. Tapu Koko facing Gyarados + Lightning Rod Raichu must NOT fire Thunderbolt (slot 0); picks Dazzling Gleam (slot 1).
        res_lr = _run_think(cli_bin, assets_dir, [
            "FORMAT 1",
            "PROMPT 0",
            "BUDGET_MS 500",
            "SEED 281",
            "SLOT_NEEDED 3",
            _sim_mon_cmd(0, 0, SP_TAPU_KOKO, AB_ELECTRIC_SURGE, 0,
                         (MV_THUNDERBOLT, MV_DAZZLING_GLEAM, 0, 0), 50, 150, 150,
                         (135, 105, 150, 95, 190), T_ELECTRIC, T_FAIRY, T_FAIRY, 10, 0),
            _sim_mon_cmd(0, 1, SP_GARCHOMP, 0, 0,
                         (MV_DRAGON_CLAW, MV_PROTECT, 0, 0), 50, 183, 183,
                         (182, 115, 90, 105, 169), T_DRAGON, T_GROUND, T_GROUND, 10, 0),
            _sim_mon_cmd(1, 0, SP_GYARADOS, AB_INTIMIDATE, 0,
                         (MV_WATERFALL, 0, 0, 0), 50, 170, 170,
                         (145, 99, 80, 120, 101), T_WATER, T_FLYING, T_WATER, 10, 0),
            _sim_mon_cmd(1, 1, SP_RAICHU, AB_LIGHTNING_ROD, 0,
                         (MV_TACKLE, 0, 0, 0), 50, 150, 150,
                         (110, 75, 110, 100, 130), T_ELECTRIC, T_ELECTRIC, T_ELECTRIC, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
        ])
        d_lr0 = res_lr["decisions"][0]
        lr_avoided = (res_lr["ok"] and d_lr0["actionType"] == 0 and d_lr0["moveSlot"] == 1)

        # 28b. Unjustified 2x Protect (protectStreak == 1, healthy mon, no field/residual timer): must attack (slot 1), not Protect (slot 0).
        res_no2p = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 400",
            "SEED 282",
            _sim_mon_cmd(0, 0, SP_HEATRAN, AB_FLASH_FIRE, 0,
                         (MV_PROTECT, MV_FLAMETHROWER, 0, 0), 50, 198, 198,
                         (99, 126, 180, 126, 120), T_FIRE, T_STEEL, T_FIRE, 10, 0),
            _sim_mon_cmd(1, 0, SP_RILLABOOM, AB_GRASSY_SURGE, 0,
                         (MV_TACKLE, 0, 0, 0), 50, 190, 190,
                         (130, 110, 72, 90, 105), T_GRASS, T_GRASS, T_GRASS, 10, 0),
            "MON_VOLATILE 0 0 1 0 0 0 0 0 0 0 1 0",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d_no2p = res_no2p["decisions"][0]
        unjust_rejected = (res_no2p["ok"] and d_no2p["actionType"] == 0 and d_no2p["moveSlot"] == 1)

        # 28c. Justified desperation+stall 2x Protect (protectStreak == 1, last mon at 20 HP vs faster OHKOing burned foe at 10 HP):
        # attacking loses 100% (outsped & KO'd), while 2x Protect wins 1/3 via burn EoT KO -> must choose Protect (slot 0)!
        res_yes2p = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 400",
            "SEED 283",
            _sim_mon_cmd(0, 0, SP_HEATRAN, AB_FLASH_FIRE, 0,
                         (MV_PROTECT, MV_TACKLE, 0, 0), 50, 20, 198,
                         (99, 126, 180, 126, 80), T_FIRE, T_STEEL, T_FIRE, 10, 0),
            _sim_mon_cmd(1, 0, SP_GARCHOMP, 0, 0,
                         (MV_EARTHQUAKE, 0, 0, 0), 50, 10, 183,
                         (182, 115, 90, 105, 169), T_DRAGON, T_GROUND, T_GROUND, 10, 0),
            "MON_STATUS 1 0 16",  # POKE_SIM_STATUS1_BURN -> 11 HP EoT chip KOs 10 HP Garchomp!
            "MON_VOLATILE 0 0 1 0 0 0 0 0 0 0 1 0",
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d_yes2p = res_yes2p["decisions"][0]
        just_picked = (res_yes2p["ok"] and d_yes2p["actionType"] == 0 and d_yes2p["moveSlot"] == 0)

        check(
            "28. Doubles Lightning Rod avoidance & justified vs pointless 2x Protect EV search",
            lr_avoided and unjust_rejected and just_picked,
            f"lr={lr_avoided}({d_lr0}) unjust={unjust_rejected}({d_no2p}) just2p={just_picked}({d_yes2p})",
        )
    except Exception as exc:
        check("28. Doubles Lightning Rod avoidance & 2x Protect EV search", False, str(exc))

    # 29-35. Tactical EV upgrade: pinned-foe Protect weighting, bidirectional 2x Protect & accuracy EV,
    # Focus Sash priority chip protection (Doubles/Singles), opponent behavior history, tie-band mixed
    # strategy, and worst-case branching time budget.
    try:
        SP_GENGAR = 94
        SP_SNORLAX_T = 143
        SP_TERRAKION = 639
        SP_HOOPA = 720
        MV_FLAMETHROWER = 53
        MV_HYDRO_PUMP = 56
        MV_ICE_BEAM = 58
        MV_BLIZZARD = 59
        MV_ROCK_THROW = 88
        MV_SHADOW_BALL = 247
        MV_ICICLE_SPEAR = 333
        MV_CLOSE_COMBAT = 370
        MV_AIR_SLASH = 403
        MV_FOCUS_BLAST = 411
        MV_HEAD_SMASH = 457
        MV_ACCELEROCK = 663
        IT_FOCUS_SASH = 481
        T_ROCK = 6
        T_WATER = 12
        T_ICE = 16

        # 29. Doubles: pinned foe A (outsped OHKO + Protect) shifts attack pressure onto unprotected partner B.
        res_pin = _run_think(cli_bin, assets_dir, [
            "FORMAT 1",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 291",
            "POLICY_FLAGS 1",
            "SLOT_NEEDED 3",
            _sim_mon_cmd(0, 0, SP_HOOPA, 0, 0,
                         (MV_SHADOW_BALL, MV_PROTECT, 0, 0), 50, 155, 155,
                         (110, 80, 222, 150, 180), T_PSYCHIC, T_GHOST, T_GHOST, 10, 0),
            _sim_mon_cmd(0, 1, SP_TERRAKION, 0, 0,
                         (MV_CLOSE_COMBAT, MV_ACCELEROCK, MV_PROTECT, 0), 50, 166, 166,
                         (199, 110, 80, 110, 176), T_ROCK, T_FIGHTING, T_ROCK, 10, 0),
            _sim_mon_cmd(1, 0, SP_GENGAR, 0, 0,
                         (MV_PROTECT, MV_SHADOW_BALL, 0, 0), 50, 135, 135,
                         (80, 80, 182, 95, 150), T_GHOST, T_GHOST, T_GHOST, 10, 0),
            _sim_mon_cmd(1, 1, SP_SNORLAX_T, 0, 0,
                         (MV_TACKLE, 0, 0, 0), 50, 160, 240,
                         (130, 85, 65, 130, 50), T_NORMAL, T_NORMAL, T_NORMAL, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
        ])
        d_pin0, d_pin1 = res_pin["decisions"][0], res_pin["decisions"][1]
        # Terrakion (slot 1) should target Snorlax (ROM target 2 = opp flank 1) with Close Combat instead of double-targeting Protect Gengar.
        pin_ok = (
            res_pin["ok"]
            and d_pin1["actionType"] == 0
            and d_pin1["moveSlot"] == 0
            and d_pin1["targetBattler"] == 2
        )
        check(
            "29. Doubles pinned-foe Protect prediction shifts pressure onto unprotected partner",
            pin_ok,
            f"d0={d_pin0} d1={d_pin1}",
        )

        # 30. Bidirectional 2x Protect (opp streak == 1) x Head Smash (80%) yields seed-stable EV:
        # Depth 1 (direct SearchEvalTurnWithChanceEv) has near-zero spread across seeds, and Depth 3
        # consistently commits Terrakion to Head Smash (slot 0) across all 10 seeds.
        d1_scores = []
        d3_moves1 = set()
        for sd in range(300, 310):
            base_30 = [
                "FORMAT 1",
                "PROMPT 0",
                "BUDGET_MS 800",
                f"SEED {sd}",
                "POLICY_FLAGS 1",
                "SLOT_NEEDED 3",
                _sim_mon_cmd(0, 0, SP_HOOPA, 0, 0,
                             (MV_PROTECT, MV_SHADOW_BALL, 0, 0), 50, 155, 155,
                             (110, 80, 160, 150, 130), T_PSYCHIC, T_GHOST, T_GHOST, 10, 0),
                _sim_mon_cmd(0, 1, SP_TERRAKION, 0, 0,
                             (MV_HEAD_SMASH, MV_ACCELEROCK, 0, 0), 50, 166, 166,
                             (199, 110, 80, 110, 176), T_ROCK, T_FIGHTING, T_ROCK, 10, 0),
                _sim_mon_cmd(0, 2, SP_SNORLAX_T, 0, 0,
                             (MV_TACKLE, 0, 0, 0), 50, 250, 250,
                             (130, 110, 65, 130, 50), T_NORMAL, T_NORMAL, T_NORMAL, 10, 0),
                _sim_mon_cmd(1, 0, SP_GENGAR, 0, 0,
                             (MV_PROTECT, MV_SHADOW_BALL, 0, 0), 50, 135, 135,
                             (80, 80, 182, 95, 160), T_GHOST, T_GHOST, T_GHOST, 10, 0),
                "MON_VOLATILE 1 0 1 0 0 0 0 0 0 0 1 0",
                "ACTIVE 0 0 0",
                "ACTIVE 0 1 1",
                "ACTIVE 1 0 0",
            ]
            r30_d1 = _run_think(cli_bin, assets_dir, ["POLICY_TIER 1"] + base_30)
            r30_d3 = _run_think(cli_bin, assets_dir, ["POLICY_TIER 3"] + base_30)
            if not r30_d1["ok"] or not r30_d3["ok"]:
                d1_scores = []
                break
            d1_scores.append(r30_d1["bestScore"])
            d3_moves1.add(r30_d3["decisions"][1]["moveSlot"])
        spread_30_d1 = (max(d1_scores) - min(d1_scores)) if d1_scores else 99999
        check(
            "30. Opponent 2x Protect x Head Smash (80%) produces seed-stable EV (D1) & consistent move (D3)",
            len(d1_scores) == 10 and spread_30_d1 <= 40 and d3_moves1 == {0},
            f"d1_spread={spread_30_d1} d3_moves1={d3_moves1} d1_scores={d1_scores[:5]}",
        )

        # 31. Opponent sub-100% accuracy EV: 70% incoming lethal (Focus Blast) scores higher than 95% (Air Slash) / 100% (Ice Beam).
        def _run_acc_case(opp_move: int, opp_type: int, seed: int) -> dict:
            return _run_think(cli_bin, assets_dir, [
                "FORMAT 0",
                "PROMPT 0",
                "BUDGET_MS 600",
                f"SEED {seed}",
                "POLICY_FLAGS 1",
                _sim_mon_cmd(0, 0, SP_TERRAKION, 0, 0,
                             (MV_CLOSE_COMBAT, MV_TACKLE, 0, 0), 50, 110, 166,
                             (199, 100, 80, 90, 120), T_ROCK, T_FIGHTING, T_ROCK, 10, 0),
                _sim_mon_cmd(1, 0, SP_GENGAR, 0, 0,
                             (opp_move, 0, 0, 0), 50, 135, 135,
                             (80, 75, 220, 90, 178), opp_type, opp_type, opp_type, 10, 0),
                "ACTIVE 0 0 0",
                "ACTIVE 1 0 0",
            ])

        r_acc70 = _run_acc_case(MV_FOCUS_BLAST, T_FIGHTING, 311)
        r_acc95 = _run_acc_case(MV_AIR_SLASH, T_NORMAL, 311)
        r_acc100 = _run_acc_case(MV_ICE_BEAM, T_ICE, 311)
        # Ensure opponent Focus Blast (70%) yields strictly higher expected survival/counter-KO value than 100% lethal Ice Beam,
        # and also stays consistent across a second seed (312).
        r_acc70_b = _run_acc_case(MV_FOCUS_BLAST, T_FIGHTING, 312)
        acc_ok = (
            r_acc70["ok"] and r_acc95["ok"] and r_acc100["ok"] and r_acc70_b["ok"]
            and r_acc70["bestScore"] > r_acc100["bestScore"] + 150
            and abs(r_acc70["bestScore"] - r_acc70_b["bestScore"]) <= 120
        )
        check(
            "31. Opponent sub-100% accuracy EV separates 70% lethal from 100% lethal consistently",
            acc_ok,
            f"acc70={r_acc70['bestScore']}/{r_acc70_b['bestScore']} acc95={r_acc95['bestScore']} acc100={r_acc100['bestScore']}",
        )

        # 32. Focus Sash chip & multi-hit awareness in both Doubles (Accelerock + Shadow Ball) and Singles (Icicle Spear breaks Sash).
        res_sash_d = _run_think(cli_bin, assets_dir, [
            "FORMAT 1",
            "PROMPT 0",
            "BUDGET_MS 1000",
            "SEED 321",
            "POLICY_FLAGS 1",
            "SLOT_NEEDED 3",
            _sim_mon_cmd(0, 0, SP_TERRAKION, 0, 0,
                         (MV_ACCELEROCK, MV_ROCK_THROW, MV_TACKLE, MV_PROTECT), 50, 166, 166,
                         (181, 110, 80, 110, 140), T_ROCK, T_FIGHTING, T_ROCK, 10, 0),
            _sim_mon_cmd(0, 1, SP_HOOPA, 0, 0,
                         (MV_SHADOW_BALL, MV_PROTECT, 0, 0), 50, 155, 155,
                         (110, 80, 210, 150, 120), T_PSYCHIC, T_GHOST, T_GHOST, 10, 0),
            _sim_mon_cmd(1, 0, SP_GENGAR, 0, IT_FOCUS_SASH,
                         (MV_SHADOW_BALL, 0, 0, 0), 50, 135, 135,
                         (80, 80, 200, 95, 178), T_GHOST, T_GHOST, T_GHOST, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
        ])
        res_sash_s = _run_think(cli_bin, assets_dir, [
            "FORMAT 0",
            "PROMPT 0",
            "BUDGET_MS 800",
            "SEED 322",
            "POLICY_FLAGS 1",
            _sim_mon_cmd(0, 0, SP_TERRAKION, 0, 0,
                         (MV_ICICLE_SPEAR, MV_SHADOW_BALL, MV_ACCELEROCK, 0), 50, 166, 166,
                         (199, 110, 199, 110, 185), T_ICE, T_ROCK, T_ICE, 10, 0),
            _sim_mon_cmd(1, 0, SP_GENGAR, 0, IT_FOCUS_SASH,
                         (MV_FOCUS_BLAST, MV_SHADOW_BALL, 0, 0), 50, 135, 135,
                         (80, 75, 200, 90, 150), T_GHOST, T_GHOST, T_GHOST, 10, 0),
            "ACTIVE 0 0 0",
            "ACTIVE 1 0 0",
        ])
        d_sd0, d_sd1 = res_sash_d["decisions"][0], res_sash_d["decisions"][1]
        d_ss0 = res_sash_s["decisions"][0]
        sash_ok = (
            res_sash_d["ok"] and d_sd0["actionType"] == 0 and d_sd0["moveSlot"] == 0
            and d_sd1["actionType"] == 0 and d_sd1["moveSlot"] == 0
            and res_sash_s["ok"] and d_ss0["actionType"] == 0 and d_ss0["moveSlot"] == 0
        )
        check(
            "32. Focus Sash awareness: Doubles Accelerock+Shadow Ball KO & Singles multi-hit Sash break",
            sash_ok,
            f"doubles=({d_sd0},{d_sd1}) singles={d_ss0}",
        )

        # 33 & 34. C11 probe for opponent behavior history (dedup, faint exclusion, DISABLE_HISTORY) and
        # format-separated mixed strategy (tie-band sampling, wide-gap argmax, DETERMINISTIC_SELECT).
        probe_33_src = r'''
#include <stdio.h>
#include <string.h>
#include "mgba/internal/gba/poketopia_ai_battle.h"

static void set_mon(struct PoketopiaSimMon* m, uint16_t sp, uint16_t mv0, uint16_t mv1,
		uint16_t hp, uint16_t atk, uint16_t def, uint16_t spa, uint16_t spd, uint16_t spe,
		uint8_t t1, uint8_t t2) {
	memset(m, 0, sizeof(*m));
	m->species = sp;
	m->level = 50u;
	m->curHp = hp;
	m->maxHp = hp;
	m->baseMaxHp = hp;
	m->stats[0] = atk; m->stats[1] = def; m->stats[2] = spa; m->stats[3] = spd; m->stats[4] = spe;
	m->type1 = t1; m->type2 = t2; m->teraType = t1;
	m->moves[0] = mv0; m->pp[0] = mv0 ? 10u : 0u;
	m->moves[1] = mv1; m->pp[1] = mv1 ? 10u : 0u;
}

int main(int argc, char** argv) {
	if (argc < 2) return 2;
	struct PoketopiaAiDatabase baseDb;
	struct PoketopiaAiBattleDatabase bdb;
	if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 3;
	if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) return 4;

	struct PoketopiaAiBattleInitReq ireq;
	memset(&ireq, 0, sizeof(ireq));
	ireq.battleSeed = 777u;
	ireq.format = POKE_AI_FORMAT_DOUBLES;
	ireq.actingSide = 1u;
	ireq.oppCount = 3u;
	ireq.selfCount = 2u;
	ireq.poolId = POKE_AIB_POOL_ID_UNKNOWN;
	ireq.oppSpecies[0] = 94u;  /* Gengar */
	ireq.oppSpecies[1] = 143u; /* Snorlax */
	ireq.oppSpecies[2] = 639u; /* Terrakion */
	for (uint8_t i = 0; i < 3u; ++i) {
		ireq.oppLevel[i] = 50u;
		ireq.oppRevealPolicy[i] = POKE_AI_POLICY_PUBLIC;
	}
	struct PoketopiaAiBattleSession sess;
	PoketopiaAiBattleSessionInit(&sess, &bdb, &ireq);

	struct PoketopiaSimState st;
	memset(&st, 0, sizeof(st));
	st.format = POKE_AI_FORMAT_DOUBLES;
	st.partyCount[0] = 2u;
	st.partyCount[1] = 3u;
	st.activeIdx[0][0] = 0u; st.activeIdx[0][1] = 1u;
	st.activeIdx[1][0] = 0u; st.activeIdx[1][1] = 1u;
	set_mon(&st.party[0][0], 720u, 247u, 182u, 155u, 110u, 80u, 222u, 150u, 180u, 15u, 8u);
	set_mon(&st.party[0][1], 639u, 370u, 663u, 166u, 199u, 110u, 80u, 110u, 176u, 6u, 2u);
	set_mon(&st.party[1][0], 94u,  182u, 247u, 135u, 80u, 80u, 182u, 95u, 150u, 8u, 8u);
	set_mon(&st.party[1][1], 143u, 33u,  0u,   200u, 130u, 90u, 65u, 130u, 50u, 1u, 1u);
	set_mon(&st.party[1][2], 639u, 370u, 0u,   166u, 181u, 110u, 80u, 110u, 160u, 6u, 2u);

	/* Turn 1: Gengar (slot 0) faces fasterLethal from Hoopa Shadow Ball, Protect observed TWICE -> counts once. */
	PoketopiaAiBattleSessionRecordTurnContext(&sess, &bdb, &st);
	if ((sess.oppBehavior.pendingThreatMask & 1u) == 0u) {
		fprintf(stderr, "expected pendingThreatMask bit 0 set\n");
		return 10;
	}
	struct PoketopiaAiBattleObsEvent ev;
	memset(&ev, 0, sizeof(ev));
	ev.eventSeq = 1u; ev.eventType = POKE_AIB_EVT_MOVE_USED; ev.battler = 0u; ev.partySlot = 0u; ev.arg0 = 182u;
	PoketopiaAiBattleSessionObserve(&sess, &ev);
	ev.eventSeq = 2u;
	PoketopiaAiBattleSessionObserve(&sess, &ev);
	if (sess.oppBehavior.threatProtectOps != 1u || sess.oppBehavior.threatProtectUses != 1u) {
		fprintf(stderr, "dedup failed: ops=%u uses=%u\n",
			sess.oppBehavior.threatProtectOps, sess.oppBehavior.threatProtectUses);
		return 11;
	}

	/* Turn 2: Gengar now at protectStreak == 1 attempts 2x Protect; Snorlax (flank 1) faints then replacement enters -> not voluntary switch. */
	st.party[1][0].protectStreak = 1u;
	PoketopiaAiBattleSessionRecordTurnContext(&sess, &bdb, &st);
	if ((sess.oppBehavior.pendingStreak1Mask & 1u) == 0u) {
		fprintf(stderr, "expected pendingStreak1Mask bit 0 set\n");
		return 12;
	}
	ev.eventSeq = 3u; ev.eventType = POKE_AIB_EVT_MOVE_USED; ev.battler = 0u; ev.partySlot = 0u; ev.arg0 = 182u;
	PoketopiaAiBattleSessionObserve(&sess, &ev);
	ev.eventSeq = 4u; ev.eventType = POKE_AIB_EVT_FAINTED; ev.battler = 2u; ev.partySlot = 1u; ev.arg0 = 0u;
	PoketopiaAiBattleSessionObserve(&sess, &ev);
	ev.eventSeq = 5u; ev.eventType = POKE_AIB_EVT_SWITCH_IN; ev.battler = 2u; ev.partySlot = 2u; ev.arg0 = 0u;
	PoketopiaAiBattleSessionObserve(&sess, &ev);
	if (sess.oppBehavior.doubleProtectOps != 1u || sess.oppBehavior.doubleProtectUses != 1u
			|| sess.oppBehavior.voluntarySwitchCount != 0u) {
		fprintf(stderr, "turn2 mismatch: dops=%u duses=%u vsw=%u\n",
			sess.oppBehavior.doubleProtectOps, sess.oppBehavior.doubleProtectUses,
			sess.oppBehavior.voluntarySwitchCount);
		return 13;
	}

	/* Turn 3: Living Gengar voluntarily switches out to slot 2 on flank 0 -> voluntarySwitchCount == 1. */
	st.party[1][0].protectStreak = 0u;
	PoketopiaAiBattleSessionRecordTurnContext(&sess, &bdb, &st);
	ev.eventSeq = 6u; ev.eventType = POKE_AIB_EVT_SWITCH_IN; ev.battler = 0u; ev.partySlot = 2u; ev.arg0 = 0u;
	PoketopiaAiBattleSessionObserve(&sess, &ev);
	if (sess.oppBehavior.voluntarySwitchCount != 1u) {
		fprintf(stderr, "expected voluntarySwitchCount==1, got %u\n", sess.oppBehavior.voluntarySwitchCount);
		return 14;
	}

	/* Compare Decide score with heavy Protect history vs DISABLE_HISTORY flag.
	 * Reveal Protect + Shadow Ball on Gengar first so PIMC hypotheses include Protect. */
	struct PoketopiaAiBattleSession sessNoHist;
	PoketopiaAiBattleSessionInit(&sessNoHist, &bdb, &ireq);
	memset(&ev, 0, sizeof(ev));
	ev.eventSeq = 1u; ev.eventType = POKE_AIB_EVT_MOVE_USED; ev.battler = 0u; ev.partySlot = 0u; ev.arg0 = 182u;
	PoketopiaAiBattleSessionObserve(&sessNoHist, &ev);
	ev.eventSeq = 2u; ev.arg0 = 247u;
	PoketopiaAiBattleSessionObserve(&sessNoHist, &ev);
	memset(&sessNoHist.oppBehavior, 0, sizeof(sessNoHist.oppBehavior));
	sessNoHist.oppBehavior.pendingActiveSlot[0] = POKE_SIM_SLOT_NONE;
	sessNoHist.oppBehavior.pendingActiveSlot[1] = POKE_SIM_SLOT_NONE;

	struct PoketopiaAiBattleSession sessHeavy = sessNoHist;
	sessHeavy.oppBehavior.threatProtectOps = 8u;
	sessHeavy.oppBehavior.threatProtectUses = 8u;

	struct PoketopiaAiBattleThinkReq treq;
	memset(&treq, 0, sizeof(treq));
	treq.format = POKE_AI_FORMAT_DOUBLES;
	treq.promptType = POKE_AIB_PROMPT_ACTION;
	treq.turnNumber = 4u;
	treq.timeBudgetMs = 600u;
	treq.policyTier = POKE_AIB_POLICY_OPTIMAL;
	treq.policyFlags = POKE_AIB_POLICY_FLAG_DETERMINISTIC_SELECT;
	treq.searchSeed = 999u;
	treq.baseState = st;

	struct PoketopiaAiBattleThinkResult rBase, rHeavy, rDisabled;
	if (!PoketopiaAiBattleDecide(&bdb, &sessNoHist, &treq, &rBase)) return 15;
	if (!PoketopiaAiBattleDecide(&bdb, &sessHeavy, &treq, &rHeavy)) return 16;
	treq.policyFlags |= POKE_AIB_POLICY_FLAG_DISABLE_HISTORY;
	if (!PoketopiaAiBattleDecide(&bdb, &sessHeavy, &treq, &rDisabled)) return 17;
	if (rDisabled.bestScore != rBase.bestScore) {
		fprintf(stderr, "DISABLE_HISTORY did not match baseline: base=%d dis=%d\n",
			rBase.bestScore, rDisabled.bestScore);
		return 18;
	}
	if (rHeavy.bestScore == rBase.bestScore) {
		fprintf(stderr, "Heavy threat Protect history had no score effect: both=%d\n", rBase.bestScore);
		return 19;
	}

	/* 34. Mixed strategy test: symmetric tied Singles moves mix across seeds, DETERMINISTIC_SELECT locks 1st,
	 * and a clear best-move board never picks the bad move. */
	struct PoketopiaSimState stTie;
	memset(&stTie, 0, sizeof(stTie));
	stTie.format = POKE_AI_FORMAT_SINGLES;
	stTie.partyCount[0] = 1u;
	stTie.partyCount[1] = 1u;
	stTie.activeIdx[0][0] = 0u; stTie.activeIdx[0][1] = POKE_SIM_SLOT_NONE;
	stTie.activeIdx[1][0] = 0u; stTie.activeIdx[1][1] = POKE_SIM_SLOT_NONE;
	/* Identical-damage twin moves (Shadow Ball in slots 0 and 1) -> exact 0-point tie! */
	set_mon(&stTie.party[0][0], 720u, 247u, 247u, 155u, 110u, 80u, 180u, 150u, 160u, 15u, 8u);
	set_mon(&stTie.party[1][0], 143u, 33u,  0u,   240u, 130u, 90u, 65u, 130u, 50u, 12u, 12u);

	struct PoketopiaAiBattleThinkReq tieReq;
	memset(&tieReq, 0, sizeof(tieReq));
	tieReq.format = POKE_AI_FORMAT_SINGLES;
	tieReq.promptType = POKE_AIB_PROMPT_ACTION;
	tieReq.turnNumber = 1u;
	tieReq.timeBudgetMs = 400u;
	tieReq.policyTier = POKE_AIB_POLICY_OPTIMAL;
	tieReq.policyFlags = POKE_AIB_POLICY_FLAG_NONE;
	tieReq.baseState = stTie;

	uint32_t seenMask = 0u;
	uint8_t detFirst = 0xFFu;
	for (uint32_t sd = 1u; sd <= 24u; ++sd) {
		struct PoketopiaAiBattleThinkResult rMix, rMix2, rDet;
		tieReq.searchSeed = sd * 1337u + 19u;
		tieReq.policyFlags = POKE_AIB_POLICY_FLAG_NONE;
		if (!PoketopiaAiBattleDecide(&bdb, NULL, &tieReq, &rMix)) return 20;
		if (!PoketopiaAiBattleDecide(&bdb, NULL, &tieReq, &rMix2)) return 21;
		if (rMix.decisions[0].moveSlot != rMix2.decisions[0].moveSlot) {
			fprintf(stderr, "mixed selection not deterministic for fixed seed\n");
			return 22;
		}
		if (rMix.decisions[0].moveSlot < 4u) {
			seenMask |= (1u << rMix.decisions[0].moveSlot);
		}
		tieReq.policyFlags = POKE_AIB_POLICY_FLAG_DETERMINISTIC_SELECT;
		if (!PoketopiaAiBattleDecide(&bdb, NULL, &tieReq, &rDet)) return 23;
		if (detFirst == 0xFFu) detFirst = rDet.decisions[0].moveSlot;
		else if (detFirst != rDet.decisions[0].moveSlot) {
			fprintf(stderr, "DETERMINISTIC_SELECT varied across seeds\n");
			return 24;
		}
	}
	if ((seenMask & 0x3u) != 0x3u) {
		fprintf(stderr, "mixed tie-band never sampled both tied moves: mask=0x%x\n", seenMask);
		return 25;
	}

	/* Clear-advantage Singles board: Shadow Ball (OHKO) vs Tackle (immune on Ghost) must NEVER mix to Tackle. */
	struct PoketopiaSimState stClear = stTie;
	set_mon(&stClear.party[0][0], 720u, 247u, 33u, 155u, 110u, 80u, 222u, 150u, 180u, 15u, 8u);
	set_mon(&stClear.party[1][0], 94u,  33u,  0u,  135u, 80u, 80u, 182u, 95u, 150u, 8u, 8u);
	tieReq.baseState = stClear;
	tieReq.policyFlags = POKE_AIB_POLICY_FLAG_NONE;
	for (uint32_t sd = 1u; sd <= 12u; ++sd) {
		struct PoketopiaAiBattleThinkResult rClr;
		tieReq.searchSeed = sd * 977u + 3u;
		if (!PoketopiaAiBattleDecide(&bdb, NULL, &tieReq, &rClr)) return 26;
		if (rClr.decisions[0].moveSlot != 0u) {
			fprintf(stderr, "mixed strategy blundered on clear board: slot=%u\n", rClr.decisions[0].moveSlot);
			return 27;
		}
	}

	PoketopiaAiBattleDbDeinit(&bdb);
	PoketopiaAiDbDeinit(&baseDb);
	return 0;
}
'''
        with tempfile.TemporaryDirectory() as td33:
            cpath = Path(td33) / "probe_tactical_ev.c"
            bpath = Path(td33) / "probe_tactical_ev"
            cpath.write_text(probe_33_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    str(cpath), "-o", str(bpath), "-lm",
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("33-34. Behavior history & tied mixed strategy C11 probe", False, comp.stderr.strip())
            else:
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=15, check=False)
                check("33-34. Behavior history & tied mixed strategy C11 probe", run.returncode == 0, run.stderr.strip())

        # 35. Worst-case chance branching time budget: all 4 Doubles mons hold sub-100% moves + protectStreak == 1.
        res_wc = _run_think(cli_bin, assets_dir, [
            "FORMAT 1",
            "PROMPT 0",
            "BUDGET_MS 3000",
            "SEED 351",
            "SLOT_NEEDED 3",
            _sim_mon_cmd(0, 0, SP_TERRAKION, 0, 0,
                         (MV_HEAD_SMASH, MV_FOCUS_BLAST, MV_PROTECT, MV_ACCELEROCK), 50, 166, 166,
                         (199, 110, 140, 110, 176), T_ROCK, T_FIGHTING, T_ROCK, 10, 0),
            _sim_mon_cmd(0, 1, SP_HOOPA, 0, 0,
                         (MV_FOCUS_BLAST, MV_BLIZZARD, MV_PROTECT, MV_SHADOW_BALL), 50, 155, 155,
                         (110, 80, 210, 150, 155), T_PSYCHIC, T_GHOST, T_GHOST, 10, 0),
            _sim_mon_cmd(1, 0, SP_GENGAR, 0, 0,
                         (MV_FOCUS_BLAST, MV_HYDRO_PUMP, MV_PROTECT, MV_SHADOW_BALL), 50, 135, 135,
                         (80, 80, 182, 95, 178), T_GHOST, T_GHOST, T_GHOST, 10, 0),
            _sim_mon_cmd(1, 1, SP_SNORLAX_T, 0, 0,
                         (MV_BLIZZARD, MV_HEAD_SMASH, MV_PROTECT, MV_FLAMETHROWER), 50, 240, 240,
                         (160, 110, 120, 130, 60), T_NORMAL, T_NORMAL, T_NORMAL, 10, 0),
            "MON_VOLATILE 0 0 1 0 0 0 0 0 0 0 1 0",
            "MON_VOLATILE 0 1 1 0 0 0 0 0 0 0 1 0",
            "MON_VOLATILE 1 0 1 0 0 0 0 0 0 0 1 0",
            "MON_VOLATILE 1 1 1 0 0 0 0 0 0 0 1 0",
            "ACTIVE 0 0 0",
            "ACTIVE 0 1 1",
            "ACTIVE 1 0 0",
            "ACTIVE 1 1 1",
        ])
        wc_ok = res_wc["ok"] and (not res_wc.get("timedOut", False)) and res_wc.get("elapsedMs", 99999) < 3000
        check(
            "35. Worst-case 4-slot sub-100% accuracy + 2x Protect stays well within 3s budget",
            wc_ok,
            f"ok={res_wc.get('ok')} timedOut={res_wc.get('timedOut')} elapsedMs={res_wc.get('elapsedMs')} depth={res_wc.get('searchDepth')}",
        )
    except Exception as exc:
        check("29-35. Tactical EV, history & mixed strategy suite", False, str(exc))

    print(f"SUMMARY: {passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


def verify_ga(mgba_root: Path, assets_dir: Path) -> int:
    """Verify CLI ``--self-play`` arena and GA trainer smoke invariants.

    Runs deterministic Singles/Doubles self-play checks, confirms exact JSON
    schema and repeatability, executes a 1-generation GA smoke run into a
    temporary directory, and verifies the emitted 38-key TSV loads cleanly
    via ``PoketopiaAiBattleLoadWeightsTsv`` within interpretable bounds.
    """
    passed = 0
    failed = 0

    def check(name: str, cond: bool, detail: str = "") -> None:
        nonlocal passed, failed
        if cond:
            passed += 1
            print(f"PASS: {name}" + (f" ({detail})" if detail else ""))
        else:
            failed += 1
            print(f"FAIL: {name}" + (f" ({detail})" if detail else ""))

    try:
        cli_bin = _build_battle_cli(mgba_root)
        check("0. Compile poketopia_battle_cli (-std=c11 -O2 -Wall -Wextra -Werror)", True, str(cli_bin))
    except Exception as exc:
        check("0. Compile poketopia_battle_cli (-std=c11 -O2 -Wall -Wextra -Werror)", False, str(exc))
        print(f"SUMMARY: {passed} passed, {failed} failed")
        return 1

    required_keys = {
        "ok",
        "format",
        "matches",
        "winsA",
        "winsB",
        "draws",
        "winRateA",
        "avgKoDiffA",
        "avgTurns",
        "avgSwitchesA",
        "excessSwitchRateA",
        "timeoutOrLoopRateA",
        "maxTurnMsA",
        "elapsedTotalMs",
    }
    weights_singles = mgba_root / "tools" / "poketopia_assets" / "battle_weights_singles.tsv"
    weights_doubles = mgba_root / "tools" / "poketopia_assets" / "battle_weights_doubles.tsv"

    for fmt_int, fmt_name, wpath in ((0, "singles", weights_singles), (1, "doubles", weights_doubles)):
        cmd = [
            str(cli_bin),
            "--self-play",
            "--assets",
            str(assets_dir),
            "--format",
            str(fmt_int),
            "--weights-a",
            str(wpath),
            "--weights-b",
            str(wpath),
            "--matches",
            "4",
            "--seed",
            "77",
            "--time-budget-ms",
            "15",
            "--max-turns",
            "40",
        ]
        r1 = subprocess.run(cmd, text=True, capture_output=True, timeout=30, check=False)
        r2 = subprocess.run(cmd, text=True, capture_output=True, timeout=30, check=False)
        ok_rc = r1.returncode == 0 and r2.returncode == 0
        if not ok_rc:
            check(f"self_play_{fmt_name}_schema_and_determinism", False, f"rc={r1.returncode}/{r2.returncode} err={r1.stderr.strip()}")
            continue
        d1 = json.loads(r1.stdout.strip().splitlines()[-1])
        d2 = json.loads(r2.stdout.strip().splitlines()[-1])
        keys_ok = required_keys.issubset(d1.keys()) and d1.get("ok") is True and d1.get("format") == fmt_int
        counts_ok = (d1["winsA"] + d1["winsB"] + d1["draws"]) == 4 and 0.0 <= d1["winRateA"] <= 1.0
        rates_ok = 0.0 <= d1["excessSwitchRateA"] <= 1.0 and 0.0 <= d1["timeoutOrLoopRateA"] <= 1.0
        det_ok = (
            d1["winsA"] == d2["winsA"]
            and d1["winsB"] == d2["winsB"]
            and d1["draws"] == d2["draws"]
            and d1["avgKoDiffA"] == d2["avgKoDiffA"]
            and d1["avgTurns"] == d2["avgTurns"]
            and d1["avgSwitchesA"] == d2["avgSwitchesA"]
        )
        check(
            f"self_play_{fmt_name}_schema_and_determinism",
            keys_ok and counts_ok and rates_ok and det_ok,
            f"W/L/D={d1['winsA']}/{d1['winsB']}/{d1['draws']} turns={d1['avgTurns']} ms={d1['elapsedTotalMs']}",
        )

    # Validate GA trainer helpers and bounds directly without modifying committed TSVs.
    import sys
    sys.path.insert(0, str(mgba_root / "tools" / "poketopia_assets"))
    import train_battle_ai_ga as ga

    fit_val = ga.compute_fitness(
        {
            "winRateA": 0.5,
            "avgKoDiffA": 0.25,
            "avgTurns": 10.0,
            "excessSwitchRateA": 0.2,
            "timeoutOrLoopRateA": 0.1,
        }
    )
    check("ga_fitness_exact_formula", abs(fit_val - 34.9) < 1e-6, f"got={fit_val}")

    for fmt_name, wpath in (("singles", weights_singles), ("doubles", weights_doubles)):
        base_w = ga.load_weights_tsv(wpath)
        in_bounds = all(ga.WEIGHT_BOUNDS[k][0] <= base_w[k] <= ga.WEIGHT_BOUNDS[k][1] for k in ga.WEIGHT_KEYS)
        check(f"ga_baseline_within_bounds_{fmt_name}", in_bounds and len(base_w) == 38, f"keys={len(base_w)}")

    # Run a 1-generation GA smoke test into an isolated temp directory and load output TSV via C CLI.
    ga_script = mgba_root / "tools" / "poketopia_assets" / "train_battle_ai_ga.py"
    with tempfile.TemporaryDirectory() as td:
        out_dir = Path(td) / "ga_out"
        proc = subprocess.run(
            [
                sys.executable,
                str(ga_script),
                "--format",
                "singles",
                "--generations",
                "1",
                "--population",
                "4",
                "--matches-per-eval",
                "4",
                "--seed",
                "42",
                "--assets",
                str(assets_dir),
                "--out-dir",
                str(out_dir),
                "--cli",
                str(cli_bin),
                "--dry-run-smoke",
            ],
            text=True,
            capture_output=True,
            timeout=60,
            check=False,
        )
        gen_json = out_dir / "singles_gen_00.json"
        sum_json = out_dir / "singles_summary.json"
        best_tsv = out_dir / "best_weights_singles.tsv"
        files_ok = proc.returncode == 0 and gen_json.is_file() and sum_json.is_file() and best_tsv.is_file()
        check("ga_trainer_smoke_outputs", files_ok, proc.stderr.strip() or proc.stdout.strip())
        if files_ok:
            dump = subprocess.run(
                [str(cli_bin), "--weights-dump", str(best_tsv)],
                text=True,
                capture_output=True,
                timeout=10,
                check=False,
            )
            loaded = json.loads(dump.stdout) if dump.returncode == 0 else {}
            bounds_ok = (
                dump.returncode == 0
                and len(loaded) == 38
                and all(ga.WEIGHT_BOUNDS[k][0] <= loaded[k] <= ga.WEIGHT_BOUNDS[k][1] for k in ga.WEIGHT_KEYS)
            )
            check("ga_best_tsv_c_loader_and_bounds", bounds_ok, f"rc={dump.returncode} keys={len(loaded)}")
            summary = json.loads(sum_json.read_text(encoding="utf-8"))
            gen0 = json.loads(gen_json.read_text(encoding="utf-8"))
            meta_ok = (
                summary.get("generations_completed") == 1
                and "best_fitness" in gen0
                and "baseline_fitness" in gen0
                and "best_win_rate_vs_baseline" in gen0
                and "excess_switch_rate" in gen0
                and "max_turn_ms" in gen0
            )
            check("ga_log_json_schema", meta_ok, f"best={gen0.get('best_fitness')} base={gen0.get('baseline_fitness')}")

    # --- Fix Round 1 Regressions (I1-I5) ---

    # I1, I2, I3, I4: Direct C11 tests covering simulator trace 'executed', PoketopiaSimApplySwitchIn,
    # and the exact shared poketopia_battle_cli.c event/switch-in helpers.
    fix_r1_src = r"""
#define _POSIX_C_SOURCE 200809L
#define POKE_BATTLE_CLI_UNIT_TEST 1
#include "poketopia_battle_cli.c"
#include <stdio.h>
#include <stdlib.h>

static void InitBasicMon(struct PoketopiaSimMon* m, uint16_t sp, uint16_t ab, uint16_t item,
    uint16_t m0, uint16_t m1, uint16_t hp, uint16_t maxHp, uint16_t spe,
    uint8_t t1, uint8_t t2, uint8_t tera, uint8_t gmask) {
    memset(m, 0, sizeof(*m));
    m->species = sp; m->baseSpecies = sp; m->ability = ab; m->item = item;
    m->moves[0] = m0; m->moves[1] = m1;
    m->pp[0] = m0 ? 10u : 0u; m->pp[1] = m1 ? 10u : 0u;
    m->level = 50u; m->curHp = hp; m->maxHp = maxHp; m->baseMaxHp = maxHp;
    m->stats[0] = 100u; m->stats[1] = 100u; m->stats[2] = 100u; m->stats[3] = 100u; m->stats[4] = spe;
    m->type1 = t1; m->type2 = t2; m->baseType1 = t1; m->baseType2 = t2;
    m->teraType = tera; m->canGimmickMask = gmask; m->dynamaxLevel = 10u;
    m->fainted = (hp == 0u) ? 1u : 0u;
}

static void InitSessPair(const struct PoketopiaAiBattleDatabase* bdb,
    const struct PoketopiaSimState* sim, uint8_t format,
    struct PoketopiaAiBattleSession* sessA, struct PoketopiaAiBattleSession* sessB) {
    struct PoketopiaAiBattleInitReq ra, rb;
    memset(&ra, 0, sizeof(ra)); memset(&rb, 0, sizeof(rb));
    ra.format = format; ra.actingSide = 0u; ra.allowedGimmickMask = POKE_AI_GIMMICK_ALL; ra.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    rb.format = format; rb.actingSide = 1u; rb.allowedGimmickMask = POKE_AI_GIMMICK_ALL; rb.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    ra.oppCount = sim->partyCount[1]; ra.selfCount = sim->partyCount[0];
    rb.oppCount = sim->partyCount[0]; rb.selfCount = sim->partyCount[1];
    for (uint8_t i = 0; i < sim->partyCount[1]; ++i) {
        ra.oppSpecies[i] = sim->party[1][i].species; ra.oppLevel[i] = 50u;
        ra.oppType1[i] = sim->party[1][i].type1; ra.oppType2[i] = sim->party[1][i].type2;
        ra.oppRevealPolicy[i] = POKE_AI_POLICY_PUBLIC;
    }
    for (uint8_t i = 0; i < sim->partyCount[0]; ++i) {
        rb.oppSpecies[i] = sim->party[0][i].species; rb.oppLevel[i] = 50u;
        rb.oppType1[i] = sim->party[0][i].type1; rb.oppType2[i] = sim->party[0][i].type2;
        rb.oppRevealPolicy[i] = POKE_AI_POLICY_PUBLIC;
    }
    PoketopiaAiBattleSessionInit(sessA, bdb, &ra);
    PoketopiaAiBattleSessionInit(sessB, bdb, &rb);
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const char* mode = argv[1];
    const char* assetsDir = argv[2];
    struct PoketopiaAiDatabase baseDb;
    if (!PoketopiaAiDbInit(&baseDb, assetsDir, true)) return 3;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, assetsDir)) return 4;

    int rc = 0;
    if (strcmp(mode, "i1_zmove_tera") == 0) {
        /* Case A: real Z-Move sets POKE_AIB_GIMMICK_ZMOVE and must emit GIMMICK_USED(Z_MOVE). */
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_DOUBLES; sim.partyCount[0] = 2u; sim.partyCount[1] = 2u;
        InitBasicMon(&sim.party[0][0], 727u, 22u, 358u, 394u, 282u, 200u, 200u, 100u, 11u, 18u, 11u, POKE_AIB_GIMMICK_ZMOVE);
        InitBasicMon(&sim.party[0][1], 1379u, 281u, 0u, 585u, 247u, 150u, 150u, 150u, 19u, 8u, 19u, POKE_AIB_GIMMICK_TERA);
        InitBasicMon(&sim.party[1][0], 485u, 18u, 0u, 53u, 430u, 200u, 200u, 90u, 11u, 9u, 11u, POKE_AIB_GIMMICK_TERA);
        InitBasicMon(&sim.party[1][1], 591u, 144u, 0u, 188u, 182u, 200u, 200u, 50u, 13u, 4u, 13u, POKE_AIB_GIMMICK_TERA);
        sim.activeIdx[0][0] = 0u; sim.activeIdx[0][1] = 1u; sim.activeIdx[1][0] = 0u; sim.activeIdx[1][1] = 1u;
        struct PoketopiaAiBattleSession sA, sB; InitSessPair(&bdb, &sim, POKE_AI_FORMAT_DOUBLES, &sA, &sB);
        uint8_t preIdx[2][2] = {{0u, 1u}, {0u, 1u}};
        uint16_t prevItem[2][6] = {{0}}; uint8_t prevG[2][6] = {{0}}, prevF[2][6] = {{0}}, prevGU[2] = {0, 0};
        struct PoketopiaSimJointAction ja; memset(&ja, 0, sizeof(ja));
        ja.actions[0][0].actionType = POKE_SIM_ACT_MOVE; ja.actions[0][0].gimmickReq = POKE_AIB_ROM_GIMMICK_Z_MOVE;
        ja.actions[0][1].actionType = POKE_SIM_ACT_MOVE; ja.actions[0][1].gimmickReq = POKE_AIB_ROM_GIMMICK_NONE;
        struct PoketopiaSimStepTrace tr; memset(&tr, 0, sizeof(tr));
        sim.gimmickUsedMask[0] = POKE_AIB_GIMMICK_ZMOVE;
        uint32_t seq = 1u;
        CliEmitTurnEvents(&bdb, &sim, &ja, &tr, preIdx, prevItem, prevG, prevF, prevGU, &sA, &sB, &seq);
        if ((sB.opp[0].revealedGimmickMask & POKE_AIB_GIMMICK_ZMOVE) == 0u) {
            fprintf(stderr, "I1A: Z-Move not revealed (mask=%u)\n", sB.opp[0].revealedGimmickMask);
            rc = 11;
        }
        /* Case B: flank 0 requested Z_MOVE (blocked), flank 1 activated TERA -> NO bogus Z-Move reveal! */
        InitSessPair(&bdb, &sim, POKE_AI_FORMAT_DOUBLES, &sA, &sB);
        sim.gimmickUsedMask[0] = POKE_AIB_GIMMICK_TERA;
        sim.party[0][1].activeGimmick = POKE_AIB_ROM_GIMMICK_TERA;
        sim.party[0][1].teraType = 19u;
        seq = 1u;
        CliEmitTurnEvents(&bdb, &sim, &ja, &tr, preIdx, prevItem, prevG, prevF, prevGU, &sA, &sB, &seq);
        if ((sB.opp[0].revealedGimmickMask & POKE_AIB_GIMMICK_ZMOVE) != 0u) {
            fprintf(stderr, "I1B: Bogus Z-Move reveal on partner Tera (mask=%u)\n", sB.opp[0].revealedGimmickMask);
            rc = 12;
        }
    } else if (strcmp(mode, "i2_unexecuted_move") == 0) {
        /* Case A: simulator trace sets executed=0 for Fake-Out-flinched move, executed=1 for Fake Out. */
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_SINGLES; sim.partyCount[0] = 1u; sim.partyCount[1] = 1u;
        InitBasicMon(&sim.party[0][0], 727u, 22u, 0u, 252u, 282u, 200u, 200u, 150u, 11u, 18u, 11u, 0u);
        InitBasicMon(&sim.party[1][0], 485u, 18u, 0u, 53u, 182u, 200u, 200u, 90u, 11u, 9u, 11u, 0u);
        sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
        struct PoketopiaSimJointAction ja; memset(&ja, 0, sizeof(ja));
        ja.actions[0][0].actionType = POKE_SIM_ACT_MOVE; ja.actions[0][0].moveSlot = 0u; ja.actions[0][0].targetSide = 1u;
        ja.actions[1][0].actionType = POKE_SIM_ACT_MOVE; ja.actions[1][0].moveSlot = 0u; ja.actions[1][0].targetSide = 0u;
        struct PoketopiaSimStepTrace tr; memset(&tr, 0, sizeof(tr));
        uint32_t rng = 7u;
        if (!PoketopiaSimStepTurnTrace(&bdb, &sim, &ja, &rng, &tr)) return 20;
        bool sawExecFakeOut = false, sawUnexecFlame = false;
        for (uint8_t i = 0; i < tr.turnOrderCount; ++i) {
            if (tr.turnOrder[i].side == 0u && tr.turnOrder[i].moveId == 252u && tr.turnOrder[i].executed) sawExecFakeOut = true;
            if (tr.turnOrder[i].side == 1u && tr.turnOrder[i].moveId == 53u && !tr.turnOrder[i].executed) sawUnexecFlame = true;
        }
        if (!sawExecFakeOut || !sawUnexecFlame) {
            fprintf(stderr, "I2A: executed flags wrong (fakeOut=%d unexecFlame=%d)\n", sawExecFakeOut, sawUnexecFlame);
            rc = 21;
        }
        /* Case B: CLI event emitter must NOT leak unexecuted move into opponent belief. */
        struct PoketopiaAiBattleSession sA, sB; InitSessPair(&bdb, &sim, POKE_AI_FORMAT_SINGLES, &sA, &sB);
        uint8_t preIdx[2][2] = {{0u, 0xFFu}, {0u, 0xFFu}};
        uint16_t prevItem[2][6] = {{0}}; uint8_t prevG[2][6] = {{0}}, prevF[2][6] = {{0}}, prevGU[2] = {0, 0};
        uint32_t seq = 1u;
        CliEmitTurnEvents(&bdb, &sim, &ja, &tr, preIdx, prevItem, prevG, prevF, prevGU, &sA, &sB, &seq);
        if (sA.opp[0].revealedMoveCount != 0u) {
            fprintf(stderr, "I2B: Leaked unexecuted opp move count=%u\n", sA.opp[0].revealedMoveCount);
            rc = 22;
        }
        if (sB.opp[0].revealedMoveCount != 1u || sB.opp[0].revealedMoves[0] != 252u) {
            fprintf(stderr, "I2C: Executed Fake Out missing (count=%u mv=%u)\n", sB.opp[0].revealedMoveCount, sB.opp[0].revealedMoves[0]);
            rc = 23;
        }
    } else if (strcmp(mode, "i2_phazed_unexecuted_move") == 0) {
        /* Faster Roar phazes out slower unacted Roar; replacement must not act/lose PP, and phazed move must not leak. */
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_SINGLES; sim.partyCount[0] = 1u; sim.partyCount[1] = 2u;
        InitBasicMon(&sim.party[0][0], 727u, 0u, 0u, 46u, 282u, 200u, 200u, 150u, 11u, 18u, 11u, 0u); /* Roar */
        InitBasicMon(&sim.party[1][0], 485u, 18u, 0u, 46u, 53u, 200u, 200u, 90u, 11u, 9u, 11u, 0u);  /* Roar (unacted) */
        InitBasicMon(&sim.party[1][1], 591u, 144u, 0u, 188u, 182u, 200u, 200u, 50u, 13u, 4u, 13u, 0u);
        sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
        struct PoketopiaSimJointAction ja; memset(&ja, 0, sizeof(ja));
        ja.actions[0][0].actionType = POKE_SIM_ACT_MOVE; ja.actions[0][0].moveSlot = 0u; ja.actions[0][0].targetSide = 1u;
        ja.actions[1][0].actionType = POKE_SIM_ACT_MOVE; ja.actions[1][0].moveSlot = 0u; ja.actions[1][0].targetSide = 0u;
        struct PoketopiaSimStepTrace tr; memset(&tr, 0, sizeof(tr));
        uint32_t rng = 11u;
        if (!PoketopiaSimStepTurnTrace(&bdb, &sim, &ja, &rng, &tr)) return 24;
        bool sawExecP0 = false, sawUnexecP1 = false;
        for (uint8_t i = 0; i < tr.turnOrderCount; ++i) {
            if (tr.turnOrder[i].side == 0u && tr.turnOrder[i].moveId == 46u && tr.turnOrder[i].executed) sawExecP0 = true;
            if (tr.turnOrder[i].side == 1u && tr.turnOrder[i].moveId == 46u && !tr.turnOrder[i].executed) sawUnexecP1 = true;
        }
        if (sim.activeIdx[1][0] != 1u || sim.party[1][1].pp[0] != 10u || !sawExecP0 || !sawUnexecP1) {
            fprintf(stderr, "I2P-A: phazed order bug act1=%u replPp0=%u exec0=%d unexec1=%d\n",
                sim.activeIdx[1][0], sim.party[1][1].pp[0], sawExecP0, sawUnexecP1);
            rc = 25;
        }
        struct PoketopiaAiBattleSession sA, sB; InitSessPair(&bdb, &sim, POKE_AI_FORMAT_SINGLES, &sA, &sB);
        uint8_t preIdx[2][2] = {{0u, 0xFFu}, {0u, 0xFFu}};
        uint16_t prevItem[2][6] = {{0}}; uint8_t prevG[2][6] = {{0}}, prevF[2][6] = {{0}}, prevGU[2] = {0, 0};
        uint32_t seq = 1u;
        CliEmitTurnEvents(&bdb, &sim, &ja, &tr, preIdx, prevItem, prevG, prevF, prevGU, &sA, &sB, &seq);
        if (sA.opp[0].revealedMoveCount != 0u || sA.opp[1].revealedMoveCount != 0u) {
            fprintf(stderr, "I2P-B: phazed move leaked opp0=%u opp1=%u\n",
                sA.opp[0].revealedMoveCount, sA.opp[1].revealedMoveCount);
            rc = 26;
        }
        if (sB.opp[0].revealedMoveCount != 1u || sB.opp[0].revealedMoves[0] != 46u) {
            fprintf(stderr, "I2P-C: faster executed Roar missing (count=%u mv=%u)\n",
                sB.opp[0].revealedMoveCount, sB.opp[0].revealedMoves[0]);
            rc = 27;
        }
    } else if (strcmp(mode, "i3_stellar_tera") == 0) {
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_SINGLES; sim.partyCount[0] = 1u; sim.partyCount[1] = 1u;
        InitBasicMon(&sim.party[0][0], 1431u, 0u, 0u, 834u, 182u, 200u, 200u, 100u, 1u, 1u, 20u, POKE_AIB_GIMMICK_TERA);
        InitBasicMon(&sim.party[1][0], 485u, 18u, 0u, 53u, 430u, 200u, 200u, 90u, 11u, 9u, 11u, 0u);
        sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
        sim.party[0][0].activeGimmick = POKE_AIB_ROM_GIMMICK_TERA; /* type1 stays 1 (Normal), teraType=20 (Stellar) */
        struct PoketopiaAiBattleSession sA, sB; InitSessPair(&bdb, &sim, POKE_AI_FORMAT_SINGLES, &sA, &sB);
        struct PoketopiaSimJointAction ja; memset(&ja, 0, sizeof(ja));
        struct PoketopiaSimStepTrace tr; memset(&tr, 0, sizeof(tr));
        uint8_t preIdx[2][2] = {{0u, 0xFFu}, {0u, 0xFFu}};
        uint16_t prevItem[2][6] = {{0}}; uint8_t prevG[2][6] = {{0}}, prevF[2][6] = {{0}}, prevGU[2] = {0, 0};
        uint32_t seq = 1u;
        CliEmitTurnEvents(&bdb, &sim, &ja, &tr, preIdx, prevItem, prevG, prevF, prevGU, &sA, &sB, &seq);
        if (sB.opp[0].revealedTeraType != 20u) {
            fprintf(stderr, "I3: Stellar revealedTeraType=%u (expected 20)\n", sB.opp[0].revealedTeraType);
            rc = 31;
        }
    } else if (strcmp(mode, "i4_switch_in_effects") == 0) {
        /* Part A: Turn-0 leads apply entry abilities (Intimidate + Drizzle) without hazard damage. */
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_SINGLES; sim.partyCount[0] = 2u; sim.partyCount[1] = 2u;
        InitBasicMon(&sim.party[0][0], 727u, 22u, 0u, 252u, 282u, 200u, 200u, 150u, 11u, 18u, 11u, 0u); /* Intimidate */
        InitBasicMon(&sim.party[0][1], 485u, 18u, 0u, 53u, 430u, 200u, 200u, 90u, 11u, 9u, 11u, 0u);
        InitBasicMon(&sim.party[1][0], 279u, 2u, 0u, 58u, 182u, 200u, 200u, 100u, 12u, 3u, 12u, 0u); /* Drizzle */
        InitBasicMon(&sim.party[1][1], 6u, 66u, 0u, 53u, 182u, 80u, 200u, 120u, 11u, 3u, 11u, 0u);
        sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
        sim.sideStealthRock[0] = 1u; sim.sideStealthRock[1] = 1u;
        struct PoketopiaAiBattleSession sA, sB; InitSessPair(&bdb, &sim, POKE_AI_FORMAT_SINGLES, &sA, &sB);
        uint32_t seq = 1u;
        CliApplyLeadSwitchIns(&bdb, &sim, &sA, &sB, &seq);
        if (sim.party[1][0].statStages[0] != -1 || sim.weather != POKE_SIM_WEATHER_RAIN
                || sim.party[0][0].curHp != 200u || sim.party[1][0].curHp != 200u
                || sB.opp[0].revealedAbility != 22u || sA.opp[0].revealedAbility != 2u) {
            fprintf(stderr, "I4A: lead effects failed atkSt=%d wx=%u hp0=%u hp1=%u revA=%u revB=%u\n",
                (int)sim.party[1][0].statStages[0], sim.weather,
                sim.party[0][0].curHp, sim.party[1][0].curHp, sB.opp[0].revealedAbility, sA.opp[0].revealedAbility);
            rc = 41;
        }
        /* Part B: Post-KO switch-in into Stealth Rock faints mon 1 (NO ability reveal!), brings mon 2 alive (SR dmg + Intimidate!). */
        struct PoketopiaSimState sim2; memset(&sim2, 0, sizeof(sim2));
        sim2.format = POKE_AI_FORMAT_SINGLES; sim2.partyCount[0] = 3u; sim2.partyCount[1] = 1u;
        InitBasicMon(&sim2.party[0][0], 485u, 18u, 0u, 53u, 430u, 0u, 200u, 90u, 11u, 9u, 11u, 0u); /* Fainted */
        InitBasicMon(&sim2.party[0][1], 6u, 22u, 0u, 53u, 182u, 80u, 200u, 120u, 11u, 3u, 11u, 0u); /* 4x SR = 100 dmg -> faints! */
        InitBasicMon(&sim2.party[0][2], 727u, 22u, 0u, 252u, 282u, 200u, 200u, 100u, 11u, 18u, 11u, 0u); /* 2x SR = 50 dmg -> lives at 150! */
        InitBasicMon(&sim2.party[1][0], 448u, 0u, 0u, 370u, 418u, 200u, 200u, 110u, 2u, 9u, 2u, 0u);
        sim2.activeIdx[0][0] = 0u; sim2.activeIdx[1][0] = 0u;
        sim2.sideStealthRock[0] = 1u;
        struct PoketopiaAiBattleWeights w; PoketopiaAiBattleSetDefaultWeights(&w, POKE_AI_FORMAT_SINGLES);
        InitSessPair(&bdb, &sim2, POKE_AI_FORMAT_SINGLES, &sA, &sB);
        uint32_t maxMs = 0u; seq = 1u;
        /* Direct API check: Charizard faints to SR and returns false without Intimidate drop. */
        sim2.activeIdx[0][0] = 1u;
        bool surv = PoketopiaSimApplySwitchIn(&bdb, &sim2, 0u, 0u, true);
        if (surv || !sim2.party[0][1].fainted || sim2.party[1][0].statStages[0] != 0) {
            fprintf(stderr, "I4B: PoketopiaSimApplySwitchIn hazard faint failed surv=%d f=%u stg=%d\n",
                surv, sim2.party[0][1].fainted, (int)sim2.party[1][0].statStages[0]);
            rc = 42;
        }
        /* Part C: Both bench mons (Charizard 4x SR, 80/200 HP) faint on entry -> CliHandlePostKoSwitches chains both,
         * emits FAINTED, suppresses ABILITY_REVEALED on both, and leaves no Intimidate drop. */
        sim2.party[0][1].curHp = 80u; sim2.party[0][1].fainted = 0u;
        InitBasicMon(&sim2.party[0][2], 6u, 22u, 0u, 53u, 182u, 80u, 200u, 120u, 11u, 3u, 11u, 0u);
        sim2.activeIdx[0][0] = 0u;
        InitSessPair(&bdb, &sim2, POKE_AI_FORMAT_SINGLES, &sA, &sB);
        CliHandlePostKoSwitches(&bdb, &sim2, &sA, &sB, &w, &w, POKE_AI_GIMMICK_ALL, 15u, 99u, &seq, &maxMs);
        if (!sim2.party[0][1].fainted || !sim2.party[0][2].fainted
                || !sB.opp[1].fainted || !sB.opp[2].fainted
                || sB.opp[1].revealedAbility != 0u || sB.opp[2].revealedAbility != 0u
                || sim2.activeIdx[0][0] != POKE_SIM_SLOT_NONE
                || sim2.party[1][0].statStages[0] != 0) {
            fprintf(stderr, "I4C: SR faint chain failed f=(%u,%u) oppF=(%u,%u) rev=(%u,%u) act=%u stg=%d\n",
                sim2.party[0][1].fainted, sim2.party[0][2].fainted,
                sB.opp[1].fainted, sB.opp[2].fainted,
                sB.opp[1].revealedAbility, sB.opp[2].revealedAbility,
                sim2.activeIdx[0][0], (int)sim2.party[1][0].statStages[0]);
            rc = 43;
        }
        /* Part D: Living replacement (Incineroar 200 HP, 2x SR = 50 dmg) survives, fires Intimidate, and reveals ability. */
        struct PoketopiaSimState sim3; memset(&sim3, 0, sizeof(sim3));
        sim3.format = POKE_AI_FORMAT_SINGLES; sim3.partyCount[0] = 2u; sim3.partyCount[1] = 1u;
        InitBasicMon(&sim3.party[0][0], 485u, 18u, 0u, 53u, 430u, 0u, 200u, 90u, 11u, 9u, 11u, 0u);
        InitBasicMon(&sim3.party[0][1], 727u, 22u, 0u, 252u, 282u, 200u, 200u, 100u, 11u, 18u, 11u, 0u);
        InitBasicMon(&sim3.party[1][0], 448u, 0u, 0u, 370u, 418u, 200u, 200u, 110u, 2u, 9u, 2u, 0u);
        sim3.activeIdx[0][0] = 0u; sim3.activeIdx[1][0] = 0u;
        sim3.sideStealthRock[0] = 1u;
        InitSessPair(&bdb, &sim3, POKE_AI_FORMAT_SINGLES, &sA, &sB);
        seq = 1u;
        CliHandlePostKoSwitches(&bdb, &sim3, &sA, &sB, &w, &w, POKE_AI_GIMMICK_ALL, 15u, 99u, &seq, &maxMs);
        if (sim3.activeIdx[0][0] != 1u || sim3.party[0][1].curHp != 150u
                || sim3.party[1][0].statStages[0] != -1 || sB.opp[1].revealedAbility != 22u) {
            fprintf(stderr, "I4D: living post-KO switch failed act=%u hp=%u stg=%d rev=%u\n",
                sim3.activeIdx[0][0], sim3.party[0][1].curHp, (int)sim3.party[1][0].statStages[0],
                sB.opp[1].revealedAbility);
            rc = 44;
        }
    } else if (strcmp(mode, "i5_fair_play_leak") == 0) {
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_SINGLES; sim.partyCount[0] = 1u; sim.partyCount[1] = 1u;
        InitBasicMon(&sim.party[0][0], 485u, 18u, 0u, 53u, 89u, 180u, 180u, 100u, 11u, 9u, 11u, 0u);
        InitBasicMon(&sim.party[1][0], 727u, 22u, 0u, 394u, 282u, 200u, 200u, 90u, 11u, 18u, 11u, 0u);
        sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
        sim.party[0][0].choicedMove = 53u;
        sim.party[0][0].status1 = 5u;
        sim.party[1][0].choicedMove = 89u;
        sim.party[1][0].status1 = 5u;
        struct PoketopiaAiBattleSession sA, sB; InitSessPair(&bdb, &sim, POKE_AI_FORMAT_SINGLES, &sA, &sB);
        struct PoketopiaSimState outSt;
        CliBuildPerspectiveState(&bdb, &sA, &sim, 0u, POKE_AI_GIMMICK_ALL, &outSt);
        if (outSt.party[0][0].choicedMove != 53u || (outSt.party[0][0].status1 & POKE_SIM_STATUS1_SLEEP_MASK) != 5u) {
            fprintf(stderr, "I5A: self state altered choice=%u st=0x%x\n", outSt.party[0][0].choicedMove, outSt.party[0][0].status1);
            rc = 51;
        } else if (outSt.party[1][0].choicedMove != 0u || (outSt.party[1][0].status1 & POKE_SIM_STATUS1_SLEEP_MASK) != 1u) {
            fprintf(stderr, "I5B: opp leak choice=%u st=0x%x\n", outSt.party[1][0].choicedMove, outSt.party[1][0].status1);
            rc = 52;
        } else {
            /* Non-sleep status must remain exact. */
            sim.party[1][0].status1 = POKE_SIM_STATUS1_POISON;
            CliBuildPerspectiveState(&bdb, &sA, &sim, 0u, POKE_AI_GIMMICK_ALL, &outSt);
            if (outSt.party[1][0].status1 != POKE_SIM_STATUS1_POISON) {
                fprintf(stderr, "I5C: opp poison corrupted st=0x%x\n", outSt.party[1][0].status1);
                rc = 53;
            }
        }
    }
    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return rc;
}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "fix_r1_reg.c"
            bpath = Path(td) / "fix_r1_reg"
            cpath.write_text(fix_r1_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    f"-I{mgba_root / 'tools' / 'poketopia_assets'}",
                    str(cpath),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                for label in ("i1_zmove_tera", "i2_unexecuted_move", "i2_phazed_unexecuted_move", "i3_stellar_tera", "i4_switch_in_effects", "i5_fair_play_leak"):
                    check(f"fix_r1_{label}", False, f"compile failed: {comp.stderr.splitlines()[0] if comp.stderr else comp.returncode}")
            else:
                for label in ("i1_zmove_tera", "i2_unexecuted_move", "i2_phazed_unexecuted_move", "i3_stellar_tera", "i4_switch_in_effects", "i5_fair_play_leak"):
                    prefix = "fix_r2_" if label == "i2_phazed_unexecuted_move" else ("final_fix_" if label == "i5_fair_play_leak" else "fix_r1_")
                    run = subprocess.run([str(bpath), label, str(assets_dir)], text=True, capture_output=True, timeout=15, check=False)
                    check(f"{prefix}{label}", run.returncode == 0, run.stderr.strip())
    except Exception as exc:
        check("fix_r1_c_harness", False, str(exc))

    # I5: Cross-generation stagnation must use baseline-relative margin (best - baseline).
    with tempfile.TemporaryDirectory() as td:
        orig_eval = ga.evaluate_population
        try:
            def make_fake_eval(seq: list[tuple[float, float]]):
                call_idx = {"n": 0}
                def _fake_eval(**kwargs):
                    gen_i = call_idx["n"]
                    call_idx["n"] += 1
                    best_f, base_f = seq[gen_i]
                    pop = kwargs["population"]
                    eval_recs = []
                    vs_base = []
                    for idx in range(len(pop)):
                        fit = best_f if idx == 1 else base_f
                        rec = {
                            "matches": 4, "winsA": 2, "winsB": 2, "draws": 0,
                            "winRateA": 0.6 if idx == 1 else 0.5, "avgKoDiffA": 0.0,
                            "avgTurns": 8.0, "avgSwitchesA": 0.5, "excessSwitchRateA": 0.0,
                            "timeoutOrLoopRateA": 0.0, "maxTurnMsA": 1, "elapsedTotalMs": 1,
                            "fitness": fit,
                        }
                        eval_recs.append(rec)
                        vs_base.append(dict(rec))
                    return eval_recs, vs_base, dict(eval_recs[0])
                return _fake_eval

            # Case A: raw fitness drops -25 due to harder seed/roster, but margin improves +20 -> +23.
            ga.evaluate_population = make_fake_eval([(60.0, 40.0), (35.0, 12.0)])
            out_a = Path(td) / "i5_shift"
            ns_a = argparse.Namespace(
                format="singles", generations=2, population=4, matches_per_eval=4,
                seed=42, time_budget_ms=10, max_turns=30, assets=assets_dir,
                out_dir=out_a, workers=1, cli=cli_bin, dry_run_smoke=False,
            )
            ga.run_ga(ns_a)
            sum_a = json.loads((out_a / "singles_summary.json").read_text(encoding="utf-8"))
            shift_ok = (
                sum_a.get("stagnant_generations") == 0
                and sum_a.get("best_generation") == 1
                and abs(float(sum_a.get("best_margin_vs_baseline", -999.0)) - 23.0) < 1e-4
                and sum_a.get("early_stopped") is False
            )
            check("fix_r1_i5_margin_ignores_seed_shift", shift_ok, f"summary={sum_a}")

            # Case B: margin improves by < 0.5 for 3 consecutive generations -> early stops at gen 3 (4 gens completed).
            ga.evaluate_population = make_fake_eval([(60.0, 40.0), (50.2, 30.0), (45.4, 25.0), (40.1, 20.0), (90.0, 10.0)])
            out_b = Path(td) / "i5_stop"
            ns_b = argparse.Namespace(
                format="singles", generations=5, population=4, matches_per_eval=4,
                seed=42, time_budget_ms=10, max_turns=30, assets=assets_dir,
                out_dir=out_b, workers=1, cli=cli_bin, dry_run_smoke=False,
            )
            ga.run_ga(ns_b)
            sum_b = json.loads((out_b / "singles_summary.json").read_text(encoding="utf-8"))
            stop_ok = (
                sum_b.get("early_stopped") is True
                and sum_b.get("generations_completed") == 4
                and sum_b.get("stagnant_generations") == 3
            )
            check("fix_r1_i5_margin_triggers_early_stop", stop_ok, f"summary={sum_b}")
        finally:
            ga.evaluate_population = orig_eval

    # --- Phase 2 Task 7: Mode-Aware Self-Play, Greedy Policy & Regularized GA v2 ---

    # 1. Mode-aware --self-play for Passive (0x60), Balance (0x5F), and Full (0x7F).
    for mode_hex, mode_int, label in (("0x60", 0x60, "passive"), ("0x5F", 0x5F, "balance"), ("0x7F", 0x7F, "full")):
        cmd_m = [
            str(cli_bin),
            "--self-play",
            "--assets", str(assets_dir),
            "--format", "1",
            "--mode-mask", mode_hex,
            "--weights-a", str(weights_doubles),
            "--weights-b", str(weights_doubles),
            "--matches", "4",
            "--seed", "88",
            "--time-budget-ms", "15",
            "--max-turns", "60",
        ]
        rm = subprocess.run(cmd_m, text=True, capture_output=True, timeout=60, check=False)
        if rm.returncode != 0:
            check(f"p2_t7_self_play_mode_{label}", False, f"rc={rm.returncode} err={rm.stderr.strip()}")
        else:
            dm = json.loads(rm.stdout.strip().splitlines()[-1])
            want_passive = (mode_int & 0x20) != 0
            passive_cnt = int(dm.get("passiveMonAssignments", 0))
            ok_m = (
                dm.get("ok") is True
                and dm.get("modeMask") == mode_int
                and dm.get("opponentPolicy") == "search"
                and (dm["winsA"] + dm["winsB"] + dm["draws"]) == 4
                and float(dm.get("timeoutOrLoopRateA", 1.0)) == 0.0
                and (passive_cnt > 0 if want_passive else passive_cnt == 0)
            )
            check(
                f"p2_t7_self_play_mode_{label}",
                ok_m,
                f"mask={dm.get('modeMask')} policy={dm.get('opponentPolicy')} passives={passive_cnt} to={dm.get('timeoutOrLoopRateA')}",
            )

    # 2. Offensive greedy opponent policy determinism, schema, and clean play.
    for fmt_int, fmt_name, wpath in ((0, "singles", weights_singles), (1, "doubles", weights_doubles)):
        cmd_g = [
            str(cli_bin),
            "--self-play",
            "--assets", str(assets_dir),
            "--format", str(fmt_int),
            "--mode-mask", "0x40",
            "--opponent-policy", "greedy",
            "--weights-a", str(wpath),
            "--weights-b", str(wpath),
            "--matches", "4",
            "--seed", "77",
            "--time-budget-ms", "15",
            "--max-turns", "40",
        ]
        rg1 = subprocess.run(cmd_g, text=True, capture_output=True, timeout=60, check=False)
        rg2 = subprocess.run(cmd_g, text=True, capture_output=True, timeout=60, check=False)
        if rg1.returncode != 0 or rg2.returncode != 0:
            check(f"p2_t7_greedy_{fmt_name}", False, f"rc={rg1.returncode}/{rg2.returncode} err={rg1.stderr.strip()}")
        else:
            dg1 = json.loads(rg1.stdout.strip().splitlines()[-1])
            dg2 = json.loads(rg2.stdout.strip().splitlines()[-1])
            ok_g = (
                dg1.get("ok") is True
                and dg1.get("opponentPolicy") == "greedy"
                and dg1.get("modeMask") == 0x40
                and (dg1["winsA"] + dg1["winsB"] + dg1["draws"]) == 4
                and dg1["winsA"] == dg2["winsA"]
                and dg1["winsB"] == dg2["winsB"]
                and dg1["draws"] == dg2["draws"]
                and dg1["avgKoDiffA"] == dg2["avgKoDiffA"]
                and dg1["avgTurns"] == dg2["avgTurns"]
                and float(dg1.get("timeoutOrLoopRateA", 1.0)) == 0.0
                and float(dg1.get("excessSwitchRateA", 1.0)) <= 0.5
            )
            check(
                f"p2_t7_greedy_{fmt_name}",
                ok_g,
                f"W/L/D={dg1['winsA']}/{dg1['winsB']}/{dg1['draws']} ko={dg1['avgKoDiffA']} ex_sw={dg1['excessSwitchRateA']}",
            )

    # 3. Direct C11 fair-play passive belief, switch-in passive reveal, and greedy targeting checks.
    p2_t7_c_src = r"""
#define _POSIX_C_SOURCE 200809L
#define POKE_BATTLE_CLI_UNIT_TEST 1
#include "poketopia_battle_cli.c"
#include <stdio.h>
#include <stdlib.h>

static void InitMon(struct PoketopiaSimMon* m, uint16_t sp, uint16_t ab, uint16_t passive,
    uint16_t item, uint16_t m0, uint16_t m1, uint16_t hp, uint16_t maxHp, uint16_t spe,
    uint8_t t1, uint8_t t2) {
    memset(m, 0, sizeof(*m));
    m->species = sp; m->baseSpecies = sp; m->ability = ab; m->passiveAbility = passive; m->item = item;
    m->moves[0] = m0; m->moves[1] = m1;
    m->pp[0] = m0 ? 10u : 0u; m->pp[1] = m1 ? 10u : 0u;
    m->level = 50u; m->curHp = hp; m->maxHp = maxHp; m->baseMaxHp = maxHp;
    m->stats[0] = 120u; m->stats[1] = 100u; m->stats[2] = 120u; m->stats[3] = 100u; m->stats[4] = spe;
    m->type1 = t1; m->type2 = t2; m->baseType1 = t1; m->baseType2 = t2;
    m->teraType = t1; m->dynamaxLevel = 10u;
    m->fainted = (hp == 0u) ? 1u : 0u;
}

static void InitSessPairMode(const struct PoketopiaAiBattleDatabase* bdb,
    const struct PoketopiaSimState* sim, uint8_t format, uint8_t modeMask,
    struct PoketopiaAiBattleSession* sessA, struct PoketopiaAiBattleSession* sessB) {
    struct PoketopiaAiBattleInitReq ra, rb;
    memset(&ra, 0, sizeof(ra)); memset(&rb, 0, sizeof(rb));
    ra.format = format; ra.actingSide = 0u; ra.balanceModeMask = modeMask;
    rb.format = format; rb.actingSide = 1u; rb.balanceModeMask = modeMask;
    ra.allowedGimmickMask = POKE_AI_GIMMICK_ALL; ra.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    rb.allowedGimmickMask = POKE_AI_GIMMICK_ALL; rb.poolId = POKE_AIB_POOL_ID_UNKNOWN;
    ra.oppCount = sim->partyCount[1]; ra.selfCount = sim->partyCount[0];
    rb.oppCount = sim->partyCount[0]; rb.selfCount = sim->partyCount[1];
    for (uint8_t i = 0; i < sim->partyCount[1]; ++i) {
        ra.oppSpecies[i] = sim->party[1][i].species; ra.oppLevel[i] = 50u;
        ra.oppType1[i] = sim->party[1][i].type1; ra.oppType2[i] = sim->party[1][i].type2;
        ra.oppRevealPolicy[i] = POKE_AI_POLICY_PUBLIC;
    }
    for (uint8_t i = 0; i < sim->partyCount[0]; ++i) {
        rb.oppSpecies[i] = sim->party[0][i].species; rb.oppLevel[i] = 50u;
        rb.oppType1[i] = sim->party[0][i].type1; rb.oppType2[i] = sim->party[0][i].type2;
        rb.oppRevealPolicy[i] = POKE_AI_POLICY_PUBLIC;
    }
    PoketopiaAiBattleSessionInit(sessA, bdb, &ra);
    PoketopiaAiBattleSessionInit(sessB, bdb, &rb);
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    struct PoketopiaAiDatabase baseDb;
    if (!PoketopiaAiDbInit(&baseDb, argv[1], true)) return 3;
    struct PoketopiaAiBattleDatabase bdb;
    if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, argv[1])) return 4;

    int rc = 0;
    /* A: Fair-play passive belief must NOT leak real->passiveAbility when unrevealed & prior==0. */
    {
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_SINGLES; sim.balanceModeMask = POKE_AI_BALANCE_MASK_PASSIVE | POKE_AI_BALANCE_MASK_CHAMPIONS;
        sim.partyCount[0] = 1u; sim.partyCount[1] = 1u;
        InitMon(&sim.party[0][0], 485u, 18u, 0u, 0u, 53u, 430u, 200u, 200u, 100u, 11u, 9u);
        InitMon(&sim.party[1][0], 727u, 66u, 22u, 0u, 394u, 282u, 200u, 200u, 90u, 11u, 18u);
        sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
        struct PoketopiaAiBattleSession sA, sB;
        InitSessPairMode(&bdb, &sim, POKE_AI_FORMAT_SINGLES, sim.balanceModeMask, &sA, &sB);
        sA.opp[0].revealedPassiveAbility = 0u;
        sA.opp[0].passivePriorPermille = 0u;
        struct PoketopiaSimState view;
        CliBuildPerspectiveState(&bdb, &sA, &sim, 0u, POKE_AI_GIMMICK_ALL, &view);
        if (view.party[1][0].passiveAbility != 0u) {
            fprintf(stderr, "passive leaked with prior=0: got=%u\n", view.party[1][0].passiveAbility);
            rc = 11;
        }
        /* Revealed passive takes precedence (when distinct from ability) and dup-suppresses against dst->ability. */
        sA.opp[0].revealedAbility = 66u;
        sA.opp[0].revealedPassiveAbility = 22u;
        CliBuildPerspectiveState(&bdb, &sA, &sim, 0u, POKE_AI_GIMMICK_ALL, &view);
        if (view.party[1][0].passiveAbility != 22u) {
            fprintf(stderr, "revealed passive missing: got=%u (ab=%u)\n", view.party[1][0].passiveAbility, view.party[1][0].ability);
            rc = 12;
        }
        sA.opp[0].revealedAbility = 22u;
        CliBuildPerspectiveState(&bdb, &sA, &sim, 0u, POKE_AI_GIMMICK_ALL, &view);
        if (view.party[1][0].passiveAbility != 0u) {
            fprintf(stderr, "dup passive not suppressed: got=%u\n", view.party[1][0].passiveAbility);
            rc = 13;
        }
    }
    /* B: Switch-in passive Intimidate emits POKE_AIB_EVT_ABILITY_REVEALED with POKE_AIB_EVT_FLAG_PASSIVE. */
    if (rc == 0) {
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_SINGLES; sim.balanceModeMask = POKE_AI_BALANCE_MASK_PASSIVE | POKE_AI_BALANCE_MASK_CHAMPIONS;
        sim.partyCount[0] = 1u; sim.partyCount[1] = 1u;
        InitMon(&sim.party[0][0], 485u, 18u, 22u, 0u, 53u, 430u, 200u, 200u, 100u, 11u, 9u); /* passive Intimidate */
        InitMon(&sim.party[1][0], 727u, 66u, 2u, 0u, 394u, 282u, 200u, 200u, 90u, 11u, 18u);  /* passive Drizzle */
        sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
        struct PoketopiaAiBattleSession sA, sB;
        InitSessPairMode(&bdb, &sim, POKE_AI_FORMAT_SINGLES, sim.balanceModeMask, &sA, &sB);
        uint32_t seq = 1u;
        CliApplyLeadSwitchIns(&bdb, &sim, &sA, &sB, &seq);
        if (sB.opp[0].revealedPassiveAbility != 22u || sA.opp[0].revealedPassiveAbility != 2u
                || sB.opp[0].revealedAbility != 0u || sA.opp[0].revealedAbility != 0u
                || sim.weather != POKE_SIM_WEATHER_RAIN || sim.party[1][0].statStages[0] != -1) {
            fprintf(stderr, "passive lead reveal failed revB=(%u,%u) revA=(%u,%u) wx=%u stg=%d\n",
                sB.opp[0].revealedAbility, sB.opp[0].revealedPassiveAbility,
                sA.opp[0].revealedAbility, sA.opp[0].revealedPassiveAbility,
                sim.weather, (int)sim.party[1][0].statStages[0]);
            rc = 14;
        }
    }
    /* C: Greedy policy picks super-effective move, never targets own ally, respects Choice lock.
     * Also verify passive Neutralizing Gas suppresses passive Intimidate reveal, and greedy post-KO switch. */
    if (rc == 0 && bdb.simAbilities.neutralizingGas != 0u) {
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_SINGLES; sim.balanceModeMask = POKE_AI_BALANCE_MASK_PASSIVE | POKE_AI_BALANCE_MASK_CHAMPIONS;
        sim.partyCount[0] = 1u; sim.partyCount[1] = 1u;
        InitMon(&sim.party[0][0], 110u, bdb.simAbilities.neutralizingGas, 0u, 0u, 53u, 182u, 200u, 200u, 150u, 8u, 8u);
        InitMon(&sim.party[1][0], 485u, 18u, 22u, 0u, 53u, 430u, 200u, 200u, 90u, 11u, 9u); /* passive Intimidate suppressed */
        sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
        struct PoketopiaAiBattleSession sA, sB;
        InitSessPairMode(&bdb, &sim, POKE_AI_FORMAT_SINGLES, sim.balanceModeMask, &sA, &sB);
        uint32_t seq = 1u;
        CliApplyLeadSwitchIns(&bdb, &sim, &sA, &sB, &seq);
        if (sB.opp[0].revealedAbility != bdb.simAbilities.neutralizingGas
                || sA.opp[0].revealedPassiveAbility != 0u
                || sim.party[0][0].statStages[0] != 0) {
            fprintf(stderr, "NG suppression failed revNG=%u revPass=%u stg=%d\n",
                sB.opp[0].revealedAbility, sA.opp[0].revealedPassiveAbility, (int)sim.party[0][0].statStages[0]);
            rc = 17;
        }
    }
    if (rc == 0) {
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_DOUBLES; sim.balanceModeMask = POKE_AI_BALANCE_MASK_CHAMPIONS;
        sim.partyCount[0] = 2u; sim.partyCount[1] = 3u;
        /* Side 1 Flank 0 has Tackle (33) and Flamethrower (53); Foe 0 is Grass/Steel (Ferrothorn 598) -> Flamethrower 4x! */
        InitMon(&sim.party[0][0], 598u, 160u, 0u, 0u, 438u, 360u, 150u, 150u, 20u, 13u, 9u);
        InitMon(&sim.party[0][1], 485u, 18u, 0u, 0u, 53u, 430u, 200u, 200u, 90u, 11u, 9u);
        InitMon(&sim.party[1][0], 6u, 66u, 0u, 0u, 33u, 53u, 200u, 200u, 120u, 11u, 3u);
        InitMon(&sim.party[1][1], 448u, 0u, 0u, 0u, 370u, 418u, 200u, 200u, 110u, 2u, 9u);
        InitMon(&sim.party[1][2], 260u, 0u, 0u, 0u, 89u, 57u, 200u, 200u, 60u, 12u, 5u);
        sim.activeIdx[0][0] = 0u; sim.activeIdx[0][1] = 1u;
        sim.activeIdx[1][0] = 0u; sim.activeIdx[1][1] = 1u;
        struct PoketopiaAiBattleSession sA, sB;
        InitSessPairMode(&bdb, &sim, POKE_AI_FORMAT_DOUBLES, sim.balanceModeMask, &sA, &sB);
        struct PoketopiaSimSlotAction acts[POKE_SIM_MAX_FLANKS];
        CliDecideGreedySideActions(&bdb, &sB, &sim, 1u, POKE_AI_GIMMICK_ALL, 0x3u, acts);
        if (acts[0].actionType != POKE_SIM_ACT_MOVE || acts[0].moveSlot != 1u
                || acts[0].targetSide != 0u || acts[0].targetFlank != 0u) {
            fprintf(stderr, "greedy choice wrong: act=%u mv=%u tgt=(%u,%u)\n",
                acts[0].actionType, acts[0].moveSlot, acts[0].targetSide, acts[0].targetFlank);
            rc = 15;
        }
        /* Choice-locked into slot 0 (Tackle) must obey Choice lock. */
        sim.party[1][0].choicedMove = 33u;
        CliDecideGreedySideActions(&bdb, &sB, &sim, 1u, POKE_AI_GIMMICK_ALL, 0x3u, acts);
        if (acts[0].moveSlot != 0u) {
            fprintf(stderr, "greedy ignored Choice lock: mv=%u\n", acts[0].moveSlot);
            rc = 16;
        }
        /* Greedy post-KO switch must pick the only healthy unoccupied bench slot (2). */
        uint8_t sw = CliDecideGreedySwitch(&bdb, &sB, &sim, 1u, POKE_AI_GIMMICK_ALL, 0x3u);
        if (sw != 2u) {
            fprintf(stderr, "greedy switch wrong: sw=%u\n", sw);
            rc = 18;
        }
    }
    /* D: Monotype foe defensive scoring in CliDecideGreedySwitch (Ghost 0x vs Poison 1x into monotype Normal). */
    if (rc == 0) {
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_SINGLES; sim.balanceModeMask = POKE_AI_BALANCE_MASK_CHAMPIONS;
        sim.partyCount[0] = 1u; sim.partyCount[1] = 3u;
        InitMon(&sim.party[0][0], 143u, 0u, 0u, 0u, 33u, 34u, 300u, 300u, 30u, 1u, 0u); /* monotype Normal (t2=0) */
        InitMon(&sim.party[1][0], 6u, 0u, 0u, 0u, 57u, 0u, 0u, 200u, 100u, 11u, 3u);    /* fainted active */
        InitMon(&sim.party[1][1], 89u, 0u, 0u, 0u, 57u, 0u, 200u, 200u, 80u, 4u, 0u);   /* Poison: takes 1x Normal */
        InitMon(&sim.party[1][2], 94u, 0u, 0u, 0u, 57u, 0u, 200u, 200u, 80u, 8u, 0u);   /* Ghost: immune (0x) Normal */
        sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
        struct PoketopiaAiBattleSession sA, sB;
        InitSessPairMode(&bdb, &sim, POKE_AI_FORMAT_SINGLES, sim.balanceModeMask, &sA, &sB);
        uint8_t sw = CliDecideGreedySwitch(&bdb, &sB, &sim, 1u, POKE_AI_GIMMICK_ALL, 0x1u);
        if (sw != 2u) {
            fprintf(stderr, "monotype foe greedy switch wrong: sw=%u (expected 2 Ghost immune)\n", sw);
            rc = 19;
        }
    }
    /* E: Fake Out +150 bonus must NOT inflate Tera/Z/Dynamax activation gate. */
    if (rc == 0) {
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_SINGLES; sim.balanceModeMask = POKE_AI_BALANCE_MASK_CHAMPIONS;
        sim.partyCount[0] = 1u; sim.partyCount[1] = 1u;
        InitMon(&sim.party[0][0], 143u, 17u, 0u, 0u, 33u, 0u, 400u, 400u, 30u, 1u, 0u);
        InitMon(&sim.party[1][0], 727u, 66u, 0u, 0u, 252u, 33u, 200u, 200u, 100u, 11u, 18u);
        sim.party[1][0].teraType = 11u; /* Tera Fire does NOT boost Normal Fake Out */
        sim.party[1][0].canGimmickMask = POKE_AIB_GIMMICK_TERA;
        sim.party[1][0].turnsOnField = 0u;
        sim.activeIdx[0][0] = 0u; sim.activeIdx[1][0] = 0u;
        struct PoketopiaAiBattleSession sA, sB;
        InitSessPairMode(&bdb, &sim, POKE_AI_FORMAT_SINGLES, sim.balanceModeMask, &sA, &sB);
        /* Reveal Immunity (17) so Layer 1 Thick Fat prior does not halve Flare Blitz in the Tera gain check. */
        sB.opp[0].revealedAbility = 17u;
        struct PoketopiaSimSlotAction acts[POKE_SIM_MAX_FLANKS];
        CliDecideGreedySideActions(&bdb, &sB, &sim, 1u, POKE_AI_GIMMICK_ALL, 0x1u, acts);
        if (acts[0].actionType != POKE_SIM_ACT_MOVE || acts[0].moveSlot != 0u
                || acts[0].gimmickReq != POKE_AIB_ROM_GIMMICK_NONE) {
            fprintf(stderr, "greedy burned gimmick on non-boosted Fake Out: mv=%u g=%u\n",
                acts[0].moveSlot, acts[0].gimmickReq);
            rc = 20;
        }
        /* Positive check: Tera Fire genuinely boosts physical STAB Flare Blitz (394u, 1.5x -> 2.0x = 133% >= 115%)
         * against Snorlax's lower Def (base 65 Def vs 110 SpD), beating Fake Out's +150 bonus legitimately. */
        sim.party[1][0].moves[1] = 394u; /* Flare Blitz */
        sim.party[1][0].pp[1] = 10u;
        CliDecideGreedySideActions(&bdb, &sB, &sim, 1u, POKE_AI_GIMMICK_ALL, 0x1u, acts);
        if (acts[0].moveSlot != 1u || acts[0].gimmickReq != POKE_AIB_ROM_GIMMICK_TERA) {
            fprintf(stderr, "greedy failed to Tera on genuine >=115%% gain: mv=%u g=%u\n",
                acts[0].moveSlot, acts[0].gimmickReq);
            rc = 21;
        }
    }
    /* F: FOES_AND_ALLY penalty must match between pass 1 (baseNonGimmickBest) and pass 2. */
    if (rc == 0) {
        struct PoketopiaSimState sim; memset(&sim, 0, sizeof(sim));
        sim.format = POKE_AI_FORMAT_DOUBLES; sim.balanceModeMask = POKE_AI_BALANCE_MASK_CHAMPIONS;
        sim.partyCount[0] = 2u; sim.partyCount[1] = 2u;
        /* Foes neutral to Fire and Ground; Ally 1 is fragile Fire/Steel (4x weak to EQ -> huge ally penalty). */
        InitMon(&sim.party[0][0], 143u, 0u, 0u, 0u, 33u, 0u, 400u, 400u, 30u, 1u, 0u);
        InitMon(&sim.party[0][1], 143u, 0u, 0u, 0u, 33u, 0u, 400u, 400u, 30u, 1u, 0u);
        InitMon(&sim.party[1][0], 485u, 18u, 0u, 0u, 89u, 394u, 200u, 200u, 100u, 11u, 9u); /* EQ + Flare Blitz */
        InitMon(&sim.party[1][1], 485u, 18u, 0u, 0u, 53u, 0u, 200u, 200u, 80u, 11u, 9u);   /* fragile ally 4x weak to EQ */
        sim.party[1][0].teraType = 11u;
        sim.party[1][0].canGimmickMask = POKE_AIB_GIMMICK_TERA;
        sim.activeIdx[0][0] = 0u; sim.activeIdx[0][1] = 1u;
        sim.activeIdx[1][0] = 0u; sim.activeIdx[1][1] = 1u;
        struct PoketopiaAiBattleSession sA, sB;
        InitSessPairMode(&bdb, &sim, POKE_AI_FORMAT_DOUBLES, sim.balanceModeMask, &sA, &sB);
        struct PoketopiaSimSlotAction acts[POKE_SIM_MAX_FLANKS];
        CliDecideGreedySideActions(&bdb, &sB, &sim, 1u, POKE_AI_GIMMICK_ALL, 0x3u, acts);
        if (acts[0].moveSlot != 1u || acts[0].gimmickReq != POKE_AIB_ROM_GIMMICK_TERA) {
            fprintf(stderr, "FOES_AND_ALLY pass mismatch blocked valid Tera: mv=%u g=%u\n",
                acts[0].moveSlot, acts[0].gimmickReq);
            rc = 22;
        }
    }
    PoketopiaAiBattleDbDeinit(&bdb);
    PoketopiaAiDbDeinit(&baseDb);
    return rc;
}
"""
    try:
        with tempfile.TemporaryDirectory() as td:
            cpath = Path(td) / "p2_t7_reg.c"
            bpath = Path(td) / "p2_t7_reg"
            cpath.write_text(p2_t7_c_src, encoding="utf-8")
            comp = subprocess.run(
                [
                    "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{mgba_root / 'include'}",
                    f"-I{mgba_root / 'tools' / 'poketopia_assets'}",
                    str(cpath),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_select.c"),
                    str(mgba_root / "src" / "gba" / "poketopia_ai_battle.c"),
                    "-o", str(bpath),
                ],
                text=True, capture_output=True, check=False,
            )
            if comp.returncode != 0:
                check("p2_t7_c_passive_and_greedy_unit", False, comp.stderr.splitlines()[0] if comp.stderr else str(comp.returncode))
            else:
                run = subprocess.run([str(bpath), str(assets_dir)], text=True, capture_output=True, timeout=15, check=False)
                check("p2_t7_c_passive_and_greedy_unit", run.returncode == 0, run.stderr.strip())
    except Exception as exc:
        check("p2_t7_c_passive_and_greedy_unit", False, str(exc))

    # 4. GA v2 L2 regularization, SINGLES_FROZEN_KEYS, and build_roster even-paired splits.
    base_s = ga.load_weights_tsv(weights_singles)
    base_d = ga.load_weights_tsv(weights_doubles)
    same_stats = {"winRateA": 0.5, "avgKoDiffA": 0.0, "avgTurns": 10.0, "excessSwitchRateA": 0.0, "timeoutOrLoopRateA": 0.0}
    drifted_s = dict(base_s)
    drifted_s["ko_value"] = 1800
    drifted_s["burn_physical_bonus"] = 350
    try:
        fit_base_l2 = ga.compute_fitness(same_stats, weights=base_s, baseline=base_s, l2_lambda=6.0)
        fit_drift_l2 = ga.compute_fitness(same_stats, weights=drifted_s, baseline=base_s, l2_lambda=6.0)
        check("p2_t7_ga_l2_penalizes_drift", fit_drift_l2 < fit_base_l2, f"base={fit_base_l2:.4f} drift={fit_drift_l2:.4f}")
    except TypeError as exc:
        check("p2_t7_ga_l2_penalizes_drift", False, str(exc))

    import random
    import os
    frozen_keys = getattr(ga, "SINGLES_FROZEN_KEYS", ())
    expected_frozen = {"fakeout_respect_weight", "redirect_support_bonus", "partner_combo_bonus"}
    rng_f = random.Random(123)
    try:
        s_frozen_ok = set(frozen_keys) == expected_frozen
        for _ in range(20):
            p1 = ga.perturb_weights(base_s, rng_f, 0.25, frozen_keys=frozen_keys)
            p2 = ga.perturb_weights(base_s, rng_f, 0.25, frozen_keys=frozen_keys)
            ch = ga.crossover_and_mutate(p1, p2, rng_f, 0.25, frozen_keys=frozen_keys, baseline=base_s)
            if any(p1[k] != base_s[k] or ch[k] != base_s[k] for k in expected_frozen):
                s_frozen_ok = False
                break
        doubles_mutated = any(
            ga.perturb_weights(base_d, rng_f, 0.25)[k] != base_d[k]
            for _ in range(20)
            for k in expected_frozen
        )
        check("p2_t7_ga_singles_frozen_keys", s_frozen_ok and doubles_mutated, f"frozen={frozen_keys} d_mut={doubles_mutated}")
    except TypeError as exc:
        check("p2_t7_ga_singles_frozen_keys", False, str(exc))

    try:
        roster_ok = True
        detail_parts = []
        for total in (4, 6, 12, 24):
            r_no_e = ga.build_roster(base_s, None, total, greedy_fraction=0.35)
            r_with_e = ga.build_roster(base_s, drifted_s, total, greedy_fraction=0.35)
            for tag, r in ((f"noE{total}", r_no_e), (f"E{total}", r_with_e)):
                counts = [slot[2] for slot in r]
                policies = [slot[3] for slot in r]
                if sum(counts) != total or any(c < 2 or (c % 2 != 0) for c in counts) or "greedy" not in policies or "search" not in policies:
                    roster_ok = False
                    detail_parts.append(f"{tag}={[(x[0], x[2], x[3]) for x in r]}")
        check("p2_t7_ga_roster_even_paired_mixed", roster_ok, "; ".join(detail_parts) or "all even & paired")
    except (TypeError, IndexError, ValueError) as exc:
        check("p2_t7_ga_roster_even_paired_mixed", False, str(exc))

    # 5. Small GA v2 smoke runs for passive (Singles & Doubles) and full (Doubles) + val seed check.
    with tempfile.TemporaryDirectory() as td:
        for fmt_name, profile in (("singles", "passive"), ("doubles", "passive"), ("doubles", "full")):
            out_p2 = Path(td) / f"{fmt_name}_{profile}"
            cmd_p2 = [
                sys.executable, str(ga_script),
                "--format", fmt_name,
                "--profile", profile,
                "--generations", "2",
                "--population", "6",
                "--matches-per-eval", "12",
                "--greedy-fraction", "0.35",
                "--l2-lambda", "6.0",
                "--seed", "42",
                "--time-budget-ms", "10",
                "--max-turns", "30",
                "--val-seed", "999",
                "--val-matches", "4",
                "--assets", str(assets_dir),
                "--out-dir", str(out_p2),
                "--cli", str(cli_bin),
            ]
            rp2 = subprocess.run(cmd_p2, text=True, capture_output=True, timeout=180, check=False)
            best_tsv = out_p2 / f"best_weights_{fmt_name}_{profile}.tsv"
            sum_json = out_p2 / f"{fmt_name}_{profile}_summary.json"
            ok_files = rp2.returncode == 0 and best_tsv.is_file() and sum_json.is_file()
            if not ok_files:
                check(f"p2_t7_ga_smoke_{fmt_name}_{profile}", False, rp2.stderr.strip() or rp2.stdout.strip())
                continue
            dump = subprocess.run([str(cli_bin), "--weights-dump", str(best_tsv)], text=True, capture_output=True, timeout=10, check=False)
            loaded = json.loads(dump.stdout) if dump.returncode == 0 else {}
            sdata = json.loads(sum_json.read_text(encoding="utf-8"))
            want_mask = {"passive": 0x60, "full": 0x7F}[profile]
            frozen_ok = True
            if fmt_name == "singles":
                frozen_ok = all(loaded.get(k) == base_s[k] for k in expected_frozen)
            ok_s = (
                dump.returncode == 0
                and len(loaded) == 38
                and frozen_ok
                and sdata.get("profile") == profile
                and sdata.get("mode_mask") == want_mask
                and sdata.get("generations_completed") == 2
                and "best_greedy_win_rate" in sdata
                and isinstance(sdata.get("validation"), dict)
                and sdata["validation"].get("val_seed") == 999
                and sdata["validation"].get("val_matches") == 4
            )
            check(
                f"p2_t7_ga_smoke_{fmt_name}_{profile}",
                ok_s,
                f"mask={sdata.get('mode_mask')} greedy_wr={sdata.get('best_greedy_win_rate')} frozen_ok={frozen_ok}",
            )

    # 6. Stale CLI binary mtime rebuild check (M6).
    with tempfile.TemporaryDirectory() as td:
        stale_cli = Path(td) / "poketopia_battle_cli"
        stale_cli.write_bytes(b"stale")
        os.utime(stale_cli, (1_000_000, 1_000_000))
        rebuilt = ga.ensure_battle_cli(mgba_root, stale_cli)
        check(
            "p2_t7_ga_stale_cli_rebuild",
            rebuilt.is_file() and rebuilt.stat().st_size > 1024 and rebuilt.read_bytes() != b"stale",
            f"size={rebuilt.stat().st_size if rebuilt.is_file() else 0}",
        )

    print(f"SUMMARY: {passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


def verify_rom_eval(repo_root: Path, emerald_root: Path, assets_dir: Path) -> int:
    """Verify real-ROM promotion gates, --promote safety, and 2-match ROM smoke."""
    import os
    import stat
    import sys

    sys.path.insert(0, str(repo_root / "tools" / "poketopia_assets"))
    import eval_battle_ai_rom as rom_eval  # type: ignore[import-not-found]
    import train_battle_ai_ga as ga  # type: ignore[import-not-found]

    def _base_summary(**overrides: object) -> dict[str, object]:
        d: dict[str, object] = {
            "format": "singles",
            "matchCount": 20,
            "completedMatches": 20,
            "npcWins": 12,
            "npcWinRate": 0.60,
            "avgNpcKoDiff": 0.50,
            "avgTurns": 10.0,
            "excessSwitchRate": 0.05,
            "maxHptlElapsedMs": 2500,
            "totalHptlThinks": 180,
            "totalHptlTimeouts": 0,
            "totalHptlErrors": 0,
            "totalHptlFallbacks": 0,
            "crashesOrHangs": 0,
            "vanillaMaskOk": True,
            "timerVerified": True,
        }
        d.update(overrides)
        return d

    # Gate 1/2/3 unit matrix.
    base = _base_summary()
    ok, reasons, gates = rom_eval.evaluate_promotion_gates(base, _base_summary(npcWinRate=0.65, avgNpcKoDiff=0.80))
    if not ok or reasons or not all(gates.values()):
        print(f"FAIL: expected promotion gate pass, got ok={ok} reasons={reasons} gates={gates}")
        return 1

    # Boundary: maxHptlElapsedMs == 55000 is allowed (<= 55000 and < 60000); 55001 / 60000 rejected.
    ok_b, reasons_b, _ = rom_eval.evaluate_promotion_gates(base, _base_summary(maxHptlElapsedMs=55000))
    if not ok_b:
        print(f"FAIL: expected maxHptlElapsedMs=55000 to pass, got reasons={reasons_b}")
        return 1

    # Boundary: excessSwitchRate == baseline + 0.05 passes; + 0.06 fails.
    ok_sw, reasons_sw, _ = rom_eval.evaluate_promotion_gates(base, _base_summary(excessSwitchRate=0.10))
    if not ok_sw:
        print(f"FAIL: expected excessSwitchRate=base+0.05 to pass, got reasons={reasons_sw}")
        return 1

    # verify_timer=False bypasses timerVerified check.
    ok_nt, reasons_nt, _ = rom_eval.evaluate_promotion_gates(
        base, _base_summary(timerVerified=False), verify_timer=False
    )
    if not ok_nt:
        print(f"FAIL: expected verify_timer=False to bypass timer check, got reasons={reasons_nt}")
        return 1

    def _drop_key(d: dict[str, object], key: str) -> dict[str, object]:
        out = dict(d)
        out.pop(key, None)
        return out

    reject_cases = [
        ("crash", _base_summary(crashesOrHangs=1), "gate1_runtime_ok"),
        ("incomplete", _base_summary(completedMatches=19), "gate1_runtime_ok"),
        ("hptl_error", _base_summary(totalHptlErrors=1), "gate1_runtime_ok"),
        ("zero_thinks", _base_summary(totalHptlThinks=0), "gate1_runtime_ok"),
        ("bad_vanilla_mask", _base_summary(vanillaMaskOk=False), "gate1_runtime_ok"),
        ("timer_unverified", _base_summary(timerVerified=False), "gate1_runtime_ok"),
        ("elapsed_over_55s", _base_summary(maxHptlElapsedMs=55001), "gate2_time_budget_ok"),
        ("elapsed_60s", _base_summary(maxHptlElapsedMs=60000), "gate2_time_budget_ok"),
        ("elapsed_negative", _base_summary(maxHptlElapsedMs=-1), "gate2_time_budget_ok"),
        ("timeout_nonzero", _base_summary(totalHptlTimeouts=1), "gate2_time_budget_ok"),
        ("lower_win_rate", _base_summary(npcWinRate=0.55), "gate3_perf_ok"),
        ("tied_wr_worse_ko", _base_summary(npcWinRate=0.60, avgNpcKoDiff=0.40), "gate3_perf_ok"),
        ("excess_switch_reg", _base_summary(excessSwitchRate=0.11), "gate3_perf_ok"),
        ("missing_hptl_errors", _drop_key(base, "totalHptlErrors"), "gate1_runtime_ok"),
        ("missing_hptl_timeouts", _drop_key(base, "totalHptlTimeouts"), "gate2_time_budget_ok"),
        ("missing_max_elapsed", _drop_key(base, "maxHptlElapsedMs"), "gate2_time_budget_ok"),
        ("missing_crashes", _drop_key(base, "crashesOrHangs"), "gate1_runtime_ok"),
        ("missing_timer_verified", _drop_key(base, "timerVerified"), "gate1_runtime_ok"),
        ("bool_as_int_errors", _base_summary(totalHptlErrors=False), "gate1_runtime_ok"),
        ("nan_win_rate", _base_summary(npcWinRate=float("nan")), "gate3_perf_ok"),
    ]
    for name, cand, expected_gate in reject_cases:
        ok_c, reasons_c, gates_c = rom_eval.evaluate_promotion_gates(base, cand, verify_timer=True)
        if ok_c or gates_c[expected_gate] or not reasons_c:
            print(f"FAIL: gate case {name!r} should reject via {expected_gate}, got ok={ok_c} gates={gates_c} reasons={reasons_c}")
            return 1

    ok_bm, reasons_bm, gates_bm = rom_eval.evaluate_promotion_gates(_drop_key(base, "npcWinRate"), base, verify_timer=True)
    if ok_bm or gates_bm["gate3_perf_ok"] or not reasons_bm:
        print(f"FAIL: missing baseline npcWinRate should fail closed, got ok={ok_bm} gates={gates_bm} reasons={reasons_bm}")
        return 1

    # P4: run_rom_eval must reject unexpected multi-line stdout.
    orig_subproc_run = rom_eval.subprocess.run
    try:
        rom_eval.subprocess.run = lambda *a, **kw: subprocess.CompletedProcess(
            a[0], 0, stdout='{"ok": true}\n{"extra": true}\n', stderr=""
        )
        multi_failed = False
        try:
            rom_eval.run_rom_eval(
                eval_bin=Path("dummy"), rom_path=Path("dummy.gba"), save_path=None,
                assets_dir=assets_dir, fmt="singles", matches=1, seed=1,
                weights_singles=None, weights_doubles=None, verify_timer=False,
                max_frames_per_match=100,
            )
        except RuntimeError:
            multi_failed = True
        if not multi_failed:
            print("FAIL: run_rom_eval accepted multiple stdout JSON lines")
            return 1
    finally:
        rom_eval.subprocess.run = orig_subproc_run

    # End-to-end --promote refusal and success checks using a temp stub evaluator.
    with tempfile.TemporaryDirectory(prefix="poketopia_rom_eval_test_") as td:
        td_path = Path(td)
        src_assets = td_path / "src_assets"
        bld_assets = td_path / "bld_assets"
        cand_dir = td_path / "cand"
        src_assets.mkdir()
        bld_assets.mkdir()
        cand_dir.mkdir()
        fake_rom = td_path / "dummy.gba"
        fake_rom.write_bytes(b"ROM")

        base_s_text = (repo_root / "tools" / "poketopia_assets" / "battle_weights_singles.tsv").read_text(encoding="utf-8")
        base_d_text = (repo_root / "tools" / "poketopia_assets" / "battle_weights_doubles.tsv").read_text(encoding="utf-8")
        (src_assets / "battle_weights_singles.tsv").write_text(base_s_text, encoding="utf-8")
        (src_assets / "battle_weights_doubles.tsv").write_text(base_d_text, encoding="utf-8")
        (bld_assets / "battle_weights_singles.tsv").write_text(base_s_text, encoding="utf-8")
        (bld_assets / "battle_weights_doubles.tsv").write_text(base_d_text, encoding="utf-8")

        base_sw = ga.load_weights_tsv(src_assets / "battle_weights_singles.tsv")
        cand_sw = dict(base_sw)
        cand_sw["ko_value"] = min(2000, cand_sw["ko_value"] + 25)
        cand_s_path = cand_dir / "best_singles.tsv"
        ga.write_weights_tsv(cand_s_path, cand_sw, "singles", 1, 100.0, 42)
        cand_s_text = cand_s_path.read_text(encoding="utf-8")

        stub_bin = td_path / "stub_rom_eval.py"
        stub_bin.write_text(
            "#!/usr/bin/env python3\n"
            "import json, os, sys\n"
            "args = sys.argv[1:]\n"
            "fmt = args[args.index('--format') + 1]\n"
            "ws = args[args.index('--weights-singles') + 1] if '--weights-singles' in args else ''\n"
            "mode = os.environ.get('STUB_MODE', 'pass')\n"
            "is_cand = 'best_singles' in ws\n"
            "wr = 0.70 if (is_cand and mode == 'pass') else (0.40 if is_cand else 0.60)\n"
            "print(json.dumps({\n"
            "  'format': fmt, 'matchCount': 2, 'completedMatches': 2,\n"
            "  'npcWins': int(round(wr * 2)), 'npcWinRate': wr, 'avgNpcKoDiff': 0.5,\n"
            "  'avgTurns': 8.0, 'excessSwitchRate': 0.0, 'maxHptlElapsedMs': 1500,\n"
            "  'totalHptlThinks': 16, 'totalHptlTimeouts': 0, 'totalHptlErrors': 0,\n"
            "  'totalHptlFallbacks': 0, 'crashesOrHangs': 0,\n"
            "  'vanillaMaskOk': True, 'timerVerified': True, 'matches': []\n"
            "}))\n",
            encoding="utf-8",
        )
        stub_bin.chmod(stub_bin.stat().st_mode | stat.S_IEXEC)

        # Fail mode: must exit non-zero and NOT touch source/build TSVs.
        env_fail = dict(os.environ, STUB_MODE="fail")
        proc_fail = subprocess.run(
            [
                sys.executable,
                str(repo_root / "tools" / "poketopia_assets" / "eval_battle_ai_rom.py"),
                "--rom", str(fake_rom),
                "--assets", str(bld_assets),
                "--source-assets", str(src_assets),
                "--baseline-singles", str(src_assets / "battle_weights_singles.tsv"),
                "--candidate-singles", str(cand_s_path),
                "--format", "singles",
                "--matches", "2",
                "--eval-bin", str(stub_bin),
                "--report-out", str(td_path / "fail_report.json"),
                "--promote",
            ],
            env=env_fail,
            text=True,
            capture_output=True,
            check=False,
        )
        if proc_fail.returncode == 0:
            print("FAIL: --promote must exit non-zero when a gate fails")
            return 1
        if (src_assets / "battle_weights_singles.tsv").read_text(encoding="utf-8") != base_s_text:
            print("FAIL: --promote mutated source singles TSV on gate failure")
            return 1
        if (bld_assets / "battle_weights_singles.tsv").read_text(encoding="utf-8") != base_s_text:
            print("FAIL: --promote mutated build singles TSV on gate failure")
            return 1

        # Pass mode: must exit 0 and atomically update both source and build TSVs.
        env_pass = dict(os.environ, STUB_MODE="pass")
        proc_pass = subprocess.run(
            [
                sys.executable,
                str(repo_root / "tools" / "poketopia_assets" / "eval_battle_ai_rom.py"),
                "--rom", str(fake_rom),
                "--assets", str(bld_assets),
                "--source-assets", str(src_assets),
                "--baseline-singles", str(src_assets / "battle_weights_singles.tsv"),
                "--candidate-singles", str(cand_s_path),
                "--format", "singles",
                "--matches", "2",
                "--eval-bin", str(stub_bin),
                "--report-out", str(td_path / "pass_report.json"),
                "--promote",
            ],
            env=env_pass,
            text=True,
            capture_output=True,
            check=False,
        )
        if proc_pass.returncode != 0:
            print(f"FAIL: --promote pass case failed (rc={proc_pass.returncode}):\n{proc_pass.stdout}\n{proc_pass.stderr}")
            return 1
        if (src_assets / "battle_weights_singles.tsv").read_text(encoding="utf-8") != cand_s_text:
            print("FAIL: --promote did not update source singles TSV on pass")
            return 1
        if (bld_assets / "battle_weights_singles.tsv").read_text(encoding="utf-8") != cand_s_text:
            print("FAIL: --promote did not update build singles TSV on pass")
            return 1

        # Invalid negative weight TSV must be rejected before overwriting.
        bad_cand = cand_dir / "bad_singles.tsv"
        bad_cand.write_text(cand_s_text.replace("ko_value\t", "ko_value\t-"), encoding="utf-8")
        try:
            rom_eval.promote_weights(bad_cand, "singles", src_assets, bld_assets, cli_bin=repo_root / "build" / "poketopia_battle_cli")
            print("FAIL: promote_weights accepted negative weight TSV")
            return 1
        except ValueError:
            pass

        # Dual-seed 4-mode pure unit matrix.
        def _mode_summary(mode: str, expected_mask: int, **overrides: object) -> dict[str, object]:
            d = _base_summary(
                mode=mode,
                expectedModeMask=expected_mask,
                observedModeMask=expected_mask,
                modeMaskOk=True,
                vanillaMaskOk=(mode == "vanilla"),
            )
            d.update(overrides)
            return d

        # Beat on both seeds (passive 0x60).
        ok_ds, rs_ds, g_ds, pooled_ds = rom_eval.evaluate_dual_seed_promotion(
            [
                (42, _mode_summary("passive", 0x60, npcWins=12, npcWinRate=0.60, avgNpcKoDiff=0.50),
                 _mode_summary("passive", 0x60, npcWins=13, npcWinRate=0.65, avgNpcKoDiff=0.70)),
                (123, _mode_summary("passive", 0x60, npcWins=10, npcWinRate=0.50, avgNpcKoDiff=0.10),
                 _mode_summary("passive", 0x60, npcWins=12, npcWinRate=0.60, avgNpcKoDiff=0.40)),
            ],
            verify_timer=True,
            mode="passive",
        )
        if not ok_ds or rs_ds or not all(g_ds.values()) or abs(pooled_ds["candNpcWinRate"] - 0.625) > 1e-9:
            print(f"FAIL: dual-seed both-win passive should pass, got ok={ok_ds} rs={rs_ds} g={g_ds} pooled={pooled_ds}")
            return 1

        # Pooled beats baseline with seed 2 at exactly -0.05 (no severe collapse).
        ok_pool, rs_pool, _, _ = rom_eval.evaluate_dual_seed_promotion(
            [
                (42, _mode_summary("balance", 0x5F, npcWins=12, npcWinRate=0.60),
                 _mode_summary("balance", 0x5F, npcWins=14, npcWinRate=0.70)),
                (123, _mode_summary("balance", 0x5F, npcWins=12, npcWinRate=0.60),
                 _mode_summary("balance", 0x5F, npcWins=11, npcWinRate=0.55)),
            ],
            verify_timer=True,
            mode="balance",
        )
        if not ok_pool:
            print(f"FAIL: dual-seed pooled win with -0.05 seed should pass, got rs={rs_pool}")
            return 1

        # Tied WR with +0.05 KO diff on pooled passes for non-vanilla; exact tie rejects for non-vanilla.
        ok_tie_ko, rs_tie_ko, _, _ = rom_eval.evaluate_dual_seed_promotion(
            [
                (42, _mode_summary("passive", 0x60, npcWins=12, npcWinRate=0.60, avgNpcKoDiff=0.50),
                 _mode_summary("passive", 0x60, npcWins=12, npcWinRate=0.60, avgNpcKoDiff=0.55)),
                (123, _mode_summary("passive", 0x60, npcWins=12, npcWinRate=0.60, avgNpcKoDiff=0.50),
                 _mode_summary("passive", 0x60, npcWins=12, npcWinRate=0.60, avgNpcKoDiff=0.55)),
            ],
            verify_timer=True,
            mode="passive",
        )
        if not ok_tie_ko:
            print(f"FAIL: passive tied WR with +0.05 KO diff should pass, got rs={rs_tie_ko}")
            return 1

        ds_reject_cases = [
            (
                "seed2_crash",
                "passive",
                [
                    (42, _mode_summary("passive", 0x60), _mode_summary("passive", 0x60, npcWins=14, npcWinRate=0.70)),
                    (123, _mode_summary("passive", 0x60), _mode_summary("passive", 0x60, crashesOrHangs=1)),
                ],
                "gate1_runtime_ok",
            ),
            (
                "seed2_collapse",
                "full",
                [
                    (42, _mode_summary("full", 0x7F), _mode_summary("full", 0x7F, npcWins=18, npcWinRate=0.90)),
                    (123, _mode_summary("full", 0x7F), _mode_summary("full", 0x7F, npcWins=10, npcWinRate=0.50)),
                ],
                "gate3_perf_ok",
            ),
            (
                "bad_mode_mask",
                "passive",
                [
                    (42, _mode_summary("passive", 0x60), _mode_summary("passive", 0x60, modeMaskOk=False, observedModeMask=0x40)),
                    (123, _mode_summary("passive", 0x60), _mode_summary("passive", 0x60, npcWins=14, npcWinRate=0.70)),
                ],
                "gate1_runtime_ok",
            ),
            (
                "missing_mode_mask_non_vanilla",
                "balance",
                [
                    (42, _mode_summary("balance", 0x5F), _drop_key(_mode_summary("balance", 0x5F), "modeMaskOk")),
                    (123, _mode_summary("balance", 0x5F), _mode_summary("balance", 0x5F)),
                ],
                "gate1_runtime_ok",
            ),
            (
                "negative_elapsed_ms",
                "vanilla",
                [
                    (42, _mode_summary("vanilla", 0x40), _mode_summary("vanilla", 0x40, maxHptlElapsedMs=-5)),
                    (123, _mode_summary("vanilla", 0x40), _mode_summary("vanilla", 0x40)),
                ],
                "gate2_time_budget_ok",
            ),
            (
                "passive_exact_tie_rejected",
                "passive",
                [
                    (42, _mode_summary("passive", 0x60, npcWins=12, npcWinRate=0.60, avgNpcKoDiff=0.50),
                     _mode_summary("passive", 0x60, npcWins=12, npcWinRate=0.60, avgNpcKoDiff=0.50)),
                    (123, _mode_summary("passive", 0x60, npcWins=12, npcWinRate=0.60, avgNpcKoDiff=0.50),
                     _mode_summary("passive", 0x60, npcWins=12, npcWinRate=0.60, avgNpcKoDiff=0.50)),
                ],
                "gate3_perf_ok",
            ),
            (
                "empty_seeds",
                "vanilla",
                [],
                "gate1_runtime_ok",
            ),
        ]
        for ds_name, ds_mode, ds_pairs, exp_gate in ds_reject_cases:
            ok_x, rs_x, g_x, _ = rom_eval.evaluate_dual_seed_promotion(ds_pairs, verify_timer=True, mode=ds_mode)
            if ok_x or g_x[exp_gate] or not rs_x:
                print(f"FAIL: dual-seed case {ds_name!r} should reject via {exp_gate}, got ok={ok_x} g={g_x} rs={rs_x}")
                return 1

        # Dual-seed --mode passive --promote writes ONLY *_passive.tsv when passing both seeds and never touches vanilla.
        stub_ds = td_path / "stub_dual_seed.py"
        stub_ds.write_text(
            "#!/usr/bin/env python3\n"
            "import json, os, sys\n"
            "args = sys.argv[1:]\n"
            "fmt = args[args.index('--format') + 1]\n"
            "mode = args[args.index('--mode') + 1] if '--mode' in args else 'vanilla'\n"
            "seed = int(args[args.index('--seed') + 1])\n"
            "ws = args[args.index('--weights-singles') + 1] if '--weights-singles' in args else ''\n"
            "st = os.environ.get('STUB_DS_MODE', 'pass')\n"
            "if st == 'malformed':\n"
            "    print(json.dumps({'format': fmt, 'matchCount': 2}))\n"
            "    sys.exit(0)\n"
            "is_cand = 'best_singles' in ws\n"
            "if not is_cand:\n"
            "    wr = 0.50\n"
            "elif st == 'fail_seed2' and seed == 123:\n"
            "    wr = 0.40\n"
            "elif st == 'pass':\n"
            "    wr = 0.70\n"
            "else:\n"
            "    wr = 0.50\n"
            "mask_map = {'vanilla': 0x40, 'passive': 0x60, 'balance': 0x5F, 'full': 0x7F}\n"
            "mask = mask_map[mode]\n"
            "print(json.dumps({\n"
            "  'format': fmt, 'mode': mode, 'expectedModeMask': mask, 'observedModeMask': mask,\n"
            "  'modeMaskOk': True, 'vanillaMaskOk': (mode == 'vanilla'),\n"
            "  'matchCount': 2, 'completedMatches': 2,\n"
            "  'npcWins': int(round(wr * 2)), 'npcWinRate': wr, 'avgNpcKoDiff': 0.5,\n"
            "  'avgTurns': 8.0, 'excessSwitchRate': 0.0, 'maxHptlElapsedMs': 1500,\n"
            "  'totalHptlThinks': 16, 'totalHptlTimeouts': 0, 'totalHptlErrors': 0,\n"
            "  'totalHptlFallbacks': 0, 'crashesOrHangs': 0, 'timerVerified': True, 'matches': []\n"
            "}))\n",
            encoding="utf-8",
        )
        stub_ds.chmod(stub_ds.stat().st_mode | stat.S_IEXEC)

        passive_src = src_assets / "battle_weights_singles_passive.tsv"
        passive_bld = bld_assets / "battle_weights_singles_passive.tsv"
        # Reset vanilla TSVs to baseline text.
        (src_assets / "battle_weights_singles.tsv").write_text(base_s_text, encoding="utf-8")
        (bld_assets / "battle_weights_singles.tsv").write_text(base_s_text, encoding="utf-8")

        # Seed 2 failure must refuse promotion and NOT create *_passive.tsv.
        proc_ds_fail = subprocess.run(
            [
                sys.executable,
                str(repo_root / "tools" / "poketopia_assets" / "eval_battle_ai_rom.py"),
                "--rom", str(fake_rom),
                "--assets", str(bld_assets),
                "--source-assets", str(src_assets),
                "--candidate-singles", str(cand_s_path),
                "--mode", "passive",
                "--format", "singles",
                "--matches", "2",
                "--seeds", "42,123",
                "--eval-bin", str(stub_ds),
                "--report-out", str(td_path / "ds_fail_report.json"),
                "--promote",
            ],
            env=dict(os.environ, STUB_DS_MODE="fail_seed2"),
            text=True,
            capture_output=True,
            check=False,
        )
        if proc_ds_fail.returncode == 0 or passive_src.exists() or passive_bld.exists():
            print(f"FAIL: passive seed-2 collapse promoted or returned 0 (rc={proc_ds_fail.returncode})")
            return 1

        # Malformed JSON must exit 1 and still write --report-out cleanly (no KeyError traceback).
        mal_report = td_path / "ds_malformed_report.json"
        proc_mal = subprocess.run(
            [
                sys.executable,
                str(repo_root / "tools" / "poketopia_assets" / "eval_battle_ai_rom.py"),
                "--rom", str(fake_rom),
                "--assets", str(bld_assets),
                "--source-assets", str(src_assets),
                "--mode", "passive",
                "--format", "singles",
                "--matches", "2",
                "--seeds", "42",
                "--eval-bin", str(stub_ds),
                "--report-out", str(mal_report),
            ],
            env=dict(os.environ, STUB_DS_MODE="malformed"),
            text=True,
            capture_output=True,
            check=False,
        )
        if proc_mal.returncode != 1 or not mal_report.is_file() or "Traceback" in proc_mal.stderr:
            print(f"FAIL: malformed JSON handling broken (rc={proc_mal.returncode}, exists={mal_report.is_file()}, stderr={proc_mal.stderr})")
            return 1

        # Passing both seeds creates *_passive.tsv and leaves vanilla battle_weights_singles.tsv untouched.
        proc_ds_pass = subprocess.run(
            [
                sys.executable,
                str(repo_root / "tools" / "poketopia_assets" / "eval_battle_ai_rom.py"),
                "--rom", str(fake_rom),
                "--assets", str(bld_assets),
                "--source-assets", str(src_assets),
                "--candidate-singles", str(cand_s_path),
                "--mode", "passive",
                "--format", "singles",
                "--matches", "2",
                "--seeds", "42,123",
                "--eval-bin", str(stub_ds),
                "--report-out", str(td_path / "ds_pass_report.json"),
                "--promote",
            ],
            env=dict(os.environ, STUB_DS_MODE="pass"),
            text=True,
            capture_output=True,
            check=False,
        )
        if proc_ds_pass.returncode != 0:
            print(f"FAIL: passive dual-seed pass failed (rc={proc_ds_pass.returncode}):\n{proc_ds_pass.stdout}\n{proc_ds_pass.stderr}")
            return 1
        if not passive_src.is_file() or passive_src.read_text(encoding="utf-8") != cand_s_text:
            print("FAIL: passive dual-seed pass did not write source *_passive.tsv")
            return 1
        if not passive_bld.is_file() or passive_bld.read_text(encoding="utf-8") != cand_s_text:
            print("FAIL: passive dual-seed pass did not write build *_passive.tsv")
            return 1
        if (src_assets / "battle_weights_singles.tsv").read_text(encoding="utf-8") != base_s_text:
            print("FAIL: passive dual-seed promote modified vanilla source TSV")
            return 1

    # Live 1-match real-ROM smoke test across ALL 4 modes (vanilla=0x40, passive=0x60, balance=0x5F, full=0x7F).
    rom_path = emerald_root / "pokeemerald.gba"
    if not rom_path.is_file():
        print(f"SKIP: real-ROM smoke skipped (ROM not found at {rom_path})")
        print("OK: rom-eval unit checks passed")
        return 0

    eval_bin = rom_eval.ensure_rom_eval_bin(repo_root, repo_root / "build" / "poketopia_rom_eval")
    mode_expectations = (
        ("vanilla", 0x40),
        ("passive", 0x60),
        ("balance", 0x5F),
        ("full", 0x7F),
    )
    for mode, expected_mask in mode_expectations:
        for fmt in ("singles", "doubles"):
            proc = subprocess.run(
                [
                    str(eval_bin),
                    "--rom", str(rom_path),
                    "--assets", str(assets_dir),
                    "--mode", mode,
                    "--format", fmt,
                    "--matches", "1",
                    "--seed", "42",
                    "--verify-timer",
                ],
                text=True,
                capture_output=True,
                timeout=240,
                check=False,
            )
            if proc.returncode != 0:
                print(f"FAIL: real-ROM smoke ({mode}/{fmt}) exited {proc.returncode}:\n{proc.stderr}\n{proc.stdout}")
                return 1
            data = json.loads(proc.stdout.strip().splitlines()[-1])
            if (
                data.get("crashesOrHangs") != 0
                or data.get("completedMatches") != 1
                or data.get("totalHptlThinks", 0) <= 0
                or data.get("totalHptlErrors") != 0
                or data.get("totalHptlTimeouts") != 0
                or data.get("maxHptlElapsedMs", 999999) < 0
                or data.get("maxHptlElapsedMs", 999999) >= 55000
                or data.get("mode") != mode
                or data.get("expectedModeMask") != expected_mask
                or data.get("observedModeMask") != expected_mask
                or data.get("modeMaskOk") is not True
                or data.get("vanillaMaskOk") is not (mode == "vanilla")
                or data.get("timerVerified") is not True
            ):
                print(f"FAIL: real-ROM smoke ({mode}/{fmt}) assertions failed: {json.dumps(data, indent=2)}")
                return 1
            print(
                f"  [rom-smoke:{mode}:{fmt}] completed={data['completedMatches']}/{data['matchCount']} "
                f"mask=0x{data['observedModeMask']:02X} thinks={data['totalHptlThinks']} "
                f"maxMs={data['maxHptlElapsedMs']} timer={data['timerVerified']}"
            )

    print("OK: rom-eval unit checks + 4-mode real-ROM smoke passed")
    return 0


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
    parser.add_argument(
        "--belief-only",
        action="store_true",
        help="Verify only 3-layer set knowledge loader and Bayesian belief engine.",
    )
    parser.add_argument(
        "--sim-only",
        action="store_true",
        help="Verify only the 4-gimmick ROM-parity battle simulator.",
    )
    parser.add_argument(
        "--search-only",
        action="store_true",
        help="Verify only the evaluator, Expectiminimax+PIMC search, and host HPTL integration.",
    )
    parser.add_argument(
        "--ga-only",
        action="store_true",
        help="Verify only CLI self-play arena and GA trainer smoke invariants.",
    )
    parser.add_argument(
        "--rom-eval-only",
        action="store_true",
        help="Verify only real-ROM promotion gates, --promote safety, and 2-match ROM smoke.",
    )
    args = parser.parse_args()

    if args.meta_only:
        return verify_meta(args.emerald.resolve(), args.assets.resolve())
    if args.belief_only:
        return verify_belief(repo_root, args.emerald.resolve(), args.assets.resolve())
    if args.sim_only:
        return verify_sim(repo_root, args.emerald.resolve(), args.assets.resolve())
    if args.search_only:
        return verify_search(repo_root, args.emerald.resolve(), args.assets.resolve())
    if args.ga_only:
        return verify_ga(repo_root, args.assets.resolve())
    if args.rom_eval_only:
        return verify_rom_eval(repo_root, args.emerald.resolve(), args.assets.resolve())
    rc = verify_meta(args.emerald.resolve(), args.assets.resolve())
    if rc != 0:
        return rc
    rc = verify_belief(repo_root, args.emerald.resolve(), args.assets.resolve())
    if rc != 0:
        return rc
    rc = verify_sim(repo_root, args.emerald.resolve(), args.assets.resolve())
    if rc != 0:
        return rc
    rc = verify_search(repo_root, args.emerald.resolve(), args.assets.resolve())
    if rc != 0:
        return rc
    rc = verify_ga(repo_root, args.assets.resolve())
    if rc != 0:
        return rc
    return verify_rom_eval(repo_root, args.emerald.resolve(), args.assets.resolve())


if __name__ == "__main__":
    raise SystemExit(main())
