#!/usr/bin/env python3
"""Comprehensive scenario verification suite for poketopia_ai_select.c.

Compiles poketopia_select_cli with -Wall -Wextra -Werror, resolves real ROM
SPECIES/ITEM/ABILITY/MOVE IDs from emerald-poketopia, and validates 14 competitive
team-preview scenarios including minor Pokemon, special gimmicks (Beat Up,
Weakness Policy, Simple Beam, Ability Swap, Tailwind, Trick Room, Commander,
Minor Rain), team-level type complement, hidden-type privacy, and size edge cases.
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from ai_meta_gen import find_cpp, parse_enum_values, run_cpp


def build_cli(mgba_root: Path) -> Path:
    """Compile standalone poketopia_select_cli binary with strict C11 warnings."""
    out_bin = mgba_root / "build" / "poketopia_select_cli"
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
        str(mgba_root / "tools" / "poketopia_assets" / "poketopia_select_cli.c"),
        "-o",
        str(out_bin),
    ]
    proc = subprocess.run(cmd, text=True, capture_output=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"CLI compile failed:\n{proc.stderr}")
    return out_bin


def load_rom_enums(emerald_root: Path) -> dict[str, int]:
    """Extract compiled SPECIES/ITEM/ABILITY/MOVE/TYPE enum IDs from emerald-poketopia."""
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
    return env


def run_scenario(
    cli_bin: Path,
    assets_dir: Path,
    env: dict[str, int],
    *,
    fmt: str,
    pick: int,
    self_mons: list[tuple[str, str, str, list[str], tuple[int, int, int, int, int, int] | None]],
    opp_mons: list[tuple[str, str, str, int]],
    no_overrides: bool = False,
    hint: int = 0,
    ace: int = 0,
    gimmicks: int = 0,
    balance_mask: int = 0,
    self_tera: list[str] | None = None,
    self_gflags: list[int] | None = None,
) -> dict:
    """Execute one team-preview scenario against poketopia_select_cli and return parsed JSON."""
    lines = [
        f"FORMAT {1 if fmt == 'doubles' else 0}",
        f"PICK {pick}",
        f"HINT {hint:x}",
        f"ACE {ace}",
    ]
    if gimmicks != 0:
        lines.append(f"GIMMICKS {gimmicks:x}")
    if balance_mask != 0:
        lines.append(f"BALANCE_MASK 0x{balance_mask:x}")
    for i, (sp, item, ab, moves, stats) in enumerate(self_mons):
        mids = [env[m] for m in moves]
        while len(mids) < 4:
            mids.append(0)
        st = stats if stats is not None else (0, 0, 0, 0, 0, 0)
        tera_id = env[self_tera[i]] if (self_tera is not None and i < len(self_tera)) else 0
        gflags = self_gflags[i] if (self_gflags is not None and i < len(self_gflags)) else 0
        lines.append(
            f"SELF {env[sp]} {env[item]} {env[ab]} "
            f"{mids[0]} {mids[1]} {mids[2]} {mids[3]} {tera_id} 50 "
            f"{st[0]} {st[1]} {st[2]} {st[3]} {st[4]} {st[5]} {gflags:x}"
        )
    for sp, t1, t2, policy in opp_mons:
        lines.append(f"OPP {env[sp]} {env[t1]} {env[t2]} {policy} 50")

    cmd = [str(cli_bin), "--assets", str(assets_dir)]
    if no_overrides:
        cmd.append("--no-overrides")
    proc = subprocess.run(cmd, input="\n".join(lines) + "\n", text=True, capture_output=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"CLI execution failed:\n{proc.stderr}")
    return json.loads(proc.stdout)


def format_names(indices: list[int], mons: list) -> str:
    return " / ".join(f"[{i}]{mons[i][0].removeprefix('SPECIES_')}" for i in indices)


def main() -> int:
    mgba_root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description="Verify poketopia_ai_select.c competitive scenarios.")
    parser.add_argument("--assets", type=Path, default=mgba_root / "build" / "poketopia_assets")
    parser.add_argument("--emerald-root", type=Path, default=mgba_root.parent / "emerald-poketopia")
    args = parser.parse_args()

    emerald_root = args.emerald_root.resolve()
    assets_dir = args.assets.resolve()

    cli_bin = build_cli(mgba_root)
    env = load_rom_enums(emerald_root)

    passed = 0
    failed = 0

    def check(name: str, cond: bool, detail: str) -> None:
        nonlocal passed, failed
        if cond:
            passed += 1
            print(f"[PASS] {name}: {detail}")
        else:
            failed += 1
            print(f"[FAIL] {name}: {detail}")

    # -----------------------------------------------------------------------
    # 1. El-Terra (Whimsicott + Terrakion) vs balanced team (Doubles 6->4)
    # -----------------------------------------------------------------------
    self_elterra = [
        ("SPECIES_WHIMSICOTT", "ITEM_FOCUS_SASH", "ABILITY_PRANKSTER",
         ["MOVE_BEAT_UP", "MOVE_TAILWIND", "MOVE_MOONBLAST", "MOVE_PROTECT"], (135, 78, 105, 97, 95, 184)),
        ("SPECIES_TERRAKION", "ITEM_LIFE_ORB", "ABILITY_JUSTIFIED",
         ["MOVE_ROCK_SLIDE", "MOVE_CLOSE_COMBAT", "MOVE_SACRED_SWORD", "MOVE_PROTECT"], (167, 181, 110, 82, 110, 176)),
        ("SPECIES_FLUTTER_MANE", "ITEM_BOOSTER_ENERGY", "ABILITY_PROTOSYNTHESIS",
         ["MOVE_MOONBLAST", "MOVE_SHADOW_BALL", "MOVE_DAZZLING_GLEAM", "MOVE_PROTECT"], (131, 67, 75, 187, 155, 205)),
        ("SPECIES_INCINEROAR", "ITEM_SAFETY_GOGGLES", "ABILITY_INTIMIDATE",
         ["MOVE_FAKE_OUT", "MOVE_FLARE_BLITZ", "MOVE_KNOCK_OFF", "MOVE_PARTING_SHOT"], (202, 135, 110, 90, 110, 80)),
        ("SPECIES_RILLABOOM", "ITEM_ASSAULT_VEST", "ABILITY_GRASSY_SURGE",
         ["MOVE_FAKE_OUT", "MOVE_GRASSY_GLIDE", "MOVE_WOOD_HAMMER", "MOVE_U_TURN"], (207, 177, 110, 72, 90, 105)),
        ("SPECIES_URSHIFU_RAPID_STRIKE", "ITEM_CHOICE_SCARF", "ABILITY_UNSEEN_FIST",
         ["MOVE_SURGING_STRIKES", "MOVE_CLOSE_COMBAT", "MOVE_AQUA_JET", "MOVE_U_TURN"], (175, 182, 120, 74, 80, 163)),
    ]
    opp_standard = [
        ("SPECIES_DRAGONITE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GHOLDENGO", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_CHI_YU", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_LANDORUS_THERIAN", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_RAGING_BOLT", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_KINGAMBIT", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r1 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_elterra, opp_mons=opp_standard)
    check(
        "1. El-Terra lead combo vs standard",
        "BeatUp" in r1["detectedSelfCombo"] and set(r1["outIndices"][:2]) == {0, 1},
        f"pick={format_names(r1['outIndices'], self_elterra)} combo={r1['topSelfPlans'][0]['comboTags']} score={r1['topSelfPlans'][0]['final']}",
    )

    # -----------------------------------------------------------------------
    # 2. El-Terra combo score dampened against heavy anti-combo disruption
    # -----------------------------------------------------------------------
    opp_heavy_disrupt = [
        ("SPECIES_INDEEDEE_F", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_AMOONGUSS", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_INCINEROAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_RILLABOOM", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FLUTTER_MANE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_URSHIFU_RAPID_STRIKE", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r2 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_elterra, opp_mons=opp_heavy_disrupt)
    elterra_combo_std = next((p["combo"] for p in r1["topSelfPlans"] if set(p["indices"][:2]) == {0, 1}), 0)
    elterra_combo_dis = next((p["combo"] for p in r2["topSelfPlans"] if set(p["indices"][:2]) == {0, 1}), 0)
    check(
        "2. Disruption dampens El-Terra lead",
        (set(r2["outIndices"][:2]) != {0, 1}) or (elterra_combo_dis < elterra_combo_std),
        f"vs_std_combo={elterra_combo_std} vs_disrupt_combo={elterra_combo_dis} pick={format_names(r2['outIndices'], self_elterra)}",
    )

    # -----------------------------------------------------------------------
    # 3. Minor Beat Up (NO OVERRIDES): Weavile + Mudsdale (Stamina)
    # -----------------------------------------------------------------------
    self_minor_beatup = [
        ("SPECIES_WEAVILE", "ITEM_FOCUS_SASH", "ABILITY_PRESSURE",
         ["MOVE_BEAT_UP", "MOVE_ICICLE_CRASH", "MOVE_FAKE_OUT", "MOVE_PROTECT"], (145, 172, 85, 58, 105, 194)),
        ("SPECIES_MUDSDALE", "ITEM_ASSAULT_VEST", "ABILITY_STAMINA",
         ["MOVE_HIGH_HORSEPOWER", "MOVE_BODY_PRESS", "MOVE_HEAVY_SLAM", "MOVE_ROCK_SLIDE"], (207, 177, 120, 67, 105, 55)),
        ("SPECIES_FLORGES", "ITEM_LEFTOVERS", "ABILITY_FLOWER_VEIL",
         ["MOVE_MOONBLAST", "MOVE_PROTECT", "MOVE_POLLEN_PUFF", "MOVE_CALM_MIND"], (185, 76, 88, 132, 174, 95)),
        ("SPECIES_MAGNEZONE", "ITEM_CHOICE_SPECS", "ABILITY_STURDY",
         ["MOVE_THUNDERBOLT", "MOVE_FLASH_CANNON", "MOVE_VOLT_SWITCH", "MOVE_DISCHARGE"], (145, 81, 135, 182, 110, 80)),
        ("SPECIES_STARAPTOR", "ITEM_CHOICE_SCARF", "ABILITY_INTIMIDATE",
         ["MOVE_BRAVE_BIRD", "MOVE_CLOSE_COMBAT", "MOVE_U_TURN", "MOVE_FINAL_GAMBIT"], (160, 172, 90, 63, 80, 152)),
        ("SPECIES_GASTRODON", "ITEM_SITRUS_BERRY", "ABILITY_STORM_DRAIN",
         ["MOVE_EARTH_POWER", "MOVE_ICE_BEAM", "MOVE_RECOVER", "MOVE_PROTECT"], (218, 92, 110, 112, 115, 59)),
    ]
    r3 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_minor_beatup, opp_mons=opp_standard, no_overrides=True)
    check(
        "3. Minor Beat Up (no overrides) Weavile+Mudsdale",
        "BeatUp" in r3["detectedSelfCombo"] and {0, 1}.issubset(set(r3["outIndices"])),
        f"pick={format_names(r3['outIndices'], self_minor_beatup)} combo={r3['topSelfPlans'][0]['comboTags']}",
    )

    # -----------------------------------------------------------------------
    # 4. Self Weakness Policy + Steam Engine: Dragapult + Coalossal
    # -----------------------------------------------------------------------
    self_wp_coal = [
        ("SPECIES_DRAGAPULT", "ITEM_LIFE_ORB", "ABILITY_CLEAR_BODY",
         ["MOVE_SURF", "MOVE_DRAGON_DARTS", "MOVE_PHANTOM_FORCE", "MOVE_PROTECT"], (163, 172, 95, 120, 95, 213)),
        ("SPECIES_COALOSSAL", "ITEM_WEAKNESS_POLICY", "ABILITY_STEAM_ENGINE",
         ["MOVE_HEAT_WAVE", "MOVE_METEOR_BEAM", "MOVE_EARTH_POWER", "MOVE_PROTECT"], (217, 90, 140, 132, 110, 50)),
        ("SPECIES_VENUSAUR", "ITEM_FOCUS_SASH", "ABILITY_CHLOROPHYLL",
         ["MOVE_SLUDGE_BOMB", "MOVE_LEAF_STORM", "MOVE_EARTH_POWER", "MOVE_PROTECT"], (155, 92, 103, 152, 120, 132)),
        ("SPECIES_GASTRODON", "ITEM_SITRUS_BERRY", "ABILITY_STORM_DRAIN",
         ["MOVE_EARTH_POWER", "MOVE_ICE_BEAM", "MOVE_YAWN", "MOVE_PROTECT"], (218, 92, 110, 112, 115, 59)),
        ("SPECIES_GRIMMSNARL", "ITEM_LIGHT_CLAY", "ABILITY_PRANKSTER",
         ["MOVE_REFLECT", "MOVE_LIGHT_SCREEN", "MOVE_SPIRIT_BREAK", "MOVE_FAKE_OUT"], (202, 140, 95, 103, 115, 80)),
        ("SPECIES_SCIZOR", "ITEM_CHOICE_BAND", "ABILITY_TECHNICIAN",
         ["MOVE_BULLET_PUNCH", "MOVE_U_TURN", "MOVE_CLOSE_COMBAT", "MOVE_KNOCK_OFF"], (177, 182, 120, 67, 100, 85)),
    ]
    r4 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_wp_coal, opp_mons=opp_standard)
    check(
        "4. Self WP + Steam Engine Dragapult+Coalossal",
        "SelfWP" in r4["detectedSelfCombo"] and set(r4["outIndices"][:2]) == {0, 1},
        f"pick={format_names(r4['outIndices'], self_wp_coal)} combo={r4['topSelfPlans'][0]['comboTags']}",
    )

    # -----------------------------------------------------------------------
    # 5. Pure Minor Self Weakness Policy (NO OVERRIDES): Sneasel Ice Shard -> WP Flygon/Rhyperior
    # -----------------------------------------------------------------------
    self_minor_wp = [
        ("SPECIES_SNEASEL", "ITEM_FOCUS_SASH", "ABILITY_INNER_FOCUS",
         ["MOVE_ICE_SHARD", "MOVE_FAKE_OUT", "MOVE_KNOCK_OFF", "MOVE_PROTECT"], (130, 115, 75, 50, 95, 183)),
        ("SPECIES_RHYPERIOR", "ITEM_WEAKNESS_POLICY", "ABILITY_SOLID_ROCK",
         ["MOVE_ROCK_SLIDE", "MOVE_HIGH_HORSEPOWER", "MOVE_ICE_PUNCH", "MOVE_PROTECT"], (222, 192, 150, 67, 107, 60)),
        ("SPECIES_DUSCLOPS", "ITEM_EVIOLITE", "ABILITY_FRISK",
         ["MOVE_TRICK_ROOM", "MOVE_NIGHT_SHADE", "MOVE_WILL_O_WISP", "MOVE_HELPING_HAND"], (147, 81, 180, 72, 180, 45)),
        ("SPECIES_ROTOM_WASH", "ITEM_SITRUS_BERRY", "ABILITY_LEVITATE",
         ["MOVE_HYDRO_PUMP", "MOVE_THUNDERBOLT", "MOVE_WILL_O_WISP", "MOVE_PROTECT"], (157, 76, 127, 125, 127, 106)),
        ("SPECIES_TOGEKISS", "ITEM_SAFETY_GOGGLES", "ABILITY_SERENE_GRACE",
         ["MOVE_FOLLOW_ME", "MOVE_AIR_SLASH", "MOVE_DAZZLING_GLEAM", "MOVE_PROTECT"], (192, 63, 115, 140, 135, 100)),
        ("SPECIES_ARCANINE", "ITEM_ASSAULT_VEST", "ABILITY_INTIMIDATE",
         ["MOVE_FLARE_BLITZ", "MOVE_EXTREME_SPEED", "MOVE_SNARL", "MOVE_CLOSE_COMBAT"], (197, 162, 100, 108, 100, 115)),
    ]
    r5 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_minor_wp, opp_mons=opp_standard, no_overrides=True)
    check(
        "5. Minor Self WP (no overrides) Sneasel+Rhyperior",
        "SelfWP" in r5["detectedSelfCombo"] and {0, 1}.issubset(set(r5["outIndices"])),
        f"pick={format_names(r5['outIndices'], self_minor_wp)} combo={r5['topSelfPlans'][0]['comboTags']}",
    )

    # -----------------------------------------------------------------------
    # 6. Simple Beam + Stored Power Setup (NO OVERRIDES): Audino + Latias/Espeon
    # -----------------------------------------------------------------------
    self_simple = [
        ("SPECIES_AUDINO", "ITEM_MENTAL_HERB", "ABILITY_REGENERATOR",
         ["MOVE_SIMPLE_BEAM", "MOVE_HEAL_PULSE", "MOVE_HELPING_HAND", "MOVE_PROTECT"], (210, 72, 138, 72, 138, 70)),
        ("SPECIES_ESPEON", "ITEM_SITRUS_BERRY", "ABILITY_MAGIC_BOUNCE",
         ["MOVE_CALM_MIND", "MOVE_STORED_POWER", "MOVE_DAZZLING_GLEAM", "MOVE_PROTECT"], (172, 76, 95, 165, 115, 178)),
        ("SPECIES_CONKELDURR", "ITEM_FLAME_ORB", "ABILITY_GUTS",
         ["MOVE_DRAIN_PUNCH", "MOVE_MACH_PUNCH", "MOVE_KNOCK_OFF", "MOVE_PROTECT"], (212, 192, 115, 67, 85, 65)),
        ("SPECIES_ROTOM_HEAT", "ITEM_SITRUS_BERRY", "ABILITY_LEVITATE",
         ["MOVE_OVERHEAT", "MOVE_THUNDERBOLT", "MOVE_WILL_O_WISP", "MOVE_PROTECT"], (157, 76, 127, 125, 127, 106)),
        ("SPECIES_MILOTIC", "ITEM_LEFTOVERS", "ABILITY_COMPETITIVE",
         ["MOVE_SCALD", "MOVE_ICE_BEAM", "MOVE_RECOVER", "MOVE_PROTECT"], (202, 72, 110, 120, 145, 101)),
        ("SPECIES_KROOKODILE", "ITEM_CHOICE_SCARF", "ABILITY_INTIMIDATE",
         ["MOVE_EARTHQUAKE", "MOVE_KNOCK_OFF", "MOVE_ROCK_SLIDE", "MOVE_CLOSE_COMBAT"], (170, 169, 100, 76, 90, 158)),
    ]
    r6 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_simple, opp_mons=opp_standard, no_overrides=True)
    check(
        "6. Simple Beam + Stored Power (no overrides) Audino+Espeon",
        "SimpleBeam" in r6["detectedSelfCombo"] and {0, 1}.issubset(set(r6["outIndices"])),
        f"pick={format_names(r6['outIndices'], self_simple)} combo={r6['topSelfPlans'][0]['comboTags']}",
    )

    # -----------------------------------------------------------------------
    # 7. Neutralizing Gas + Slaking (Negative ability unlock)
    # -----------------------------------------------------------------------
    self_gas = [
        ("SPECIES_WEEZING_GALAR", "ITEM_SITRUS_BERRY", "ABILITY_NEUTRALIZING_GAS",
         ["MOVE_DAZZLING_GLEAM", "MOVE_SLUDGE_BOMB", "MOVE_WILL_O_WISP", "MOVE_PROTECT"], (172, 99, 172, 105, 90, 80)),
        ("SPECIES_SLAKING", "ITEM_CHOICE_BAND", "ABILITY_TRUANT",
         ["MOVE_DOUBLE_EDGE", "MOVE_EARTHQUAKE", "MOVE_KNOCK_OFF", "MOVE_ROCK_SLIDE"], (225, 212, 120, 103, 85, 167)),
        ("SPECIES_ROTOM_WASH", "ITEM_LEFTOVERS", "ABILITY_LEVITATE",
         ["MOVE_HYDRO_PUMP", "MOVE_THUNDERBOLT", "MOVE_WILL_O_WISP", "MOVE_PROTECT"], (157, 76, 127, 125, 127, 106)),
        ("SPECIES_CORVIKNIGHT", "ITEM_ROCKY_HELMET", "ABILITY_MIRROR_ARMOR",
         ["MOVE_BRAVE_BIRD", "MOVE_BODY_PRESS", "MOVE_TAILWIND", "MOVE_ROOST"], (205, 107, 157, 65, 105, 87)),
        ("SPECIES_HYDREIGON", "ITEM_LIFE_ORB", "ABILITY_LEVITATE",
         ["MOVE_DRACO_METEOR", "MOVE_DARK_PULSE", "MOVE_HEAT_WAVE", "MOVE_PROTECT"], (167, 112, 110, 177, 110, 165)),
        ("SPECIES_TYRANITAR", "ITEM_ASSAULT_VEST", "ABILITY_SAND_STREAM",
         ["MOVE_ROCK_SLIDE", "MOVE_CRUNCH", "MOVE_LOW_KICK", "MOVE_HEAVY_SLAM"], (207, 186, 130, 103, 120, 81)),
    ]
    r7 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_gas, opp_mons=opp_standard, no_overrides=True)
    check(
        "7. Neutralizing Gas + Slaking pair (no overrides)",
        "AbilitySwap" in r7["detectedSelfCombo"] and set(r7["outIndices"][:2]) == {0, 1},
        f"pick={format_names(r7['outIndices'], self_gas)} combo={r7['topSelfPlans'][0]['comboTags']}",
    )

    # -----------------------------------------------------------------------
    # 8. Tailwind core (Tornadus + fast/mid sweepers)
    # -----------------------------------------------------------------------
    self_tw = [
        ("SPECIES_TORNADUS", "ITEM_COVERT_CLOAK", "ABILITY_PRANKSTER",
         ["MOVE_TAILWIND", "MOVE_BLEAKWIND_STORM", "MOVE_TAUNT", "MOVE_PROTECT"], (186, 121, 90, 145, 100, 179)),
        ("SPECIES_CHI_YU", "ITEM_CHOICE_SPECS", "ABILITY_BEADS_OF_RUIN",
         ["MOVE_HEAT_WAVE", "MOVE_DARK_PULSE", "MOVE_OVERHEAT", "MOVE_SNARL"], (131, 90, 100, 187, 140, 167)),
        ("SPECIES_FLUTTER_MANE", "ITEM_FOCUS_SASH", "ABILITY_PROTOSYNTHESIS",
         ["MOVE_MOONBLAST", "MOVE_SHADOW_BALL", "MOVE_DAZZLING_GLEAM", "MOVE_PROTECT"], (131, 67, 75, 187, 155, 205)),
        ("SPECIES_URSHIFU_RAPID_STRIKE", "ITEM_MYSTIC_WATER", "ABILITY_UNSEEN_FIST",
         ["MOVE_SURGING_STRIKES", "MOVE_CLOSE_COMBAT", "MOVE_AQUA_JET", "MOVE_DETECT"], (175, 182, 120, 74, 80, 149)),
        ("SPECIES_RILLABOOM", "ITEM_ASSAULT_VEST", "ABILITY_GRASSY_SURGE",
         ["MOVE_FAKE_OUT", "MOVE_GRASSY_GLIDE", "MOVE_WOOD_HAMMER", "MOVE_U_TURN"], (207, 177, 110, 72, 90, 105)),
        ("SPECIES_AMOONGUSS", "ITEM_ROCKY_HELMET", "ABILITY_REGENERATOR",
         ["MOVE_SPORE", "MOVE_RAGE_POWDER", "MOVE_POLLEN_PUFF", "MOVE_PROTECT"], (221, 94, 134, 105, 100, 50)),
    ]
    r8 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_tw, opp_mons=opp_standard)
    check(
        "8. Tailwind setter leads with sweeper",
        "Tailwind" in r8["detectedSelfCombo"] and (0 in r8["outIndices"][:2]),
        f"pick={format_names(r8['outIndices'], self_tw)} combo={r8['topSelfPlans'][0]['comboTags']}",
    )

    # -----------------------------------------------------------------------
    # 9. Minor Trick Room (NO OVERRIDES): Beheeyem + Escavalier/Torkoal
    # -----------------------------------------------------------------------
    self_tr = [
        ("SPECIES_BEHEEYEM", "ITEM_MENTAL_HERB", "ABILITY_TELEPATHY",
         ["MOVE_TRICK_ROOM", "MOVE_PSYCHIC", "MOVE_ALLY_SWITCH", "MOVE_PROTECT"], (182, 85, 120, 160, 115, 40)),
        ("SPECIES_ESCAVALIER", "ITEM_LIFE_ORB", "ABILITY_OVERCOAT",
         ["MOVE_IRON_HEAD", "MOVE_MEGAHORN", "MOVE_CLOSE_COMBAT", "MOVE_PROTECT"], (177, 205, 125, 72, 125, 22)),
        ("SPECIES_TORKOAL", "ITEM_CHARCOAL", "ABILITY_DROUGHT",
         ["MOVE_ERUPTION", "MOVE_HEAT_WAVE", "MOVE_EARTH_POWER", "MOVE_PROTECT"], (177, 94, 160, 150, 90, 22)),
        ("SPECIES_INDEEDEE_F", "ITEM_SAFETY_GOGGLES", "ABILITY_PSYCHIC_SURGE",
         ["MOVE_FOLLOW_ME", "MOVE_TRICK_ROOM", "MOVE_HELPING_HAND", "MOVE_PSYCHIC"], (177, 67, 117, 115, 125, 85)),
        ("SPECIES_JOLTEON", "ITEM_CHOICE_SPECS", "ABILITY_VOLT_ABSORB",
         ["MOVE_THUNDERBOLT", "MOVE_SHADOW_BALL", "MOVE_VOLT_SWITCH", "MOVE_PROTECT"], (140, 76, 80, 162, 115, 200)),
        ("SPECIES_CROBAT", "ITEM_FOCUS_SASH", "ABILITY_INNER_FOCUS",
         ["MOVE_BRAVE_BIRD", "MOVE_TAUNT", "MOVE_TAILWIND", "MOVE_SUPER_FANG"], (160, 110, 100, 81, 100, 200)),
    ]
    r9 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_tr, opp_mons=opp_standard, no_overrides=True)
    has_tr_setter = (0 in r9["outIndices"]) or (3 in r9["outIndices"])
    has_tr_sweeper = (1 in r9["outIndices"]) or (2 in r9["outIndices"])
    check(
        "9. Minor Trick Room (no overrides) setter+sweeper co-selected",
        "TrickRoom" in r9["detectedSelfCombo"] and has_tr_setter and has_tr_sweeper,
        f"pick={format_names(r9['outIndices'], self_tr)} combo={r9['topSelfPlans'][0]['comboTags']}",
    )

    # -----------------------------------------------------------------------
    # 10. Commander (Dondozo + Tatsugiri): paired in Doubles, Tatsugiri banned in Singles
    # -----------------------------------------------------------------------
    self_sushi = [
        ("SPECIES_DONDOZO", "ITEM_LEFTOVERS", "ABILITY_UNAWARE",
         ["MOVE_WAVE_CRASH", "MOVE_ORDER_UP", "MOVE_EARTHQUAKE", "MOVE_PROTECT"], (257, 152, 135, 76, 95, 55)),
        ("SPECIES_TATSUGIRI", "ITEM_CHOICE_SCARF", "ABILITY_COMMANDER",
         ["MOVE_MUDDY_WATER", "MOVE_DRACO_METEOR", "MOVE_ICY_WIND", "MOVE_PROTECT"], (143, 63, 80, 172, 115, 147)),
        ("SPECIES_FLUTTER_MANE", "ITEM_FOCUS_SASH", "ABILITY_PROTOSYNTHESIS",
         ["MOVE_MOONBLAST", "MOVE_SHADOW_BALL", "MOVE_DAZZLING_GLEAM", "MOVE_PROTECT"], (131, 67, 75, 187, 155, 205)),
        ("SPECIES_CHI_YU", "ITEM_LIFE_ORB", "ABILITY_BEADS_OF_RUIN",
         ["MOVE_HEAT_WAVE", "MOVE_DARK_PULSE", "MOVE_OVERHEAT", "MOVE_PROTECT"], (131, 90, 100, 187, 140, 167)),
        ("SPECIES_DRAGONITE", "ITEM_CHOICE_BAND", "ABILITY_INNER_FOCUS",
         ["MOVE_EXTREME_SPEED", "MOVE_OUTRAGE", "MOVE_EARTHQUAKE", "MOVE_FIRE_PUNCH"], (167, 204, 115, 108, 120, 132)),
        ("SPECIES_GLIMMORA", "ITEM_FOCUS_SASH", "ABILITY_TOXIC_DEBRIS",
         ["MOVE_MORTAL_SPIN", "MOVE_POWER_GEM", "MOVE_EARTH_POWER", "MOVE_SPIKY_SHIELD"], (158, 67, 110, 182, 101, 151)),
    ]
    r10d = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_sushi, opp_mons=opp_standard)
    r10s = run_scenario(cli_bin, assets_dir, env, fmt="singles", pick=3, self_mons=self_sushi, opp_mons=opp_standard)
    check(
        "10a. Commander paired in Doubles",
        "Commander" in r10d["detectedSelfCombo"] and {0, 1}.issubset(set(r10d["outIndices"])),
        f"pick={format_names(r10d['outIndices'], self_sushi)}",
    )
    check(
        "10b. Tatsugiri avoided in Singles",
        1 not in r10s["outIndices"],
        f"pick={format_names(r10s['outIndices'], self_sushi)}",
    )

    # -----------------------------------------------------------------------
    # 11. Opponent Minor Rain (NO OVERRIDES): Pelipper + Floatzel + Kabutops
    #     Verify Floatzel's context threat jumps when paired with Pelipper vs alone,
    #     and AI brings weather denial / grass-electric answers.
    # -----------------------------------------------------------------------
    opp_minor_rain = [
        ("SPECIES_PELIPPER", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FLOATZEL", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_KABUTOPS", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FERROTHORN", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_ZAPDOS", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_SCIZOR", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    opp_no_rain = [
        ("SPECIES_STARAPTOR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FLOATZEL", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_RAMPARDOS", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FERROTHORN", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_ZAPDOS", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_SCIZOR", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    self_vs_rain = [
        ("SPECIES_TYRANITAR", "ITEM_ASSAULT_VEST", "ABILITY_SAND_STREAM",
         ["MOVE_ROCK_SLIDE", "MOVE_CRUNCH", "MOVE_LOW_KICK", "MOVE_THUNDER_PUNCH"], (207, 186, 130, 103, 120, 81)),
        ("SPECIES_RILLABOOM", "ITEM_MIRACLE_SEED", "ABILITY_GRASSY_SURGE",
         ["MOVE_FAKE_OUT", "MOVE_GRASSY_GLIDE", "MOVE_WOOD_HAMMER", "MOVE_HIGH_HORSEPOWER"], (207, 194, 110, 72, 90, 105)),
        ("SPECIES_RAGING_BOLT", "ITEM_LEFT_OVERS" if "ITEM_LEFT_OVERS" in env else "ITEM_LEFTOVERS", "ABILITY_PROTOSYNTHESIS",
         ["MOVE_THUNDERCLAP", "MOVE_THUNDERBOLT", "MOVE_DRACO_METEOR", "MOVE_PROTECT"], (232, 84, 111, 189, 109, 95)),
        ("SPECIES_ARCANINE", "ITEM_SITRUS_BERRY", "ABILITY_INTIMIDATE",
         ["MOVE_FLARE_BLITZ", "MOVE_EXTREME_SPEED", "MOVE_WILL_O_WISP", "MOVE_PROTECT"], (197, 162, 100, 108, 100, 115)),
        ("SPECIES_COAL_BAD" if False else "SPECIES_MAGCARGO", "ITEM_SITRUS_BERRY", "ABILITY_FLAME_BODY",
         ["MOVE_LAVA_PLUME", "MOVE_ANCIENT_POWER", "MOVE_RECOVER", "MOVE_PROTECT"], (167, 63, 140, 110, 100, 50)),
        ("SPECIES_INCINEROAR", "ITEM_SAFETY_GOGGLES", "ABILITY_INTIMIDATE",
         ["MOVE_FAKE_OUT", "MOVE_FLARE_BLITZ", "MOVE_KNOCK_OFF", "MOVE_PARTING_SHOT"], (202, 135, 110, 90, 110, 80)),
    ]
    r11_rain = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_vs_rain, opp_mons=opp_minor_rain, no_overrides=True)
    r11_norain = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_vs_rain, opp_mons=opp_no_rain, no_overrides=True)
    check(
        "11a. Minor Floatzel threat rises in Rain context (no overrides)",
        "Weather" in r11_rain["detectedOppCombo"] and r11_rain["oppContextThreat"][1] > r11_norain["oppContextThreat"][1],
        f"floatzel_threat_with_pelipper={r11_rain['oppContextThreat'][1]} vs without={r11_norain['oppContextThreat'][1]}",
    )
    check(
        "11b. AI brings grass/electric/weather answers vs Minor Rain & drops 4x-weak Magcargo",
        4 not in r11_rain["outIndices"] and ({1, 2}.issubset(set(r11_rain["outIndices"]))),
        f"pick={format_names(r11_rain['outIndices'], self_vs_rain)}",
    )

    # -----------------------------------------------------------------------
    # 12. Team-level Type Complement: avoid 4x Ground-weak stack vs Ground team
    # -----------------------------------------------------------------------
    self_type_comp = [
        ("SPECIES_HEATRAN", "ITEM_LEFTOVERS", "ABILITY_FLASH_FIRE",
         ["MOVE_HEAT_WAVE", "MOVE_FLASH_CANNON", "MOVE_EARTH_POWER", "MOVE_PROTECT"], (198, 99, 126, 182, 126, 97)),
        ("SPECIES_MAGNEZONE", "ITEM_CHOICE_SPECS", "ABILITY_STURDY",
         ["MOVE_THUNDERBOLT", "MOVE_FLASH_CANNON", "MOVE_VOLT_SWITCH", "MOVE_DISCHARGE"], (145, 81, 135, 182, 110, 80)),
        ("SPECIES_TYRANITAR", "ITEM_ASSAULT_VEST", "ABILITY_SAND_STREAM",
         ["MOVE_ROCK_SLIDE", "MOVE_CRUNCH", "MOVE_LOW_KICK", "MOVE_ICE_PUNCH"], (207, 186, 130, 103, 120, 81)),
        ("SPECIES_TOXTRICITY", "ITEM_LIFE_ORB", "ABILITY_PUNK_ROCK",
         ["MOVE_OVERDRIVE", "MOVE_SLUDGE_BOMB", "MOVE_BOOMBURST", "MOVE_PROTECT"], (150, 108, 90, 166, 90, 127)),
        ("SPECIES_CORVIKNIGHT", "ITEM_ROCKY_HELMET", "ABILITY_MIRROR_ARMOR",
         ["MOVE_BRAVE_BIRD", "MOVE_BODY_PRESS", "MOVE_TAILWIND", "MOVE_ROOST"], (205, 107, 157, 65, 105, 87)),
        ("SPECIES_ROTOM_WASH", "ITEM_SITRUS_BERRY", "ABILITY_LEVITATE",
         ["MOVE_HYDRO_PUMP", "MOVE_THUNDERBOLT", "MOVE_WILL_O_WISP", "MOVE_PROTECT"], (157, 76, 127, 125, 127, 106)),
    ]
    opp_ground = [
        ("SPECIES_LANDORUS_THERIAN", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GARCHOMP", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_URSALUNA", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_EXCADRILL", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_HIPPOWDON", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_TING_LU", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r12 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_type_comp, opp_mons=opp_ground, no_overrides=True)
    check(
        "12. Type complement brings Ground-immune pivots vs Ground team",
        {4, 5}.issubset(set(r12["outIndices"])),
        f"pick={format_names(r12['outIndices'], self_type_comp)}",
    )

    # -----------------------------------------------------------------------
    # 13. Public Information Privacy: Arceus TYPE_DISPLAY_HIDDEN ignores fake passed types
    # -----------------------------------------------------------------------
    opp_arceus_a = [
        ("SPECIES_ARCEUS", "TYPE_FIRE", "TYPE_FIRE", 2),
        ("SPECIES_DRAGONITE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GHOLDENGO", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_INCINEROAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_RILLABOOM", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FLUTTER_MANE", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    opp_arceus_b = [
        ("SPECIES_ARCEUS", "TYPE_WATER", "TYPE_WATER", 2),
        ("SPECIES_DRAGONITE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GHOLDENGO", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_INCINEROAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_RILLABOOM", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FLUTTER_MANE", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r13a = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_vs_rain, opp_mons=opp_arceus_a)
    r13b = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_vs_rain, opp_mons=opp_arceus_b)
    check(
        "13. Hidden-type Arceus never leaks type into AI selection",
        r13a["outIndices"] == r13b["outIndices"] and r13a["topSelfPlans"][0]["final"] == r13b["topSelfPlans"][0]["final"],
        f"fire_hidden={r13a['outIndices']}/{r13a['topSelfPlans'][0]['final']} vs water_hidden={r13b['outIndices']}/{r13b['topSelfPlans'][0]['final']}",
    )

    # -----------------------------------------------------------------------
    # 14. Party size edge cases (6->3, 5->3, 4->3, 3->3, 2->2, 1->1) + strict determinism
    # -----------------------------------------------------------------------
    edge_ok = True
    edge_details = []
    for fmt_name, n_self, p_cnt in [("singles", 6, 3), ("singles", 5, 3), ("singles", 4, 3), ("singles", 3, 3), ("doubles", 2, 2), ("singles", 1, 1)]:
        r_a = run_scenario(cli_bin, assets_dir, env, fmt=fmt_name, pick=p_cnt, self_mons=self_elterra[:n_self], opp_mons=opp_standard[:n_self])
        r_b = run_scenario(cli_bin, assets_dir, env, fmt=fmt_name, pick=p_cnt, self_mons=self_elterra[:n_self], opp_mons=opp_standard[:n_self])
        idx = r_a["outIndices"]
        valid = (
            r_a["ok"]
            and len(idx) == p_cnt
            and len(set(idx)) == p_cnt
            and all(0 <= x < n_self for x in idx)
            and idx == r_b["outIndices"]
        )
        if not valid:
            edge_ok = False
        edge_details.append(f"{fmt_name[0]}{n_self}->{p_cnt}:{idx}")
    check("14. Size boundaries & strict determinism", edge_ok, " ".join(edge_details))

    # -----------------------------------------------------------------------
    # 15. Metadata table integrity check (verifying generated TSVs themselves)
    # -----------------------------------------------------------------------
    mv_rows = {}
    for ln in (assets_dir / "moves_ai_meta.tsv").read_text(encoding="utf-8").splitlines():
        p = ln.split("\t")
        if len(p) == 8:
            mv_rows[int(p[0])] = (int(p[1]), int(p[2]), int(p[3]), int(p[6]), int(p[7], 16))
    surf_row = mv_rows.get(env["MOVE_SURF"])
    meta_ok = (
        len(mv_rows) >= 900
        and all(r[1] in (0, 1, 2, 3) for r in mv_rows.values())
        and surf_row is not None
        and surf_row[1] == 2  # DAMAGE_CATEGORY_SPECIAL
        and surf_row[3] == 2  # MTARGET_FOES_AND_ALLY
        and (surf_row[4] & (1 << 40)) != 0  # MFLAG_HITS_ALLY
    )
    check(
        "15. Metadata TSV integrity (categories + ternary target MOVE_SURF)",
        meta_ok,
        f"moves={len(mv_rows)} surf={surf_row}",
    )

    # -----------------------------------------------------------------------
    # 16. Perish Trap (Gothitelle + Scream Tail) co-selected in Doubles
    # -----------------------------------------------------------------------
    self_perish = [
        ("SPECIES_GOTHITELLE", "ITEM_SITRUS_BERRY", "ABILITY_SHADOW_TAG",
         ["MOVE_FAKE_OUT", "MOVE_PSYCHIC", "MOVE_TRICK_ROOM", "MOVE_PROTECT"], (177, 67, 132, 115, 161, 85)),
        ("SPECIES_SCREAM_TAIL", "ITEM_BOOSTER_ENERGY", "ABILITY_PROTOSYNTHESIS",
         ["MOVE_PERISH_SONG", "MOVE_DISABLE", "MOVE_ENCORE", "MOVE_PROTECT"], (222, 76, 130, 85, 135, 179)),
        ("SPECIES_INCINEROAR", "ITEM_SAFETY_GOGGLES", "ABILITY_INTIMIDATE",
         ["MOVE_FAKE_OUT", "MOVE_FLARE_BLITZ", "MOVE_PARTING_SHOT", "MOVE_PROTECT"], (202, 135, 110, 90, 110, 80)),
        ("SPECIES_AMOONGUSS", "ITEM_ROCKY_HELMET", "ABILITY_REGENERATOR",
         ["MOVE_SPORE", "MOVE_RAGE_POWDER", "MOVE_POLLEN_PUFF", "MOVE_PROTECT"], (221, 94, 134, 105, 100, 50)),
        ("SPECIES_FLUTTER_MANE", "ITEM_FOCUS_SASH", "ABILITY_PROTOSYNTHESIS",
         ["MOVE_MOONBLAST", "MOVE_SHADOW_BALL", "MOVE_DAZZLING_GLEAM", "MOVE_PROTECT"], (131, 67, 75, 187, 155, 205)),
        ("SPECIES_RILLABOOM", "ITEM_ASSAULT_VEST", "ABILITY_GRASSY_SURGE",
         ["MOVE_FAKE_OUT", "MOVE_GRASSY_GLIDE", "MOVE_WOOD_HAMMER", "MOVE_U_TURN"], (207, 177, 110, 72, 90, 105)),
    ]
    r16 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_perish, opp_mons=opp_standard)
    check(
        "16. Perish Trap (Gothitelle+Scream Tail) co-selected in Doubles",
        "PerishTrap" in r16["detectedSelfCombo"] and {0, 1}.issubset(set(r16["outIndices"])),
        f"pick={format_names(r16['outIndices'], self_perish)} combo={r16['topSelfPlans'][0]['comboTags']}",
    )

    # -----------------------------------------------------------------------
    # 17. PsySpam (Indeedee-F + Iron Crown) + Snow/Aurora Veil (Ninetales-Alola + Baxcalibur)
    # -----------------------------------------------------------------------
    self_psyspam = [
        ("SPECIES_INDEEDEE_F", "ITEM_PSYCHIC_SEED", "ABILITY_PSYCHIC_SURGE",
         ["MOVE_FOLLOW_ME", "MOVE_HELPING_HAND", "MOVE_TRICK_ROOM", "MOVE_PSYCHIC"], (177, 67, 128, 115, 132, 105)),
        ("SPECIES_IRON_CROWN", "ITEM_BOOSTER_ENERGY", "ABILITY_QUARK_DRIVE",
         ["MOVE_TACHYON_CUTTER", "MOVE_EXPANDING_FORCE", "MOVE_FOCUS_BLAST", "MOVE_PROTECT"], (166, 82, 120, 174, 128, 165)),
        ("SPECIES_NINETALES_ALOLA", "ITEM_LIGHT_CLAY", "ABILITY_SNOW_WARNING",
         ["MOVE_AURORA_VEIL", "MOVE_BLIZZARD", "MOVE_FREEZE_DRY", "MOVE_PROTECT"], (149, 78, 95, 133, 120, 177)),
        ("SPECIES_BAXCALIBUR", "ITEM_LOADED_DICE", "ABILITY_THERMAL_EXCHANGE",
         ["MOVE_ICICLE_SPEAR", "MOVE_SCALE_SHOT", "MOVE_GLAIVE_RUSH", "MOVE_PROTECT"], (191, 197, 112, 85, 106, 152)),
        ("SPECIES_URSALUNA_BLOODMOON", "ITEM_LIFE_ORB", "ABILITY_MINDS_EYE",
         ["MOVE_BLOOD_MOON", "MOVE_EARTH_POWER", "MOVE_VACUUM_WAVE", "MOVE_PROTECT"], (220, 81, 140, 205, 86, 72)),
        ("SPECIES_URSHIFU_SINGLE_STRIKE", "ITEM_FOCUS_SASH", "ABILITY_UNSEEN_FIST",
         ["MOVE_WICKED_BLOW", "MOVE_CLOSE_COMBAT", "MOVE_SUCKER_PUNCH", "MOVE_PROTECT"], (176, 182, 120, 74, 80, 163)),
    ]
    r17 = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_psyspam, opp_mons=opp_standard)
    check(
        "17. PsySpam (Indeedee-F+Iron Crown) co-selected in Doubles",
        "Terrain" in r17["detectedSelfCombo"] and {0, 1}.issubset(set(r17["outIndices"])),
        f"pick={format_names(r17['outIndices'], self_psyspam)} combo={r17['topSelfPlans'][0]['comboTags']}",
    )

    # -----------------------------------------------------------------------
    # 18. Meta overrides 100% symbol resolution check (0 dropped rows, PAIR <= 128)
    # -----------------------------------------------------------------------
    src_ov_lines = [
        ln.strip()
        for ln in (mgba_root / "tools" / "poketopia_assets" / "meta_overrides_src.tsv").read_text(encoding="utf-8").splitlines()
        if ln.strip() and not ln.strip().startswith("#")
    ]
    gen_ov_lines = [
        ln.strip()
        for ln in (assets_dir / "meta_overrides.tsv").read_text(encoding="utf-8").splitlines()
        if ln.strip() and not ln.strip().startswith("#")
    ]
    pair_lines = [ln for ln in gen_ov_lines if ln.startswith("PAIR\t")]
    check(
        "18. Meta overrides 100% resolved & within PAIR cap (<=128)",
        len(src_ov_lines) == len(gen_ov_lines) and len(src_ov_lines) >= 150 and len(pair_lines) <= 128,
        f"src={len(src_ov_lines)} resolved={len(gen_ov_lines)} pairs={len(pair_lines)}/128",
    )

    # -----------------------------------------------------------------------
    # 19. Auto-extracted forms_gimmick_meta.tsv integrity (Mega, Primal, Ultra, G-Max)
    # -----------------------------------------------------------------------
    forms_tsv = assets_dir / "forms_gimmick_meta.tsv"
    form_rows: set[tuple[int, int, int, int, int]] = set()
    gmax_rows: dict[int, tuple[int, int, int, int]] = {}
    if forms_tsv.is_file():
        for ln in forms_tsv.read_text(encoding="utf-8").splitlines():
            p = ln.split("\t")
            if len(p) == 6 and p[0] == "FORM":
                form_rows.add((int(p[1]), int(p[2]), int(p[3]), int(p[4]), int(p[5], 16)))
            elif len(p) == 6 and p[0] == "GMAX":
                gmax_rows[int(p[1])] = (int(p[2]), int(p[3]), int(p[4]), int(p[5]))

    expected_forms = {
        (env["SPECIES_GENGAR"], 1, env["SPECIES_GENGAR_MEGA"], env["ITEM_GENGARITE"], 0),
        (env["SPECIES_RAYQUAZA"], 2, env["SPECIES_RAYQUAZA_MEGA"], env["MOVE_DRAGON_ASCENT"], 1),
        (env["SPECIES_KYOGRE"], 3, env["SPECIES_KYOGRE_PRIMAL"], env["ITEM_BLUE_ORB"], 0),
        (env["SPECIES_NECROZMA_DUSK_MANE"], 4, env["SPECIES_NECROZMA_ULTRA"], env["ITEM_ULTRANECROZIUM_Z"], 0),
        (env["SPECIES_NECROZMA_DAWN_WINGS"], 4, env["SPECIES_NECROZMA_ULTRA"], env["ITEM_ULTRANECROZIUM_Z"], 0),
    }
    lapras_gm = gmax_rows.get(env["SPECIES_LAPRAS"])
    charizard_gm = gmax_rows.get(env["SPECIES_CHARIZARD"])
    urshifu_gm = gmax_rows.get(env["SPECIES_URSHIFU_SINGLE_STRIKE"])
    forms_ok = (
        forms_tsv.is_file()
        and len(form_rows) >= 50
        and len(gmax_rows) >= 30
        and expected_forms.issubset(form_rows)
        and lapras_gm == (env["SPECIES_LAPRAS_GMAX"], env["MOVE_G_MAX_RESONANCE"], env["TYPE_ICE"], 1)
        and charizard_gm == (env["SPECIES_CHARIZARD_GMAX"], env["MOVE_G_MAX_WILDFIRE"], env["TYPE_FIRE"], 2)
        and urshifu_gm == (env["SPECIES_URSHIFU_SINGLE_STRIKE_GMAX"], env["MOVE_G_MAX_ONE_BLOW"], env["TYPE_DARK"], 3)
    )
    check(
        "19. forms_gimmick_meta.tsv auto-extraction (Mega/Primal/Ultra/G-Max)",
        forms_ok,
        f"exists={forms_tsv.is_file()} forms={len(form_rows)} gmax={len(gmax_rows)} "
        f"missing_forms={len(expected_forms - form_rows)} "
        f"lapras={lapras_gm} charizard={charizard_gm} urshifu_ss={urshifu_gm}",
    )

    # -----------------------------------------------------------------------
    # 20. Type-intrinsic immunities (NO OVERRIDES):
    #     Dark vs Prankster, Grass vs Spore/Rage Powder, Ghost vs Fake Out & Shadow Tag
    #     Difference-in-differences against same-type control team without those threats.
    # -----------------------------------------------------------------------
    opp_intrinsic = [
        ("SPECIES_WHIMSICOTT", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_AMOONGUSS", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_INCINEROAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GOTHITELLE", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    opp_intrinsic_ctrl = [
        ("SPECIES_MEGANIUM", "TYPE_GRASS", "TYPE_FAIRY", 0),
        ("SPECIES_SEVIPER", "TYPE_GRASS", "TYPE_POISON", 0),
        ("SPECIES_FLAREON", "TYPE_FIRE", "TYPE_DARK", 0),
        ("SPECIES_GRUMPIG", "TYPE_PSYCHIC", "TYPE_PSYCHIC", 0),
    ]
    shared_neutral_moves = ["MOVE_ROCK_TOMB", "MOVE_ANCIENT_POWER", "MOVE_DRAGON_PULSE", "MOVE_PROTECT"]
    shared_stats = (180, 120, 110, 120, 110, 110)
    self_intrinsic = [
        ("SPECIES_UMBREON", "ITEM_SITRUS_BERRY", "ABILITY_SYNCHRONIZE", shared_neutral_moves, shared_stats),     # Dark
        ("SPECIES_LEAFEON", "ITEM_SITRUS_BERRY", "ABILITY_LEAF_GUARD", shared_neutral_moves, shared_stats),      # Grass
        ("SPECIES_DUSKNOIR", "ITEM_SITRUS_BERRY", "ABILITY_PRESSURE", shared_neutral_moves, shared_stats),       # Ghost
        ("SPECIES_MILTANK", "ITEM_SITRUS_BERRY", "ABILITY_SCRAPPY", shared_neutral_moves, shared_stats),         # Normal
        ("SPECIES_GLACEON", "ITEM_SITRUS_BERRY", "ABILITY_SNOW_CLOAK", shared_neutral_moves, shared_stats),      # Ice
        ("SPECIES_MUSHARNA", "ITEM_SITRUS_BERRY", "ABILITY_SYNCHRONIZE", shared_neutral_moves, shared_stats),    # Psychic
    ]
    self_imm_only = [self_intrinsic[0], self_intrinsic[1], self_intrinsic[2], self_intrinsic[5]]
    self_non_imm = [self_intrinsic[3], self_intrinsic[4], self_intrinsic[5], ("SPECIES_VAPOREON", "ITEM_SITRUS_BERRY", "ABILITY_WATER_ABSORB", shared_neutral_moves, shared_stats)]
    r20 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_intrinsic, opp_mons=opp_intrinsic, no_overrides=True,
    )
    r20_imm_t = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_imm_only, opp_mons=opp_intrinsic, no_overrides=True)
    r20_non_t = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_non_imm, opp_mons=opp_intrinsic, no_overrides=True)
    r20_imm_c = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_imm_only, opp_mons=opp_intrinsic_ctrl, no_overrides=True)
    r20_non_c = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_non_imm, opp_mons=opp_intrinsic_ctrl, no_overrides=True)
    imm_t_dl = r20_imm_t["topSelfPlans"][0]["defense"] + r20_imm_t["topSelfPlans"][0]["lead"]
    non_t_dl = r20_non_t["topSelfPlans"][0]["defense"] + r20_non_t["topSelfPlans"][0]["lead"]
    imm_c_dl = r20_imm_c["topSelfPlans"][0]["defense"] + r20_imm_c["topSelfPlans"][0]["lead"]
    non_c_dl = r20_non_c["topSelfPlans"][0]["defense"] + r20_non_c["topSelfPlans"][0]["lead"]
    did_20 = (imm_t_dl - non_t_dl) - (imm_c_dl - non_c_dl)
    picked_set_20 = set(r20["outIndices"])
    check(
        "20. Type-intrinsic immunities (no overrides) Dark+Grass+Ghost preferred & DiD vs same-type control",
        {0, 1, 2}.issubset(picked_set_20) and did_20 >= 40,
        f"pick={format_names(r20['outIndices'], self_intrinsic)} "
        f"imm_t={imm_t_dl} non_t={non_t_dl} imm_c={imm_c_dl} non_c={non_c_dl} DiD={did_20}",
    )

    # -----------------------------------------------------------------------
    # 21. Contextual ability priority, Body Press, Foul Play, Snow/Sand defense (NO OVERRIDES)
    # -----------------------------------------------------------------------
    opp_sand_exca = [
        ("SPECIES_TYRANITAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_EXCADRILL", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_STARAPTOR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FERROTHORN", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GASTRODON", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_SCIZOR", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    opp_nosand_exca = [
        ("SPECIES_STARAPTOR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_EXCADRILL", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_RAMPARDOS", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FERROTHORN", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GASTRODON", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_SCIZOR", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r21a_sand = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_type_comp, opp_mons=opp_sand_exca, no_overrides=True,
    )
    r21a_nosand = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_type_comp, opp_mons=opp_nosand_exca, no_overrides=True,
    )
    exca_diff = r21a_sand["oppContextThreat"][1] - r21a_nosand["oppContextThreat"][1]
    exca_ab = r21a_sand["oppPrimaryAbility"][1]
    gastro_ab = r21a_sand["oppPrimaryAbility"][4]
    # Verify Gastrodon's inferred Storm Drain sets immuneTypeLikely == T_WATER vs same-type Swampert (no Water immunity).
    self_water_chk = [("SPECIES_VAPOREON", "ITEM_LEFTOVERS", "ABILITY_WATER_ABSORB",
                       ["MOVE_HYDRO_PUMP", "MOVE_PROTECT", "MOVE_PROTECT", "MOVE_PROTECT"], (205, 65, 80, 178, 115, 85))]
    opp_sand_gastro = [("SPECIES_TYRANITAR", "TYPE_NONE", "TYPE_NONE", 0), ("SPECIES_GASTRODON", "TYPE_NONE", "TYPE_NONE", 0)]
    opp_sand_swampert = [("SPECIES_TYRANITAR", "TYPE_NONE", "TYPE_NONE", 0), ("SPECIES_SWAMPERT", "TYPE_NONE", "TYPE_NONE", 0)]
    r21a_g = run_scenario(cli_bin, assets_dir, env, fmt="singles", pick=1, self_mons=self_water_chk, opp_mons=opp_sand_gastro, no_overrides=True)
    r21a_s = run_scenario(cli_bin, assets_dir, env, fmt="singles", pick=1, self_mons=self_water_chk, opp_mons=opp_sand_swampert, no_overrides=True)
    check(
        "21a. Sand context selects Sand Rush (Excadrill) & Storm Drain+Water immunity (Gastrodon) (no overrides)",
        exca_diff >= 45
        and exca_ab == env["ABILITY_SAND_RUSH"]
        and gastro_ab == env["ABILITY_STORM_DRAIN"]
        and r21a_g["oppPrimaryAbility"][1] == env["ABILITY_STORM_DRAIN"]
        and r21a_g["topSelfPlans"][0]["offense"] < r21a_s["topSelfPlans"][0]["offense"] - 50,
        f"sand={r21a_sand['oppContextThreat'][1]} nosand={r21a_nosand['oppContextThreat'][1]} diff={exca_diff} "
        f"exca_ab={exca_ab}(exp {env['ABILITY_SAND_RUSH']}) gastro_ab={gastro_ab}(exp {env['ABILITY_STORM_DRAIN']}) "
        f"vs_gastro_off={r21a_g['topSelfPlans'][0]['offense']} vs_swampert_off={r21a_s['topSelfPlans'][0]['offense']}",
    )

    opp_sun_whim = [
        ("SPECIES_TORKOAL", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_WHIMSICOTT", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_CHARIZARD", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FLUTTER_MANE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_RILLABOOM", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_INCINEROAR", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r21b = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_vs_rain, opp_mons=opp_sun_whim, no_overrides=True,
    )
    t_whim = r21b["oppContextThreat"][1]
    t_char = r21b["oppContextThreat"][2]
    t_flut = r21b["oppContextThreat"][3]
    whim_ab = r21b["oppPrimaryAbility"][1]
    char_ab = r21b["oppPrimaryAbility"][2]
    # Verify Charizard (Solar Power, estSpeFast=167) is still outsped by Spe=170 (no fake 1.75x speed).
    self_spe170 = [("SPECIES_ZAPDOS", "ITEM_LEFTOVERS", "ABILITY_STATIC",
                    ["MOVE_THUNDERBOLT", "MOVE_PROTECT", "MOVE_PROTECT", "MOVE_PROTECT"], (165, 99, 105, 177, 110, 170))]
    self_spe160 = [("SPECIES_ZAPDOS", "ITEM_LEFTOVERS", "ABILITY_STATIC",
                    ["MOVE_THUNDERBOLT", "MOVE_PROTECT", "MOVE_PROTECT", "MOVE_PROTECT"], (165, 99, 105, 177, 110, 160))]
    opp_sun_char = [("SPECIES_CHARIZARD", "TYPE_NONE", "TYPE_NONE", 0), ("SPECIES_TORKOAL", "TYPE_NONE", "TYPE_NONE", 0)]
    r21b_170 = run_scenario(cli_bin, assets_dir, env, fmt="singles", pick=1, self_mons=self_spe170, opp_mons=opp_sun_char, no_overrides=True)
    r21b_160 = run_scenario(cli_bin, assets_dir, env, fmt="singles", pick=1, self_mons=self_spe160, opp_mons=opp_sun_char, no_overrides=True)
    check(
        "21b. Torkoal+Whimsicott keeps Prankster/Solar Power (no fake speed) & Whimsicott below Charizard/Flutter Mane",
        t_whim < t_char and t_whim < t_flut
        and whim_ab == env["ABILITY_PRANKSTER"]
        and char_ab == env["ABILITY_SOLAR_POWER"]
        and r21b_170["topSelfPlans"][0]["lead"] > r21b_160["topSelfPlans"][0]["lead"],
        f"whimsicott={t_whim}(ab={whim_ab}) charizard={t_char}(ab={char_ab}) flutter_mane={t_flut} "
        f"lead_spe170={r21b_170['topSelfPlans'][0]['lead']} lead_spe160={r21b_160['topSelfPlans'][0]['lead']}",
    )

    opp_fighting_weak = [
        ("SPECIES_SNORLAX", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_BLISSEY", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_UMBREON", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_TYRANITAR", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    self_orthworm_bp = [
        ("SPECIES_ORTHWORM", "ITEM_LEFTOVERS", "ABILITY_EARTH_EATER",
         ["MOVE_BODY_PRESS", "MOVE_PROTECT", "MOVE_PROTECT", "MOVE_PROTECT"], (177, 80, 210, 60, 75, 85)),
    ]
    self_orthworm_ss = [
        ("SPECIES_ORTHWORM", "ITEM_LEFTOVERS", "ABILITY_EARTH_EATER",
         ["MOVE_SACRED_SWORD", "MOVE_PROTECT", "MOVE_PROTECT", "MOVE_PROTECT"], (177, 80, 210, 60, 75, 85)),
    ]
    r21c_bp = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_orthworm_bp, opp_mons=opp_fighting_weak, no_overrides=True,
    )
    r21c_ss = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_orthworm_ss, opp_mons=opp_fighting_weak, no_overrides=True,
    )
    bp_lead = r21c_bp["topSelfPlans"][0]["lead"]
    ss_lead = r21c_ss["topSelfPlans"][0]["lead"]
    bp_off = r21c_bp["topSelfPlans"][0]["offense"]
    ss_off = r21c_ss["topSelfPlans"][0]["offense"]
    check(
        "21c. Body Press Orthworm outperforms higher-BP Atk fighting move via Def",
        bp_lead > ss_lead + 50 and bp_off > ss_off,
        f"bp_lead={bp_lead} ss_lead={ss_lead} bp_off={bp_off} ss_off={ss_off}",
    )

    opp_high_atk = [
        ("SPECIES_RAMPARDOS", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_METAGROSS", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    self_foul_play = [
        ("SPECIES_UMBREON", "ITEM_LEFTOVERS", "ABILITY_SYNCHRONIZE",
         ["MOVE_FOUL_PLAY", "MOVE_PROTECT", "MOVE_PROTECT", "MOVE_PROTECT"], (202, 76, 178, 72, 151, 85)),
    ]
    self_dark_atk = [
        ("SPECIES_UMBREON", "ITEM_LEFTOVERS", "ABILITY_SYNCHRONIZE",
         ["MOVE_NIGHT_SLASH", "MOVE_PROTECT", "MOVE_PROTECT", "MOVE_PROTECT"], (202, 76, 178, 72, 151, 85)),
    ]
    r21d_fp = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_foul_play, opp_mons=opp_high_atk, no_overrides=True,
    )
    r21d_ns = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_dark_atk, opp_mons=opp_high_atk, no_overrides=True,
    )
    fp_lead = r21d_fp["topSelfPlans"][0]["lead"]
    ns_lead = r21d_ns["topSelfPlans"][0]["lead"]
    check(
        "21d. Foul Play Umbreon uses opponent Attack instead of own low Attack",
        fp_lead > ns_lead + 50,
        f"fp_lead={fp_lead} ns_lead={ns_lead}",
    )

    # Hidden-type Arceus under Snow + Sand setters must never leak type defense bonuses.
    self_weather_arceus_check = [
        ("SPECIES_NINETALES_ALOLA", "ITEM_LIGHT_CLAY", "ABILITY_SNOW_WARNING",
         ["MOVE_BLIZZARD", "MOVE_MOONBLAST", "MOVE_PROTECT", "MOVE_AURORA_VEIL"], (149, 78, 95, 133, 120, 177)),
        ("SPECIES_TYRANITAR", "ITEM_ASSAULT_VEST", "ABILITY_SAND_STREAM",
         ["MOVE_ROCK_SLIDE", "MOVE_CRUNCH", "MOVE_LOW_KICK", "MOVE_PROTECT"], (207, 186, 130, 103, 120, 81)),
        ("SPECIES_BAXCALIBUR", "ITEM_LOADED_DICE", "ABILITY_THERMAL_EXCHANGE",
         ["MOVE_ICICLE_SPEAR", "MOVE_GLAIVE_RUSH", "MOVE_EARTHQUAKE", "MOVE_PROTECT"], (191, 197, 112, 85, 106, 152)),
        ("SPECIES_FLUTTER_MANE", "ITEM_FOCUS_SASH", "ABILITY_PROTOSYNTHESIS",
         ["MOVE_MOONBLAST", "MOVE_SHADOW_BALL", "MOVE_PROTECT", "MOVE_DAZZLING_GLEAM"], (131, 67, 75, 187, 155, 205)),
    ]
    opp_arceus_ice = [("SPECIES_ARCEUS", "TYPE_ICE", "TYPE_ICE", 2), ("SPECIES_DRAGONITE", "TYPE_NONE", "TYPE_NONE", 0)]
    opp_arceus_rock = [("SPECIES_ARCEUS", "TYPE_ROCK", "TYPE_ROCK", 2), ("SPECIES_DRAGONITE", "TYPE_NONE", "TYPE_NONE", 0)]
    r21e_ice = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_weather_arceus_check, opp_mons=opp_arceus_ice)
    r21e_rock = run_scenario(cli_bin, assets_dir, env, fmt="doubles", pick=4, self_mons=self_weather_arceus_check, opp_mons=opp_arceus_rock)
    check(
        "21e. Hidden-type Arceus under Snow/Sand never leaks type defenses",
        r21e_ice["outIndices"] == r21e_rock["outIndices"]
        and r21e_ice["topSelfPlans"][0]["final"] == r21e_rock["topSelfPlans"][0]["final"],
        f"ice={r21e_ice['topSelfPlans'][0]['final']} rock={r21e_rock['topSelfPlans'][0]['final']}",
    )

    # -----------------------------------------------------------------------
    # 22. Mega transformed performance: [26] セレナ (Gengar + Gengarite)
    # -----------------------------------------------------------------------
    self_serena = [
        ("SPECIES_GENGAR", "ITEM_GENGARITE", "ABILITY_CURSED_BODY",
         ["MOVE_SHADOW_BALL", "MOVE_SLUDGE_BOMB", "MOVE_ICY_WIND", "MOVE_PROTECT"], (136, 76, 80, 182, 95, 178)),
        ("SPECIES_CALYREX_SHADOW", "ITEM_FOCUS_SASH", "ABILITY_AS_ONE_SHADOW_RIDER",
         ["MOVE_ASTRAL_BARRAGE", "MOVE_PSYSHOCK", "MOVE_DAZZLING_GLEAM", "MOVE_PROTECT"], (176, 94, 100, 217, 120, 222)),
        ("SPECIES_MARSHADOW", "ITEM_LIFE_ORB", "ABILITY_TECHNICIAN",
         ["MOVE_SPECTRAL_THIEF", "MOVE_CLOSE_COMBAT", "MOVE_SHADOW_SNEAK", "MOVE_PROTECT"], (166, 177, 100, 99, 110, 194)),
        ("SPECIES_INDEEDEE_F", "ITEM_PSYCHIC_SEED", "ABILITY_PSYCHIC_SURGE",
         ["MOVE_FOLLOW_ME", "MOVE_HELPING_HAND", "MOVE_TRICK_ROOM", "MOVE_PSYCHIC"], (177, 67, 117, 115, 131, 105)),
        ("SPECIES_URSHIFU_RAPID_STRIKE", "ITEM_CHOICE_SCARF", "ABILITY_UNSEEN_FIST",
         ["MOVE_SURGING_STRIKES", "MOVE_CLOSE_COMBAT", "MOVE_U_TURN", "MOVE_AQUA_JET"], (176, 200, 120, 74, 80, 149)),
        ("SPECIES_INCINEROAR", "ITEM_SITRUS_BERRY", "ABILITY_INTIMIDATE",
         ["MOVE_FAKE_OUT", "MOVE_FLARE_BLITZ", "MOVE_KNOCK_OFF", "MOVE_PARTING_SHOT"], (202, 136, 122, 90, 134, 80)),
    ]
    serena_tera = ["TYPE_GHOST", "TYPE_FAIRY", "TYPE_GHOST", "TYPE_FAIRY", "TYPE_WATER", "TYPE_GRASS"]
    r22 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_serena, opp_mons=opp_standard, gimmicks=0x3F, hint=0x03, self_tera=serena_tera,
    )
    gp22 = r22["gimmickPlan"]
    gengar_picked = 0 in r22["outIndices"]
    check(
        "22. Mega transformed performance ([26] Serena selects Gengar & sets recMegaSlot)",
        gengar_picked and gp22["recMegaSlot"] == r22["outIndices"].index(0),
        f"pick={format_names(r22['outIndices'], self_serena)} gp={gp22}",
    )

    # -----------------------------------------------------------------------
    # 23. 6-mon comparative Mega competition (NO OVERRIDES)
    # -----------------------------------------------------------------------
    opp_mega_comp = [
        ("SPECIES_TYRANITAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_EXCADRILL", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GARCHOMP", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GENGAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_AMOONGUSS", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_INCINEROAR", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r23 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_mega_comp, no_overrides=True, gimmicks=0x3F,
    )
    gp23 = r23["gimmickPlan"]
    check(
        "23. 6-mon Mega competition selects Gengar over Excadrill/Garchomp (no overrides)",
        gp23["oppPrimaryMegaIdx"] == 3,
        f"oppPrimaryMegaIdx={gp23['oppPrimaryMegaIdx']} oppContextThreat={r23['oppContextThreat']}",
    )

    # -----------------------------------------------------------------------
    # 24. Gigantamax marginal gain (self [27] Claude & opponent Charizard/Drednaw/Grimmsnarl)
    # -----------------------------------------------------------------------
    self_claude = [
        ("SPECIES_LUCARIO", "ITEM_LUCARIONITE", "ABILITY_INNER_FOCUS",
         ["MOVE_CLOSE_COMBAT", "MOVE_METEOR_MASH", "MOVE_BULLET_PUNCH", "MOVE_PROTECT"], (146, 162, 90, 121, 90, 156)),
        ("SPECIES_LAPRAS", "ITEM_LIGHT_CLAY", "ABILITY_WATER_ABSORB",
         ["MOVE_FREEZE_DRY", "MOVE_HYDRO_PUMP", "MOVE_THUNDER", "MOVE_PROTECT"], (237, 94, 100, 150, 116, 80)),
        ("SPECIES_ZACIAN_CROWNED", "ITEM_RUSTED_SWORD", "ABILITY_INTREPID_SWORD",
         ["MOVE_BEHEMOTH_BLADE", "MOVE_PLAY_ROUGH", "MOVE_SACRED_SWORD", "MOVE_PROTECT"], (168, 202, 135, 90, 135, 220)),
        ("SPECIES_MIRAIDON", "ITEM_CHOICE_SPECS", "ABILITY_HADRON_ENGINE",
         ["MOVE_ELECTRO_DRIFT", "MOVE_DRACO_METEOR", "MOVE_VOLT_SWITCH", "MOVE_DAZZLING_GLEAM"], (176, 94, 120, 187, 135, 205)),
        ("SPECIES_RILLABOOM", "ITEM_ASSAULT_VEST", "ABILITY_GRASSY_SURGE",
         ["MOVE_FAKE_OUT", "MOVE_WOOD_HAMMER", "MOVE_GRASSY_GLIDE", "MOVE_U_TURN"], (207, 194, 110, 72, 91, 105)),
        ("SPECIES_INCINEROAR", "ITEM_SITRUS_BERRY", "ABILITY_INTIMIDATE",
         ["MOVE_FAKE_OUT", "MOVE_FLARE_BLITZ", "MOVE_KNOCK_OFF", "MOVE_PARTING_SHOT"], (202, 136, 122, 90, 134, 80)),
    ]
    claude_tera = ["TYPE_FIGHTING", "TYPE_WATER", "TYPE_FAIRY", "TYPE_ELECTRIC", "TYPE_FIRE", "TYPE_GRASS"]
    claude_gflags = [0x00, 0x03, 0x00, 0x00, 0x00, 0x00]
    r24a = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_claude, opp_mons=opp_standard, gimmicks=0x3F, hint=0x03,
        self_tera=claude_tera, self_gflags=claude_gflags,
    )
    gp24a = r24a["gimmickPlan"]
    check(
        "24a. [27] Claude picks Lapras + Lucario with recDmaxSlot->Lapras & recMegaSlot->Lucario",
        0 in r24a["outIndices"] and 1 in r24a["outIndices"]
        and gp24a["recMegaSlot"] == r24a["outIndices"].index(0)
        and gp24a["recDmaxSlot"] == r24a["outIndices"].index(1),
        f"pick={format_names(r24a['outIndices'], self_claude)} gp={gp24a}",
    )

    opp_dmax_sun = [
        ("SPECIES_TORKOAL", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_CHARIZARD", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_STARAPTOR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_DREDNAW", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GRIMMSNARL", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_SCIZOR", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    opp_dmax_nosun = [
        ("SPECIES_HIPPOWDON", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_DREDNAW", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GRIMMSNARL", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_STARAPTOR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FERROTHORN", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_SCIZOR", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r24b_sun = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_vs_rain, opp_mons=opp_dmax_sun, no_overrides=True, gimmicks=0x3F,
    )
    r24b_nosun = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_vs_rain, opp_mons=opp_dmax_nosun, no_overrides=True, gimmicks=0x3F,
    )
    check(
        "24b. G-Max Solar Power Charizard wins oppPrimaryDmaxIdx; Drednaw/Grimmsnarl lose to sweeper",
        r24b_sun["gimmickPlan"]["oppPrimaryDmaxIdx"] == 1
        and r24b_nosun["gimmickPlan"]["oppPrimaryDmaxIdx"] == 3,
        f"sun_dmax={r24b_sun['gimmickPlan']['oppPrimaryDmaxIdx']} nosun_dmax={r24b_nosun['gimmickPlan']['oppPrimaryDmaxIdx']}",
    )

    # -----------------------------------------------------------------------
    # 25. First-principles 4-axis Tera deduction (NO OVERRIDES) + Arceus privacy
    # -----------------------------------------------------------------------
    opp_tera_ded = [
        ("SPECIES_KORAIDON", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_INCINEROAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_ARCEUS", "TYPE_FIRE", "TYPE_FIRE", 2),
        ("SPECIES_RILLABOOM", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FLUTTER_MANE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_AMOONGUSS", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r25 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_vs_rain, opp_mons=opp_tera_ded, no_overrides=True, gimmicks=0x3F,
    )
    pred_t = r25.get("oppPredTera", [[0, 0]] * 6)
    kora_tera = pred_t[0]
    incin_tera = pred_t[1]
    arc_tera = pred_t[2]
    incin_ok_types = {env["TYPE_BUG"], env["TYPE_GRASS"], env["TYPE_GHOST"]}
    check(
        "25. First-principles Tera deduction: Koraidon->FIRE, Incineroar->BUG/GRASS/GHOST, Arceus->[0,0]",
        env["TYPE_FIRE"] in kora_tera
        and any(t in incin_ok_types for t in incin_tera)
        and arc_tera == [0, 0],
        f"koraidon={kora_tera}(FIRE={env['TYPE_FIRE']}) incin={incin_tera}(ok={sorted(incin_ok_types)}) arceus={arc_tera}",
    )

    # -----------------------------------------------------------------------
    # 26. allowedGimmickMask = 0x01 (EXPLICIT + zero gimmicks) disables all plans
    # -----------------------------------------------------------------------
    r26_s = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_serena, opp_mons=opp_standard, gimmicks=0x01, hint=0x03, self_tera=serena_tera,
    )
    r26_c = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_claude, opp_mons=opp_standard, gimmicks=0x01, hint=0x03,
        self_tera=claude_tera, self_gflags=claude_gflags,
    )
    none_fields = ("recMegaSlot", "recDmaxSlot", "recTeraSlot", "recZSlot",
                   "oppPrimaryMegaIdx", "oppPrimaryDmaxIdx", "oppPrimaryTeraIdx")
    all_none_s = all(r26_s["gimmickPlan"][k] == 255 for k in none_fields)
    all_none_c = all(r26_c["gimmickPlan"][k] == 255 for k in none_fields)
    check(
        "26. allowedGimmickMask=0x01 disables all self & opponent gimmick plans",
        all_none_s and all_none_c,
        f"serena_gp={r26_s['gimmickPlan']} claude_gp={r26_c['gimmickPlan']}",
    )

    # 26b. GIMMICKS 05 (EXPLICIT | ULTRA_BURST, Z_MOVE banned): ordinary Z-Crystal gets zero
    #      multiplier/slot while Ultra Necrozma keeps Ultra Burst active.
    self_z_only = [
        ("SPECIES_DRAGONITE", "ITEM_FIGHTINIUM_Z", "ABILITY_MULTISCALE",
         ["MOVE_CLOSE_COMBAT", "MOVE_EXTREME_SPEED", "MOVE_OUTRAGE", "MOVE_PROTECT"], (167, 204, 115, 108, 120, 132)),
    ]
    self_ultra_only = [
        ("SPECIES_NECROZMA_DUSK_MANE", "ITEM_ULTRANECROZIUM_Z", "ABILITY_PRISM_ARMOR",
         ["MOVE_PHOTON_GEYSER", "MOVE_SUNSTEEL_STRIKE", "MOVE_EARTHQUAKE", "MOVE_PROTECT"], (173, 209, 147, 119, 129, 141)),
    ]
    opp_ultra_fav = [
        ("SPECIES_TOXAPEX", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_MACHAMP", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r26b_z_05 = run_scenario(cli_bin, assets_dir, env, fmt="singles", pick=1, self_mons=self_z_only, opp_mons=opp_standard[:2], gimmicks=0x05)
    r26b_z_01 = run_scenario(cli_bin, assets_dir, env, fmt="singles", pick=1, self_mons=self_z_only, opp_mons=opp_standard[:2], gimmicks=0x01)
    r26b_z_09 = run_scenario(cli_bin, assets_dir, env, fmt="singles", pick=1, self_mons=self_z_only, opp_mons=opp_standard[:2], gimmicks=0x09)
    r26b_u_05 = run_scenario(cli_bin, assets_dir, env, fmt="singles", pick=1, self_mons=self_ultra_only, opp_mons=opp_ultra_fav, gimmicks=0x05)
    r26b_u_01 = run_scenario(cli_bin, assets_dir, env, fmt="singles", pick=1, self_mons=self_ultra_only, opp_mons=opp_ultra_fav, gimmicks=0x01)
    check(
        "26b. GIMMICKS=0x05 disables ordinary Z-Crystal while keeping Ultra Burst active",
        r26b_z_05["gimmickPlan"]["recZSlot"] == 255
        and r26b_z_05["topSelfPlans"][0]["final"] == r26b_z_01["topSelfPlans"][0]["final"]
        and r26b_z_09["gimmickPlan"]["recZSlot"] == 0
        and r26b_z_09["topSelfPlans"][0]["final"] > r26b_z_01["topSelfPlans"][0]["final"]
        and r26b_u_05["gimmickPlan"]["recZSlot"] == 0
        and r26b_u_05["topSelfPlans"][0]["final"] > r26b_u_01["topSelfPlans"][0]["final"],
        f"z05={r26b_z_05['topSelfPlans'][0]['final']}/slot={r26b_z_05['gimmickPlan']['recZSlot']} "
        f"z01={r26b_z_01['topSelfPlans'][0]['final']} "
        f"z09={r26b_z_09['topSelfPlans'][0]['final']}/slot={r26b_z_09['gimmickPlan']['recZSlot']} "
        f"u05={r26b_u_05['topSelfPlans'][0]['final']}/slot={r26b_u_05['gimmickPlan']['recZSlot']} "
        f"u01={r26b_u_01['topSelfPlans'][0]['final']}",
    )

    # -----------------------------------------------------------------------
    # 27. High-power dual-lead tempo: Calyrex-Shadow + Zacian-Crowned lead vs slower non-TR team
    # -----------------------------------------------------------------------
    self_dual_carry = [
        ("SPECIES_CALYREX_SHADOW", "ITEM_FOCUS_SASH", "ABILITY_AS_ONE_SHADOW_RIDER",
         ["MOVE_ASTRAL_BARRAGE", "MOVE_PSYSHOCK", "MOVE_DAZZLING_GLEAM", "MOVE_PROTECT"], (176, 94, 100, 217, 120, 222)),
        ("SPECIES_ZACIAN_CROWNED", "ITEM_RUSTED_SWORD", "ABILITY_INTREPID_SWORD",
         ["MOVE_BEHEMOTH_BLADE", "MOVE_PLAY_ROUGH", "MOVE_SACRED_SWORD", "MOVE_PROTECT"], (168, 202, 135, 90, 135, 220)),
        ("SPECIES_TORNADUS", "ITEM_COVERT_CLOAK", "ABILITY_PRANKSTER",
         ["MOVE_TAILWIND", "MOVE_BLEAKWIND_STORM", "MOVE_TAUNT", "MOVE_PROTECT"], (186, 121, 90, 145, 100, 179)),
        ("SPECIES_INCINEROAR", "ITEM_SITRUS_BERRY", "ABILITY_INTIMIDATE",
         ["MOVE_FAKE_OUT", "MOVE_FLARE_BLITZ", "MOVE_KNOCK_OFF", "MOVE_PARTING_SHOT"], (202, 136, 122, 90, 134, 80)),
        ("SPECIES_RILLABOOM", "ITEM_ASSAULT_VEST", "ABILITY_GRASSY_SURGE",
         ["MOVE_FAKE_OUT", "MOVE_WOOD_HAMMER", "MOVE_GRASSY_GLIDE", "MOVE_U_TURN"], (207, 194, 110, 72, 91, 105)),
        ("SPECIES_URSHIFU_RAPID_STRIKE", "ITEM_CHOICE_SCARF", "ABILITY_UNSEEN_FIST",
         ["MOVE_SURGING_STRIKES", "MOVE_CLOSE_COMBAT", "MOVE_U_TURN", "MOVE_AQUA_JET"], (176, 200, 120, 74, 80, 149)),
    ]
    opp_slow_non_tr = [
        ("SPECIES_GASTRODON", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_RILLABOOM", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_FLORGES", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_MUDSDALE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_TOGEKISS", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_ARCANINE", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r27 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_dual_carry, opp_mons=opp_slow_non_tr, gimmicks=0x3F,
    )
    check(
        "27. High-power dual lead tempo leads Calyrex-Shadow + Zacian-Crowned",
        set(r27["outIndices"][:2]) == {0, 1},
        f"pick={format_names(r27['outIndices'], self_dual_carry)} top3={r27['topSelfPlans'][:3]}",
    )

    # -----------------------------------------------------------------------
    # 28. G-Max legality & Mega/Z-Crystal mutual exclusion with Dynamax
    # -----------------------------------------------------------------------
    self_gmax_blocked = [
        ("SPECIES_LAPRAS", "ITEM_LIGHT_CLAY", "ABILITY_SHELL_ARMOR",
         ["MOVE_FREEZE_DRY", "MOVE_HYDRO_PUMP", "MOVE_THUNDER", "MOVE_PROTECT"], (237, 94, 100, 137, 115, 80)),
    ]
    r28_blocked = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_gmax_blocked, opp_mons=opp_standard[:2], gimmicks=0x3F,
        self_gflags=[0x01],
    )
    self_gmax_mega = [
        ("SPECIES_CHARIZARD", "ITEM_CHARIZARDITE_Y", "ABILITY_BLAZE",
         ["MOVE_FLAMETHROWER", "MOVE_SOLAR_BEAM", "MOVE_AIR_SLASH", "MOVE_PROTECT"], (153, 93, 98, 177, 105, 167)),
    ]
    r28_mega = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_gmax_mega, opp_mons=opp_standard[:2], gimmicks=0x3F,
        self_gflags=[0x03],
    )
    self_z_dmax = [
        ("SPECIES_CHARIZARD", "ITEM_FIRIUM_Z", "ABILITY_BLAZE",
         ["MOVE_FLAMETHROWER", "MOVE_SOLAR_BEAM", "MOVE_AIR_SLASH", "MOVE_PROTECT"], (153, 93, 98, 177, 105, 167)),
    ]
    r28_z = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_z_dmax, opp_mons=opp_standard[:2], gimmicks=0x3F,
        self_gflags=[0x03],
    )
    check(
        "28. G-Max blocked without CAN_DYNAMAX, Mega/Z-Crystal mutually exclude recDmaxSlot",
        r28_blocked["gimmickPlan"]["recDmaxSlot"] == 255
        and r28_mega["gimmickPlan"]["recMegaSlot"] == 0
        and r28_mega["gimmickPlan"]["recDmaxSlot"] == 255
        and r28_z["gimmickPlan"]["recZSlot"] == 0
        and r28_z["gimmickPlan"]["recDmaxSlot"] == 255,
        f"blocked={r28_blocked['gimmickPlan']} mega={r28_mega['gimmickPlan']} z={r28_z['gimmickPlan']}",
    )

    # -----------------------------------------------------------------------
    # 29. G-Max Aurora Veil (Light Clay) leads Turn 1 when Dynamax allowed,
    #     and drops out of lead when Dynamax is disallowed by allowedGimmickMask
    # -----------------------------------------------------------------------
    self_gmax_veil = [
        ("SPECIES_LUCARIO", "ITEM_LUCARIONITE", "ABILITY_INNER_FOCUS",
         ["MOVE_CLOSE_COMBAT", "MOVE_METEOR_MASH", "MOVE_BULLET_PUNCH", "MOVE_PROTECT"], (146, 162, 90, 121, 90, 156)),
        ("SPECIES_LAPRAS", "ITEM_LIGHT_CLAY", "ABILITY_WATER_ABSORB",
         ["MOVE_FREEZE_DRY", "MOVE_HYDRO_PUMP", "MOVE_THUNDER", "MOVE_PROTECT"], (237, 94, 100, 150, 115, 80)),
        ("SPECIES_ZACIAN_CROWNED", "ITEM_RUSTED_SWORD", "ABILITY_INTREPID_SWORD",
         ["MOVE_BEHEMOTH_BLADE", "MOVE_PLAY_ROUGH", "MOVE_SACRED_SWORD", "MOVE_PROTECT"], (167, 202, 135, 90, 135, 220)),
        ("SPECIES_MIRAIDON", "ITEM_CHOICE_SPECS", "ABILITY_HADRON_ENGINE",
         ["MOVE_ELECTRO_DRIFT", "MOVE_DRACO_METEOR", "MOVE_DAZZLING_GLEAM", "MOVE_VOLT_SWITCH"], (175, 94, 120, 187, 135, 205)),
        ("SPECIES_RILLABOOM", "ITEM_ASSAULT_VEST", "ABILITY_GRASSY_SURGE",
         ["MOVE_FAKE_OUT", "MOVE_GRASSY_GLIDE", "MOVE_WOOD_HAMMER", "MOVE_HIGH_HORSEPOWER"], (207, 194, 110, 72, 90, 105)),
        ("SPECIES_INCINEROAR", "ITEM_SITRUS_BERRY", "ABILITY_INTIMIDATE",
         ["MOVE_FAKE_OUT", "MOVE_FLARE_BLITZ", "MOVE_KNOCK_OFF", "MOVE_PARTING_SHOT"], (202, 136, 110, 90, 156, 80)),
    ]
    gflags_veil = [0x02, 0x03, 0x02, 0x02, 0x02, 0x02]
    r29_dbl_on = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_gmax_veil, opp_mons=opp_standard, gimmicks=0x3F,
        self_gflags=gflags_veil,
    )
    r29_sgl_on = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=3,
        self_mons=self_gmax_veil, opp_mons=opp_standard, gimmicks=0x3F,
        self_gflags=gflags_veil,
    )
    r29_dbl_off = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_gmax_veil, opp_mons=opp_standard, gimmicks=0x23,
        self_gflags=gflags_veil,
    )
    check(
        "29. G-Max Aurora Veil leads Turn 1 in Doubles & Singles when DMax allowed, not when disallowed",
        1 in r29_dbl_on["outIndices"][:2]
        and r29_sgl_on["outIndices"][0] == 1
        and 1 not in r29_dbl_off["outIndices"][:2],
        f"dbl_on={format_names(r29_dbl_on['outIndices'], self_gmax_veil)} "
        f"sgl_on={format_names(r29_sgl_on['outIndices'], self_gmax_veil)} "
        f"dbl_off={format_names(r29_dbl_off['outIndices'], self_gmax_veil)}",
    )

    # -----------------------------------------------------------------------
    # 30. Balance Mode (0x0F): buffed minor species, abilities & synergy
    # -----------------------------------------------------------------------
    opp_bal_buff = [
        ("SPECIES_CHERRIM_OVERCAST", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_VENUSAUR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_CALYREX", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_GOGOAT", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_LEDIAN", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_MINUN", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r30_van = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_bal_buff, no_overrides=True, balance_mask=0x00,
    )
    r30_bal = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_bal_buff, no_overrides=True, balance_mask=0x0F,
    )
    check(
        "30. Balance Mode 0x0F boosts Ledian, sets Drought/GrassySurge/Prankster, detects Weather+Terrain",
        r30_bal["oppPrimaryAbility"][0] == env["ABILITY_DROUGHT"]
        and r30_van["oppPrimaryAbility"][0] != env["ABILITY_DROUGHT"]
        and r30_bal["oppPrimaryAbility"][2] == env["ABILITY_GRASSY_SURGE"]
        and r30_van["oppPrimaryAbility"][2] != env["ABILITY_GRASSY_SURGE"]
        and r30_bal["oppPrimaryAbility"][5] == env["ABILITY_PRANKSTER"]
        and r30_van["oppPrimaryAbility"][5] != env["ABILITY_PRANKSTER"]
        and "Weather" not in r30_van["detectedOppCombo"]
        and "Weather" in r30_bal["detectedOppCombo"]
        and "Terrain" not in r30_van["detectedOppCombo"]
        and "Terrain" in r30_bal["detectedOppCombo"]
        and r30_bal["oppContextThreat"][4] > r30_van["oppContextThreat"][4] + 15,
        f"cherrim_ab={r30_van['oppPrimaryAbility'][0]}->{r30_bal['oppPrimaryAbility'][0]} "
        f"calyrex_ab={r30_van['oppPrimaryAbility'][2]}->{r30_bal['oppPrimaryAbility'][2]} "
        f"minun_ab={r30_van['oppPrimaryAbility'][5]}->{r30_bal['oppPrimaryAbility'][5]} "
        f"oppCombo={r30_van['detectedOppCombo']}->{r30_bal['detectedOppCombo']} "
        f"ledian_threat={r30_van['oppContextThreat'][4]}->{r30_bal['oppContextThreat'][4]}",
    )

    # -----------------------------------------------------------------------
    # 31. Balance Mode (0x0F): nerfed Paradox threat drops cleanly
    # -----------------------------------------------------------------------
    opp_bal_nerf = [
        ("SPECIES_FLUTTER_MANE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_DRAGONITE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_INCINEROAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_RILLABOOM", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r31_van = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_bal_nerf, no_overrides=True, balance_mask=0x00,
    )
    r31_bal = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_bal_nerf, no_overrides=True, balance_mask=0x0F,
    )
    check(
        "31. Balance Mode 0x0F lowers Flutter Mane oppContextThreat",
        r31_bal["oppContextThreat"][0] < r31_van["oppContextThreat"][0],
        f"flutter_threat={r31_van['oppContextThreat'][0]}->{r31_bal['oppContextThreat'][0]}",
    )

    # -----------------------------------------------------------------------
    # 32. Balance Mode (0x08): move overrides (Rock Smash +1 prio/60 BP, Cut Grass/70 BP)
    # -----------------------------------------------------------------------
    self_rock_smash = [
        ("SPECIES_MACHAMP", "ITEM_LEFTOVERS", "ABILITY_NO_GUARD",
         ["MOVE_ROCK_SMASH", "MOVE_PROTECT", "MOVE_PROTECT", "MOVE_PROTECT"], (197, 165, 100, 76, 105, 75)),
    ]
    opp_fast_rock = [
        ("SPECIES_TYRANITAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_JOLTEON", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r32a_van = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_rock_smash, opp_mons=opp_fast_rock, no_overrides=True, balance_mask=0x00,
    )
    r32a_bal = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_rock_smash, opp_mons=opp_fast_rock, no_overrides=True, balance_mask=0x08,
    )
    self_cut = [
        ("SPECIES_SCEPTILE", "ITEM_LEFTOVERS", "ABILITY_OVERGROW",
         ["MOVE_CUT", "MOVE_PROTECT", "MOVE_PROTECT", "MOVE_PROTECT"], (145, 105, 85, 125, 105, 140)),
    ]
    opp_water_ground = [
        ("SPECIES_SWAMPERT", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r32b_van = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_cut, opp_mons=opp_water_ground, no_overrides=True, balance_mask=0x00,
    )
    r32b_bal = run_scenario(
        cli_bin, assets_dir, env, fmt="singles", pick=1,
        self_mons=self_cut, opp_mons=opp_water_ground, no_overrides=True, balance_mask=0x08,
    )
    check(
        "32. Balance Mode 0x08 applies Rock Smash (+1 prio/60 BP) & Cut (Grass/70 BP) overrides",
        r32a_bal["topSelfPlans"][0]["lead"] > r32a_van["topSelfPlans"][0]["lead"]
        and r32a_bal["topSelfPlans"][0]["final"] > r32a_van["topSelfPlans"][0]["final"]
        and r32b_bal["topSelfPlans"][0]["offense"] > r32b_van["topSelfPlans"][0]["offense"]
        and r32b_bal["topSelfPlans"][0]["lead"] > r32b_van["topSelfPlans"][0]["lead"],
        f"rock_smash_lead={r32a_van['topSelfPlans'][0]['lead']}->{r32a_bal['topSelfPlans'][0]['lead']} "
        f"final={r32a_van['topSelfPlans'][0]['final']}->{r32a_bal['topSelfPlans'][0]['final']} "
        f"cut_off={r32b_van['topSelfPlans'][0]['offense']}->{r32b_bal['topSelfPlans'][0]['offense']} "
        f"cut_lead={r32b_van['topSelfPlans'][0]['lead']}->{r32b_bal['topSelfPlans'][0]['lead']}",
    )

    # -----------------------------------------------------------------------
    # 33. Balance Mode bit isolation: 0x01 (STATS_TYPES only) vs 0x02 (ABILITIES only)
    # -----------------------------------------------------------------------
    opp_iso_ab = [
        ("SPECIES_CHERRIM_OVERCAST", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_CALYREX", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_DRAGONITE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_INCINEROAR", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    opp_iso_st = [
        ("SPECIES_IRON_BUNDLE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_DRAGONITE", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_INCINEROAR", "TYPE_NONE", "TYPE_NONE", 0),
        ("SPECIES_RILLABOOM", "TYPE_NONE", "TYPE_NONE", 0),
    ]
    r33_ab0 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_iso_ab, no_overrides=True, balance_mask=0x00,
    )
    r33_ab1 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_iso_ab, no_overrides=True, balance_mask=0x01,
    )
    r33_ab2 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_iso_ab, no_overrides=True, balance_mask=0x02,
    )
    r33_st0 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_iso_st, no_overrides=True, balance_mask=0x00,
    )
    r33_st1 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_iso_st, no_overrides=True, balance_mask=0x01,
    )
    r33_st2 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_iso_st, no_overrides=True, balance_mask=0x02,
    )
    r33_st3 = run_scenario(
        cli_bin, assets_dir, env, fmt="doubles", pick=4,
        self_mons=self_elterra, opp_mons=opp_iso_st, no_overrides=True, balance_mask=0x03,
    )
    check(
        "33. Balance mask bit isolation (0x01 stats/types only vs 0x02 abilities only vs 0x03 both)",
        r33_st1["oppContextThreat"][0] < r33_st0["oppContextThreat"][0]
        and r33_st2["oppContextThreat"][0] == r33_st0["oppContextThreat"][0]
        and r33_st3["oppContextThreat"][0] == r33_st1["oppContextThreat"][0]
        and r33_ab1["oppPrimaryAbility"][0] == r33_ab0["oppPrimaryAbility"][0]
        and r33_ab1["oppPrimaryAbility"][1] == r33_ab0["oppPrimaryAbility"][1]
        and r33_ab2["oppPrimaryAbility"][0] == env["ABILITY_DROUGHT"]
        and r33_ab2["oppPrimaryAbility"][1] == env["ABILITY_GRASSY_SURGE"],
        f"bundle(0/1/2/3)={r33_st0['oppContextThreat'][0]}/{r33_st1['oppContextThreat'][0]}/{r33_st2['oppContextThreat'][0]}/{r33_st3['oppContextThreat'][0]} "
        f"cherrim_ab(0/1/2)={r33_ab0['oppPrimaryAbility'][0]}/{r33_ab1['oppPrimaryAbility'][0]}/{r33_ab2['oppPrimaryAbility'][0]} "
        f"calyrex_ab(0/1/2)={r33_ab0['oppPrimaryAbility'][1]}/{r33_ab1['oppPrimaryAbility'][1]}/{r33_ab2['oppPrimaryAbility'][1]}",
    )

    # -----------------------------------------------------------------------
    # 34. Graceful optional loading when balance_*.tsv files are absent
    # -----------------------------------------------------------------------
    with tempfile.TemporaryDirectory() as tmp_dir:
        tmp_assets = Path(tmp_dir) / "assets"
        tmp_assets.mkdir()
        skip_names = {"balance_species.tsv", "balance_items.tsv", "balance_moves.tsv", "bonus_moves.tsv"}
        for fpath in assets_dir.glob("*.tsv"):
            if fpath.name not in skip_names:
                shutil.copy2(fpath, tmp_assets / fpath.name)
        r34_van = run_scenario(
            cli_bin, tmp_assets, env, fmt="doubles", pick=4,
            self_mons=self_elterra, opp_mons=opp_bal_buff, no_overrides=True, balance_mask=0x00,
        )
        r34_bal = run_scenario(
            cli_bin, tmp_assets, env, fmt="doubles", pick=4,
            self_mons=self_elterra, opp_mons=opp_bal_buff, no_overrides=True, balance_mask=0x0F,
        )
    check(
        "34. Absent balance TSVs degrade gracefully to vanilla behavior",
        r34_van["ok"]
        and r34_bal["ok"]
        and r34_bal["outIndices"] == r34_van["outIndices"]
        and r34_bal["oppContextThreat"] == r34_van["oppContextThreat"]
        and r34_bal["oppPrimaryAbility"] == r34_van["oppPrimaryAbility"],
        f"van_threat={r34_van['oppContextThreat']} bal_threat={r34_bal['oppContextThreat']}",
    )

    print(f"\nSUMMARY: {passed} PASSED, {failed} FAILED")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
