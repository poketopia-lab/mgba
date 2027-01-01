#!/usr/bin/env python3
"""Generate 3-layer battle AI set knowledge base TSVs from local ROM sources.

Produces deterministic integer-ID TSV tables consumed by the host-side battle AI
(Bayesian set belief tracker, gimmick simulator, and Expectiminimax search):

  ai_battle_npc_sets.tsv (Layer 1):
    species_id, pool_id, format_mask, ability_id, item_id, nature_id, tera_type,
    ev_preset, move1, move2, move3, move4, gimmick_flags, weight,
    slot_id, req_mode_mask, priority
    Derived from emerald-poketopia/tools/custom_colosseum/rosters_*.tsv with
    mode-tagged rows for all conditional overlays (PASSIVE, BAL_*, BONUS, CHAMPIONS)
    and stacked multi-overlay combinations.

  ai_battle_archetypes.tsv (Layer 2):
    kind, species_id, partner_species_id, format_mask, ability_id, item_id,
    tera_type, req_moves_csv, flex_moves_csv, partner_item_id, prior_weight,
    req_mode_mask
    Derived from #@ARCHETYPE and #@PARTNER_COMBO rows in meta_overrides_src.tsv.

  ai_battle_bonus_moves.tsv:
    species_id, count, move1, move2, move3, move4
    Numeric MOVE_* IDs derived from bonus_moves.tsv.

  ai_battle_species_builds.tsv (Layer 3):
    species_id, format_mask, ability_id, item_id, tera_type,
    move1, move2, move3, move4, learnset_csv
    Derived for all active ROM species using gen_species_rank._eval_4slot_builds
    and src/data/custom/generated_learnables.h.

Also copies battle_weights_singles.tsv and battle_weights_doubles.tsv into
out_dir when invoked standalone or via build_assets.py.
"""

from __future__ import annotations

import argparse
import re
import shutil
import sys
from pathlib import Path
from typing import Any

from ai_meta_gen import (
    extract_designated_entries,
    find_cpp,
    parse_enum_values,
    parse_form_table_base_species,
    parse_species_aliases,
    run_cpp,
)

# Format bitmask values matching host C11 constants.
FMT_SINGLES = 1
FMT_DOUBLES = 2
FMT_BOTH = 3

# Gimmick bitflags for ai_battle_npc_sets.tsv gimmick_flags column.
GIMMICK_MEGA = 1 << 0
GIMMICK_ZMOVE = 1 << 1
GIMMICK_DYNAMAX = 1 << 2
GIMMICK_GMAX = 1 << 3
GIMMICK_SPEED_ZERO = 1 << 4
GIMMICK_TERA = 1 << 5

# EV preset enum values for ai_battle_npc_sets.tsv ev_preset column.
EV_PRESET_BALANCED = 0
EV_PRESET_FAST_ATK = 1
EV_PRESET_FAST_SPA = 2
EV_PRESET_BULKY_ATK = 3
EV_PRESET_BULKY_SPA = 4
EV_PRESET_PHYS_WALL = 5
EV_PRESET_SPEC_WALL = 6
EV_PRESET_MIXED_BULK = 7
EV_PRESET_TR_ATK = 8
EV_PRESET_TR_SPA = 9

# Mode mask bits mirroring POKE_AI_BALANCE_MASK_* in poketopia_ai_select.h.
_MODE_TOKEN_BITS: dict[str, int] = {
    "BAL_STATS": 0x01,
    "BAL_ABILITY": 0x02,
    "BAL_ITEM": 0x04,
    "BAL_ITEMS": 0x04,
    "BAL_MOVE": 0x08,
    "BAL_MOVES": 0x08,
    "BONUS": 0x10,
    "PASSIVE": 0x20,
    "PASSIVE_SLOT_ACTIVE": 0x20,
    "CHAMPIONS": 0x40,
}

# Inheritable build fields for V2 rosters_sets.tsv base_set_id sparse inheritance.
_SET_INHERIT_FIELDS: tuple[str, ...] = (
    "species",
    "format",
    "item",
    "ability_slot",
    "nature",
    "tera_type",
    "iv_speed_zero",
    "dmax_level",
    "gmax_factor",
    "is_shiny",
    "points",
    "moves",
)

NPC_SETS_HEADER = (
    "species_id\tpool_id\tformat_mask\tability_id\titem_id\tnature_id\t"
    "tera_type\tev_preset\tmove1\tmove2\tmove3\tmove4\tgimmick_flags\tweight\t"
    "slot_id\treq_mode_mask\tpriority\trule_bucket"
)

# Regulation bucket identifiers matching enum PoketopiaAiRuleBucket in poketopia_ai_battle.h.
_POOL_GROUP_RULE_BUCKET: dict[str, int] = {
    "SUNSET_NO_GIMMICK": 1,
    "GATE_STD": 2,
    "SURVIVAL_ENDURANCE": 2,
    "NEON_TRADE": 2,
    "FACTORY_LEADER": 2,
    "CASTLE_GS": 3,
    "GIMMICK_OPEN": 4,
    "STARVIEW_ALL": 5,
    "REVERSE_INVERSE": 6,
}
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

# Move pools used when synthesizing concrete 4-move builds for Layer 3.
_TRASH_MOVES = frozenset({
    "MOVE_NONE", "MOVE_STRUGGLE", "MOVE_SPLASH", "MOVE_CELEBRATE",
    "MOVE_HOLD_HANDS", "MOVE_HAPPY_HOUR", "MOVE_TELEPORT", "MOVE_SNORE",
    "MOVE_SLEEP_TALK", "MOVE_ASSIST", "MOVE_METRONOME", "MOVE_MIMIC",
    "MOVE_LAST_RESORT", "MOVE_BELCH", "MOVE_DREAM_EATER", "MOVE_SYNCHRONOISE",
    "MOVE_NATURAL_GIFT", "MOVE_MEMENTO", "MOVE_HEALING_WISH", "MOVE_LUNAR_DANCE",
    "MOVE_FINAL_GAMBIT", "MOVE_SELFDESTRUCT", "MOVE_EXPLOSION", "MOVE_MISTY_EXPLOSION",
})
_PROTECT_MOVES = frozenset({
    "MOVE_PROTECT", "MOVE_DETECT", "MOVE_SPIKY_SHIELD", "MOVE_KINGS_SHIELD",
    "MOVE_BANEFUL_BUNKER", "MOVE_SILK_TRAP", "MOVE_BURNING_BULWARK", "MOVE_OBSTRUCT",
})
_RECOVERY_MOVES = frozenset({
    "MOVE_RECOVER", "MOVE_ROOST", "MOVE_SOFT_BOILED", "MOVE_SLACK_OFF",
    "MOVE_SHORE_UP", "MOVE_MILK_DRINK", "MOVE_HEAL_ORDER", "MOVE_STRENGTH_SAP",
    "MOVE_SYNTHESIS", "MOVE_MOONLIGHT", "MOVE_MORNING_SUN", "MOVE_WISH",
    "MOVE_LIFE_DEW", "MOVE_LUNAR_BLESSING",
})
_PIVOT_MOVES = frozenset({
    "MOVE_U_TURN", "MOVE_VOLT_SWITCH", "MOVE_FLIP_TURN",
    "MOVE_PARTING_SHOT", "MOVE_CHILLY_RECEPTION", "MOVE_SHED_TAIL",
})
_REDIRECT_MOVES = frozenset({"MOVE_FOLLOW_ME", "MOVE_RAGE_POWDER"})
_SPREAD_MOVES = frozenset({
    "MOVE_HEAT_WAVE", "MOVE_DAZZLING_GLEAM", "MOVE_ROCK_SLIDE", "MOVE_EARTHQUAKE",
    "MOVE_BLIZZARD", "MOVE_ERUPTION", "MOVE_WATER_SPOUT", "MOVE_HYPER_VOICE",
    "MOVE_ASTRAL_BARRAGE", "MOVE_GLACIAL_LANCE", "MOVE_MAKE_IT_RAIN",
    "MOVE_PRECIPICE_BLADES", "MOVE_ORIGIN_PULSE", "MOVE_BLEAKWIND_STORM",
    "MOVE_WILDBOLT_STORM", "MOVE_SANDSEAR_STORM", "MOVE_SPRINGTIDE_STORM",
    "MOVE_EXPANDING_FORCE", "MOVE_MUDDY_WATER", "MOVE_DISCHARGE",
    "MOVE_MATCHA_GOTCHA", "MOVE_LAVA_PLUME", "MOVE_ICY_WIND", "MOVE_SNARL",
    "MOVE_ELECTROWEB", "MOVE_SLUDGE_WAVE", "MOVE_SURF",
})
_SETUP_ATK_MOVES = frozenset({
    "MOVE_SWORDS_DANCE", "MOVE_DRAGON_DANCE", "MOVE_BULK_UP", "MOVE_COIL",
    "MOVE_TIDY_UP", "MOVE_SHIFT_GEAR", "MOVE_VICTORY_DANCE", "MOVE_BELLY_DRUM",
})
_SETUP_SPA_MOVES = frozenset({
    "MOVE_NASTY_PLOT", "MOVE_QUIVER_DANCE", "MOVE_GEOMANCY", "MOVE_TAIL_GLOW",
    "MOVE_TORCH_SONG",
})
_SETUP_MIX_MOVES = frozenset({
    "MOVE_SHELL_SMASH", "MOVE_CALM_MIND", "MOVE_CLANGOROUS_SOUL", "MOVE_NO_RETREAT",
})
_HAZARD_MOVES = frozenset({
    "MOVE_CEASELESS_EDGE", "MOVE_STEALTH_ROCK", "MOVE_SPIKES", "MOVE_TOXIC_SPIKES",
    "MOVE_STICKY_WEB",
})
_REMOVAL_MOVES = frozenset({
    "MOVE_RAPID_SPIN", "MOVE_DEFOG", "MOVE_MORTAL_SPIN", "MOVE_TIDY_UP",
})
_STATUS_MOVES = frozenset({
    "MOVE_SPORE", "MOVE_DARK_VOID", "MOVE_SLEEP_POWDER", "MOVE_THUNDER_WAVE",
    "MOVE_WILL_O_WISP", "MOVE_TOXIC", "MOVE_YAWN", "MOVE_GLARE",
})
_PRIORITY_ATTACKS = frozenset({
    "MOVE_EXTREME_SPEED", "MOVE_SUCKER_PUNCH", "MOVE_FIRST_IMPRESSION", "MOVE_JET_PUNCH",
    "MOVE_THUNDERCLAP", "MOVE_GRASSY_GLIDE", "MOVE_BULLET_PUNCH", "MOVE_AQUA_JET",
    "MOVE_MACH_PUNCH", "MOVE_ICE_SHARD", "MOVE_SHADOW_SNEAK", "MOVE_ACCELEROCK",
    "MOVE_VACUUM_WAVE", "MOVE_WATER_SHURIKEN",
})
_GOOD_SUPPORT_DOUBLES = frozenset({
    "MOVE_FAKE_OUT", "MOVE_TAILWIND", "MOVE_WIDE_GUARD", "MOVE_HELPING_HAND",
    "MOVE_ENCORE", "MOVE_TAUNT", "MOVE_CLEAR_SMOG", "MOVE_POLLEN_PUFF",
    "MOVE_TRICK_ROOM", "MOVE_AURORA_VEIL", "MOVE_REFLECT", "MOVE_LIGHT_SCREEN",
    "MOVE_COACHING", "MOVE_AFTER_YOU", "MOVE_QUASH",
})
_GOOD_SUPPORT_SINGLES = frozenset({
    "MOVE_KNOCK_OFF", "MOVE_ENCORE", "MOVE_TAUNT", "MOVE_TRICK", "MOVE_SWITCHEROO",
    "MOVE_AURORA_VEIL", "MOVE_REFLECT", "MOVE_LIGHT_SCREEN", "MOVE_WHIRLWIND",
    "MOVE_ROAR", "MOVE_SUBSTITUTE", "MOVE_PAIN_SPLIT",
})

# Defensive Tera fallback recommendations for types with severe common weaknesses.
_DEFENSIVE_TERA_MAP: dict[str, str] = {
    "TYPE_GRASS": "TYPE_FIRE",
    "TYPE_ICE": "TYPE_WATER",
    "TYPE_BUG": "TYPE_STEEL",
    "TYPE_ROCK": "TYPE_GRASS",
    "TYPE_DARK": "TYPE_POISON",
    "TYPE_STEEL": "TYPE_FAIRY",
    "TYPE_DRAGON": "TYPE_STEEL",
    "TYPE_FIGHTING": "TYPE_GHOST",
    "TYPE_GROUND": "TYPE_WATER",
    "TYPE_PSYCHIC": "TYPE_FAIRY",
    "TYPE_GHOST": "TYPE_FAIRY",
    "TYPE_FIRE": "TYPE_GRASS",
    "TYPE_WATER": "TYPE_GRASS",
    "TYPE_ELECTRIC": "TYPE_FAIRY",
    "TYPE_POISON": "TYPE_FLYING",
    "TYPE_FLYING": "TYPE_STEEL",
    "TYPE_NORMAL": "TYPE_GHOST",
    "TYPE_FAIRY": "TYPE_STEEL",
}


def _parse_nature_defines(pokemon_h: Path) -> dict[str, int]:
    """Parse ``#define NATURE_*`` integer constants from constants/pokemon.h.

    Args:
        pokemon_h: Path to ``include/constants/pokemon.h``.

    Returns:
        Mapping from ``NATURE_*`` macro name to integer ID (0..24).

    Raises:
        FileNotFoundError: If ``pokemon_h`` does not exist.
        ValueError: If fewer than 25 natures are found.
    """
    if not pokemon_h.is_file():
        raise FileNotFoundError(f"missing pokemon.h: {pokemon_h}")
    out: dict[str, int] = {}
    pat = re.compile(r"^\s*#define\s+(NATURE_[A-Z]+)\s+(\d+)\b", re.MULTILINE)
    for m in pat.finditer(pokemon_h.read_text(encoding="utf-8")):
        val = int(m.group(2))
        if 0 <= val <= 24:
            out[m.group(1)] = val
    if len(out) < 25:
        raise ValueError(f"expected 25 NATURE_* defines in {pokemon_h}, found {len(out)}")
    return out


def _read_tsv_dicts(path: Path) -> list[dict[str, str]]:
    """Read a comment-filtered TSV file with a header line into dicts.

    Args:
        path: Path to the TSV file.

    Returns:
        List of row dicts keyed by header column names.

    Raises:
        FileNotFoundError: If ``path`` does not exist.
        ValueError: If no header line is found.
    """
    if not path.is_file():
        raise FileNotFoundError(f"missing TSV source: {path}")
    header: list[str] | None = None
    rows: list[dict[str, str]] = []
    for raw in path.read_text(encoding="utf-8").splitlines():
        if not raw.strip() or raw.lstrip().startswith("#"):
            continue
        parts = raw.split("\t")
        if header is None:
            header = [c.strip() for c in parts]
            continue
        padded = parts + [""] * max(0, len(header) - len(parts))
        rows.append(dict(zip(header, padded)))
    if header is None:
        raise ValueError(f"TSV has no header row: {path}")
    return rows


def _classify_ev_preset(points_csv: str, iv_speed_zero: int) -> int:
    """Map Champions EV points (HP,Atk,Def,SpA,SpD,Spe) to a compact preset enum.

    Args:
        points_csv: Comma-separated 6-tuple of integer stat points (each 0..32).
        iv_speed_zero: Non-zero if the set uses 0 Speed IV (Trick Room orientation).

    Returns:
        Integer ``EV_PRESET_*`` constant (0..9).
    """
    parts = [int(x.strip()) for x in points_csv.split(",") if x.strip()]
    if len(parts) != 6:
        return EV_PRESET_BALANCED
    hp, atk, dfn, spa, spd, spe = parts
    if iv_speed_zero:
        if atk >= spa + 8:
            return EV_PRESET_TR_ATK
        if spa >= atk + 8:
            return EV_PRESET_TR_SPA
        return EV_PRESET_MIXED_BULK
    if spe >= 16:
        if atk >= spa + 8:
            return EV_PRESET_FAST_ATK
        if spa >= atk + 8:
            return EV_PRESET_FAST_SPA
        return EV_PRESET_BALANCED
    if hp >= 16:
        if atk >= 16 and atk >= spa + 8:
            return EV_PRESET_BULKY_ATK
        if spa >= 16 and spa >= atk + 8:
            return EV_PRESET_BULKY_SPA
        if dfn >= 16 and dfn >= spd + 6:
            return EV_PRESET_PHYS_WALL
        if spd >= 16 and spd >= dfn + 6:
            return EV_PRESET_SPEC_WALL
        return EV_PRESET_MIXED_BULK
    return EV_PRESET_BALANCED


def _parse_format_mask(fmt_text: str, ctx: str) -> int:
    """Convert ``SINGLES``, ``DOUBLES``, or ``BOTH`` to a bitmask.

    Args:
        fmt_text: Format label text.
        ctx: Error context string.

    Returns:
        ``FMT_SINGLES`` (1), ``FMT_DOUBLES`` (2), or ``FMT_BOTH`` (3).

    Raises:
        ValueError: If ``fmt_text`` is unrecognized.
    """
    norm = fmt_text.strip().upper()
    if norm == "SINGLES":
        return FMT_SINGLES
    if norm == "DOUBLES":
        return FMT_DOUBLES
    if norm == "BOTH":
        return FMT_BOTH
    raise ValueError(f"{ctx}: invalid format {fmt_text!r} (expected SINGLES|DOUBLES|BOTH)")


def _parse_item_gimmick_flags(
    cpp: str,
    emerald_root: Path,
    item_ids: dict[str, int],
    str_defs: list[str],
) -> dict[int, int]:
    """Detect Mega Stone and Z-Crystal items from ROM ``data/items.h``.

    Args:
        cpp: Path to C preprocessor executable.
        emerald_root: Root of emerald-poketopia repository.
        item_ids: Mapping from ``ITEM_*`` symbol to integer ID.
        str_defs: Preprocessor string-macro stubs.

    Returns:
        Dict mapping ``item_id`` to ``GIMMICK_MEGA`` / ``GIMMICK_ZMOVE`` bits.
    """
    items_pp = run_cpp(
        cpp,
        emerald_root,
        """
        #include "config/general.h"
        #include "config/item.h"
        #include "config/battle.h"
        #include "config/pokemon.h"
        #include "constants/items.h"
        #include "constants/item.h"
        #include "constants/hold_effects.h"
        #include "constants/battle.h"
        #include "constants/pokemon.h"
        #include "data/items.h"
        """,
        extra_defs=str_defs,
    )
    out: dict[int, int] = {}
    for enum_name, block in extract_designated_entries(items_pp, "ITEM_"):
        iid = item_ids.get(enum_name)
        if not iid or iid <= 0:
            continue
        bits = 0
        if "HOLD_EFFECT_MEGA_STONE" in block:
            bits |= GIMMICK_MEGA
        if "HOLD_EFFECT_Z_CRYSTAL" in block or "HOLD_EFFECT_Z_POWER" in block:
            bits |= GIMMICK_ZMOVE
        if bits:
            out[iid] = bits
    return out


def _parse_overlay_cond_expr(expr: str, ctx: str) -> int:
    """Parse an ``&``-delimited ``cond_expr`` (overlays, sets, or pools) into a mode mask.

    Ignores ``ALWAYS`` and ``CAULDRON>=N`` predicates while validating every flag token.

    Raises:
        ValueError: If ``expr`` is empty or contains any unrecognized token.
    """
    raw = expr.strip()
    if not raw:
        raise ValueError(f"{ctx}: empty cond_expr")
    if raw == "ALWAYS":
        return 0
    mask = 0
    for tok in raw.split("&"):
        key = tok.strip()
        if not key or key == "ALWAYS" or key.startswith("CAULDRON>="):
            continue
        bit = _MODE_TOKEN_BITS.get(key)
        if bit is None:
            raise ValueError(f"{ctx}: unknown cond_expr token {key!r} in {expr!r}")
        mask |= bit
    return mask


def _resolve_sets_with_inheritance(sets_path: Path) -> dict[str, tuple[dict[str, str], int]]:
    """Read rosters_sets.tsv, resolve single-level base_set_id inheritance, and parse cond_expr.

    Returns:
        Dict mapping set_id to ``(resolved_row_dict, req_mode_mask)``.
    """
    if not sets_path.is_file():
        return {}
    raw_rows = _read_tsv_dicts(sets_path)
    raw_by_id: dict[str, dict[str, str]] = {r["set_id"].strip(): r for r in raw_rows}
    resolved: dict[str, tuple[dict[str, str], int]] = {}
    for sr in raw_rows:
        sid = sr["set_id"].strip()
        eff = dict(sr)
        base_id = sr.get("base_set_id", "").strip()
        if base_id:
            parent = raw_by_id.get(base_id)
            if parent is None:
                raise ValueError(f"rosters_sets:{sid}: unknown base_set_id {base_id!r}")
            for field in _SET_INHERIT_FIELDS:
                if not eff.get(field, "").strip():
                    eff[field] = parent.get(field, "")
        cond_raw = eff.get("cond_expr", "").strip() or "ALWAYS"
        req_mask = _parse_overlay_cond_expr(cond_raw, f"rosters_sets:{sid}")
        resolved[sid] = (eff, req_mask)
    return resolved


def _parse_layer2_mode_mask(cell: str, ctx: str) -> int:
    """Parse an optional Layer 2 ``req_mode_mask`` cell (symbols, hex, or decimal).

    Raises:
        ValueError: On unknown tokens or values outside ``0..0x7F``.
    """
    raw = cell.strip()
    if raw in ("", "0", "-"):
        return 0
    if re.fullmatch(r"0[xX][0-9a-fA-F]+|\d+", raw):
        val = int(raw, 0)
        if not (0 <= val <= 0x7F):
            raise ValueError(f"{ctx}: req_mode_mask {raw!r} out of range 0..0x7F")
        return val
    mask = 0
    for tok in re.split(r"[|&]", raw):
        key = tok.strip()
        bit = _MODE_TOKEN_BITS.get(key)
        if bit is None:
            raise ValueError(f"{ctx}: unknown req_mode_mask token {key!r} in {raw!r}")
        mask |= bit
    return mask


def _load_balance_species_abilities(
    balance_species_path: Path,
    ability_ids: dict[str, int],
) -> dict[int, list[str]]:
    """Load per-species overridden ability symbols from ``balance_species.tsv``.

    Retains ``CUSTOM_BALANCE_ABILITY_KEEP`` sentinels so callers merge onto vanilla
    slots cleanly. Returns an empty dict when ``balance_species.tsv`` is absent.
    """
    if not balance_species_path.is_file():
        return {}
    out: dict[int, list[str]] = {}
    errors: list[str] = []
    for lineno, raw in enumerate(balance_species_path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#") or line.startswith("species_id\t"):
            continue
        parts = line.split("\t")
        if len(parts) != 13:
            errors.append(f"{balance_species_path.name}:{lineno}: expected 13 columns, got {len(parts)}")
            continue
        sid = int(parts[0])
        slots: list[str] = []
        for ab_sym in parts[10:13]:
            tok = ab_sym.strip()
            if tok != "CUSTOM_BALANCE_ABILITY_KEEP" and tok not in ability_ids:
                errors.append(f"{balance_species_path.name}:{lineno}: unknown ability {tok!r}")
            slots.append(tok)
        out[sid] = slots
    if errors:
        raise ValueError("balance_species.tsv validation failed:\n  " + "\n  ".join(errors[:25]))
    return out


def _generate_bonus_moves_numeric(
    bonus_src_path: Path,
    out_path: Path,
    move_ids: dict[str, int],
) -> tuple[dict[str, int], dict[int, set[int]]]:
    """Convert symbolic ``bonus_moves.tsv`` into numeric ``ai_battle_bonus_moves.tsv``.

    Returns ``(counts_dict, bonus_move_id_sets_by_species)``. Raises ``ValueError``
    on any unknown move symbol or malformed row.
    """
    if not bonus_src_path.is_file():
        return {"bonus_moves_rows": 0}, {}
    lines = [
        "# Poketopia Battle AI numeric bonus moves (compiled MOVE_* IDs).",
        BONUS_MOVES_HEADER,
    ]
    bonus_by_sp: dict[int, set[int]] = {}
    errors: list[str] = []
    emitted = 0
    for lineno, raw in enumerate(bonus_src_path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#") or line.startswith("species_id\t"):
            continue
        parts = line.split("\t")
        if len(parts) != 7:
            errors.append(f"{bonus_src_path.name}:{lineno}: expected 7 columns, got {len(parts)}")
            continue
        sid = int(parts[0])
        cnt = int(parts[2])
        if sid <= 0 or not (0 <= cnt <= 4):
            errors.append(f"{bonus_src_path.name}:{lineno}: invalid species_id={sid} or count={cnt}")
            continue
        m_ids: list[int] = []
        bad = False
        for slot_i, ms in enumerate(parts[3:7]):
            tok = ms.strip()
            if tok in ("", "MOVE_NONE", "0"):
                m_ids.append(0)
                continue
            mid = move_ids.get(tok, -1)
            if mid <= 0:
                errors.append(f"{bonus_src_path.name}:{lineno}: unknown bonus move {tok!r} (slot {slot_i})")
                bad = True
                break
            m_ids.append(mid)
        if bad:
            continue
        lines.append(f"{sid}\t{cnt}\t{m_ids[0]}\t{m_ids[1]}\t{m_ids[2]}\t{m_ids[3]}")
        bonus_by_sp[sid] = {m for m in m_ids if m > 0}
        emitted += 1
    if errors:
        raise ValueError("bonus_moves.tsv conversion failed:\n  " + "\n  ".join(errors[:25]))
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return {"bonus_moves_rows": emitted}, bonus_by_sp


def _generate_layer1_npc_sets(
    emerald_root: Path,
    out_path: Path,
    species_ids: dict[str, int],
    item_ids: dict[str, int],
    ability_ids: dict[str, int],
    move_ids: dict[str, int],
    type_ids: dict[str, int],
    nature_ids: dict[str, int],
    sp_abilities_by_id: dict[int, list[str]],
    bal_abilities_by_id: dict[int, list[str]],
    item_gimmicks: dict[int, int],
) -> dict[str, int]:
    """Generate mode-tagged ``ai_battle_npc_sets.tsv`` from Colosseum roster TSVs.

    Emits a base row (``req_mode_mask=0, priority=0``) for every member of an
    active pool (``unlock_cond == "ALWAYS"``), plus one row for every reachable
    non-empty combination of conditional overlays on ``(pool_id, slot_id)``
    (including stacked multi-overlay combinations such as ``BAL_ABILITY|BONUS``).
    When ``req_mode_mask & 0x02`` is set, ``ability_slot`` resolves against
    ``balance_species.tsv`` merged onto vanilla ability slots.

    Raises:
        ValueError: On unknown ``cond_expr`` tokens or unresolved symbols.
    """
    col_dir = emerald_root / "tools" / "custom_colosseum"
    pools_raw = _read_tsv_dicts(col_dir / "rosters_pools.tsv")
    members_raw = _read_tsv_dicts(col_dir / "rosters_members.tsv")
    overlays_raw = _read_tsv_dicts(col_dir / "rosters_overlays.tsv")
    sets_path = col_dir / "rosters_sets.tsv"
    sets_by_id = _resolve_sets_with_inheritance(sets_path)

    # Assign deterministic 1-based integer pool IDs across all pools sorted by key.
    # Include mode-gated pools alongside ALWAYS pools, tagging them with their unlock mode mask.
    pool_keys = sorted(r["pool_id"].strip() for r in pools_raw)
    pool_num_map = {key: idx for idx, key in enumerate(pool_keys, 1)}
    active_pools: dict[str, tuple[int, int, int, int]] = {}
    skipped_pools = 0
    for r in pools_raw:
        pkey = r["pool_id"].strip()
        unlock_raw = r["unlock_cond"].strip() or "ALWAYS"
        pool_req_mask = _parse_overlay_cond_expr(unlock_raw, f"rosters_pools:{pkey}")
        fmt_mask = _parse_format_mask(r["format"], f"rosters_pools:{pkey}")
        pgroup = r.get("pool_group", "").strip()
        rule_bucket = _POOL_GROUP_RULE_BUCKET.get(pgroup, 2)
        active_pools[pkey] = (pool_num_map[pkey], fmt_mask, rule_bucket, pool_req_mask)

    # Parse ALL conditional overlay rows indexed by (pool_id, slot_id).
    overlays_by_key: dict[tuple[str, str], list[tuple[int, int, int, dict[str, str]]]] = {}
    skipped_overlays = 0
    for ov_idx, ov in enumerate(overlays_raw):
        pkey = ov["pool_id"].strip()
        slot_id = ov["slot_id"].strip()
        ov_mask = _parse_overlay_cond_expr(ov["cond_expr"], f"rosters_overlays:{pkey}:{slot_id}#{ov_idx}")
        if pkey not in active_pools:
            skipped_overlays += 1
            continue
        ov_prio = int(ov["priority"].strip() or "0")
        overlays_by_key.setdefault((pkey, slot_id), []).append((ov_prio, ov_idx, ov_mask, ov))
    for ov_list in overlays_by_key.values():
        ov_list.sort(key=lambda item: (item[0], item[1]))

    lines = [
        "# Poketopia Battle AI Layer 1: Mode-tagged Colosseum NPC constructed sets.",
        "# req_mode_mask: 0=base, 0x01=BAL_STATS, 0x02=BAL_ABILITY, 0x04=BAL_ITEMS, 0x08=BAL_MOVES, 0x10=BONUS, 0x20=PASSIVE, 0x40=CHAMPIONS",
        "# ev_preset: 0=BALANCED,1=FAST_ATK,2=FAST_SPA,3=BULKY_ATK,4=BULKY_SPA,5=PHYS_WALL,6=SPEC_WALL,7=MIXED_BULK,8=TR_ATK,9=TR_SPA",
        "# gimmick_flags: 1=MEGA,2=ZMOVE,4=DYNAMAX,8=GMAX,16=SPEED_ZERO,32=TERA",
        "# rule_bucket: 1=NO_GIMMICK,2=TERA,3=GS_TERA,4=GIMMICK_ALL,5=UNRESTRICTED_ALL,6=INVERSE",
        NPC_SETS_HEADER,
    ]
    errors: list[str] = []
    emitted = 0
    applied_overlays = 0
    stacked_overlays = 0

    def emit_row(
        row: dict[str, str],
        idx: int,
        pkey: str,
        slot_id: str,
        pool_num: int,
        fmt_mask: int,
        rule_bucket: int,
        req_mask: int,
        prio: int,
        ov_applied: bool,
        set_weight_num: int = 1,
        set_weight_den: int = 1,
    ) -> None:
        nonlocal emitted
        sp_sym = row["species"].strip()
        sid = species_ids.get(sp_sym, 0)
        if sid <= 0:
            errors.append(f"member #{idx} ({pkey}:{slot_id} mask={req_mask:#x}): unknown species {sp_sym!r}")
            return

        it_sym = row["item"].strip()
        iid = item_ids.get(it_sym)
        if iid is None:
            errors.append(f"member #{idx} ({pkey}:{slot_id} mask={req_mask:#x}): unknown item {it_sym!r}")
            return

        nat_sym = row["nature"].strip()
        nid = nature_ids.get(nat_sym)
        if nid is None:
            errors.append(f"member #{idx} ({pkey}:{slot_id} mask={req_mask:#x}): unknown nature {nat_sym!r}")
            return

        tera_sym = row["tera_type"].strip()
        tid = type_ids.get(tera_sym) if tera_sym else 0
        if tid is None:
            errors.append(f"member #{idx} ({pkey}:{slot_id} mask={req_mask:#x}): unknown tera_type {tera_sym!r}")
            return

        ab_slot = int(row["ability_slot"].strip() or "0")
        ab_choices = list(sp_abilities_by_id.get(sid, ["ABILITY_NONE", "ABILITY_NONE", "ABILITY_NONE"]))
        # Resolve BAL_ABILITY overlays against balance_species.tsv merged onto vanilla slots.
        if (req_mask & 0x02) and sid in bal_abilities_by_id:
            bal_slots = bal_abilities_by_id[sid]
            for s_idx in range(min(3, len(bal_slots))):
                if bal_slots[s_idx] != "CUSTOM_BALANCE_ABILITY_KEEP":
                    ab_choices[s_idx] = bal_slots[s_idx]
        ab_sym = ab_choices[ab_slot] if 0 <= ab_slot < len(ab_choices) else ab_choices[0]
        if ab_sym == "ABILITY_NONE":
            # Emerald falls back to slot 0 when an alternate ability slot is empty.
            ab_sym = ab_choices[0]
        ab_id = ability_ids.get(ab_sym, 0)

        move_syms = [m.strip() for m in row["moves"].split(",") if m.strip() and m.strip() != "MOVE_NONE"]
        m_ids: list[int] = []
        for ms in move_syms[:4]:
            mid = move_ids.get(ms, 0)
            if mid <= 0:
                errors.append(f"member #{idx} ({pkey}:{slot_id} mask={req_mask:#x}): unknown move {ms!r}")
                return
            m_ids.append(mid)
        if not m_ids:
            errors.append(f"member #{idx} ({pkey}:{slot_id} mask={req_mask:#x}): empty move list")
            return
        while len(m_ids) < 4:
            m_ids.append(0)

        iv_spe_zero = int(row["iv_speed_zero"].strip() or "0")
        dmax_lv = int(row["dmax_level"].strip() or "0")
        gmax_fac = int(row["gmax_factor"].strip() or "0")
        ev_preset = _classify_ev_preset(row["points"], iv_spe_zero)

        gflags = item_gimmicks.get(iid, 0)
        if dmax_lv > 0 or (rule_bucket in (4, 5) and (gflags & (GIMMICK_MEGA | GIMMICK_ZMOVE)) == 0):
            gflags |= GIMMICK_DYNAMAX
        if gmax_fac > 0:
            gflags |= GIMMICK_GMAX
        if iv_spe_zero > 0:
            gflags |= GIMMICK_SPEED_ZERO
        if tid > 0:
            gflags |= GIMMICK_TERA

        if row.get("decoy_flag", "0").strip() == "1":
            weight = 40
        elif row.get("battle_core", "0").strip() == "1":
            weight = 120
        elif row.get("must_include", "0").strip() == "1":
            weight = 100
        else:
            weight = 70
        if ov_applied and weight < 120:
            weight = 120
        # Scale multi-set variants relative to the slot's primary set weight so
        # relative draw ratios from rosters_sets.tsv are preserved without
        # starving multi-set Layer 1 rows below single-set slots or Layer 3.
        if set_weight_den > 0 and set_weight_num < set_weight_den:
            weight = max(35, round(weight * set_weight_num / set_weight_den))

        slot_num = int(slot_id)
        clamped_prio = max(0, min(255, prio))
        lines.append(
            f"{sid}\t{pool_num}\t{fmt_mask}\t{ab_id}\t{iid}\t{nid}\t{tid}\t{ev_preset}\t"
            f"{m_ids[0]}\t{m_ids[1]}\t{m_ids[2]}\t{m_ids[3]}\t{gflags}\t{weight}\t"
            f"{slot_num}\t{req_mask}\t{clamped_prio}\t{rule_bucket}"
        )
        emitted += 1

    ov_fields = (
        "species", "item", "ability_slot", "nature", "tera_type",
        "iv_speed_zero", "dmax_level", "gmax_factor", "points", "moves",
        "battle_core", "decoy_flag",
    )
    for idx, mem in enumerate(members_raw, 1):
        pkey = mem["pool_id"].strip()
        if pkey not in active_pools:
            continue
        pool_num, fmt_mask, rule_bucket, pool_req_mask = active_pools[pkey]
        slot_id = mem["slot_id"].strip()

        # Expand set_ids references against rosters_sets.tsv when present; fall back to legacy inline rows.
        # Each tuple carries (row_dict, set_weight, max_weight_in_slot, set_req_mode_mask).
        expanded_rows: list[tuple[dict[str, str], int, int, int]] = []
        raw_set_ids = mem.get("set_ids", "").strip()
        if raw_set_ids:
            sids = [tok.strip() for tok in raw_set_ids.split(",") if tok.strip()]
            resolved_sets: list[tuple[dict[str, str], int, int]] = []
            for sid_key in sids:
                srec_pair = sets_by_id.get(sid_key)
                if srec_pair is None:
                    errors.append(f"member #{idx} ({pkey}:{slot_id}): unknown set_id {sid_key!r}")
                    continue
                srec, set_req_mask = srec_pair
                sw = max(1, int(srec.get("weight", "100").strip() or "100"))
                merged = dict(srec)
                for keep_k in ("pool_id", "slot_id", "must_include", "battle_core", "decoy_flag"):
                    if keep_k in mem:
                        merged[keep_k] = mem[keep_k]
                resolved_sets.append((merged, sw, pool_req_mask | set_req_mask))
            w_max = max((sw for _, sw, _ in resolved_sets), default=1) or 1
            for merged, sw, eff_req_mask in resolved_sets:
                expanded_rows.append((merged, sw, w_max, eff_req_mask))
        else:
            expanded_rows.append((mem, 1, 1, pool_req_mask))

        ov_list = overlays_by_key.get((pkey, slot_id))
        if ov_list:
            applied_overlays += len(ov_list)
            single_masks = {item[2] for item in ov_list}
            union_masks: set[int] = set()
            if len(ov_list) <= 6:
                for bits in range(1, 1 << len(ov_list)):
                    umask = 0
                    for j, item in enumerate(ov_list):
                        if bits & (1 << j):
                            umask |= item[2]
                    union_masks.add(umask)
            else:
                cum = 0
                for item in ov_list:
                    union_masks.add(item[2])
                    cum |= item[2]
                    union_masks.add(cum)
        else:
            single_masks = set()
            union_masks = set()

        for base_row, sw_num, sw_den, base_req_mask in expanded_rows:
            # Emit each set variant with its own req_mode_mask (priority=0 so weighted variants coexist).
            emit_row(base_row, idx, pkey, slot_id, pool_num, fmt_mask, rule_bucket, base_req_mask, 0, False, sw_num, sw_den)

            if not ov_list:
                continue

            for umask in sorted(union_masks, key=lambda m: (m.bit_count(), m)):
                # Apply every overlay satisfied when mode mask contains all bits of umask.
                matching = [item for item in ov_list if (item[2] & umask) == item[2]]
                row = dict(base_row)
                prio_sum = 0
                for ov_prio, _, _, ov in matching:
                    for field in ov_fields:
                        val = ov.get(field, "").strip()
                        if val:
                            row[field] = val
                    prio_sum += max(0, ov_prio)
                if umask not in single_masks and len(matching) > 1:
                    stacked_overlays += 1
                emit_row(
                    row, idx, pkey, slot_id, pool_num, fmt_mask, rule_bucket,
                    base_req_mask | umask, prio_sum, True, sw_num, sw_den,
                )

    if errors:
        raise ValueError("Layer 1 NPC set generation failed:\n  " + "\n  ".join(errors[:25]))

    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return {
        "npc_sets": emitted,
        "npc_pools_active": len(active_pools),
        "npc_pools_skipped": skipped_pools,
        "npc_overlays_applied": applied_overlays,
        "npc_overlays_stacked": stacked_overlays,
        "npc_overlays_skipped": skipped_overlays,
    }


def _resolve_optional_enum(sym: str, table: dict[str, int], label: str, ctx: str, errors: list[str]) -> int:
    """Resolve an enum symbol where ``0`` or ``-`` explicitly denotes none.

    Args:
        sym: Raw cell string.
        table: Symbol-to-integer enum map.
        label: Human-readable field label for error diagnostics.
        ctx: Line context string.
        errors: Accumulator list for validation errors.

    Returns:
        Resolved positive integer ID, or ``0`` if explicitly unset.
    """
    tok = sym.strip()
    if tok in ("", "0", "-"):
        return 0
    val = table.get(tok, 0)
    if val <= 0:
        errors.append(f"{ctx}: unknown {label} {tok!r}")
        return 0
    return val


def _resolve_move_csv(
    cell: str,
    move_ids: dict[str, int],
    allow_empty: bool,
    label: str,
    ctx: str,
    errors: list[str],
) -> list[int]:
    """Resolve and deduplicate-check a comma-separated list of ``MOVE_*`` symbols.

    Args:
        cell: Raw CSV cell text.
        move_ids: Resolved ``MOVE_*`` enum map.
        allow_empty: Whether ``0``, ``-``, or empty cell is allowed.
        label: Field name for error messages.
        ctx: Line context string.
        errors: Accumulator list for validation errors.

    Returns:
        List of resolved positive integer move IDs in source order.
    """
    raw = cell.strip()
    if raw in ("", "0", "-"):
        if not allow_empty:
            errors.append(f"{ctx}: {label} must not be empty")
        return []
    out: list[int] = []
    seen: set[int] = set()
    for tok in raw.split(","):
        sym = tok.strip()
        mid = move_ids.get(sym, 0)
        if mid <= 0:
            errors.append(f"{ctx}: unknown {label} move {sym!r}")
            continue
        if mid in seen:
            errors.append(f"{ctx}: duplicate {label} move {sym!r}")
            continue
        seen.add(mid)
        out.append(mid)
    return out


def _generate_layer2_archetypes(
    src_ov_path: Path,
    out_path: Path,
    species_ids: dict[str, int],
    item_ids: dict[str, int],
    ability_ids: dict[str, int],
    move_ids: dict[str, int],
    type_ids: dict[str, int],
    sp_abilities_by_id: dict[int, list[str]],
    bal_abilities_by_id: dict[int, list[str]],
    base_learnsets_by_sp: dict[int, set[int]] | None = None,
    bonus_moves_by_sp: dict[int, set[int]] | None = None,
) -> dict[str, int]:
    """Generate mode-tagged ``ai_battle_archetypes.tsv`` from ``meta_overrides_src.tsv``.

    Parses ``#@ARCHETYPE`` (9 or 10 TAB fields) and ``#@PARTNER_COMBO`` (11 or 12 TAB
    fields). Validates every move against base learnset (plus ``bonus_moves.tsv`` when
    ``req_mode_mask & 0x10``) and every non-zero ability against vanilla abilities (plus
    ``balance_species.tsv`` when ``req_mode_mask & 0x02``).
    """
    if not src_ov_path.is_file():
        raise FileNotFoundError(f"missing meta_overrides_src.tsv: {src_ov_path}")

    lines = [
        "# Poketopia Battle AI Layer 2: Mode-tagged archetypes and partner-conditioned combos.",
        "# Source: #@ARCHETYPE / #@PARTNER_COMBO entries in meta_overrides_src.tsv.",
        ARCHETYPES_HEADER,
    ]
    errors: list[str] = []
    arch_rows = 0
    combo_rows = 0
    mode_gated_rows = 0
    arch_species: set[int] = set()

    def validate_legality(
        ctx: str,
        sid: int,
        ab_id: int,
        all_mids: list[int],
        req_mode_mask: int,
    ) -> None:
        if ab_id > 0:
            legal_abs = {
                ability_ids.get(sym, 0)
                for sym in sp_abilities_by_id.get(sid, ())
                if sym != "ABILITY_NONE"
            }
            if req_mode_mask & 0x02:
                for sym in bal_abilities_by_id.get(sid, ()):
                    if sym not in ("CUSTOM_BALANCE_ABILITY_KEEP", "ABILITY_NONE"):
                        legal_abs.add(ability_ids.get(sym, 0))
            if ab_id not in legal_abs:
                errors.append(f"{ctx}: ability_id={ab_id} illegal for species_id={sid} under mask={req_mode_mask:#x}")
        if base_learnsets_by_sp is not None:
            legal_mvs = set(base_learnsets_by_sp.get(sid, set()))
            if req_mode_mask & 0x10 and bonus_moves_by_sp is not None:
                legal_mvs |= bonus_moves_by_sp.get(sid, set())
            bad_mvs = [m for m in all_mids if m not in legal_mvs]
            if bad_mvs:
                errors.append(f"{ctx}: moves {bad_mvs} illegal for species_id={sid} under mask={req_mode_mask:#x}")

    for lineno, raw in enumerate(src_ov_path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not (line.startswith("#@ARCHETYPE\t") or line.startswith("#@PARTNER_COMBO\t")):
            continue
        ctx = f"{src_ov_path.name}:{lineno}"
        parts = line.split("\t")
        tag = parts[0]

        if tag == "#@ARCHETYPE":
            if len(parts) not in (9, 10):
                errors.append(f"{ctx}: #@ARCHETYPE expects 9 or 10 columns, got {len(parts)}")
                continue
            sp_sym, fmt_s, ab_s, it_s, ty_s, req_s, flex_s, wt_s = parts[1:9]
            mode_s = parts[9] if len(parts) == 10 else "0"
            sid = species_ids.get(sp_sym.strip(), 0)
            if sid <= 0:
                errors.append(f"{ctx}: unknown ARCHETYPE species {sp_sym!r}")
                continue
            try:
                fmt_mask = _parse_format_mask(fmt_s, ctx)
                req_mode_mask = _parse_layer2_mode_mask(mode_s, ctx)
            except ValueError as exc:
                errors.append(str(exc))
                continue
            ab_id = _resolve_optional_enum(ab_s, ability_ids, "ability", ctx, errors)
            it_id = _resolve_optional_enum(it_s, item_ids, "item", ctx, errors)
            ty_id = _resolve_optional_enum(ty_s, type_ids, "tera type", ctx, errors)
            req_ids = _resolve_move_csv(req_s, move_ids, False, "req_moves", ctx, errors)
            flex_ids = _resolve_move_csv(flex_s, move_ids, True, "flex_moves", ctx, errors)
            overlap = set(req_ids) & set(flex_ids)
            if overlap:
                errors.append(f"{ctx}: move IDs appear in both req and flex: {sorted(overlap)}")
            try:
                wt = int(wt_s.strip())
                if wt <= 0:
                    raise ValueError("weight must be positive")
            except ValueError as exc:
                errors.append(f"{ctx}: invalid prior_weight {wt_s!r} ({exc})")
                continue
            validate_legality(ctx, sid, ab_id, req_ids + flex_ids, req_mode_mask)
            lines.append(
                f"ARCHETYPE\t{sid}\t0\t{fmt_mask}\t{ab_id}\t{it_id}\t{ty_id}\t"
                f"{','.join(map(str, req_ids))}\t{','.join(map(str, flex_ids)) or '-'}\t0\t{wt}\t{req_mode_mask}"
            )
            arch_rows += 1
            if req_mode_mask != 0:
                mode_gated_rows += 1
            arch_species.add(sid)
        else:
            if len(parts) not in (11, 12):
                errors.append(f"{ctx}: #@PARTNER_COMBO expects 11 or 12 columns, got {len(parts)}")
                continue
            sp_sym, psp_sym, fmt_s, ab_s, it_s, ty_s, req_s, flex_s, pit_s, wt_s = parts[1:11]
            mode_s = parts[11] if len(parts) == 12 else "0"
            sid = species_ids.get(sp_sym.strip(), 0)
            psid = species_ids.get(psp_sym.strip(), 0)
            if sid <= 0:
                errors.append(f"{ctx}: unknown PARTNER_COMBO species {sp_sym!r}")
                continue
            if psid <= 0:
                errors.append(f"{ctx}: unknown PARTNER_COMBO partner species {psp_sym!r}")
                continue
            try:
                fmt_mask = _parse_format_mask(fmt_s, ctx)
                req_mode_mask = _parse_layer2_mode_mask(mode_s, ctx)
            except ValueError as exc:
                errors.append(str(exc))
                continue
            ab_id = _resolve_optional_enum(ab_s, ability_ids, "ability", ctx, errors)
            it_id = _resolve_optional_enum(it_s, item_ids, "item", ctx, errors)
            ty_id = _resolve_optional_enum(ty_s, type_ids, "tera type", ctx, errors)
            pit_id = _resolve_optional_enum(pit_s, item_ids, "partner item", ctx, errors)
            req_ids = _resolve_move_csv(req_s, move_ids, False, "req_moves", ctx, errors)
            flex_ids = _resolve_move_csv(flex_s, move_ids, True, "flex_moves", ctx, errors)
            overlap = set(req_ids) & set(flex_ids)
            if overlap:
                errors.append(f"{ctx}: move IDs appear in both req and flex: {sorted(overlap)}")
            try:
                wt = int(wt_s.strip())
                if wt <= 0:
                    raise ValueError("weight must be positive")
            except ValueError as exc:
                errors.append(f"{ctx}: invalid prior_weight {wt_s!r} ({exc})")
                continue
            validate_legality(ctx, sid, ab_id, req_ids + flex_ids, req_mode_mask)
            lines.append(
                f"PARTNER_COMBO\t{sid}\t{psid}\t{fmt_mask}\t{ab_id}\t{it_id}\t{ty_id}\t"
                f"{','.join(map(str, req_ids))}\t{','.join(map(str, flex_ids)) or '-'}\t{pit_id}\t{wt}\t{req_mode_mask}"
            )
            combo_rows += 1
            if req_mode_mask != 0:
                mode_gated_rows += 1

    if errors:
        raise ValueError("Layer 2 archetype validation failed:\n  " + "\n  ".join(errors))

    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return {
        "archetypes": arch_rows,
        "archetype_species": len(arch_species),
        "partner_combos": combo_rows,
        "archetypes_mode_gated": mode_gated_rows,
    }


def _parse_generated_learnables(
    header_path: Path,
    alias_map: dict[str, str],
) -> dict[str, list[str]]:
    """Parse ``src/data/custom/generated_learnables.h`` into species move lists.

    Args:
        header_path: Path to ``generated_learnables.h``.
        alias_map: Transitive ``SPECIES_*`` alias map from ``species.h``.

    Returns:
        Dict mapping ``SPECIES_*`` symbol (and canonical alias) to move symbols.

    Raises:
        FileNotFoundError: If ``header_path`` does not exist.
        ValueError: If pool or span tables cannot be parsed.
    """
    if not header_path.is_file():
        raise FileNotFoundError(f"missing generated_learnables.h: {header_path}")
    text = header_path.read_text(encoding="utf-8")
    pool_moves = re.findall(r"CUSTOM_LEARNABLE_PACK\((MOVE_[A-Z0-9_]+),\s*0x[0-9A-Fa-f]+u\)", text)
    spans = re.findall(
        r"\[(SPECIES_[A-Z0-9_]+)\]\s*=\s*\{\s*\.offset\s*=\s*(\d+)u,\s*\.count\s*=\s*(\d+)u\s*\}",
        text,
    )
    if not pool_moves or not spans:
        raise ValueError(f"failed to parse pool/spans from {header_path}")
    out: dict[str, list[str]] = {}
    for sp_sym, off_s, cnt_s in spans:
        off, cnt = int(off_s), int(cnt_s)
        moves = pool_moves[off:off + cnt]
        out[sp_sym] = moves
        canon = alias_map.get(sp_sym, sp_sym)
        out.setdefault(canon, moves)
    return out


# Abilities that grant instant Solar Beam (matching gen_species_rank.py).
_SUN_SETTER_ABS = frozenset({
    "ABILITY_DROUGHT", "ABILITY_ORICHALCUM_PULSE",
    "ABILITY_DESOLATE_LAND", "ABILITY_MEGA_SOL",
})

# Form suffixes stripped iteratively (longest first) to locate the closest parent
# learnset in generated_learnables.h before falling back to formSpeciesIdTable[0].
_FORM_LEARNSET_SUFFIXES: tuple[tuple[str, str], ...] = (
    ("_BUSTED_TOTEM", "_DISGUISED"),
    ("_MEGA_X", ""),
    ("_MEGA_Y", ""),
    ("_MEGA_Z", ""),
    ("_GMAX", ""),
    ("_MEGA", ""),
    ("_TOTEM", ""),
    ("_TERASTAL", ""),
    ("_STELLAR", ""),
    ("_ZEN", ""),
    ("_PRIMAL", ""),
    ("_ULTRA", ""),
    ("_LOW_KEY", ""),
    ("_BUSTED", "_DISGUISED"),
    ("_CROWNED", ""),
)


def _resolve_learnset_for_species(
    rec: Any,
    gl_map: dict[str, list[str]],
    alias_map: dict[str, str],
    form_base_map: dict[str, str],
) -> list[str] | None:
    """Resolve the closest legal learnset for ``rec`` from ``generated_learnables.h``.

    Tries direct symbol, transitive alias, iteratively stripped parent forms
    (so e.g. ``SPECIES_URSHIFU_RAPID_STRIKE_GMAX`` resolves to
    ``SPECIES_URSHIFU_RAPID_STRIKE`` and ``SPECIES_MAROWAK_ALOLA_TOTEM`` resolves
    to ``SPECIES_MAROWAK_ALOLA``), and finally ``formSpeciesIdTable[0]``.

    Args:
        rec: ``SpeciesRecord`` from ``gen_species_rank``.
        gl_map: Parsed ``generated_learnables.h`` symbol-to-moves map.
        alias_map: Transitive ``SPECIES_*`` alias map from ``constants/species.h``.
        form_base_map: ``formSpeciesIdTable`` symbol to first base entry map.

    Returns:
        List of ``MOVE_*`` symbols, or ``None`` if no learnset is found.
    """
    canon = alias_map.get(rec.symbol, rec.symbol)
    raw = gl_map.get(rec.symbol) or gl_map.get(canon)
    if raw:
        return raw

    cand = rec.symbol
    for _ in range(4):
        stripped = False
        for suf, repl in _FORM_LEARNSET_SUFFIXES:
            if cand.endswith(suf):
                nxt = cand[:-len(suf)] + repl
                nxt_canon = alias_map.get(nxt, nxt)
                raw = gl_map.get(nxt) or gl_map.get(nxt_canon)
                if raw:
                    return raw
                cand = nxt
                stripped = True
                break
        if not stripped:
            break

    if rec.form_species_table in form_base_map:
        base_sp = form_base_map[rec.form_species_table]
        return gl_map.get(base_sp) or gl_map.get(alias_map.get(base_sp, base_sp))
    return None


def _score_attack_move(
    mi: Any,
    rec: Any,
    ab: str,
    is_doubles: bool,
    prefer_phys: bool,
    excluded_spam_effects: frozenset[str] = frozenset(),
) -> float:
    """Estimate single-slot competitive score for a damaging move.

    Args:
        mi: ``MoveInfoRecord`` from ``gen_species_rank``.
        rec: ``SpeciesRecord`` from ``gen_species_rank``.
        ab: Selected ability symbol.
        is_doubles: True for Doubles scoring, False for Singles.
        prefer_phys: True when the species leans physical over special.
        excluded_spam_effects: Move effect names to exclude from auto-selection
            (sourced from ``gen_species_rank._EXCLUDED_SPAM_EFFECTS`` minus
            ``EFFECT_SUCKER_PUNCH``; ``EFFECT_SOLAR_BEAM`` remains allowed under Sun).

    Returns:
        Relative floating-point score (higher is better; ``-1000.0`` if excluded).
    """
    if mi.category == "DAMAGE_CATEGORY_STATUS" or mi.power <= 0:
        return -1000.0
    if mi.effect in excluded_spam_effects:
        if not (mi.effect == "EFFECT_SOLAR_BEAM" and ab in _SUN_SETTER_ABS):
            return -1000.0
    if mi.recharge:
        return -50.0
    eff_pow = float(mi.power)
    if mi.multi_hit:
        eff_pow *= 3.0 if ab == "ABILITY_SKILL_LINK" else 2.2
    elif mi.strike_count > 1:
        eff_pow *= float(mi.strike_count)
    if mi.always_crit:
        eff_pow *= 1.45
    acc = float(mi.accuracy) / 100.0 if 0 < mi.accuracy <= 100 else 1.0
    score = eff_pow * (0.55 + 0.45 * acc)
    if mi.move_type in rec.types:
        score *= 1.50 if ab != "ABILITY_ADAPTABILITY" else 1.85
    is_phys = (mi.category == "DAMAGE_CATEGORY_PHYSICAL")
    if is_phys != prefer_phys:
        score *= 0.62
    if is_doubles and mi.symbol in _SPREAD_MOVES:
        score += 24.0
    if mi.symbol in _PRIORITY_ATTACKS or mi.priority > 0:
        score += 22.0
    if mi.symbol in _PIVOT_MOVES:
        score += 20.0 if not is_doubles else 12.0
    if mi.symbol == "MOVE_KNOCK_OFF":
        score += 26.0
    if mi.symbol == "MOVE_FAKE_OUT" and is_doubles:
        score += 65.0
    if mi.symbol == "MOVE_BODY_PRESS" and rec.base_def >= 100:
        score += 28.0
    if mi.recoil_pct >= 33 and ab not in ("ABILITY_ROCK_HEAD", "ABILITY_MAGIC_GUARD"):
        score *= 0.88
    if mi.self_off_drop and ab != "ABILITY_CONTRARY":
        score *= 0.90
    if mi.thrash:
        # Lock-in moves (Outrage, Petal Dance, Thrash) risk confusion and Fairy/Steel traps.
        score *= 0.65
    if mi.explosion:
        score *= 0.25
    if mi.sheer_force and ab == "ABILITY_SHEER_FORCE":
        score *= 1.25
    if mi.punching and ab == "ABILITY_IRON_FIST":
        score *= 1.15
    if mi.biting and ab == "ABILITY_STRONG_JAW":
        score *= 1.30
    if mi.slicing and ab == "ABILITY_SHARPNESS":
        score *= 1.30
    if mi.sound and ab == "ABILITY_PUNK_ROCK":
        score *= 1.25
    if mi.makes_contact and ab == "ABILITY_TOUGH_CLAWS":
        score *= 1.20
    return score


def _synthesize_4moves_and_item(
    rec: Any,
    ab: str,
    pool_syms: list[str],
    move_infos: dict[str, Any],
    item_ids: dict[str, int],
    type_ids: dict[str, int],
    is_doubles: bool,
    excluded_spam_effects: frozenset[str] = frozenset(),
) -> tuple[list[str], int, int]:
    """Synthesize a legal 4-move build, held item, and Tera type for one species.

    Follows the same 4-slot build archetype structure evaluated by
    ``gen_species_rank._eval_4slot_builds`` (STAB core + Doubles Protect/utility
    or Singles setup/pivot/hazard/recovery slots).

    Args:
        rec: ``SpeciesRecord`` for the species.
        ab: Best selected ``ABILITY_*`` symbol for the format.
        pool_syms: Deduplicated legal ``MOVE_*`` symbols for this species.
        move_infos: Mapping of ``MOVE_*`` -> ``MoveInfoRecord``.
        item_ids: Resolved ``ITEM_*`` enum map.
        type_ids: Resolved ``TYPE_*`` enum map.
        is_doubles: True for Doubles build, False for Singles.

    Returns:
        Tuple ``(chosen_moves, item_id, tera_type_id)`` where ``chosen_moves``
        has up to 4 distinct moves drawn strictly from ``pool_syms``.
    """
    pool_set = set(pool_syms)
    hp, atk, dfn, spa, spd, spe = (
        rec.base_hp, rec.base_atk, rec.base_def, rec.base_spa, rec.base_spd, rec.base_spe
    )
    has_power_ab = ab in ("ABILITY_HUGE_POWER", "ABILITY_PURE_POWER")
    eff_atk = atk * 2 if has_power_ab else atk
    prefer_phys = eff_atk >= spa
    bulk_sum = hp + dfn + spd
    usable = [m for m in pool_syms if m not in _TRASH_MOVES]
    if not usable:
        usable = list(pool_syms)

    # Rank damaging attacks by STAB/stat-alignment/format synergy, excluding spam effects.
    ranked_atk: list[tuple[float, str]] = []
    for ms in usable:
        mi = move_infos.get(ms)
        if mi is None or mi.category == "DAMAGE_CATEGORY_STATUS" or mi.power <= 0:
            continue
        sc = _score_attack_move(mi, rec, ab, is_doubles, prefer_phys, excluded_spam_effects)
        if sc <= -900.0:
            continue
        ranked_atk.append((sc, ms))
    ranked_atk.sort(key=lambda pair: (-pair[0], pair[1]))

    # Choose up to 2 best distinct-type STAB/primary attacks first, then utility slots.
    chosen: list[str] = []
    covered_types: set[str] = set()

    def add_move(ms: str) -> None:
        if ms in pool_set and ms not in chosen and len(chosen) < 4:
            chosen.append(ms)
            mi = move_infos.get(ms)
            if mi is not None and mi.category != "DAMAGE_CATEGORY_STATUS":
                covered_types.add(mi.move_type)

    if is_doubles and "MOVE_FAKE_OUT" in pool_set:
        add_move("MOVE_FAKE_OUT")
    if is_doubles:
        for pm in ("MOVE_SPIKY_SHIELD", "MOVE_BURNING_BULWARK", "MOVE_KINGS_SHIELD",
                   "MOVE_BANEFUL_BUNKER", "MOVE_PROTECT", "MOVE_DETECT"):
            if pm in pool_set:
                add_move(pm)
                break

    # Pick primary STAB attack.
    for _, ms in ranked_atk:
        mi = move_infos[ms]
        if mi.move_type in rec.types:
            add_move(ms)
            break
    if not chosen or (len(chosen) == 1 and chosen[0] in _PROTECT_MOVES):
        if ranked_atk:
            add_move(ranked_atk[0][1])

    # Add up to 1 strong format-specific support/setup/pivot/hazard/recovery slot.
    def add_first_present(candidates: tuple[str, ...] | list[str]) -> bool:
        for cm in candidates:
            if cm in pool_set and cm not in chosen and len(chosen) < 4:
                add_move(cm)
                return True
        return False

    if is_doubles:
        if spe <= 60 and bulk_sum >= 230 and "MOVE_TRICK_ROOM" in pool_set:
            add_move("MOVE_TRICK_ROOM")
        elif any(m in pool_set for m in _REDIRECT_MOVES):
            add_first_present(["MOVE_FOLLOW_ME", "MOVE_RAGE_POWDER"])
        elif "MOVE_TAILWIND" in pool_set and (ab == "ABILITY_PRANKSTER" or spe >= 85):
            add_move("MOVE_TAILWIND")
        elif "MOVE_SPORE" in pool_set:
            add_move("MOVE_SPORE")
        elif "MOVE_WIDE_GUARD" in pool_set and bulk_sum >= 245:
            add_move("MOVE_WIDE_GUARD")
        elif "MOVE_PARTING_SHOT" in pool_set:
            add_move("MOVE_PARTING_SHOT")
    else:
        if "MOVE_SHELL_SMASH" in pool_set and max(eff_atk, spa) >= 65:
            add_move("MOVE_SHELL_SMASH")
        elif dfn >= 115 and "MOVE_IRON_DEFENSE" in pool_set and "MOVE_BODY_PRESS" in pool_set:
            add_move("MOVE_IRON_DEFENSE")
            add_move("MOVE_BODY_PRESS")
        elif prefer_phys and any(m in pool_set for m in _SETUP_ATK_MOVES) and eff_atk >= 80:
            add_first_present([
                "MOVE_DRAGON_DANCE", "MOVE_VICTORY_DANCE", "MOVE_SHIFT_GEAR",
                "MOVE_SWORDS_DANCE", "MOVE_BULK_UP", "MOVE_COIL", "MOVE_TIDY_UP",
            ])
        elif not prefer_phys and any(m in pool_set for m in _SETUP_SPA_MOVES) and spa >= 80:
            add_first_present([
                "MOVE_GEOMANCY", "MOVE_QUIVER_DANCE", "MOVE_TAIL_GLOW",
                "MOVE_NASTY_PLOT", "MOVE_TORCH_SONG",
            ])
        elif any(m in pool_set for m in _SETUP_MIX_MOVES) and bulk_sum >= 230:
            add_first_present(["MOVE_CALM_MIND", "MOVE_CLANGOROUS_SOUL", "MOVE_NO_RETREAT"])
        elif "MOVE_CEASELESS_EDGE" in pool_set:
            add_move("MOVE_CEASELESS_EDGE")
        elif "MOVE_STEALTH_ROCK" in pool_set and bulk_sum >= 235 and max(eff_atk, spa) < 120:
            add_move("MOVE_STEALTH_ROCK")
        elif bulk_sum >= 240 and any(m in pool_set for m in _RECOVERY_MOVES):
            add_first_present([
                "MOVE_RECOVER", "MOVE_ROOST", "MOVE_SLACK_OFF", "MOVE_SOFT_BOILED",
                "MOVE_SHORE_UP", "MOVE_STRENGTH_SAP", "MOVE_SYNTHESIS", "MOVE_MOONLIGHT",
                "MOVE_MORNING_SUN", "MOVE_WISH",
            ])

    # Add best distinct-type STAB/coverage attacks until 4 moves are filled.
    for _, ms in ranked_atk:
        if len(chosen) >= 4:
            break
        mi = move_infos[ms]
        if mi.move_type not in covered_types:
            add_move(ms)
    for _, ms in ranked_atk:
        if len(chosen) >= 4:
            break
        add_move(ms)

    # Final fallback from status/utility moves then any remaining learnable move.
    fallback_order = (
        sorted(pool_set & _STATUS_MOVES)
        + sorted(pool_set & (_GOOD_SUPPORT_DOUBLES if is_doubles else _GOOD_SUPPORT_SINGLES))
        + sorted(pool_set & _PIVOT_MOVES)
        + sorted(pool_set & _REMOVAL_MOVES)
        + sorted(pool_set & _HAZARD_MOVES)
        + sorted(pool_set & _RECOVERY_MOVES)
        + usable
        + pool_syms
    )
    for ms in fallback_order:
        if len(chosen) >= 4:
            break
        add_move(ms)

    # Select sensible Phase-1 held item from archetype signals.
    has_protect = any(m in _PROTECT_MOVES for m in chosen)
    has_status = any(
        (move_infos.get(m) is not None and move_infos[m].category == "DAMAGE_CATEGORY_STATUS")
        for m in chosen
    )
    if rec.can_evolve and bulk_sum >= 180:
        item_sym = "ITEM_EVIOLITE"
    elif not is_doubles and ("TYPE_BUG" in rec.types or "TYPE_FIRE" in rec.types or "TYPE_ICE" in rec.types or "TYPE_FLYING" in rec.types) and has_status:
        item_sym = "ITEM_HEAVY_DUTY_BOOTS"
    elif "MOVE_REFLECT" in chosen and "MOVE_LIGHT_SCREEN" in chosen:
        item_sym = "ITEM_LIGHT_CLAY"
    elif not has_status and not has_protect and bulk_sum >= 250 and max(eff_atk, spa) >= 85:
        item_sym = "ITEM_ASSAULT_VEST"
    elif not has_status and not has_protect and 70 <= spe <= 112 and max(eff_atk, spa) >= 95:
        item_sym = "ITEM_CHOICE_SCARF"
    elif not has_status and not has_protect and prefer_phys and eff_atk >= 105:
        item_sym = "ITEM_CHOICE_BAND"
    elif not has_status and not has_protect and not prefer_phys and spa >= 105:
        item_sym = "ITEM_CHOICE_SPECS"
    elif bulk_sum >= 245 and has_status:
        item_sym = "ITEM_SITRUS_BERRY" if is_doubles else "ITEM_LEFTOVERS"
    elif max(eff_atk, spa) >= 95 and spe >= 90 and bulk_sum <= 215:
        item_sym = "ITEM_FOCUS_SASH"
    else:
        item_sym = "ITEM_LIFE_ORB" if max(eff_atk, spa) >= 90 else "ITEM_LEFTOVERS"
    item_id = item_ids.get(item_sym, 0)

    # Pick primary STAB Tera for offensive breakers or defensive flip for bulkier mons.
    if max(eff_atk, spa) >= 105 and spe >= 85:
        tera_sym = rec.types[0]
    else:
        tera_sym = _DEFENSIVE_TERA_MAP.get(rec.types[0], rec.types[0])
    tera_id = type_ids.get(tera_sym, 0)

    return chosen, item_id, tera_id


def _load_layer1_modal_abilities(
    emerald_root: Path,
    species_ids: dict[str, int],
    sp_abilities_by_id: dict[int, list[str]],
) -> dict[tuple[int, int], dict[str, int]]:
    """Count observed Layer 1 (rosters_sets.tsv) ability usage per (species_id, format_mask).

    Args:
        emerald_root: Root of emerald-poketopia repository.
        species_ids: Resolved ``SPECIES_*`` enum map.
        sp_abilities_by_id: Map of ``species_id -> [slot0, slot1, hidden]``.

    Returns:
        Dict mapping ``(species_id, FMT_SINGLES|FMT_DOUBLES)`` to ``{ability_sym: weight_sum}``.
    """
    sets_path = emerald_root / "tools" / "custom_colosseum" / "rosters_sets.tsv"
    counts: dict[tuple[int, int], dict[str, int]] = {}
    if not sets_path.is_file():
        return counts
    _, alias_map = parse_species_aliases(emerald_root / "include" / "constants" / "species.h")
    rows = _read_tsv_dicts(sets_path)
    for row in rows:
        # Exclude mode-conditional variants so vanilla Layer 3 fallback abilities stay unpolluted.
        cond_raw = row.get("cond_expr", "").strip()
        if cond_raw and cond_raw != "ALWAYS":
            continue
        sp_raw = row.get("species", "").strip()
        sp_sym = alias_map.get(sp_raw, sp_raw)
        sid = species_ids.get(sp_sym, 0)
        if sid <= 0:
            continue
        ab_slots = sp_abilities_by_id.get(sid)
        if not ab_slots:
            continue
        try:
            slot = int(row.get("ability_slot", "0"))
        except ValueError:
            slot = 0
        if not (0 <= slot < len(ab_slots)):
            slot = 0
        ab_sym = ab_slots[slot]
        if not ab_sym or ab_sym == "ABILITY_NONE":
            continue
        try:
            weight = max(1, int(row.get("weight", "1")))
        except ValueError:
            weight = 1
        fmt_str = (row.get("format") or row.get("format_scope") or "ALL").strip().upper()
        fmts = (FMT_SINGLES,) if fmt_str == "SINGLES" else ((FMT_DOUBLES,) if fmt_str == "DOUBLES" else (FMT_SINGLES, FMT_DOUBLES))
        for fm in fmts:
            bucket = counts.setdefault((sid, fm), {})
            bucket[ab_sym] = bucket.get(ab_sym, 0) + weight
    return counts


def _generate_layer3_species_builds(
    cpp: str,
    emerald_root: Path,
    out_path: Path,
    species_ids: dict[str, int],
    item_ids: dict[str, int],
    ability_ids: dict[str, int],
    move_ids: dict[str, int],
    type_ids: dict[str, int],
    str_defs: list[str],
    layer1_modal_abilities: dict[tuple[int, int], dict[str, int]] | None = None,
) -> dict[str, int]:
    """Generate ``ai_battle_species_builds.tsv`` for all active ROM species.

    Imports ``gen_species_rank`` with bytecode disabled so the read-only ROM
    repository is never mutated, and scores each candidate ability via
    ``_compute_combat_physics`` + ``_eval_4slot_builds``.

    Args:
        cpp: Path to C preprocessor executable.
        emerald_root: Root of emerald-poketopia repository.
        out_path: Destination path for ``ai_battle_species_builds.tsv``.
        species_ids: Resolved ``SPECIES_*`` enum map.
        item_ids: Resolved ``ITEM_*`` enum map.
        ability_ids: Resolved ``ABILITY_*`` enum map.
        move_ids: Resolved ``MOVE_*`` enum map.
        type_ids: Resolved ``TYPE_*`` enum map.
        str_defs: Preprocessor string-macro stubs.

    Returns:
        Summary counts for emitted rows and covered species.

    Raises:
        ValueError: If any species has an empty resolved learnset or unresolved move.
    """
    rank_dir = str(emerald_root / "tools" / "custom_species_rank")
    prev_dont_write = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    added_path = False
    try:
        if rank_dir not in sys.path:
            sys.path.insert(0, rank_dir)
            added_path = True
        import gen_species_rank as gsr
    finally:
        sys.dont_write_bytecode = prev_dont_write
        if added_path and rank_dir in sys.path:
            sys.path.remove(rank_dir)

    _, move_infos = gsr._parse_moves_info(cpp, emerald_root, str_defs)
    ability_ratings = gsr.parse_ability_ratings(cpp, emerald_root, str_defs)
    excluded_spam_effects = frozenset(gsr._EXCLUDED_SPAM_EFFECTS) - {"EFFECT_SUCKER_PUNCH"}
    records = gsr.extract_species_records(cpp, emerald_root, species_ids, type_ids, str_defs)
    _, alias_map = parse_species_aliases(emerald_root / "include" / "constants" / "species.h")
    form_base_map = parse_form_table_base_species(emerald_root)
    gl_map = _parse_generated_learnables(
        emerald_root / "src" / "data" / "custom" / "generated_learnables.h",
        alias_map,
    )

    lines = [
        "# Poketopia Battle AI Layer 3: Auto 4-move builds + legal learnset fallback (all species).",
        "# format_mask: 1=SINGLES, 2=DOUBLES. learnset_csv: sorted deduplicated MOVE_* integer IDs.",
        SPECIES_BUILDS_HEADER,
    ]
    missing_learnsets: list[str] = []
    emitted = 0

    for sid in sorted(records.keys()):
        rec = records[sid]
        if sid <= 0 or rec.symbol == "SPECIES_EGG" or rec.base_hp <= 0:
            continue

        # Resolve learnset directly, via alias, closest parent form, or formSpeciesIdTable base entry.
        raw_moves = _resolve_learnset_for_species(rec, gl_map, alias_map, form_base_map)
        if not raw_moves:
            missing_learnsets.append(rec.symbol)
            continue

        # Deduplicate while validating every move symbol against compiled MOVE_* IDs.
        move_sym_by_id: dict[int, str] = {}
        for ms in raw_moves:
            mid = move_ids.get(ms, 0)
            if mid > 0:
                move_sym_by_id.setdefault(mid, ms)
        if not move_sym_by_id:
            missing_learnsets.append(rec.symbol)
            continue
        sorted_mids = sorted(move_sym_by_id.keys())
        pool_syms = [move_sym_by_id[mid] for mid in sorted_mids]
        pool_set = set(pool_syms)
        learnset_csv = ",".join(str(mid) for mid in sorted_mids)

        eff_stats = (rec.base_hp, rec.base_atk, rec.base_def, rec.base_spa, rec.base_spd, rec.base_spe)
        cand_abs = [a for a in rec.abilities if a and a != "ABILITY_NONE"]
        if not cand_abs:
            cand_abs = ["ABILITY_NONE"]

        scored_s: list[tuple[str, float]] = []
        scored_d: list[tuple[str, float]] = []
        for ab in dict.fromkeys(cand_abs):
            phys_s = gsr._compute_combat_physics(rec, ab, eff_stats, pool_set, move_infos, False, False)
            phys_d = gsr._compute_combat_physics(rec, ab, eff_stats, pool_set, move_infos, True, False)
            ms_score, md_score = gsr._eval_4slot_builds(rec, ab, eff_stats, pool_set, phys_s, phys_d)
            scored_s.append((ab, ms_score))
            scored_d.append((ab, md_score))

        # Select best ability per format; break ties & near-ties (<= 0.5 physics delta)
        # generically via Layer 1 modal set frequency, then ROM aiRating, then exact score.
        def _pick_best_ability(scored: list[tuple[str, float]], fmt_mask: int) -> str:
            max_sc = max(sc for _, sc in scored)
            modal_map = (layer1_modal_abilities or {}).get((sid, fmt_mask), {})
            near_best = [(ab, sc) for ab, sc in scored if sc >= max_sc - 0.5]
            near_best.sort(
                key=lambda pair: (
                    modal_map.get(pair[0], 0),
                    ability_ratings.get(pair[0], 0),
                    pair[1],
                ),
                reverse=True,
            )
            return near_best[0][0]

        best_ab_s = _pick_best_ability(scored_s, FMT_SINGLES)
        best_ab_d = _pick_best_ability(scored_d, FMT_DOUBLES)

        for fmt_mask, is_doubles, best_ab in (
            (FMT_SINGLES, False, best_ab_s),
            (FMT_DOUBLES, True, best_ab_d),
        ):
            chosen_syms, item_id, tera_id = _synthesize_4moves_and_item(
                rec,
                best_ab,
                pool_syms,
                move_infos,
                item_ids,
                type_ids,
                is_doubles,
                excluded_spam_effects,
            )
            chosen_ids = [move_ids[ms] for ms in chosen_syms]
            while len(chosen_ids) < 4:
                chosen_ids.append(0)
            ab_id = ability_ids.get(best_ab, 0)
            lines.append(
                f"{sid}\t{fmt_mask}\t{ab_id}\t{item_id}\t{tera_id}\t"
                f"{chosen_ids[0]}\t{chosen_ids[1]}\t{chosen_ids[2]}\t{chosen_ids[3]}\t{learnset_csv}"
            )
            emitted += 1

    if missing_learnsets:
        raise ValueError(
            f"Layer 3 missing learnsets for {len(missing_learnsets)} species: {missing_learnsets[:20]}"
        )

    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return {"species_build_rows": emitted, "species_covered": emitted // 2}


def generate_ai_battle_metadata(
    emerald_root: Path,
    out_dir: Path,
    src_assets_dir: Path,
) -> dict[str, int]:
    """Build all 3 layers of battle AI knowledge TSVs and sync weight configs.

    Args:
        emerald_root: Root path of emerald-poketopia repository (read-only).
        out_dir: Destination directory (e.g. ``build/poketopia_assets``).
        src_assets_dir: Source directory holding ``meta_overrides_src.tsv`` and
            ``battle_weights_{singles,doubles}.tsv``.

    Returns:
        Dictionary of emitted counts for build summary logging.

    Raises:
        ValueError: If any source symbol cannot be resolved or validation fails.
        FileNotFoundError: If a required input file is missing.
    """
    cpp = find_cpp()
    out_dir.mkdir(parents=True, exist_ok=True)
    str_defs = ["-D_(x)=__STR__(x)", "-DCOMPOUND_STRING(x)=__STR__(x)", "-DITEM_NAME(x)=__STR__(x)"]

    enum_pp = run_cpp(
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
    species_ids = parse_enum_values(enum_pp, "SPECIES_")
    item_ids = parse_enum_values(enum_pp, "ITEM_")
    ability_ids = parse_enum_values(enum_pp, "ABILITY_")
    move_ids = parse_enum_values(enum_pp, "MOVE_")
    type_ids = parse_enum_values(enum_pp, "TYPE_")
    nature_ids = _parse_nature_defines(emerald_root / "include" / "constants" / "pokemon.h")

    # Map species ID -> [slot0, slot1, hidden] ability symbols for Layer 1 slot lookup.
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
    sp_abilities_by_id: dict[int, list[str]] = {}
    for enum_name, block in extract_designated_entries(sp_pp, "SPECIES_"):
        sid = species_ids.get(enum_name, 0)
        if sid <= 0:
            continue
        am = re.search(r"\.abilities\s*=\s*\{([^}]*)\}", block)
        ab_names = re.findall(r"\b(ABILITY_[A-Z0-9_]+)\b", am.group(1)) if am else []
        while len(ab_names) < 3:
            ab_names.append("ABILITY_NONE")
        sp_abilities_by_id[sid] = ab_names[:3]

    bal_abilities_by_id = _load_balance_species_abilities(out_dir / "balance_species.tsv", ability_ids)
    item_gimmicks = _parse_item_gimmick_flags(cpp, emerald_root, item_ids, str_defs)

    counts: dict[str, int] = {}
    bonus_counts, bonus_moves_by_sp = _generate_bonus_moves_numeric(
        out_dir / "bonus_moves.tsv",
        out_dir / "ai_battle_bonus_moves.tsv",
        move_ids,
    )
    counts.update(bonus_counts)
    layer1_modal_abilities = _load_layer1_modal_abilities(emerald_root, species_ids, sp_abilities_by_id)
    l3_out = _generate_layer3_species_builds(
        cpp,
        emerald_root,
        out_dir / "ai_battle_species_builds.tsv",
        species_ids,
        item_ids,
        ability_ids,
        move_ids,
        type_ids,
        str_defs,
        layer1_modal_abilities=layer1_modal_abilities,
    )
    counts.update(l3_out)
    # Re-read Layer 3 learnset ID sets so Layer 2 validates moves against exact emitted tables.
    base_learnsets_by_sp: dict[int, set[int]] = {}
    for raw in (out_dir / "ai_battle_species_builds.tsv").read_text(encoding="utf-8").splitlines():
        if not raw.strip() or raw.startswith("#") or raw.startswith("species_id\t"):
            continue
        cols = raw.split("\t")
        if len(cols) == 10:
            sid = int(cols[0])
            if sid not in base_learnsets_by_sp:
                base_learnsets_by_sp[sid] = {int(m) for m in cols[9].split(",") if m}

    counts.update(
        _generate_layer1_npc_sets(
            emerald_root,
            out_dir / "ai_battle_npc_sets.tsv",
            species_ids,
            item_ids,
            ability_ids,
            move_ids,
            type_ids,
            nature_ids,
            sp_abilities_by_id,
            bal_abilities_by_id,
            item_gimmicks,
        )
    )
    counts.update(
        _generate_layer2_archetypes(
            src_assets_dir / "meta_overrides_src.tsv",
            out_dir / "ai_battle_archetypes.tsv",
            species_ids,
            item_ids,
            ability_ids,
            move_ids,
            type_ids,
            sp_abilities_by_id,
            bal_abilities_by_id,
            base_learnsets_by_sp,
            bonus_moves_by_sp,
        )
    )

    weights_copied = 0
    for fname in ("battle_weights_singles.tsv", "battle_weights_doubles.tsv"):
        src_wt = src_assets_dir / fname
        if src_wt.is_file():
            shutil.copy2(src_wt, out_dir / fname)
            weights_copied += 1
    counts["battle_weights"] = weights_copied
    return counts


def main() -> int:
    """CLI entrypoint for standalone battle AI metadata generation."""
    parser = argparse.ArgumentParser(description="Generate 3-layer Poketopia battle AI TSV assets.")
    parser.add_argument("--emerald", type=Path, required=True, help="Path to emerald-poketopia root.")
    parser.add_argument("--out", type=Path, required=True, help="Output assets directory.")
    args = parser.parse_args()

    counts = generate_ai_battle_metadata(
        args.emerald.resolve(),
        args.out.resolve(),
        Path(__file__).resolve().parent,
    )
    print(
        f"ai_battle_meta: npc_sets={counts['npc_sets']} "
        f"(pools={counts['npc_pools_active']}/{counts['npc_pools_active'] + counts['npc_pools_skipped']}, "
        f"overlays={counts['npc_overlays_applied']}, stacked={counts['npc_overlays_stacked']}) "
        f"archetypes={counts['archetypes']} (species={counts['archetype_species']}, "
        f"mode_gated={counts['archetypes_mode_gated']}) "
        f"combos={counts['partner_combos']} "
        f"builds={counts['species_build_rows']} (species={counts['species_covered']}) "
        f"bonus_moves={counts['bonus_moves_rows']} "
        f"weights={counts['battle_weights']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
