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
import re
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
            if len(parts) != 11 or parts[0] != "PARTNER_COMBO":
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


def _run_belief_dump(cli_bin: Path, assets_dir: Path, lines: list[str]) -> dict:
    """Execute one belief-state scenario against ``poketopia_battle_cli``.

    Args:
        cli_bin: Compiled ``poketopia_battle_cli`` binary path.
        assets_dir: Directory containing generated TSV assets.
        lines: Scenario commands written to stdin.

    Returns:
        Parsed JSON response emitted by ``--belief-dump``.

    Raises:
        RuntimeError: If the CLI returns a non-zero exit code.
    """
    cmd = [str(cli_bin), "--assets", str(assets_dir), "--belief-dump"]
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
            and 100 <= p_fb <= 400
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
    parser.add_argument(
        "--belief-only",
        action="store_true",
        help="Verify only 3-layer set knowledge loader and Bayesian belief engine.",
    )
    args = parser.parse_args()

    if args.meta_only:
        return verify_meta(args.emerald.resolve(), args.assets.resolve())
    if args.belief_only:
        return verify_belief(repo_root, args.emerald.resolve(), args.assets.resolve())
    rc = verify_meta(args.emerald.resolve(), args.assets.resolve())
    if rc != 0:
        return rc
    return verify_belief(repo_root, args.emerald.resolve(), args.assets.resolve())


if __name__ == "__main__":
    raise SystemExit(main())
