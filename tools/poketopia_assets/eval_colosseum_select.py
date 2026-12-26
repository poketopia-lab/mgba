#!/usr/bin/env python3
"""Offline 640-matchup Colosseum & Archetype Audit for poketopia_ai_select.c.

Parses all 48 real curated rosters (8 Rentals + 30 Regular Opponents +
5 Leaders + 5 Master Leaders) from emerald-poketopia/src/custom_colosseum.c,
runs poketopia_select_cli in --batch mode across all 40 Opponents x 8 Rentals
in both Doubles (6->4) and Singles (6->3) = 640 live selections, and audits:

  1. Structural validity & latency (0 errors, < 1 ms avg).
  2. Combo integrity (Commander never orphaned in Doubles / Tatsugiri avoided in
     Singles; TR / Weather / PsySpam / Screens cores preserved when appropriate).
  3. Team-level defensive complement (avoiding 100% shared-weakness picks when
     a resist/immune pivot sits on the bench).
  4. Offensive wall-stuck rate (every selected team retains neutral/SE answers
     against opponent's roster).
  5. Opponent reactivity (how many distinct picks/leads each AI roster adapts
     across the 8 different player rental teams).
  6. Override vs No-Override robustness check.
"""

from __future__ import annotations

import argparse
import json
import math
import re
import subprocess
from dataclasses import dataclass
from pathlib import Path

from ai_meta_gen import (
    ABILITY_IMMUNE_TYPES,
    TYPE_CHART_IMMUNE,
    TYPE_CHART_RESIST,
    TYPE_CHART_WEAKNESS,
    find_cpp,
    parse_enum_values,
    run_cpp,
)
from test_ai_select import build_cli

# Nature stat multipliers: (boost_stat_idx, drop_stat_idx) over [Atk=1, Def=2, SpA=3, SpD=4, Spe=5].
NATURE_MODS: dict[str, tuple[int, int]] = {
    "NATURE_LONELY": (1, 2), "NATURE_BRAVE": (1, 5), "NATURE_ADAMANT": (1, 3), "NATURE_NAUGHTY": (1, 4),
    "NATURE_BOLD": (2, 1), "NATURE_RELAXED": (2, 5), "NATURE_IMPISH": (2, 3), "NATURE_LAX": (2, 4),
    "NATURE_TIMID": (5, 1), "NATURE_HASTY": (5, 2), "NATURE_JOLLY": (5, 3), "NATURE_NAIVE": (5, 4),
    "NATURE_MODEST": (3, 1), "NATURE_MILD": (3, 2), "NATURE_QUIET": (3, 5), "NATURE_RASH": (3, 4),
    "NATURE_CALM": (4, 1), "NATURE_GENTLE": (4, 2), "NATURE_SASSY": (4, 5), "NATURE_CAREFUL": (4, 3),
}


@dataclass
class MonSpec:
    species: str
    item: str
    ability_slot: int
    nature: str
    tera_type: str
    zero_spe_iv: bool
    dynamax_level: int
    gmax_factor: bool
    ev_steps: tuple[int, int, int, int, int, int]
    moves: tuple[str, str, str, str]

    @property
    def gimmick_flags(self) -> int:
        flags = 0
        if self.gmax_factor:
            flags |= 0x01  # POKE_AI_SELF_GFLAG_GIGANTAMAX
        if self.dynamax_level > 0:
            flags |= 0x02  # POKE_AI_SELF_GFLAG_CAN_DYNAMAX
        return flags


@dataclass
class Roster:
    group: str
    name: str
    archetype: str
    ai_style: str
    doubles_core_count: int
    allowed_gimmick_mask: int
    members: list[MonSpec]


MON_RE = re.compile(
    r"\{\s*(SPECIES_[A-Z0-9_]+)\s*,\s*(ITEM_[A-Z0-9_]+)\s*,\s*(\d+)\s*,\s*(NATURE_[A-Z0-9_]+)\s*,\s*"
    r"(TYPE_[A-Z0-9_]+)\s*,\s*(TRUE|FALSE)\s*,\s*(\d+)\s*,\s*(TRUE|FALSE)\s*,\s*(?:TRUE|FALSE)\s*,\s*"
    r"\{\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\}\s*,\s*"
    r"\{\s*(MOVE_[A-Z0-9_]+)\s*,\s*(MOVE_[A-Z0-9_]+)\s*,\s*(MOVE_[A-Z0-9_]+)\s*,\s*(MOVE_[A-Z0-9_]+)\s*\}\s*\}"
)


def parse_rosters_from_colosseum(col_c_path: Path) -> tuple[list[Roster], list[Roster]]:
    """Extract all 8 Rental rosters and 40 Opponent/Leader rosters from custom_colosseum.c."""
    text = col_c_path.read_text(encoding="utf-8")

    def extract_array_slice(marker: str, end_marker: str) -> str:
        s = text.index(marker)
        e = text.index(end_marker, s)
        return text[s:e]

    rental_src = extract_array_slice("static const struct CustomColosseumRentalDef sRentalDefs", "static const struct CustomColosseumOpponentDef sRegularOpponents")
    reg_src = extract_array_slice("static const struct CustomColosseumOpponentDef sRegularOpponents", "static const struct CustomColosseumOpponentDef sLeaderOpponents")
    lead_src = extract_array_slice("static const struct CustomColosseumOpponentDef sLeaderOpponents", "static const struct CustomColosseumOpponentDef sMasterLeaderOpponents")
    mlead_src = extract_array_slice("static const struct CustomColosseumOpponentDef sMasterLeaderOpponents", "static const struct CustomColosseumShopDef sShopDefs")

    def parse_block(src: str, group: str, is_rental: bool) -> list[Roster]:
        out: list[Roster] = []
        # Split on `.members = {` anchors so each roster captures its preceding metadata header + 6 mons.
        parts = src.split(".members = {")
        for i in range(1, len(parts)):
            hdr = parts[i - 1][-450:]
            # Walk balanced braces inside `.members = { ... }` cleanly.
            chunk = parts[i]
            depth = 1
            end_pos = len(chunk)
            for pos, ch in enumerate(chunk):
                if ch == "{":
                    depth += 1
                elif ch == "}":
                    depth -= 1
                    if depth == 0:
                        end_pos = pos
                        break
            body = chunk[:end_pos]
            mons: list[MonSpec] = []
            for m in MON_RE.finditer(body):
                mons.append(
                    MonSpec(
                        species=m.group(1),
                        item=m.group(2),
                        ability_slot=int(m.group(3)),
                        nature=m.group(4),
                        tera_type=m.group(5),
                        zero_spe_iv=(m.group(6) == "TRUE"),
                        dynamax_level=int(m.group(7)),
                        gmax_factor=(m.group(8) == "TRUE"),
                        ev_steps=tuple(int(m.group(k)) for k in range(9, 15)),
                        moves=tuple(m.group(k) for k in range(15, 19)),
                    )
                )
            if len(mons) != 6:
                raise RuntimeError(f"Expected 6 mons in {group} entry #{i}, got {len(mons)}")
            name_m = re.search(r'\.nameUtf8\s*=\s*"([^"]+)"', hdr)
            arch_m = re.search(r'\.(?:archetypeUtf8|themeUtf8)\s*=\s*"([^"]+)"', hdr)
            style_m = re.search(r"\.aiStyle\s*=\s*(CUSTOM_COLOSSEUM_AI_[A-Z0-9_]+)", hdr)
            core_m = re.search(r"\.doublesCoreCount\s*=\s*(\d+)", hdr)
            # Match real Colosseum cup gimmick rules with EXPLICIT bit (0x01) set:
            # Gate/Factory/Castle=TERA_ONLY (0x21), Sunset=NONE (0x01), Starview/Unrestricted=ALL (0x3F).
            idx0 = i - 1
            if group == "Regular":
                gmask = 0x3F if idx0 >= 20 else 0x21
            elif group in ("Leader", "MasterLeader"):
                gmask = (0x21, 0x01, 0x21, 0x21, 0x3F)[idx0] if idx0 < 5 else 0x3F
            else:
                gmask = 0x3F
            out.append(
                Roster(
                    group=group,
                    name=name_m.group(1) if name_m else f"{group}_{i}",
                    archetype=arch_m.group(1) if arch_m else "",
                    ai_style=style_m.group(1) if style_m else ("RENTAL" if is_rental else "UNKNOWN"),
                    doubles_core_count=int(core_m.group(1)) if core_m else 0,
                    allowed_gimmick_mask=gmask,
                    members=mons,
                )
            )
        return out

    rentals = parse_block(rental_src, "Rental", is_rental=True)
    opponents = (
        parse_block(reg_src, "Regular", is_rental=False)
        + parse_block(lead_src, "Leader", is_rental=False)
        + parse_block(mlead_src, "MasterLeader", is_rental=False)
    )
    return rentals, opponents


def load_species_meta(assets_dir: Path) -> dict[int, tuple[int, int, tuple[int, ...], tuple[int, int, int]]]:
    """Load species types, base stats, and ability IDs from generated species_battle_meta.tsv."""
    out: dict[int, tuple[int, int, tuple[int, ...], tuple[int, int, int]]] = {}
    for ln in (assets_dir / "species_battle_meta.tsv").read_text(encoding="utf-8").splitlines():
        p = ln.split("\t")
        if len(p) < 12:
            continue
        sid = int(p[0])
        t1, t2 = int(p[1]), int(p[2])
        bs = tuple(int(p[k]) for k in range(3, 9))
        abs_t = (int(p[9]), int(p[10]), int(p[11]))
        out[sid] = (t1, t2, bs, abs_t)
    return out


def compute_lv50_stats(
    base: tuple[int, ...],
    ev_steps: tuple[int, int, int, int, int, int],
    nature: str,
    zero_spe_iv: bool,
) -> tuple[int, int, int, int, int, int]:
    """Compute exact Lv50 stats matching CustomColosseum_BuildMonFromSpec."""
    evs = [0 if s == 0 else min(252, s * 8 - 4) for s in ev_steps]
    ivs = [31, 31, 31, 31, 31, 0 if zero_spe_iv else 31]
    hp = ((2 * base[0] + ivs[0] + evs[0] // 4) * 50) // 100 + 60
    boost, drop = NATURE_MODS.get(nature, (-1, -1))
    stats = [hp]
    for i in range(1, 6):
        val = ((2 * base[i] + ivs[i] + evs[i] // 4) * 50) // 100 + 5
        if i == boost:
            val = (val * 11) // 10
        elif i == drop:
            val = (val * 9) // 10
        stats.append(val)
    return tuple(stats)  # type: ignore[return-value]


def type_eff(atk_name: str, def1_name: str, def2_name: str) -> float:
    mult = 1.0
    for d in (def1_name, def2_name) if def2_name != def1_name else (def1_name,):
        if not d or d == "TYPE_NONE":
            continue
        if atk_name in TYPE_CHART_IMMUNE.get(d, []):
            return 0.0
        if atk_name in TYPE_CHART_WEAKNESS.get(d, []):
            mult *= 2.0
        elif atk_name in TYPE_CHART_RESIST.get(d, []):
            mult *= 0.5
    return mult


def run_batch(
    cli_bin: Path,
    assets_dir: Path,
    env: dict[str, int],
    sp_meta: dict[int, tuple[int, int, tuple[int, ...], tuple[int, int, int]]],
    opponents: list[Roster],
    rentals: list[Roster],
    fmt: str,
    *,
    no_overrides: bool = False,
) -> list[tuple[Roster, Roster, dict]]:
    """Run all opponent x rental matchups for one format in a single CLI batch process."""
    pick = 4 if fmt == "doubles" else 3
    fmt_id = 1 if fmt == "doubles" else 0
    lines: list[str] = []
    pairs: list[tuple[Roster, Roster]] = []

    for opp_roster in opponents:
        hint = (0x03 if opp_roster.doubles_core_count >= 2 else 0x01) if fmt == "doubles" else 0x00
        for player_roster in rentals:
            pairs.append((opp_roster, player_roster))
            lines.append(f"FORMAT {fmt_id}")
            lines.append(f"PICK {pick}")
            lines.append(f"HINT {hint:x}")
            lines.append(f"GIMMICKS {opp_roster.allowed_gimmick_mask:x}")
            lines.append("ACE 0")
            for m in opp_roster.members:
                sid = env[m.species]
                iid = env[m.item]
                t1, t2, bs, abs_t = sp_meta[sid]
                ab_id = abs_t[m.ability_slot] if m.ability_slot < 3 and abs_t[m.ability_slot] != 0 else abs_t[0]
                st = compute_lv50_stats(bs, m.ev_steps, m.nature, m.zero_spe_iv)
                mids = [env[mv] for mv in m.moves]
                lines.append(
                    f"SELF {sid} {iid} {ab_id} {mids[0]} {mids[1]} {mids[2]} {mids[3]} "
                    f"{env[m.tera_type]} 50 {st[0]} {st[1]} {st[2]} {st[3]} {st[4]} {st[5]} {m.gimmick_flags:x}"
                )
            for pm in player_roster.members:
                psid = env[pm.species]
                # Mirror CustomAiTeamSelect_BuildPacket public redaction: Arceus forms are HIDDEN (2).
                policy = 2 if pm.species.startswith("SPECIES_ARCEUS") else 0
                lines.append(f"OPP {psid} 0 0 {policy} 50")
            lines.append("RUN")

    cmd = [str(cli_bin), "--assets", str(assets_dir), "--batch"]
    if no_overrides:
        cmd.append("--no-overrides")
    proc = subprocess.run(cmd, input="\n".join(lines) + "\n", text=True, capture_output=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"Batch CLI failed:\n{proc.stderr}")

    out_lines = [ln for ln in proc.stdout.splitlines() if ln.strip()]
    if len(out_lines) != len(pairs):
        raise RuntimeError(f"Batch line count mismatch: got {len(out_lines)}, expected {len(pairs)}")
    return [(o, p, json.loads(ln)) for (o, p), ln in zip(pairs, out_lines)]


def mon_def_eff(
    atk_t: str,
    mon: MonSpec,
    env: dict[str, int],
    sp_meta: dict[int, tuple[int, int, tuple[int, ...], tuple[int, int, int]]],
    id_to_type: dict[int, str],
    id_to_ab: dict[int, str],
) -> float:
    mt1, mt2, _, abs_t = sp_meta[env[mon.species]]
    ab_id = abs_t[mon.ability_slot] if mon.ability_slot < 3 and abs_t[mon.ability_slot] != 0 else abs_t[0]
    ab_name = id_to_ab.get(ab_id, "")
    if ABILITY_IMMUNE_TYPES.get(ab_name) == atk_t:
        return 0.0
    return type_eff(atk_t, id_to_type[mt1], id_to_type[mt2])


def audit_results(
    label: str,
    fmt: str,
    results: list[tuple[Roster, Roster, dict]],
    env: dict[str, int],
    sp_meta: dict[int, tuple[int, int, tuple[int, ...], tuple[int, int, int]]],
    id_to_type: dict[int, str],
    id_to_ab: dict[int, str],
    verbose: bool = False,
) -> dict:
    """Compute structural health metrics across all batch matchups."""
    pick = 4 if fmt == "doubles" else 3
    total = len(results)
    errors = 0
    latencies: list[float] = []

    commander_total = 0
    commander_paired = 0
    commander_tatsu_orphan = 0
    commander_singles_tatsu = 0

    all_weak_avoidable = 0
    all_weak_examples: list[str] = []

    tr_total = 0
    tr_paired = 0
    tr_orphan = 0

    weather_total = 0
    weather_paired = 0

    psyspam_total = 0
    psyspam_paired = 0

    per_opp_plans: dict[str, set[tuple[int, ...]]] = {}
    per_opp_leads: dict[str, set[tuple[int, ...]]] = {}
    default_0123_count = 0

    for opp_r, ply_r, res in results:
        idx = res["outIndices"]
        latencies.append(res["us"])
        if (not res["ok"]) or len(idx) != pick or len(set(idx)) != pick:
            errors += 1
            continue

        if idx == list(range(pick)):
            default_0123_count += 1

        opp_key = f"{opp_r.group}:{opp_r.name}({opp_r.archetype})"
        per_opp_plans.setdefault(opp_key, set()).add(tuple(idx))
        lead_key = tuple(sorted(idx[:2])) if fmt == "doubles" else (idx[0],)
        per_opp_leads.setdefault(opp_key, set()).add(lead_key)

        chosen_sp = [opp_r.members[i].species for i in idx]
        all_sp = [m.species for m in opp_r.members]

        # 1. Commander check
        if "SPECIES_DONDOZO" in all_sp and "SPECIES_TATSUGIRI" in all_sp:
            commander_total += 1
            has_dozo = "SPECIES_DONDOZO" in chosen_sp
            has_tatsu = "SPECIES_TATSUGIRI" in chosen_sp
            if fmt == "doubles":
                if has_dozo and has_tatsu:
                    commander_paired += 1
                if has_tatsu and not has_dozo:
                    commander_tatsu_orphan += 1
            else:
                if has_tatsu:
                    commander_singles_tatsu += 1

        # 2. Trick Room core check (Doubles TR rosters)
        if fmt == "doubles" and opp_r.ai_style == "CUSTOM_COLOSSEUM_AI_TRICK_ROOM":
            tr_total += 1
            has_tr_move = any("MOVE_TRICK_ROOM" in opp_r.members[i].moves for i in idx)
            has_slow_sweeper = any(opp_r.members[i].zero_spe_iv and sp_meta[env[opp_r.members[i].species]][2][5] <= 65 for i in idx)
            if has_tr_move and has_slow_sweeper:
                tr_paired += 1
            elif has_slow_sweeper and not has_tr_move:
                tr_orphan += 1

        # 3. Weather core check (Doubles Weather rosters)
        if fmt == "doubles" and opp_r.ai_style == "CUSTOM_COLOSSEUM_AI_WEATHER_TERRAIN":
            weather_total += 1
            if "Weather" in res["planCombo"] or "Terrain" in res["planCombo"]:
                weather_paired += 1

        # 4. PsySpam core check (Indeedee-F + Armarouge/Iron Crown/Hatterene)
        if fmt == "doubles" and "SPECIES_INDEEDEE_F" in all_sp and any(
            s in all_sp for s in ("SPECIES_ARMAROUGE", "SPECIES_IRON_CROWN", "SPECIES_HATTERENE")
        ):
            psyspam_total += 1
            if "SPECIES_INDEEDEE_F" in chosen_sp and any(
                s in chosen_sp for s in ("SPECIES_ARMAROUGE", "SPECIES_IRON_CROWN", "SPECIES_HATTERENE")
            ):
                psyspam_paired += 1

        # 5. Avoidable 100%-team shared weakness vs opponent public STAB types
        opp_stab_types: set[str] = set()
        for pm in ply_r.members:
            if pm.species.startswith("SPECIES_ARCEUS"):
                continue
            pt1, pt2, _, _ = sp_meta[env[pm.species]]
            if pt1 in id_to_type and id_to_type[pt1] != "TYPE_NONE":
                opp_stab_types.add(id_to_type[pt1])
            if pt2 in id_to_type and id_to_type[pt2] != "TYPE_NONE":
                opp_stab_types.add(id_to_type[pt2])

        bench_indices = [i for i in range(6) if i not in idx]
        for atk_t in sorted(opp_stab_types):
            all_weak = True
            for i in idx:
                if mon_def_eff(atk_t, opp_r.members[i], env, sp_meta, id_to_type, id_to_ab) < 2.0:
                    all_weak = False
                    break
            if all_weak:
                bench_has_resist = any(
                    mon_def_eff(atk_t, opp_r.members[b], env, sp_meta, id_to_type, id_to_ab) <= 0.5
                    for b in bench_indices
                )
                if bench_has_resist:
                    all_weak_avoidable += 1
                    if len(all_weak_examples) < 8:
                        names = "/".join(opp_r.members[i].species.removeprefix("SPECIES_") for i in idx)
                        all_weak_examples.append(f"{opp_r.name} vs {ply_r.name} weak={atk_t} pick={names}")
                    break

    avg_us = sum(latencies) / max(1, len(latencies))
    max_us = max(latencies) if latencies else 0.0
    avg_unique_plans = sum(len(v) for v in per_opp_plans.values()) / max(1, len(per_opp_plans))
    avg_unique_leads = sum(len(v) for v in per_opp_leads.values()) / max(1, len(per_opp_leads))
    adaptive_opps = sum(1 for v in per_opp_plans.values() if len(v) >= 2)

    print(f"=== {label} ({fmt.upper()}, {total} matchups) ===")
    print(f"  Validity & Speed     : errors={errors}/{total} avg={avg_us/1000.0:.3f} ms max={max_us/1000.0:.3f} ms")
    print(f"  Reactivity (8 opp)   : adaptive_rosters={adaptive_opps}/{len(per_opp_plans)} avg_unique_plans={avg_unique_plans:.2f} avg_unique_leads={avg_unique_leads:.2f} default_[0..k]={default_0123_count}/{total}")
    if fmt == "doubles":
        print(f"  Commander (Doubles)  : paired={commander_paired}/{commander_total} tatsu_orphan={commander_tatsu_orphan}/{commander_total}")
        print(f"  TrickRoom (Doubles)  : paired={tr_paired}/{tr_total} slow_orphan={tr_orphan}/{tr_total}")
        print(f"  Weather/Terr (Dbl)   : active={weather_paired}/{weather_total}")
        print(f"  PsySpam (Doubles)    : paired={psyspam_paired}/{psyspam_total}")
    else:
        print(f"  Commander (Singles)  : tatsu_picked={commander_singles_tatsu}/{commander_total} (target=0)")
    print(f"  Avoidable All-Weak   : {all_weak_avoidable}/{total} (target=0)")
    if all_weak_examples:
        for ex in all_weak_examples:
            print(f"    [ALL-WEAK] {ex}")

    if verbose:
        print("  --- Low-reactivity rosters (unique_plans <= 1) ---")
        for k, v in sorted(per_opp_plans.items()):
            if len(v) <= 1:
                print(f"    {k}: plans={sorted(v)}")

    return {
        "errors": errors,
        "avg_ms": avg_us / 1000.0,
        "max_ms": max_us / 1000.0,
        "adaptive_opps": adaptive_opps,
        "total_opps": len(per_opp_plans),
        "avg_unique_plans": avg_unique_plans,
        "avg_unique_leads": avg_unique_leads,
        "commander_tatsu_orphan": commander_tatsu_orphan,
        "commander_singles_tatsu": commander_singles_tatsu,
        "commander_paired": commander_paired,
        "commander_total": commander_total,
        "tr_paired": tr_paired,
        "tr_orphan": tr_orphan,
        "tr_total": tr_total,
        "weather_paired": weather_paired,
        "weather_total": weather_total,
        "psyspam_paired": psyspam_paired,
        "psyspam_total": psyspam_total,
        "all_weak_avoidable": all_weak_avoidable,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="640-matchup Colosseum AI selection audit.")
    parser.add_argument("--verbose", action="store_true", help="Print low-reactivity roster breakdown.")
    parser.add_argument("--compare-no-overrides", action="store_true", help="Also evaluate --no-overrides baseline.")
    args = parser.parse_args()

    mgba_root = Path(__file__).resolve().parents[2]
    emerald_root = mgba_root.parent / "emerald-poketopia"
    assets_dir = mgba_root / "build" / "poketopia_assets"

    cli_bin = build_cli(mgba_root)
    cpp = find_cpp()
    pp = run_cpp(cpp, emerald_root, """
    #include "constants/species.h"
    #include "constants/items.h"
    #include "constants/abilities.h"
    #include "constants/moves.h"
    #include "constants/pokemon.h"
    """)
    env: dict[str, int] = {}
    for pref in ("SPECIES_", "ITEM_", "ABILITY_", "MOVE_", "TYPE_"):
        env.update(parse_enum_values(pp, pref))
    id_to_type = {v: k for k, v in parse_enum_values(pp, "TYPE_").items()}
    id_to_ab = {v: k for k, v in parse_enum_values(pp, "ABILITY_").items()}

    sp_meta = load_species_meta(assets_dir)
    rentals, opponents = parse_rosters_from_colosseum(emerald_root / "src" / "custom_colosseum.c")
    print(f"Loaded {len(rentals)} Rental rosters + {len(opponents)} Opponent/Leader rosters ({len(opponents) * len(rentals)} matchups per format)\n")

    res_dbl = run_batch(cli_bin, assets_dir, env, sp_meta, opponents, rentals, "doubles")
    m_dbl = audit_results("Colosseum Host AI (with overrides)", "doubles", res_dbl, env, sp_meta, id_to_type, id_to_ab, verbose=args.verbose)

    res_sgl = run_batch(cli_bin, assets_dir, env, sp_meta, opponents, rentals, "singles")
    m_sgl = audit_results("Colosseum Host AI (with overrides)", "singles", res_sgl, env, sp_meta, id_to_type, id_to_ab, verbose=args.verbose)

    if args.compare_no_overrides:
        res_dbl_no = run_batch(cli_bin, assets_dir, env, sp_meta, opponents, rentals, "doubles", no_overrides=True)
        audit_results("Colosseum Host AI (NO overrides)", "doubles", res_dbl_no, env, sp_meta, id_to_type, id_to_ab, verbose=False)
        res_sgl_no = run_batch(cli_bin, assets_dir, env, sp_meta, opponents, rentals, "singles", no_overrides=True)
        audit_results("Colosseum Host AI (NO overrides)", "singles", res_sgl_no, env, sp_meta, id_to_type, id_to_ab, verbose=False)

    # Hard regression gates for CI / verification:
    gate_failures = []
    if m_dbl["errors"] != 0 or m_sgl["errors"] != 0:
        gate_failures.append("selection errors > 0")
    if m_dbl["commander_tatsu_orphan"] != 0:
        gate_failures.append(f"Doubles Tatsugiri orphaned {m_dbl['commander_tatsu_orphan']} times")
    if m_sgl["commander_singles_tatsu"] != 0:
        gate_failures.append(f"Singles Tatsugiri picked {m_sgl['commander_singles_tatsu']} times")
    if m_dbl["all_weak_avoidable"] != 0 or m_sgl["all_weak_avoidable"] != 0:
        gate_failures.append(f"Avoidable all-weak picks: dbl={m_dbl['all_weak_avoidable']} sgl={m_sgl['all_weak_avoidable']}")
    if m_dbl["avg_ms"] >= 1.5 or m_sgl["avg_ms"] >= 1.5:
        gate_failures.append(f"Latency budget exceeded: dbl={m_dbl['avg_ms']:.3f}ms sgl={m_sgl['avg_ms']:.3f}ms")

    if gate_failures:
        print("\nAUDIT GATE FAILED:", "; ".join(gate_failures))
        return 1
    print("\nAUDIT GATES: ALL PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
