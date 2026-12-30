#!/usr/bin/env python3
"""Generate Poketopia host-side AI team-selection metadata TSVs from ROM sources.

This generator extracts exact compiled enum IDs, species stats/types/abilities,
move properties, item battle roles, and all-generation learnsets directly from
an emerald-poketopia checkout. It produces compact TSV tables under --out-dir
so the host C selection engine (poketopia_ai_select.c) never hardcodes volatile
upstream enum IDs and covers every species (including obscure/minor Pokemon)
automatically while allowing optional competitive meta overrides.

Outputs under --out-dir:
  moves_ai_meta.tsv      <id>\t<type>\t<cat>\t<power>\t<acc>\t<prio>\t<target>\t<mflags_hex>
  abilities_ai_meta.tsv  <id>\t<aflags_hex>\t<immune_type>
  items_ai_meta.tsv      <id>\t<iflags_hex>
  species_battle_meta.tsv
                         <id>\t<t1>\t<t2>\t<hp>\t<atk>\t<def>\t<spa>\t<spd>\t<spe>\t
                         <ab0>\t<ab1>\t<ab2>\t<can_evo>\t<rflags_hex>\t<item_aff_hex>\t
                         <12 comma-separated 0..100 role scores>
  meta_overrides.tsv     Resolved species/pair/tera/ability overrides (optional layer)
  forms_gimmick_meta.tsv Auto-extracted Mega/Primal/Ultra/Gigantamax & G-Max move classes
  weights_config.tsv     Scoring weights for minimax + expected-value selection
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
from pathlib import Path

# ---------------------------------------------------------------------------
# Bitmask constants — MUST stay bit-exact with poketopia_ai_select.h
# ---------------------------------------------------------------------------

# Move flags (uint64_t)
MFLAG_BEAT_UP            = 1 << 0
MFLAG_MULTI_HIT          = 1 << 1
MFLAG_ALWAYS_CRIT        = 1 << 2
MFLAG_LOW_POW_WP_TRIGGER = 1 << 3
MFLAG_SIMPLE_BEAM        = 1 << 4
MFLAG_ABILITY_SWAP       = 1 << 5
MFLAG_TRICK_ROOM         = 1 << 6
MFLAG_TAILWIND           = 1 << 7
MFLAG_SPEED_DROP         = 1 << 8
MFLAG_REDIRECT           = 1 << 9
MFLAG_FAKE_OUT           = 1 << 10
MFLAG_PRIORITY_ATK       = 1 << 11
MFLAG_TAUNT_DISRUPT      = 1 << 12
MFLAG_WIDE_GUARD         = 1 << 13
MFLAG_QUICK_GUARD        = 1 << 14
MFLAG_PROTECT            = 1 << 15
MFLAG_SETUP_ATK          = 1 << 16
MFLAG_SETUP_SPA          = 1 << 17
MFLAG_SETUP_BULK         = 1 << 18
MFLAG_SCREENS            = 1 << 19
MFLAG_WEATHER_SUN        = 1 << 20
MFLAG_WEATHER_RAIN       = 1 << 21
MFLAG_WEATHER_SAND       = 1 << 22
MFLAG_WEATHER_SNOW       = 1 << 23
MFLAG_TERRAIN_ELECTRIC   = 1 << 24
MFLAG_TERRAIN_GRASSY     = 1 << 25
MFLAG_TERRAIN_PSYCHIC    = 1 << 26
MFLAG_TERRAIN_MISTY      = 1 << 27
MFLAG_PIVOT              = 1 << 28
MFLAG_PERISH_SONG        = 1 << 29
MFLAG_TRAP               = 1 << 30
MFLAG_SLEEP              = 1 << 31
MFLAG_BURN               = 1 << 32
MFLAG_HAZARD             = 1 << 33
MFLAG_RECOVERY           = 1 << 34
MFLAG_SPREAD_ATK         = 1 << 35
MFLAG_ALLY_BOOST         = 1 << 36
MFLAG_HAZE_PHAZE         = 1 << 37
MFLAG_RAGE_FIST          = 1 << 38
MFLAG_EXPANDING_FORCE    = 1 << 39
MFLAG_HITS_ALLY          = 1 << 40
MFLAG_STORED_POWER       = 1 << 41
MFLAG_BODY_PRESS         = 1 << 42
MFLAG_FOUL_PLAY          = 1 << 43
MFLAG_CONTACT            = 1 << 44
MFLAG_SOUND              = 1 << 45

# Move target categories (uint8_t)
MTARGET_SINGLE_FOE    = 0
MTARGET_ALL_FOES      = 1
MTARGET_FOES_AND_ALLY = 2
MTARGET_ALLY_OR_SELF  = 3
MTARGET_SELF          = 4
MTARGET_FIELD_OR_SIDE = 5
MTARGET_OTHER         = 6

# Ability flags (uint64_t)
AFLAG_INTIMIDATE          = 1 << 0
AFLAG_PRANKSTER           = 1 << 1
AFLAG_SUN_SETTER          = 1 << 2
AFLAG_RAIN_SETTER         = 1 << 3
AFLAG_SAND_SETTER         = 1 << 4
AFLAG_SNOW_SETTER         = 1 << 5
AFLAG_SUN_ABUSER          = 1 << 6
AFLAG_RAIN_ABUSER         = 1 << 7
AFLAG_SAND_ABUSER         = 1 << 8
AFLAG_SNOW_ABUSER         = 1 << 9
AFLAG_ETERR_SETTER        = 1 << 10
AFLAG_GTERR_SETTER        = 1 << 11
AFLAG_PTERR_SETTER        = 1 << 12
AFLAG_MTERR_SETTER        = 1 << 13
AFLAG_ETERR_ABUSER        = 1 << 14
AFLAG_GTERR_ABUSER        = 1 << 15
AFLAG_JUSTIFIED_LIKE      = 1 << 16
AFLAG_STEAM_ENGINE        = 1 << 17
AFLAG_ANGER_POINT         = 1 << 18
AFLAG_COMMANDER           = 1 << 19
AFLAG_NEGATIVE_ABILITY    = 1 << 20
AFLAG_NEUTRALIZING_GAS    = 1 << 21
AFLAG_HIGH_VALUE_SWAP     = 1 << 22
AFLAG_SIMPLE              = 1 << 23
AFLAG_TELEPATHY           = 1 << 24
AFLAG_ANTI_FLINCH         = 1 << 25
AFLAG_ANTI_TAUNT          = 1 << 26
AFLAG_PRIORITY_BLOCK      = 1 << 27
AFLAG_SHADOW_TRAP         = 1 << 28
AFLAG_GALE_WINGS          = 1 << 29
AFLAG_DEFENSIVE_TRAIT     = 1 << 30
AFLAG_OFFENSIVE_BOOST     = 1 << 31
AFLAG_SURVIVE_OHKO        = 1 << 32
AFLAG_UNSEEN_FIST         = 1 << 33
AFLAG_REDIRECT_ABILITY    = 1 << 34
AFLAG_CONTRARY            = 1 << 35
AFLAG_CLEAR_BODY_LIKE     = 1 << 36
AFLAG_DEFIANT_COMPETITIVE = 1 << 37
AFLAG_POWDER_IMMUNE       = 1 << 38
AFLAG_TYPE_IMMUNE         = 1 << 39
AFLAG_WEATHER_SPEED       = 1 << 40

# Item flags (uint32_t)
IFLAG_WEAKNESS_POLICY     = 1 << 0
IFLAG_CHOICE_SCARF        = 1 << 1
IFLAG_CHOICE_BAND         = 1 << 2
IFLAG_CHOICE_SPECS        = 1 << 3
IFLAG_FOCUS_SASH          = 1 << 4
IFLAG_ASSAULT_VEST        = 1 << 5
IFLAG_EVIOLITE            = 1 << 6
IFLAG_MENTAL_HERB         = 1 << 7
IFLAG_COVERT_CLOAK        = 1 << 8
IFLAG_CLEAR_AMULET        = 1 << 9
IFLAG_LIGHT_CLAY          = 1 << 10
IFLAG_POWER_HERB          = 1 << 11
IFLAG_LIFE_ORB            = 1 << 12
IFLAG_BOOSTER_ENERGY      = 1 << 13
IFLAG_TERRAIN_SEED        = 1 << 14
IFLAG_AIR_BALLOON         = 1 << 15
IFLAG_SAFETY_GOGGLES      = 1 << 16
IFLAG_SLOW_ITEM           = 1 << 17
IFLAG_MEGA_STONE          = 1 << 18
IFLAG_Z_CRYSTAL           = 1 << 19

# Species Role flags (uint64_t)
RFLAG_TR_SETTER           = 1 << 0
RFLAG_TW_SETTER           = 1 << 1
RFLAG_BEAT_UP_USER        = 1 << 2
RFLAG_JUSTIFIED_TARGET    = 1 << 3
RFLAG_CRIT_TRIGGER_USER   = 1 << 4
RFLAG_ANGER_POINT_TARGET  = 1 << 5
RFLAG_WP_TRIGGER_USER     = 1 << 6
RFLAG_WP_RECEIVER         = 1 << 7
RFLAG_SIMPLE_BEAM_USER    = 1 << 8
RFLAG_ABILITY_SWAP_USER   = 1 << 9
RFLAG_NEG_ABILITY_MON     = 1 << 10
RFLAG_NEUTRALIZING_GAS    = 1 << 11
RFLAG_SETUP_SWEEPER       = 1 << 12
RFLAG_REDIRECTOR          = 1 << 13
RFLAG_FAKE_OUT_USER       = 1 << 14
RFLAG_INTIMIDATE          = 1 << 15
RFLAG_SUN_SETTER          = 1 << 16
RFLAG_RAIN_SETTER         = 1 << 17
RFLAG_SAND_SETTER         = 1 << 18
RFLAG_SNOW_SETTER         = 1 << 19
RFLAG_SUN_ABUSER          = 1 << 20
RFLAG_RAIN_ABUSER         = 1 << 21
RFLAG_SAND_ABUSER         = 1 << 22
RFLAG_SNOW_ABUSER         = 1 << 23
RFLAG_ETERR_SETTER        = 1 << 24
RFLAG_GTERR_SETTER        = 1 << 25
RFLAG_PTERR_SETTER        = 1 << 26
RFLAG_MTERR_SETTER        = 1 << 27
RFLAG_TERRAIN_ABUSER      = 1 << 28
RFLAG_DONDOZO             = 1 << 29
RFLAG_TATSUGIRI           = 1 << 30
RFLAG_TAUNT_USER          = 1 << 31
RFLAG_WIDE_GUARD_USER     = 1 << 32
RFLAG_QUICK_GUARD_USER    = 1 << 33
RFLAG_SLEEP_USER          = 1 << 34
RFLAG_SCREENS_USER        = 1 << 35
RFLAG_PERISH_TRAPPER      = 1 << 36
RFLAG_PIVOT_USER          = 1 << 37
RFLAG_WALL_BULKY          = 1 << 38
RFLAG_HAZARD_USER         = 1 << 39
RFLAG_PRANKSTER           = 1 << 40
RFLAG_PRIORITY_USER       = 1 << 41
RFLAG_ANTI_FLINCH_TAUNT   = 1 << 42
RFLAG_PRIORITY_BLOCKER    = 1 << 43
RFLAG_DEFIANT_COMPETITIVE = 1 << 44
RFLAG_SPREAD_SWEEPER      = 1 << 45
RFLAG_TR_SWEEPER          = 1 << 46
RFLAG_HIGH_VALUE_SWAP     = 1 << 47
RFLAG_EXPANDING_FORCE     = 1 << 48
RFLAG_STORED_POWER_USER   = 1 << 49
RFLAG_ALLY_BOOST_USER     = 1 << 50
RFLAG_WEATHER_MOVE_SETTER = 1 << 51

# Form-change & G-Max constants — MUST match poketopia_ai_select.h
FORM_MEGA_ITEM         = 1
FORM_MEGA_MOVE         = 2
FORM_PRIMAL            = 3
FORM_ULTRA_BURST       = 4
FORM_FLAG_NO_ITEM_COST = 1 << 0

GMAX_AURORA_VEIL    = 1
GMAX_RESIDUAL_DOT   = 2
GMAX_PIERCE_PROTECT = 3
GMAX_TEAM_HEAL_BUFF = 4
GMAX_TRAP_STATUS    = 5
GMAX_HAZARD_FIELD   = 6
GMAX_OTHER          = 7

# Cap must match POKE_AI_MAX_FORM_ENTRIES in poketopia_ai_select.h.
MAX_FORM_ENTRIES = 256
MAX_PAIR_OVERRIDES = 128

FORM_CHANGE_KIND_MAP: dict[str, tuple[int, int]] = {
    "FORM_CHANGE_BATTLE_MEGA_EVOLUTION_ITEM": (FORM_MEGA_ITEM, 0),
    "FORM_CHANGE_BATTLE_MEGA_EVOLUTION_MOVE": (FORM_MEGA_MOVE, FORM_FLAG_NO_ITEM_COST),
    "FORM_CHANGE_BATTLE_PRIMAL_REVERSION": (FORM_PRIMAL, 0),
    "FORM_CHANGE_BATTLE_ULTRA_BURST": (FORM_ULTRA_BURST, 0),
}

GMAX_EFFECT_CLASS_MAP: dict[str, int] = {
    "MOVE_G_MAX_RESONANCE": GMAX_AURORA_VEIL,
    "MOVE_G_MAX_WILDFIRE": GMAX_RESIDUAL_DOT,
    "MOVE_G_MAX_VINE_LASH": GMAX_RESIDUAL_DOT,
    "MOVE_G_MAX_CANNONADE": GMAX_RESIDUAL_DOT,
    "MOVE_G_MAX_VOLCALITH": GMAX_RESIDUAL_DOT,
    "MOVE_G_MAX_ONE_BLOW": GMAX_PIERCE_PROTECT,
    "MOVE_G_MAX_RAPID_FLOW": GMAX_PIERCE_PROTECT,
    "MOVE_G_MAX_FINALE": GMAX_TEAM_HEAL_BUFF,
    "MOVE_G_MAX_CHI_STRIKE": GMAX_TEAM_HEAL_BUFF,
    "MOVE_G_MAX_REPLENISH": GMAX_TEAM_HEAL_BUFF,
    "MOVE_G_MAX_TERROR": GMAX_TRAP_STATUS,
    "MOVE_G_MAX_SNOOZE": GMAX_TRAP_STATUS,
    "MOVE_G_MAX_SMITE": GMAX_TRAP_STATUS,
    "MOVE_G_MAX_BEFUDDLE": GMAX_TRAP_STATUS,
    "MOVE_G_MAX_STUN_SHOCK": GMAX_TRAP_STATUS,
    "MOVE_G_MAX_CENTIFERNO": GMAX_TRAP_STATUS,
    "MOVE_G_MAX_SANDBLAST": GMAX_TRAP_STATUS,
    "MOVE_G_MAX_MALODOR": GMAX_TRAP_STATUS,
    "MOVE_G_MAX_CUDDLE": GMAX_TRAP_STATUS,
    "MOVE_G_MAX_FOE_TRAP": GMAX_TRAP_STATUS,
    "MOVE_G_MAX_STONESURGE": GMAX_HAZARD_FIELD,
    "MOVE_G_MAX_STEELSURGE": GMAX_HAZARD_FIELD,
    "MOVE_G_MAX_WIND_RAGE": GMAX_HAZARD_FIELD,
    "MOVE_G_MAX_GRAVITAS": GMAX_HAZARD_FIELD,
    "MOVE_G_MAX_FOAM_BURST": GMAX_HAZARD_FIELD,
    "MOVE_G_MAX_MELTDOWN": GMAX_HAZARD_FIELD,
}

# Punctuation/accent normalization matching emerald-poketopia gen_learnables.py.
KEY_NORMALIZATION_MAP: dict[str, str] = {
    "FLABÉBÉ": "FLABEBE",
    "FLABÃ©BÃ©": "FLABEBE",
    "MIME JR.": "MIME_JR",
    "MR. MIME": "MR_MIME",
    "MR. RIME": "MR_RIME",
    "PORYGON-Z": "PORYGON_Z",
}

# Exact Gen 6+ defensive type chart (attacker -> defender -> multiplier).
# Mirrors emerald-poketopia src/data/types_info.h for weakness counting.
TYPE_CHART_WEAKNESS: dict[str, list[str]] = {
    "TYPE_NORMAL":   ["TYPE_FIGHTING"],
    "TYPE_FIGHTING": ["TYPE_FLYING", "TYPE_PSYCHIC", "TYPE_FAIRY"],
    "TYPE_FLYING":   ["TYPE_ROCK", "TYPE_ELECTRIC", "TYPE_ICE"],
    "TYPE_POISON":   ["TYPE_GROUND", "TYPE_PSYCHIC"],
    "TYPE_GROUND":   ["TYPE_WATER", "TYPE_GRASS", "TYPE_ICE"],
    "TYPE_ROCK":     ["TYPE_FIGHTING", "TYPE_GROUND", "TYPE_STEEL", "TYPE_WATER", "TYPE_GRASS"],
    "TYPE_BUG":      ["TYPE_FLYING", "TYPE_ROCK", "TYPE_FIRE"],
    "TYPE_GHOST":    ["TYPE_GHOST", "TYPE_DARK"],
    "TYPE_STEEL":    ["TYPE_FIGHTING", "TYPE_GROUND", "TYPE_FIRE"],
    "TYPE_FIRE":     ["TYPE_GROUND", "TYPE_ROCK", "TYPE_WATER"],
    "TYPE_WATER":    ["TYPE_GRASS", "TYPE_ELECTRIC"],
    "TYPE_GRASS":    ["TYPE_FLYING", "TYPE_POISON", "TYPE_BUG", "TYPE_FIRE", "TYPE_ICE"],
    "TYPE_ELECTRIC": ["TYPE_GROUND"],
    "TYPE_PSYCHIC":  ["TYPE_BUG", "TYPE_GHOST", "TYPE_DARK"],
    "TYPE_ICE":      ["TYPE_FIGHTING", "TYPE_ROCK", "TYPE_STEEL", "TYPE_FIRE"],
    "TYPE_DRAGON":   ["TYPE_ICE", "TYPE_DRAGON", "TYPE_FAIRY"],
    "TYPE_DARK":     ["TYPE_FIGHTING", "TYPE_BUG", "TYPE_FAIRY"],
    "TYPE_FAIRY":    ["TYPE_POISON", "TYPE_STEEL"],
}

TYPE_CHART_RESIST: dict[str, list[str]] = {
    "TYPE_NORMAL":   [],
    "TYPE_FIGHTING": ["TYPE_ROCK", "TYPE_BUG", "TYPE_DARK"],
    "TYPE_FLYING":   ["TYPE_FIGHTING", "TYPE_BUG", "TYPE_GRASS"],
    "TYPE_POISON":   ["TYPE_FIGHTING", "TYPE_POISON", "TYPE_BUG", "TYPE_GRASS", "TYPE_FAIRY"],
    "TYPE_GROUND":   ["TYPE_POISON", "TYPE_ROCK"],
    "TYPE_ROCK":     ["TYPE_NORMAL", "TYPE_FLYING", "TYPE_POISON", "TYPE_FIRE"],
    "TYPE_BUG":      ["TYPE_FIGHTING", "TYPE_GROUND", "TYPE_GRASS"],
    "TYPE_GHOST":    ["TYPE_POISON", "TYPE_BUG"],
    "TYPE_STEEL":    ["TYPE_NORMAL", "TYPE_FLYING", "TYPE_ROCK", "TYPE_BUG", "TYPE_STEEL", "TYPE_GRASS", "TYPE_PSYCHIC", "TYPE_ICE", "TYPE_DRAGON", "TYPE_FAIRY"],
    "TYPE_FIRE":     ["TYPE_BUG", "TYPE_STEEL", "TYPE_FIRE", "TYPE_GRASS", "TYPE_ICE", "TYPE_FAIRY"],
    "TYPE_WATER":    ["TYPE_STEEL", "TYPE_FIRE", "TYPE_WATER", "TYPE_ICE"],
    "TYPE_GRASS":    ["TYPE_GROUND", "TYPE_WATER", "TYPE_GRASS", "TYPE_ELECTRIC"],
    "TYPE_ELECTRIC": ["TYPE_FLYING", "TYPE_STEEL", "TYPE_ELECTRIC"],
    "TYPE_PSYCHIC":  ["TYPE_FIGHTING", "TYPE_PSYCHIC"],
    "TYPE_ICE":      ["TYPE_ICE"],
    "TYPE_DRAGON":   ["TYPE_FIRE", "TYPE_WATER", "TYPE_GRASS", "TYPE_ELECTRIC"],
    "TYPE_DARK":     ["TYPE_GHOST", "TYPE_DARK"],
    "TYPE_FAIRY":    ["TYPE_FIGHTING", "TYPE_BUG", "TYPE_DARK"],
}

TYPE_CHART_IMMUNE: dict[str, list[str]] = {
    "TYPE_NORMAL": ["TYPE_GHOST"],
    "TYPE_FLYING": ["TYPE_GROUND"],
    "TYPE_GROUND": ["TYPE_ELECTRIC"],
    "TYPE_GHOST":  ["TYPE_NORMAL", "TYPE_FIGHTING"],
    "TYPE_STEEL":  ["TYPE_POISON"],
    "TYPE_DARK":   ["TYPE_PSYCHIC"],
    "TYPE_FAIRY":  ["TYPE_DRAGON"],
}

# Ability classification tables keyed by stable enum symbol names (resolved to IDs at generation time).
ABILITY_FLAG_SETS: list[tuple[int, set[str]]] = [
    (AFLAG_INTIMIDATE, {"ABILITY_INTIMIDATE"}),
    (AFLAG_PRANKSTER, {"ABILITY_PRANKSTER"}),
    (AFLAG_SUN_SETTER, {"ABILITY_DROUGHT", "ABILITY_ORICHALCUM_PULSE", "ABILITY_DESOLATE_LAND"}),
    (AFLAG_RAIN_SETTER, {"ABILITY_DRIZZLE", "ABILITY_PRIMORDIAL_SEA"}),
    (AFLAG_SAND_SETTER, {"ABILITY_SAND_STREAM", "ABILITY_SAND_SPIT"}),
    (AFLAG_SNOW_SETTER, {"ABILITY_SNOW_WARNING"}),
    (AFLAG_SUN_ABUSER, {
        "ABILITY_CHLOROPHYLL", "ABILITY_SOLAR_POWER", "ABILITY_PROTOSYNTHESIS",
        "ABILITY_FLOWER_GIFT", "ABILITY_LEAF_GUARD", "ABILITY_HARVEST",
        "ABILITY_CUSTOM_SOLAR_BLOOM",
    }),
    (AFLAG_RAIN_ABUSER, {"ABILITY_SWIFT_SWIM", "ABILITY_RAIN_DISH", "ABILITY_DRY_SKIN", "ABILITY_HYDRATION"}),
    (AFLAG_SAND_ABUSER, {"ABILITY_SAND_RUSH", "ABILITY_SAND_FORCE", "ABILITY_SAND_VEIL"}),
    (AFLAG_SNOW_ABUSER, {"ABILITY_SLUSH_RUSH", "ABILITY_ICE_BODY", "ABILITY_SNOW_CLOAK"}),
    (AFLAG_ETERR_SETTER, {"ABILITY_ELECTRIC_SURGE", "ABILITY_HADRON_ENGINE"}),
    (AFLAG_GTERR_SETTER, {"ABILITY_GRASSY_SURGE"}),
    (AFLAG_PTERR_SETTER, {"ABILITY_PSYCHIC_SURGE"}),
    (AFLAG_MTERR_SETTER, {"ABILITY_MISTY_SURGE"}),
    (AFLAG_ETERR_ABUSER, {"ABILITY_QUARK_DRIVE", "ABILITY_SURGE_SURFER"}),
    (AFLAG_GTERR_ABUSER, {"ABILITY_GRASS_PELT"}),
    (AFLAG_JUSTIFIED_LIKE, {
        "ABILITY_JUSTIFIED", "ABILITY_STAMINA", "ABILITY_RATTLED", "ABILITY_WEAK_ARMOR",
        "ABILITY_WATER_COMPACTION", "ABILITY_STEAM_ENGINE", "ABILITY_THERMAL_EXCHANGE",
    }),
    (AFLAG_STEAM_ENGINE, {"ABILITY_STEAM_ENGINE", "ABILITY_WATER_COMPACTION"}),
    (AFLAG_ANGER_POINT, {"ABILITY_ANGER_POINT"}),
    (AFLAG_COMMANDER, {"ABILITY_COMMANDER"}),
    (AFLAG_NEGATIVE_ABILITY, {"ABILITY_TRUANT", "ABILITY_SLOW_START", "ABILITY_DEFEATIST"}),
    (AFLAG_NEUTRALIZING_GAS, {"ABILITY_NEUTRALIZING_GAS"}),
    (AFLAG_HIGH_VALUE_SWAP, {
        "ABILITY_HUGE_POWER", "ABILITY_PURE_POWER", "ABILITY_WONDER_GUARD", "ABILITY_CONTRARY",
        "ABILITY_SIMPLE", "ABILITY_SPEED_BOOST", "ABILITY_MOODY", "ABILITY_MAGIC_BOUNCE",
        "ABILITY_PRANKSTER", "ABILITY_FRIEND_GUARD", "ABILITY_PARENTAL_BOND",
    }),
    (AFLAG_SIMPLE, {"ABILITY_SIMPLE"}),
    (AFLAG_TELEPATHY, {"ABILITY_TELEPATHY"}),
    (AFLAG_ANTI_FLINCH, {
        "ABILITY_INNER_FOCUS", "ABILITY_SHIELD_DUST", "ABILITY_STEADFAST",
        "ABILITY_CUSTOM_IRON_WILL",
    }),
    (AFLAG_ANTI_TAUNT, {"ABILITY_OBLIVIOUS", "ABILITY_AROMA_VEIL", "ABILITY_MAGIC_BOUNCE", "ABILITY_GOOD_AS_GOLD"}),
    (AFLAG_PRIORITY_BLOCK, {"ABILITY_QUEENLY_MAJESTY", "ABILITY_DAZZLING", "ABILITY_ARMOR_TAIL"}),
    (AFLAG_SHADOW_TRAP, {"ABILITY_SHADOW_TAG", "ABILITY_ARENA_TRAP"}),
    (AFLAG_GALE_WINGS, {"ABILITY_GALE_WINGS"}),
    (AFLAG_DEFENSIVE_TRAIT, {
        "ABILITY_UNAWARE", "ABILITY_MULTISCALE", "ABILITY_SHADOW_SHIELD", "ABILITY_FUR_COAT",
        "ABILITY_ICE_SCALES", "ABILITY_FRIEND_GUARD", "ABILITY_PURIFYING_SALT", "ABILITY_REGENERATOR",
        "ABILITY_VESSEL_OF_RUIN", "ABILITY_TABLETS_OF_RUIN", "ABILITY_FLUFFY", "ABILITY_FILTER",
        "ABILITY_SOLID_ROCK", "ABILITY_PRISM_ARMOR", "ABILITY_THICK_FAT", "ABILITY_MARVEL_SCALE",
        "ABILITY_DAUNTLESS_SHIELD", "ABILITY_TERA_SHELL", "ABILITY_MAGIC_GUARD", "ABILITY_POISON_HEAL",
        "ABILITY_STAMINA", "ABILITY_GOOD_AS_GOLD", "ABILITY_DELTA_STREAM", "ABILITY_DESOLATE_LAND",
        "ABILITY_PRIMORDIAL_SEA", "ABILITY_CUSTOM_TEMPEST_VEIL", "ABILITY_CUSTOM_LUNAR_GUARD",
        "ABILITY_CUSTOM_VENOM_CLOAK", "ABILITY_CUSTOM_MYSTIC_CHORUS",
    }),
    (AFLAG_OFFENSIVE_BOOST, {
        "ABILITY_HUGE_POWER", "ABILITY_PURE_POWER", "ABILITY_SWORD_OF_RUIN", "ABILITY_BEADS_OF_RUIN",
        "ABILITY_ADAPTABILITY", "ABILITY_TOUGH_CLAWS", "ABILITY_SHEER_FORCE", "ABILITY_TECHNICIAN",
        "ABILITY_PROTEAN", "ABILITY_LIBERO", "ABILITY_GUTS", "ABILITY_SHARPNESS",
        "ABILITY_SUPREME_OVERLORD", "ABILITY_PARENTAL_BOND", "ABILITY_GORILLA_TACTICS",
        "ABILITY_PIXILATE", "ABILITY_REFRIGERATE", "ABILITY_AERILATE", "ABILITY_GALVANIZE",
        "ABILITY_UNSEEN_FIST", "ABILITY_RECKLESS", "ABILITY_STRONG_JAW",
        "ABILITY_MEGA_LAUNCHER", "ABILITY_IRON_FIST", "ABILITY_TINTED_LENS", "ABILITY_SNIPER",
        "ABILITY_SOUL_HEART", "ABILITY_BEAST_BOOST", "ABILITY_MOXIE", "ABILITY_CHILLING_NEIGH",
        "ABILITY_GRIM_NEIGH", "ABILITY_AS_ONE_ICE_RIDER", "ABILITY_AS_ONE_SHADOW_RIDER",
        "ABILITY_WATER_BUBBLE", "ABILITY_STEELWORKER", "ABILITY_DRAGONS_MAW", "ABILITY_TRANSISTOR",
        "ABILITY_ROCKY_PAYLOAD", "ABILITY_HADRON_ENGINE", "ABILITY_ORICHALCUM_PULSE",
        "ABILITY_INTREPID_SWORD", "ABILITY_PROTOSYNTHESIS", "ABILITY_QUARK_DRIVE",
        "ABILITY_FAIRY_AURA", "ABILITY_DARK_AURA", "ABILITY_SOLAR_POWER", "ABILITY_SAND_FORCE",
        "ABILITY_PUNK_ROCK", "ABILITY_TOXIC_BOOST", "ABILITY_FLARE_BOOST",
        "ABILITY_CUSTOM_FROST_AURA", "ABILITY_CUSTOM_CHRONO_STEP",
        "ABILITY_CUSTOM_IRON_WILL", "ABILITY_CUSTOM_ARCANE_LENS",
        "ABILITY_CUSTOM_MYSTIC_CHORUS", "ABILITY_CUSTOM_FAST_EATER",
        "ABILITY_CUSTOM_LAST_SPARK",
    }),
    (AFLAG_SURVIVE_OHKO, {"ABILITY_STURDY", "ABILITY_DISGUISE", "ABILITY_ICE_FACE", "ABILITY_CUSTOM_LAST_SPARK"}),
    (AFLAG_UNSEEN_FIST, {"ABILITY_UNSEEN_FIST"}),
    (AFLAG_REDIRECT_ABILITY, {"ABILITY_LIGHTNING_ROD", "ABILITY_STORM_DRAIN"}),
    (AFLAG_CONTRARY, {"ABILITY_CONTRARY"}),
    (AFLAG_CLEAR_BODY_LIKE, {
        "ABILITY_CLEAR_BODY", "ABILITY_WHITE_SMOKE", "ABILITY_FULL_METAL_BODY",
        "ABILITY_HYPER_CUTTER", "ABILITY_DEFIANT", "ABILITY_COMPETITIVE",
        "ABILITY_CUSTOM_IRON_WILL",
    }),
    (AFLAG_DEFIANT_COMPETITIVE, {"ABILITY_DEFIANT", "ABILITY_COMPETITIVE"}),
    (AFLAG_POWDER_IMMUNE, {
        "ABILITY_OVERCOAT", "ABILITY_GOOD_AS_GOLD", "ABILITY_VITAL_SPIRIT",
        "ABILITY_INSOMNIA", "ABILITY_SWEET_VEIL", "ABILITY_PURIFYING_SALT",
    }),
    # Only true speed-doublers receive WEATHER_SPEED (never Sand Force / Solar Power / passive weather traits).
    (AFLAG_WEATHER_SPEED, {
        "ABILITY_SAND_RUSH", "ABILITY_SWIFT_SWIM", "ABILITY_SLUSH_RUSH",
        "ABILITY_CHLOROPHYLL", "ABILITY_SURGE_SURFER",
    }),
]

ABILITY_IMMUNE_TYPES: dict[str, str] = {
    "ABILITY_LEVITATE": "TYPE_GROUND",
    "ABILITY_EARTH_EATER": "TYPE_GROUND",
    "ABILITY_FLASH_FIRE": "TYPE_FIRE",
    "ABILITY_WELL_BAKED_BODY": "TYPE_FIRE",
    "ABILITY_WATER_ABSORB": "TYPE_WATER",
    "ABILITY_STORM_DRAIN": "TYPE_WATER",
    "ABILITY_DRY_SKIN": "TYPE_WATER",
    "ABILITY_VOLT_ABSORB": "TYPE_ELECTRIC",
    "ABILITY_LIGHTNING_ROD": "TYPE_ELECTRIC",
    "ABILITY_MOTOR_DRIVE": "TYPE_ELECTRIC",
    "ABILITY_SAP_SIPPER": "TYPE_GRASS",
    "ABILITY_CUSTOM_TEMPEST_VEIL": "TYPE_GROUND",
    "ABILITY_CUSTOM_VENOM_CLOAK": "TYPE_POISON",
}

ITEM_FLAG_MAP: dict[str, int] = {
    "ITEM_WEAKNESS_POLICY": IFLAG_WEAKNESS_POLICY,
    "ITEM_CHOICE_SCARF": IFLAG_CHOICE_SCARF,
    "ITEM_CHOICE_BAND": IFLAG_CHOICE_BAND,
    "ITEM_CHOICE_SPECS": IFLAG_CHOICE_SPECS,
    "ITEM_FOCUS_SASH": IFLAG_FOCUS_SASH,
    "ITEM_ASSAULT_VEST": IFLAG_ASSAULT_VEST,
    "ITEM_EVIOLITE": IFLAG_EVIOLITE,
    "ITEM_MENTAL_HERB": IFLAG_MENTAL_HERB,
    "ITEM_COVERT_CLOAK": IFLAG_COVERT_CLOAK,
    "ITEM_CLEAR_AMULET": IFLAG_CLEAR_AMULET,
    "ITEM_LIGHT_CLAY": IFLAG_LIGHT_CLAY,
    "ITEM_POWER_HERB": IFLAG_POWER_HERB,
    "ITEM_LIFE_ORB": IFLAG_LIFE_ORB,
    "ITEM_BOOSTER_ENERGY": IFLAG_BOOSTER_ENERGY,
    "ITEM_ELECTRIC_SEED": IFLAG_TERRAIN_SEED,
    "ITEM_GRASSY_SEED": IFLAG_TERRAIN_SEED,
    "ITEM_PSYCHIC_SEED": IFLAG_TERRAIN_SEED,
    "ITEM_MISTY_SEED": IFLAG_TERRAIN_SEED,
    "ITEM_AIR_BALLOON": IFLAG_AIR_BALLOON,
    "ITEM_SAFETY_GOGGLES": IFLAG_SAFETY_GOGGLES,
    "ITEM_ROOM_SERVICE": IFLAG_SLOW_ITEM,
    "ITEM_IRON_BALL": IFLAG_SLOW_ITEM,
}

# Explicit move symbol sets for nuanced competitive roles where effect alone is too coarse.
MOVES_STORED_POWER = {"MOVE_STORED_POWER", "MOVE_POWER_TRIP"}
MOVES_TRAP = {
    "MOVE_MEAN_LOOK", "MOVE_BLOCK", "MOVE_SPIDER_WEB", "MOVE_WHIRLPOOL",
    "MOVE_FIRE_SPIN", "MOVE_MAGMA_STORM", "MOVE_INFESTATION", "MOVE_SAND_TOMB",
    "MOVE_JAW_LOCK", "MOVE_ANCHOR_SHOT", "MOVE_SPIRIT_SHACKLE",
}
MOVES_ALLY_BOOST = {
    "MOVE_HELPING_HAND", "MOVE_COACHING", "MOVE_DECORATE", "MOVE_AFTER_YOU",
    "MOVE_ALLY_SWITCH", "MOVE_POLLEN_PUFF", "MOVE_FLORAL_HEALING", "MOVE_HEAL_PULSE",
    "MOVE_QUASH", "MOVE_INSTRUCT", "MOVE_LIFE_DEW", "MOVE_JUNGLE_HEALING",
}
MOVES_SPEED_DROP = {
    "MOVE_ICY_WIND", "MOVE_ELECTROWEB", "MOVE_BULLDOZE", "MOVE_ROCK_TOMB",
    "MOVE_STRING_SHOT", "MOVE_SCARY_FACE", "MOVE_THUNDER_WAVE", "MOVE_GLARE",
    "MOVE_STUN_SPORE", "MOVE_COTTON_SPORE", "MOVE_SNARL",
}
MOVES_LOW_POW_WP = {
    "MOVE_SHADOW_SNEAK", "MOVE_WATER_SHURIKEN", "MOVE_ICE_SHARD", "MOVE_VACUUM_WAVE",
    "MOVE_AQUA_JET", "MOVE_BULLET_PUNCH", "MOVE_MACH_PUNCH", "MOVE_QUICK_ATTACK",
    "MOVE_ACCELEROCK", "MOVE_BULLDOZE", "MOVE_SURF", "MOVE_DISCHARGE", "MOVE_BRUTAL_SWING",
    "MOVE_FLING", "MOVE_BRICK_BREAK", "MOVE_U_TURN", "MOVE_FLIP_TURN", "MOVE_FROST_BREATH",
    "MOVE_STORM_THROW", "MOVE_ICY_WIND", "MOVE_ELECTROWEB", "MOVE_LAVA_PLUME",
    "MOVE_PETAL_BLIZZARD", "MOVE_EARTHQUAKE", "MOVE_ROCK_SLIDE",
}
MOVES_HAZARD = {
    "MOVE_STEALTH_ROCK", "MOVE_SPIKES", "MOVE_TOXIC_SPIKES", "MOVE_STICKY_WEB",
    "MOVE_STONE_AXE", "MOVE_CEASELESS_EDGE",
}
MOVES_SETUP_ATK_EXTRA = {
    "MOVE_SWORDS_DANCE", "MOVE_DRAGON_DANCE", "MOVE_BULK_UP", "MOVE_BELLY_DRUM",
    "MOVE_SHELL_SMASH", "MOVE_SHIFT_GEAR", "MOVE_COIL", "MOVE_CURSE",
    "MOVE_HOWL", "MOVE_HONE_CLAWS", "MOVE_VICTORY_DANCE", "MOVE_FILLET_AWAY",
    "MOVE_CLANGOROUS_SOUL", "MOVE_NO_RETREAT", "MOVE_TIDY_UP",
}
MOVES_SETUP_SPA_EXTRA = {
    "MOVE_NASTY_PLOT", "MOVE_CALM_MIND", "MOVE_QUIVER_DANCE", "MOVE_GEOMANCY",
    "MOVE_TAIL_GLOW", "MOVE_SHELL_SMASH", "MOVE_TORCH_SONG", "MOVE_TAKE_HEART",
    "MOVE_CLANGOROUS_SOUL", "MOVE_NO_RETREAT", "MOVE_FILLET_AWAY",
}
MOVES_SETUP_BULK_EXTRA = {
    "MOVE_IRON_DEFENSE", "MOVE_COSMIC_POWER", "MOVE_COTTON_GUARD", "MOVE_AMNESIA",
    "MOVE_ACID_ARMOR", "MOVE_BARRIER", "MOVE_STOCKPILE", "MOVE_DEFEND_ORDER",
    "MOVE_MINIMIZE", "MOVE_SHELTER",
}


def find_cpp() -> str:
    """Locate a C preprocessor capable of expanding pokeemerald headers.

    Returns:
      Absolute path or executable name of arm-none-eabi-gcc / gcc.
    Raises:
      RuntimeError: If neither arm-none-eabi-gcc nor gcc is available.
    """
    candidates = [
        "/opt/devkitpro/devkitARM/bin/arm-none-eabi-gcc",
        "arm-none-eabi-gcc",
        "gcc",
    ]
    for cand in candidates:
        if os.path.isabs(cand) and os.path.isfile(cand):
            return cand
        found = shutil.which(cand)
        if found:
            return found
    raise RuntimeError("No C preprocessor (arm-none-eabi-gcc or gcc) found on PATH")


def run_cpp(cpp: str, emerald_root: Path, source_snippet: str, extra_defs: list[str] | None = None) -> str:
    """Preprocess C headers against emerald_root include directories.

    Args:
      cpp: Preprocessor binary path.
      emerald_root: Path to emerald-poketopia repository root.
      source_snippet: C snippet with #include directives.
      extra_defs: Optional extra -D macros.
    Returns:
      Expanded C source text.
    Raises:
      RuntimeError: If the preprocessor exits non-zero.
    """
    cmd = [
        cpp, "-E", "-P",
        "-DMODERN=1", "-DENGLISH=1", "-DLANGUAGE=1", "-DTRUE=1", "-DFALSE=0",
        f"-I{emerald_root / 'include'}",
        f"-I{emerald_root / 'src'}",
        f"-I{emerald_root / 'tools' / 'agbcc' / 'include'}",
    ]
    if extra_defs:
        cmd.extend(extra_defs)
    cmd.extend(["-x", "c", "-"])
    proc = subprocess.run(cmd, input=source_snippet, text=True, capture_output=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"Preprocessor failed:\n{proc.stderr[:2000]}")
    return proc.stdout


def eval_c_int(expr: str, env: dict[str, int]) -> int:
    """Evaluate a constant C integer expression using resolved enum symbols."""
    expr = expr.strip()
    expr = re.sub(r"\b(0x[0-9a-fA-F]+|\d+)[uUlL]+\b", r"\1", expr)

    def repl(m: re.Match[str]) -> str:
        tok = m.group(0)
        return str(env[tok]) if tok in env else tok

    expr = re.sub(r"\b[A-Za-z_][A-Za-z0-9_]*\b", repl, expr)
    return int(eval(expr, {"__builtins__": {}}, {}))


def eval_c_expr(expr: str, env: dict[str, int]) -> int:
    """Evaluate a constant C expression supporting ternary and boolean operators."""
    expr = expr.strip()
    while expr.startswith("(") and expr.endswith(")"):
        depth = 0
        balanced = True
        for i, ch in enumerate(expr):
            depth += (ch == "(") - (ch == ")")
            if depth == 0 and i != len(expr) - 1:
                balanced = False
                break
        if not balanced:
            break
        expr = expr[1:-1].strip()
    depth = 0
    for i, ch in enumerate(expr):
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        elif ch == "?" and depth == 0:
            inner = 0
            for j in range(i + 1, len(expr)):
                cj = expr[j]
                if cj == "(":
                    inner += 1
                elif cj == ")":
                    inner -= 1
                elif cj == "?" and inner == 0:
                    inner += 100
                elif cj == ":" and inner >= 100:
                    inner -= 100
                elif cj == ":" and inner == 0:
                    cond = eval_c_expr(expr[:i], env)
                    return eval_c_expr(expr[i + 1:j] if cond else expr[j + 1:], env)
    py = expr.replace("&&", " and ").replace("||", " or ")
    py = re.sub(r"!(?!=)", " not ", py)
    return eval_c_int(py, env)


def parse_enum_values(preprocessed: str, prefix: str) -> dict[str, int]:
    """Parse all enum declarations containing symbols starting with prefix."""
    values: dict[str, int] = {}
    for m in re.finditer(r"enum\b[^{};]*\{([^}]*)\}", preprocessed, re.DOTALL):
        body = m.group(1)
        if prefix not in body:
            continue
        cur = -1
        for raw_item in body.split(","):
            item = raw_item.strip()
            if not item:
                continue
            if "=" in item:
                name, expr = item.split("=", 1)
                name = name.strip()
                try:
                    cur = eval_c_int(expr, values)
                except Exception:
                    continue
            else:
                name = item
                cur += 1
            if re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", name):
                values[name] = cur
    return {k: v for k, v in values.items() if k.startswith(prefix)}


def extract_c_brace_body(text: str, brace_start: int) -> tuple[str, int] | None:
    """Return (inner_body, index_after_closing_brace) for a C '{ ... }' block.

    Respects double-quoted string literals and backslash escapes. Returns None
    if no matching closing brace is found before EOF.
    """
    n = len(text)
    if brace_start < 0 or brace_start >= n or text[brace_start] != "{":
        return None
    depth = 0
    i = brace_start
    in_str = False
    esc = False
    while i < n:
        ch = text[i]
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
        else:
            if ch == '"':
                in_str = True
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return text[brace_start + 1:i], i + 1
        i += 1
    return None


def extract_designated_entries(text: str, key_prefix: str) -> list[tuple[str, str]]:
    """Extract top-level [KEY_PREFIX...] = { ... } C designated initializer blocks."""
    results: list[tuple[str, str]] = []
    pat = re.compile(rf"\[\s*({re.escape(key_prefix)}[A-Z0-9_]+)\s*\]\s*=\s*\{{")
    pos = 0
    while True:
        m = pat.search(text, pos)
        if not m:
            break
        parsed = extract_c_brace_body(text, m.end() - 1)
        if parsed is None:
            break
        body, pos = parsed
        results.append((m.group(1), body))
    return results


def parse_gmax_move_table(battle_dynamax_path: Path) -> dict[str, tuple[str, str]]:
    """Parse sGMaxMoveTable from src/battle_dynamax.c into species -> (type, move).

    Raises:
      ValueError: If battle_dynamax.c or sGMaxMoveTable cannot be parsed.
    """
    if not battle_dynamax_path.is_file():
        raise ValueError(f"Missing {battle_dynamax_path} required for G-Max move extraction")
    text = battle_dynamax_path.read_text(encoding="utf-8")
    hm = re.search(r"static\s+const\s+struct\s+GMaxMove\s+sGMaxMoveTable\s*\[\s*\]\s*=\s*\{", text)
    if not hm:
        raise ValueError(f"Could not locate sGMaxMoveTable in {battle_dynamax_path}")
    parsed = extract_c_brace_body(text, hm.end() - 1)
    if parsed is None:
        raise ValueError(f"Unclosed sGMaxMoveTable initializer in {battle_dynamax_path}")
    body, _ = parsed
    table: dict[str, tuple[str, str]] = {}
    for em in re.finditer(
        r"\{\s*(SPECIES_[A-Z0-9_]+)\s*,\s*(TYPE_[A-Z0-9_]+)\s*,\s*(MOVE_[A-Z0-9_]+)\s*\}",
        body,
    ):
        sp_sym, type_sym, move_sym = em.group(1), em.group(2), em.group(3)
        table[sp_sym] = (type_sym, move_sym)
    if not table:
        raise ValueError(f"Parsed empty sGMaxMoveTable from {battle_dynamax_path}")
    return table


def extract_forms_gimmick_meta(
    cpp: str,
    emerald_root: Path,
    species_entries: list[tuple[str, str]],
    species_ids: dict[str, int],
    item_ids: dict[str, int],
    move_ids: dict[str, int],
    type_ids: dict[str, int],
    extra_defs: list[str],
) -> tuple[list[tuple[int, int, int, int, int]], list[tuple[int, int, int, int, int]]]:
    """Auto-extract Mega, Z-A Mega, Primal, Ultra Burst, and Gigantamax metadata.

    Preconditions:
      species_entries comes from preprocessed species_info.h so FORM_CHANGE_TABLE_PTR
      macros are already expanded to '.formChangeTable = s...FormChangeTable'.
    Returns:
      (form_rows, gmax_rows) sorted and deduplicated:
        form_rows: (baseId, kind, targetId, triggerId, extraFlags)
        gmax_rows: (baseId, gmaxId, gmaxMoveId, gmaxTypeId, effectClass)
    Raises:
      ValueError: On unresolved symbols, conflicting G-Max mappings, or FORM cap overflow.
    """
    # Map .formChangeTable symbols -> referencing SPECIES_* and mark gimmick target forms
    # so reverse/cross links (e.g. Mega <-> Mega-Z, G-Max -> Mega) are excluded cleanly.
    tbl_to_species: dict[str, list[str]] = {}
    gimmick_target_species: set[str] = set()
    for sp_sym, block in species_entries:
        if re.search(
            r"\.(?:isMegaEvolution|isPrimalReversion|isUltraBurst|isGigantamax)\s*=\s*(?:1|TRUE)\b",
            block,
        ):
            gimmick_target_species.add(sp_sym)
        fm = re.search(r"\.formChangeTable\s*=\s*([A-Za-z0-9_]+)", block)
        if fm:
            tbl_to_species.setdefault(fm.group(1), []).append(sp_sym)

    gmax_move_table = parse_gmax_move_table(emerald_root / "src" / "battle_dynamax.c")

    fct_pp = run_cpp(cpp, emerald_root, """
    #include "config/general.h"
    #include "config/pokemon.h"
    #include "config/battle.h"
    #include "config/item.h"
    #include "constants/global.h"
    #include "constants/pokemon.h"
    #include "constants/species.h"
    #include "constants/items.h"
    #include "constants/moves.h"
    #include "constants/form_change_types.h"
    #include "data/pokemon/form_change_tables.h"
    """, extra_defs=extra_defs)

    interesting_kinds = set(FORM_CHANGE_KIND_MAP) | {"FORM_CHANGE_BATTLE_GIGANTAMAX"}
    table_hits: dict[str, list[list[str]]] = {}
    hdr_pat = re.compile(r"\b(s[A-Za-z0-9_]+FormChangeTable)\s*\[\s*\]\s*=\s*\{")
    pos = 0
    while True:
        m = hdr_pat.search(fct_pp, pos)
        if not m:
            break
        parsed = extract_c_brace_body(fct_pp, m.end() - 1)
        if parsed is None:
            raise ValueError(f"Unclosed form change table {m.group(1)}")
        body, pos = parsed
        hits: list[list[str]] = []
        for em in re.finditer(r"\{([^{}]+)\}", body):
            toks = [t.strip() for t in em.group(1).split(",") if t.strip()]
            if toks and toks[0] in interesting_kinds:
                hits.append(toks)
                if len(toks) >= 2:
                    gimmick_target_species.add(toks[1])
        if hits:
            table_hits[m.group(1)] = hits

    # Resolve every base -> target transition excluding gimmick target forms as bases.
    form_set: set[tuple[int, int, int, int, int]] = set()
    gmax_by_base: dict[int, tuple[int, int, int, int]] = {}
    errors: list[str] = []

    for tbl_name, hits in sorted(table_hits.items()):
        base_list = tbl_to_species.get(tbl_name, [])
        for base_sym in base_list:
            if base_sym in gimmick_target_species:
                continue
            base_id = species_ids.get(base_sym)
            if base_id is None or base_id <= 0:
                errors.append(f"{tbl_name}: unknown base species {base_sym}")
                continue
            for toks in hits:
                kind_sym = toks[0]
                if len(toks) < 2:
                    errors.append(f"{tbl_name}: malformed entry {toks}")
                    continue
                target_sym = toks[1]
                target_id = species_ids.get(target_sym)
                if target_id is None or target_id <= 0:
                    errors.append(f"{tbl_name}: unknown target species {target_sym}")
                    continue
                if kind_sym == "FORM_CHANGE_BATTLE_GIGANTAMAX":
                    gm = gmax_move_table.get(target_sym)
                    if gm is None:
                        errors.append(f"{tbl_name}: missing sGMaxMoveTable entry for {target_sym}")
                        continue
                    type_sym, move_sym = gm
                    type_id = type_ids.get(type_sym)
                    move_id = move_ids.get(move_sym)
                    if type_id is None or type_id <= 0:
                        errors.append(f"{tbl_name}: unknown G-Max move type {type_sym} for {target_sym}")
                        continue
                    if move_id is None or move_id <= 0:
                        errors.append(f"{tbl_name}: unknown G-Max move {move_sym} for {target_sym}")
                        continue
                    eff_class = GMAX_EFFECT_CLASS_MAP.get(move_sym, GMAX_OTHER)
                    entry = (target_id, move_id, type_id, eff_class)
                    prev = gmax_by_base.get(base_id)
                    if prev is not None and prev != entry:
                        errors.append(f"{tbl_name}: conflicting G-Max for {base_sym} (id={base_id}): {prev} vs {entry}")
                        continue
                    gmax_by_base[base_id] = entry
                else:
                    if len(toks) < 3:
                        errors.append(f"{tbl_name}: missing trigger for {kind_sym} -> {target_sym}")
                        continue
                    kind_val, extra_flags = FORM_CHANGE_KIND_MAP[kind_sym]
                    trigger_sym = toks[2]
                    trigger_env = move_ids if kind_val == FORM_MEGA_MOVE else item_ids
                    trigger_id = trigger_env.get(trigger_sym)
                    if trigger_id is None or trigger_id <= 0:
                        errors.append(f"{tbl_name}: unknown trigger {trigger_sym} for {kind_sym} -> {target_sym}")
                        continue
                    form_set.add((base_id, kind_val, target_id, trigger_id, extra_flags))

    if len(form_set) > MAX_FORM_ENTRIES:
        errors.append(f"Extracted FORM count {len(form_set)} exceeds POKE_AI_MAX_FORM_ENTRIES ({MAX_FORM_ENTRIES})")
    if errors:
        raise ValueError("forms_gimmick_meta extraction failed:\n  " + "\n  ".join(errors))

    form_rows = sorted(form_set, key=lambda r: (r[0], r[1], r[2], r[3]))
    gmax_rows = [(bid, val[0], val[1], val[2], val[3]) for bid, val in sorted(gmax_by_base.items())]
    return form_rows, gmax_rows


def parse_species_aliases(species_h_path: Path) -> tuple[set[str], dict[str, str]]:
    """Parse canonical SPECIES_* identifiers and transitive aliases from species.h."""
    if not species_h_path.is_file():
        return set(), {}
    text = species_h_path.read_text(encoding="utf-8")
    valid = set(re.findall(r"\b(SPECIES_[A-Z0-9_]+)\b", text))
    raw_aliases: dict[str, str] = {}
    pat = re.compile(
        r"(?:#define\s+(SPECIES_[A-Z0-9_]+)\s+(SPECIES_[A-Z0-9_]+)"
        r"|\b(SPECIES_[A-Z0-9_]+)\s*=\s*(SPECIES_[A-Z0-9_]+))"
    )
    for m in pat.finditer(text):
        src = m.group(1) or m.group(3)
        dst = m.group(2) or m.group(4)
        if src != dst and dst in valid:
            raw_aliases[src] = dst
    alias_map: dict[str, str] = {}
    for src in raw_aliases:
        cur = src
        seen: set[str] = set()
        while cur in raw_aliases and cur not in seen:
            seen.add(cur)
            cur = raw_aliases[cur]
        alias_map[src] = cur
    return valid, alias_map


def collect_porymoves_learnsets(
    emerald_root: Path,
    valid_species: set[str],
    alias_map: dict[str, str],
) -> dict[str, set[str]]:
    """Collect all-generation learnable MOVE_* sets per canonical SPECIES_* name.

    Returns:
      Dict mapping canonical SPECIES_* -> set of MOVE_* identifiers.
      Returns an empty dict if porymoves_files is absent.
    """
    pory_dir = emerald_root / "tools" / "learnset_helpers" / "porymoves_files"
    if not pory_dir.is_dir():
        return {}

    learnsets: dict[str, set[str]] = {}
    for jf in sorted(pory_dir.glob("*.json")):
        data = json.loads(jf.read_text(encoding="utf-8"))
        for raw_key, sections in data.items():
            norm = KEY_NORMALIZATION_MAP.get(raw_key, raw_key)
            cand = norm if norm.startswith("SPECIES_") else f"SPECIES_{norm}"
            if cand not in valid_species:
                continue
            canon = alias_map.get(cand, cand)
            bucket = learnsets.setdefault(canon, set())
            if not isinstance(sections, dict):
                continue
            for entries in sections.values():
                if not isinstance(entries, list):
                    continue
                for entry in entries:
                    if isinstance(entry, str) and entry.startswith("MOVE_"):
                        bucket.add(entry)
                    elif isinstance(entry, dict):
                        mv = entry.get("Move")
                        if isinstance(mv, str) and mv.startswith("MOVE_"):
                            bucket.add(mv)
                    elif isinstance(entry, list):
                        for item in entry:
                            if isinstance(item, str) and item.startswith("MOVE_"):
                                bucket.add(item)
                            elif isinstance(item, dict):
                                mv = item.get("Move")
                                if isinstance(mv, str) and mv.startswith("MOVE_"):
                                    bucket.add(mv)
    return learnsets


def parse_form_table_base_species(emerald_root: Path) -> dict[str, str]:
    """Map formSpeciesIdTable symbol -> first SPECIES_* base entry in form_species_tables.h."""
    path = emerald_root / "src" / "data" / "pokemon" / "form_species_tables.h"
    if not path.is_file():
        return {}
    text = path.read_text(encoding="utf-8")
    out: dict[str, str] = {}
    pat = re.compile(r"\b(s[A-Za-z0-9_]+FormSpeciesIdTable)\s*\[\s*\]\s*=\s*\{([^}]*)\}", re.DOTALL)
    for m in pat.finditer(text):
        first = re.search(r"\b(SPECIES_[A-Z0-9_]+)\b", m.group(2))
        if first and first.group(1) != "SPECIES_NONE":
            out[m.group(1)] = first.group(1)
    return out


def classify_target_id(target_id: int, target_ids: dict[str, int]) -> int:
    """Convert evaluated ROM TARGET_* integer ID into compact AI target category."""
    if target_id == target_ids.get("TARGET_BOTH", -1):
        return MTARGET_ALL_FOES
    if target_id in (target_ids.get("TARGET_FOES_AND_ALLY", -1), target_ids.get("TARGET_ALL_BATTLERS", -1)):
        return MTARGET_FOES_AND_ALLY
    if target_id in (
        target_ids.get("TARGET_ALLY", -1),
        target_ids.get("TARGET_USER_AND_ALLY", -1),
        target_ids.get("TARGET_USER_OR_ALLY", -1),
    ):
        return MTARGET_ALLY_OR_SELF
    if target_id == target_ids.get("TARGET_USER", -1):
        return MTARGET_SELF
    if target_id in (target_ids.get("TARGET_FIELD", -1), target_ids.get("TARGET_OPPONENTS_FIELD", -1)):
        return MTARGET_FIELD_OR_SIDE
    if target_id in (
        target_ids.get("TARGET_SELECTED", -1),
        target_ids.get("TARGET_OPPONENT", -1),
        target_ids.get("TARGET_RANDOM", -1),
        target_ids.get("TARGET_SMART", -1),
        target_ids.get("TARGET_DEPENDS", -1),
        0,
    ):
        return MTARGET_SINGLE_FOE
    return MTARGET_OTHER


def classify_move_flags(
    enum_name: str,
    block: str,
    category: int,
    power: int,
    priority: int,
    target_kind: int,
    cat_status: int,
) -> int:
    """Derive 64-bit move tactical flags from ROM gMovesInfo initializer fields."""
    flags = 0

    def has_tok(tok: str) -> bool:
        return re.search(rf"\b{re.escape(tok)}\b", block) is not None

    if has_tok("EFFECT_BEAT_UP") or enum_name == "MOVE_BEAT_UP":
        flags |= MFLAG_BEAT_UP
    if has_tok("EFFECT_MULTI_HIT") or re.search(r"\.strikeCount\s*=\s*[2-9]", block):
        flags |= MFLAG_MULTI_HIT
    if re.search(r"\.alwaysCriticalHit\s*=\s*(?:1|TRUE)\b", block):
        flags |= MFLAG_ALWAYS_CRIT
    if has_tok("EFFECT_OVERWRITE_ABILITY"):
        if has_tok("ABILITY_SIMPLE") or enum_name == "MOVE_SIMPLE_BEAM":
            flags |= MFLAG_SIMPLE_BEAM
        else:
            flags |= MFLAG_ABILITY_SWAP
    if any(has_tok(e) for e in ("EFFECT_SKILL_SWAP", "EFFECT_ENTRAINMENT", "EFFECT_GASTRO_ACID", "EFFECT_DOODLE", "EFFECT_ROLE_PLAY")):
        flags |= MFLAG_ABILITY_SWAP
    if has_tok("EFFECT_TRICK_ROOM") or enum_name == "MOVE_TRICK_ROOM":
        flags |= MFLAG_TRICK_ROOM
    if has_tok("EFFECT_TAILWIND") or enum_name == "MOVE_TAILWIND":
        flags |= MFLAG_TAILWIND
    if enum_name in MOVES_SPEED_DROP or (
        has_tok("MOVE_EFFECT_STAT_MINUS") and re.search(r"\.speed\s*=\s*[1-9]", block)
    ):
        flags |= MFLAG_SPEED_DROP
    if has_tok("EFFECT_FOLLOW_ME") or enum_name in ("MOVE_FOLLOW_ME", "MOVE_RAGE_POWDER"):
        flags |= MFLAG_REDIRECT
    if has_tok("EFFECT_FIRST_TURN_ONLY") and (has_tok("MOVE_EFFECT_FLINCH") or enum_name == "MOVE_FAKE_OUT"):
        flags |= MFLAG_FAKE_OUT
    if category != cat_status and power > 0 and priority >= 1 and not (flags & MFLAG_FAKE_OUT):
        flags |= MFLAG_PRIORITY_ATK
    if any(has_tok(e) for e in ("EFFECT_TAUNT", "EFFECT_ENCORE", "EFFECT_IMPRISON")):
        flags |= MFLAG_TAUNT_DISRUPT
    if has_tok("PROTECT_WIDE_GUARD") or enum_name == "MOVE_WIDE_GUARD":
        flags |= MFLAG_WIDE_GUARD
    elif has_tok("PROTECT_QUICK_GUARD") or enum_name == "MOVE_QUICK_GUARD":
        flags |= MFLAG_QUICK_GUARD
    elif has_tok("EFFECT_PROTECT"):
        flags |= MFLAG_PROTECT

    # Setup detection: explicit core moves + self-targeted STAT_CHANGE_EFFECT_PLUS.
    if enum_name in MOVES_SETUP_ATK_EXTRA or has_tok("EFFECT_BELLY_DRUM"):
        flags |= MFLAG_SETUP_ATK
    if enum_name in MOVES_SETUP_SPA_EXTRA or has_tok("EFFECT_GEOMANCY"):
        flags |= MFLAG_SETUP_SPA
    if enum_name in MOVES_SETUP_BULK_EXTRA or has_tok("EFFECT_STOCKPILE"):
        flags |= MFLAG_SETUP_BULK
    if has_tok("EFFECT_STAT_CHANGE") and target_kind == MTARGET_SELF and has_tok("STAT_CHANGE_EFFECT_PLUS"):
        if re.search(r"\.attack\s*=\s*[1-9]", block):
            flags |= MFLAG_SETUP_ATK
        if re.search(r"\.spAttack\s*=\s*[1-9]", block):
            flags |= MFLAG_SETUP_SPA
        if re.search(r"\.(?:defense|spDefense)\s*=\s*[1-9]", block):
            flags |= MFLAG_SETUP_BULK

    if any(has_tok(e) for e in ("EFFECT_REFLECT", "EFFECT_LIGHT_SCREEN", "EFFECT_AURORA_VEIL")):
        flags |= MFLAG_SCREENS
    if has_tok("EFFECT_WEATHER"):
        if has_tok("BATTLE_WEATHER_SUN") or enum_name == "MOVE_SUNNY_DAY":
            flags |= MFLAG_WEATHER_SUN
        elif has_tok("BATTLE_WEATHER_RAIN") or enum_name == "MOVE_RAIN_DANCE":
            flags |= MFLAG_WEATHER_RAIN
        elif has_tok("BATTLE_WEATHER_SANDSTORM") or enum_name == "MOVE_SANDSTORM":
            flags |= MFLAG_WEATHER_SAND
        elif has_tok("BATTLE_WEATHER_SNOW") or has_tok("BATTLE_WEATHER_HAIL") or enum_name in ("MOVE_SNOWSCAPE", "MOVE_HAIL"):
            flags |= MFLAG_WEATHER_SNOW
    if has_tok("EFFECT_TERRAIN"):
        if has_tok("B_TERRAIN_ELECTRIC") or enum_name == "MOVE_ELECTRIC_TERRAIN":
            flags |= MFLAG_TERRAIN_ELECTRIC
        elif has_tok("B_TERRAIN_GRASSY") or enum_name == "MOVE_GRASSY_TERRAIN":
            flags |= MFLAG_TERRAIN_GRASSY
        elif has_tok("B_TERRAIN_PSYCHIC") or enum_name == "MOVE_PSYCHIC_TERRAIN":
            flags |= MFLAG_TERRAIN_PSYCHIC
        elif has_tok("B_TERRAIN_MISTY") or enum_name == "MOVE_MISTY_TERRAIN":
            flags |= MFLAG_TERRAIN_MISTY

    if any(has_tok(e) for e in ("EFFECT_HIT_ESCAPE", "EFFECT_PARTING_SHOT", "EFFECT_BATON_PASS", "EFFECT_SHED_TAIL")) or enum_name == "MOVE_CHILLY_RECEPTION":
        flags |= MFLAG_PIVOT
    if has_tok("EFFECT_PERISH_SONG") or enum_name == "MOVE_PERISH_SONG":
        flags |= MFLAG_PERISH_SONG
    if enum_name in MOVES_TRAP:
        flags |= MFLAG_TRAP
    if (has_tok("EFFECT_NON_VOLATILE_STATUS") and has_tok("MOVE_EFFECT_SLEEP")) or enum_name in ("MOVE_SPORE", "MOVE_SLEEP_POWDER", "MOVE_HYPNOSIS", "MOVE_YAWN", "MOVE_DARK_VOID", "MOVE_LOVELY_KISS"):
        flags |= MFLAG_SLEEP
    if (has_tok("EFFECT_NON_VOLATILE_STATUS") and has_tok("MOVE_EFFECT_BURN")) or enum_name == "MOVE_WILL_O_WISP":
        flags |= MFLAG_BURN
    if enum_name in MOVES_HAZARD or any(has_tok(e) for e in ("EFFECT_STEALTH_ROCK", "EFFECT_SPIKES", "EFFECT_TOXIC_SPIKES", "EFFECT_STICKY_WEB", "EFFECT_STONE_AXE")):
        flags |= MFLAG_HAZARD
    if any(has_tok(e) for e in ("EFFECT_RESTORE_HP", "EFFECT_ROOST", "EFFECT_MORNING_SUN", "EFFECT_WISH", "EFFECT_STRENGTH_SAP")):
        flags |= MFLAG_RECOVERY
    if category != cat_status and power >= 55 and target_kind in (MTARGET_ALL_FOES, MTARGET_FOES_AND_ALLY):
        flags |= MFLAG_SPREAD_ATK
    if enum_name in MOVES_ALLY_BOOST or any(has_tok(e) for e in ("EFFECT_HELPING_HAND", "EFFECT_AFTER_YOU", "EFFECT_ALLY_SWITCH", "EFFECT_QUASH")):
        flags |= MFLAG_ALLY_BOOST
    if any(has_tok(e) for e in ("EFFECT_HAZE", "EFFECT_ROAR")) or enum_name in ("MOVE_CLEAR_SMOG", "MOVE_WHIRLWIND", "MOVE_DRAGON_TAIL", "MOVE_CIRCLE_THROW"):
        flags |= MFLAG_HAZE_PHAZE
    if has_tok("EFFECT_RAGE_FIST") or enum_name == "MOVE_RAGE_FIST":
        flags |= MFLAG_RAGE_FIST
    if enum_name == "MOVE_EXPANDING_FORCE":
        flags |= MFLAG_EXPANDING_FORCE
    if target_kind == MTARGET_FOES_AND_ALLY and category != cat_status:
        flags |= MFLAG_HITS_ALLY
    if enum_name in MOVES_STORED_POWER:
        flags |= MFLAG_STORED_POWER
    if has_tok("EFFECT_BODY_PRESS") or enum_name == "MOVE_BODY_PRESS":
        flags |= MFLAG_BODY_PRESS
    if has_tok("EFFECT_FOUL_PLAY") or enum_name == "MOVE_FOUL_PLAY":
        flags |= MFLAG_FOUL_PLAY
    # Evaluate cpp-folded expressions (e.g. "8 >= 3" from B_UPDATED_MOVE_DATA >= GEN_4).
    mc = re.search(r"\.makesContact\s*=\s*([^,\n}]+)", block)
    if mc:
        try:
            if eval_c_expr(mc.group(1), {"TRUE": 1, "FALSE": 0}):
                flags |= MFLAG_CONTACT
        except Exception:
            pass
    sm = re.search(r"\.soundMove\s*=\s*([^,\n}]+)", block)
    if sm:
        try:
            if eval_c_expr(sm.group(1), {"TRUE": 1, "FALSE": 0}):
                flags |= MFLAG_SOUND
        except Exception:
            pass

    # Weakness-Policy self-trigger candidate: damages ally (single or spread) with controlled power.
    if category != cat_status and not (flags & MFLAG_FAKE_OUT):
        if enum_name in MOVES_LOW_POW_WP:
            flags |= MFLAG_LOW_POW_WP_TRIGGER
        elif target_kind in (MTARGET_SINGLE_FOE, MTARGET_FOES_AND_ALLY) and 1 <= power <= 60:
            flags |= MFLAG_LOW_POW_WP_TRIGGER

    return flags


def count_weaknesses(t1_name: str, t2_name: str) -> tuple[int, int]:
    """Count (total_2x_or_more_weaknesses, quad_weaknesses) for a type pair."""
    weak_2x = 0
    weak_4x = 0
    for atk_type in TYPE_CHART_WEAKNESS.keys():
        mult = 1.0
        for dt in (t1_name, t2_name) if t2_name != t1_name else (t1_name,):
            if atk_type in TYPE_CHART_IMMUNE.get(dt, []):
                mult *= 0.0
            elif atk_type in TYPE_CHART_WEAKNESS.get(dt, []):
                mult *= 2.0
            elif atk_type in TYPE_CHART_RESIST.get(dt, []):
                mult *= 0.5
        if mult >= 4.0:
            weak_4x += 1
            weak_2x += 1
        elif mult >= 2.0:
            weak_2x += 1
    return weak_2x, weak_4x


def clamp_score(v: float) -> int:
    """Clamp numeric role score into [0, 100]."""
    return max(0, min(100, int(round(v))))


def generate_ai_metadata(emerald_root: Path, out_dir: Path, assets_src_dir: Path) -> dict[str, int]:
    """Build all AI selection metadata TSVs from emerald_root into out_dir.

    Args:
      emerald_root: Path to emerald-poketopia repository root.
      out_dir: Output asset directory (e.g. build/poketopia_assets).
      assets_src_dir: Source directory holding meta_overrides_src.tsv & weights_config.tsv.
    Returns:
      Summary counts dictionary for logging/verification.
    """
    cpp = find_cpp()
    out_dir.mkdir(parents=True, exist_ok=True)

    # Step 1: Resolve exact compiled enum IDs directly from emerald-poketopia headers.
    enum_pp = run_cpp(cpp, emerald_root, """
    #include "constants/species.h"
    #include "constants/items.h"
    #include "constants/abilities.h"
    #include "constants/moves.h"
    #include "constants/pokemon.h"
    #include "constants/battle.h"
    """)
    species_ids = parse_enum_values(enum_pp, "SPECIES_")
    item_ids = parse_enum_values(enum_pp, "ITEM_")
    ability_ids = parse_enum_values(enum_pp, "ABILITY_")
    move_ids = parse_enum_values(enum_pp, "MOVE_")
    type_ids = parse_enum_values(enum_pp, "TYPE_")
    cat_ids = parse_enum_values(enum_pp, "DAMAGE_CATEGORY_")
    target_ids = parse_enum_values(enum_pp, "TARGET_")
    id_to_type_name = {v: k for k, v in type_ids.items() if k.startswith("TYPE_")}
    cat_status = cat_ids.get("DAMAGE_CATEGORY_STATUS", 3)

    # Step 2: Generate abilities_ai_meta.tsv (zero hardcoded ability IDs in C).
    ability_flags_by_name: dict[str, int] = {}
    ability_immune_by_name: dict[str, int] = {}
    abilities_rows: list[tuple[int, int, int]] = []
    for ab_name, ab_id in sorted(ability_ids.items(), key=lambda kv: kv[1]):
        if ab_id <= 0 or ab_name in ("ABILITIES_COUNT", "ABILITIES_COUNT_GEN3", "ABILITIES_COUNT_GEN4",
                                     "ABILITIES_COUNT_GEN5", "ABILITIES_COUNT_GEN6", "ABILITIES_COUNT_GEN7",
                                     "ABILITIES_COUNT_GEN8", "ABILITIES_COUNT_GEN9", "ABILITIES_COUNT_CUSTOM",
                                     "ABILITY_CUSTOM_FIRST"):
            continue
        aflags = 0
        for bit, names in ABILITY_FLAG_SETS:
            if ab_name in names:
                aflags |= bit
        imm_type_name = ABILITY_IMMUNE_TYPES.get(ab_name)
        imm_type = type_ids.get(imm_type_name, 0) if imm_type_name else 0
        if imm_type != 0:
            aflags |= AFLAG_TYPE_IMMUNE
        ability_flags_by_name[ab_name] = aflags
        ability_immune_by_name[ab_name] = imm_type
        if aflags != 0 or imm_type != 0:
            abilities_rows.append((ab_id, aflags, imm_type))

    with (out_dir / "abilities_ai_meta.tsv").open("w", encoding="utf-8", newline="\n") as f:
        for ab_id, aflags, imm_type in abilities_rows:
            f.write(f"{ab_id}\t{aflags:x}\t{imm_type}\n")

    # Step 3: Generate items_ai_meta.tsv (zero hardcoded item IDs in C).
    str_defs = ["-D_(x)=__STR__(x)", "-DCOMPOUND_STRING(x)=__STR__(x)", "-DITEM_NAME(x)=__STR__(x)"]
    items_pp = run_cpp(cpp, emerald_root, """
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
    """, extra_defs=str_defs)
    item_entries = extract_designated_entries(items_pp, "ITEM_")
    items_rows: list[tuple[int, int]] = []
    for enum_name, block in item_entries:
        iid = item_ids.get(enum_name)
        if iid is None or iid <= 0:
            continue
        iflags = ITEM_FLAG_MAP.get(enum_name, 0)
        if "HOLD_EFFECT_MEGA_STONE" in block:
            iflags |= IFLAG_MEGA_STONE
        if "HOLD_EFFECT_Z_CRYSTAL" in block or "HOLD_EFFECT_Z_POWER" in block:
            iflags |= IFLAG_Z_CRYSTAL
        if iflags != 0:
            items_rows.append((iid, iflags))

    with (out_dir / "items_ai_meta.tsv").open("w", encoding="utf-8", newline="\n") as f:
        for iid, iflags in sorted(items_rows):
            f.write(f"{iid}\t{iflags:x}\n")

    # Step 4: Generate moves_ai_meta.tsv directly from gMovesInfo.
    moves_pp = run_cpp(cpp, emerald_root, """
    #include "config/general.h"
    #include "config/battle.h"
    #include "config/pokemon.h"
    #include "constants/moves.h"
    #include "constants/battle.h"
    #include "constants/pokemon.h"
    #include "data/moves_info.h"
    """, extra_defs=str_defs)
    move_entries = extract_designated_entries(moves_pp, "MOVE_")
    meta_env = {**type_ids, **cat_ids, **target_ids}
    move_flags_by_name: dict[str, int] = {}
    move_power_by_name: dict[str, int] = {}
    move_cat_by_name: dict[str, int] = {}
    moves_rows: list[tuple[int, int, int, int, int, int, int, int]] = []

    for enum_name, block in move_entries:
        mid = move_ids.get(enum_name)
        if mid is None or mid <= 0:
            continue

        def read_expr(field: str, default: int = 0) -> int:
            fm = re.search(rf"\.{field}\s*=\s*([^,\n}}]+)", block)
            if not fm:
                return default
            try:
                return eval_c_expr(fm.group(1), meta_env)
            except Exception:
                return default

        mtype = read_expr("type", 0)
        mcat = read_expr("category", cat_status)
        mpow = read_expr("power", 0)
        macc = read_expr("accuracy", 100)
        mprio = read_expr("priority", 0)
        raw_target = read_expr("target", target_ids.get("TARGET_SELECTED", 1))
        tkind = classify_target_id(raw_target, target_ids)
        mflags = classify_move_flags(enum_name, block, mcat, mpow, mprio, tkind, cat_status)
        move_flags_by_name[enum_name] = mflags
        move_power_by_name[enum_name] = mpow
        move_cat_by_name[enum_name] = mcat
        moves_rows.append((mid, mtype, mcat, mpow, macc, mprio, tkind, mflags))

    with (out_dir / "moves_ai_meta.tsv").open("w", encoding="utf-8", newline="\n") as f:
        for row in sorted(moves_rows):
            mid, mtype, mcat, mpow, macc, mprio, tkind, mflags = row
            f.write(f"{mid}\t{mtype}\t{mcat}\t{mpow}\t{macc}\t{mprio}\t{tkind}\t{mflags:x}\n")

    # Step 5: Collect all-generation learnsets & form fallbacks for species_battle_meta.tsv.
    valid_species, alias_map = parse_species_aliases(emerald_root / "include" / "constants" / "species.h")
    learnsets = collect_porymoves_learnsets(emerald_root, valid_species, alias_map)
    form_base_map = parse_form_table_base_species(emerald_root)

    species_pp = run_cpp(cpp, emerald_root, """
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
    """, extra_defs=str_defs)
    species_entries = extract_designated_entries(species_pp, "SPECIES_")

    species_rows: list[str] = []
    for enum_name, block in species_entries:
        sid = species_ids.get(enum_name)
        if sid is None or sid <= 0 or enum_name == "SPECIES_EGG":
            continue

        def read_stat(field: str) -> int:
            fm = re.search(rf"\.{field}\s*=\s*([^,\n}}]+)", block)
            if not fm:
                return 0
            try:
                return max(1, min(255, eval_c_expr(fm.group(1), meta_env)))
            except Exception:
                return 0

        hp = read_stat("baseHP")
        atk = read_stat("baseAttack")
        dfn = read_stat("baseDefense")
        spa = read_stat("baseSpAttack")
        spd = read_stat("baseSpDefense")
        spe = read_stat("baseSpeed")
        if hp == 0:
            continue

        # Parse .types = { TYPE_X, TYPE_Y }
        tm = re.search(r"\.types\s*=\s*\{([^}]*)\}", block)
        t_names = re.findall(r"\b(TYPE_[A-Z0-9_]+)\b", tm.group(1)) if tm else []
        t1_name = t_names[0] if len(t_names) >= 1 else "TYPE_NORMAL"
        t2_name = t_names[1] if len(t_names) >= 2 else t1_name
        t1_id = type_ids.get(t1_name, 1)
        t2_id = type_ids.get(t2_name, t1_id)

        # Parse .abilities = { ABILITY_A, ABILITY_B, ABILITY_C }
        am = re.search(r"\.abilities\s*=\s*\{([^}]*)\}", block)
        ab_names = re.findall(r"\b(ABILITY_[A-Z0-9_]+)\b", am.group(1)) if am else []
        while len(ab_names) < 3:
            ab_names.append("ABILITY_NONE")
        ab_ids = [ability_ids.get(n, 0) for n in ab_names[:3]]
        ab_union = 0
        for n in ab_names[:3]:
            ab_union |= ability_flags_by_name.get(n, 0)

        # Detect whether species can evolve (for Eviolite item affinity).
        can_evolve = 1 if re.search(r"\.evolutions\s*=\s*\{", block) else 0

        # Resolve learnset directly or via formSpeciesIdTable base species fallback.
        canon = alias_map.get(enum_name, enum_name)
        mset = set(learnsets.get(canon, set()))
        if not mset:
            ft_m = re.search(r"\.formSpeciesIdTable\s*=\s*([A-Za-z0-9_]+)", block)
            if ft_m and ft_m.group(1) in form_base_map:
                base_sp = alias_map.get(form_base_map[ft_m.group(1)], form_base_map[ft_m.group(1)])
                mset = set(learnsets.get(base_sp, set()))

        # Aggregate move flags available to this species.
        m_union = 0
        has_spread_stab = False
        has_low_pow_wp_move = False
        for mn in mset:
            mf = move_flags_by_name.get(mn, 0)
            m_union |= mf
            if (mf & MFLAG_LOW_POW_WP_TRIGGER) and mn in MOVES_LOW_POW_WP:
                has_low_pow_wp_move = True
            if mf & MFLAG_SPREAD_ATK:
                has_spread_stab = True

        # Derive role scores (0..100) using stat+ability+learnset coherence to avoid false positives.
        bst_bulk_phys = hp * dfn / 100.0
        bst_bulk_spec = hp * spd / 100.0
        phys_bulk = clamp_score(bst_bulk_phys * 0.85 + (15 if can_evolve else 0))
        spec_bulk = clamp_score(bst_bulk_spec * 0.85 + (15 if can_evolve else 0))
        phys_off = clamp_score((atk - 35) * 0.85 + (22 if (ab_union & AFLAG_OFFENSIVE_BOOST) else 0))
        spec_off = clamp_score((spa - 35) * 0.85 + (15 if (ab_union & AFLAG_OFFENSIVE_BOOST) else 0))
        speed_tier = clamp_score((spe - 20) * 0.85)

        rflags = 0
        # Trick Room setter: filter out frail speedsters that happen to learn TR.
        tr_score = 0
        if m_union & MFLAG_TRICK_ROOM:
            tr_base = 35
            if spe <= 60:
                tr_base += 35
            elif spe <= 85:
                tr_base += 20
            if (hp + dfn + spd) >= 245 or can_evolve:
                tr_base += 20
            if ab_union & (AFLAG_ANTI_FLINCH | AFLAG_ANTI_TAUNT | AFLAG_PRIORITY_BLOCK | AFLAG_PTERR_SETTER | AFLAG_DEFENSIVE_TRAIT):
                tr_base += 15
            tr_score = clamp_score(tr_base)
            if tr_score >= 50:
                rflags |= RFLAG_TR_SETTER

        # Tailwind setter: prioritize Prankster, Gale Wings, fast flyers, weather+flying support.
        tw_score = 0
        if m_union & MFLAG_TAILWIND:
            tw_base = 30
            if ab_union & AFLAG_PRANKSTER:
                tw_base = 95
            elif ab_union & AFLAG_GALE_WINGS:
                tw_base = 88
            else:
                if spe >= 100:
                    tw_base += 40
                elif spe >= 80:
                    tw_base += 25
                elif t1_name == "TYPE_FLYING" or t2_name == "TYPE_FLYING":
                    tw_base += 20
                if (hp + dfn + spd) >= 225 or (ab_union & (AFLAG_RAIN_SETTER | AFLAG_SUN_SETTER | AFLAG_SAND_SETTER | AFLAG_SNOW_SETTER)):
                    tw_base += 15
            tw_score = clamp_score(tw_base)
            if tw_score >= 45:
                rflags |= RFLAG_TW_SETTER

        # Beat Up / Rage Fist / Justified / Anger Point synergy roles.
        if (m_union & MFLAG_BEAT_UP) and (spe >= 65 or (ab_union & AFLAG_PRANKSTER)):
            rflags |= RFLAG_BEAT_UP_USER
        if (ab_union & AFLAG_JUSTIFIED_LIKE) or (m_union & MFLAG_RAGE_FIST):
            rflags |= RFLAG_JUSTIFIED_TARGET
        if m_union & MFLAG_ALWAYS_CRIT:
            rflags |= RFLAG_CRIT_TRIGGER_USER
        if ab_union & AFLAG_ANGER_POINT:
            rflags |= RFLAG_ANGER_POINT_TARGET

        # Weakness Policy self-trigger & receiver roles.
        weak_2x, weak_4x = count_weaknesses(t1_name, t2_name)
        wp_target_score = 0
        if (hp + dfn + spd) >= 230 and max(atk, spa) >= 90 and (weak_2x >= 3 or weak_4x >= 1):
            wp_target_score = clamp_score(40 + weak_2x * 8 + weak_4x * 15 + (15 if (ab_union & AFLAG_STEAM_ENGINE) else 0))
            rflags |= RFLAG_WP_RECEIVER
        elif ab_union & AFLAG_STEAM_ENGINE:
            wp_target_score = 88
            rflags |= RFLAG_WP_RECEIVER
        if has_low_pow_wp_move and (spe >= 75 or (m_union & MFLAG_PRIORITY_ATK)):
            rflags |= RFLAG_WP_TRIGGER_USER

        # Ability manipulation (Simple Beam, Skill Swap, Entrainment, Neutralizing Gas).
        if m_union & MFLAG_SIMPLE_BEAM:
            rflags |= RFLAG_SIMPLE_BEAM_USER
        if m_union & MFLAG_ABILITY_SWAP:
            rflags |= RFLAG_ABILITY_SWAP_USER
        if ab_union & AFLAG_NEGATIVE_ABILITY:
            rflags |= RFLAG_NEG_ABILITY_MON
        if ab_union & AFLAG_NEUTRALIZING_GAS:
            rflags |= RFLAG_NEUTRALIZING_GAS
        if ab_union & AFLAG_HIGH_VALUE_SWAP:
            rflags |= RFLAG_HIGH_VALUE_SWAP

        # Setup, redirection, fake out, intimidate, disruption, support.
        setup_score = 0
        if m_union & (MFLAG_SETUP_ATK | MFLAG_SETUP_SPA | MFLAG_SETUP_BULK):
            setup_base = 30
            if (m_union & MFLAG_SETUP_ATK) and atk >= 85:
                setup_base += 30
            if (m_union & MFLAG_SETUP_SPA) and spa >= 85:
                setup_base += 30
            if (m_union & MFLAG_SETUP_BULK) and (hp + dfn + spd) >= 235:
                setup_base += 25
            if m_union & MFLAG_STORED_POWER:
                setup_base += 15
                rflags |= RFLAG_STORED_POWER_USER
            setup_score = clamp_score(setup_base)
            if setup_score >= 55:
                rflags |= RFLAG_SETUP_SWEEPER
        elif m_union & MFLAG_STORED_POWER:
            rflags |= RFLAG_STORED_POWER_USER

        support_pts = 0
        disrupt_pts = 0
        if m_union & MFLAG_REDIRECT:
            rflags |= RFLAG_REDIRECTOR
            support_pts += 45
        if m_union & MFLAG_FAKE_OUT:
            rflags |= RFLAG_FAKE_OUT_USER
            disrupt_pts += 35
            support_pts += 20
        if ab_union & AFLAG_INTIMIDATE:
            rflags |= RFLAG_INTIMIDATE
            disrupt_pts += 35
            support_pts += 25
        if ab_union & AFLAG_PRANKSTER:
            rflags |= RFLAG_PRANKSTER
            support_pts += 35
            disrupt_pts += 25
        if m_union & MFLAG_ALLY_BOOST:
            rflags |= RFLAG_ALLY_BOOST_USER
            support_pts += 20
        if m_union & MFLAG_WIDE_GUARD:
            rflags |= RFLAG_WIDE_GUARD_USER
            support_pts += 20
        if m_union & MFLAG_QUICK_GUARD:
            rflags |= RFLAG_QUICK_GUARD_USER
            support_pts += 15
        if m_union & MFLAG_SCREENS:
            if (ab_union & AFLAG_PRANKSTER) or spe >= 95 or (hp + dfn + spd) >= 250 or (ab_union & AFLAG_SNOW_SETTER):
                rflags |= RFLAG_SCREENS_USER
                support_pts += 25
        if m_union & MFLAG_SLEEP:
            if "MOVE_SPORE" in mset or "MOVE_DARK_VOID" in mset or "MOVE_SLEEP_POWDER" in mset or "MOVE_YAWN" in mset:
                rflags |= RFLAG_SLEEP_USER
                disrupt_pts += 35
        if (m_union & MFLAG_TAUNT_DISRUPT) and ((ab_union & AFLAG_PRANKSTER) or spe >= 95 or support_pts >= 35):
            rflags |= RFLAG_TAUNT_USER
            disrupt_pts += 25
        if (m_union & MFLAG_PERISH_SONG) and ((ab_union & AFLAG_SHADOW_TRAP) or (m_union & MFLAG_TRAP) or (hp + dfn + spd) >= 245):
            rflags |= RFLAG_PERISH_TRAPPER
            disrupt_pts += 30
        if ab_union & AFLAG_SHADOW_TRAP:
            rflags |= RFLAG_PERISH_TRAPPER
            disrupt_pts += 30

        support_score = clamp_score(support_pts)
        disrupt_score = clamp_score(disrupt_pts)

        # Weather & Terrain setters/abusers.
        if ab_union & AFLAG_SUN_SETTER:
            rflags |= RFLAG_SUN_SETTER
        if ab_union & AFLAG_RAIN_SETTER:
            rflags |= RFLAG_RAIN_SETTER
        if ab_union & AFLAG_SAND_SETTER:
            rflags |= RFLAG_SAND_SETTER
        if ab_union & AFLAG_SNOW_SETTER:
            rflags |= RFLAG_SNOW_SETTER
        if (ab_union & AFLAG_PRANKSTER) and (m_union & (MFLAG_WEATHER_SUN | MFLAG_WEATHER_RAIN | MFLAG_WEATHER_SAND | MFLAG_WEATHER_SNOW)):
            rflags |= RFLAG_WEATHER_MOVE_SETTER
        if ab_union & AFLAG_SUN_ABUSER:
            rflags |= RFLAG_SUN_ABUSER
        if ab_union & AFLAG_RAIN_ABUSER:
            rflags |= RFLAG_RAIN_ABUSER
        if ab_union & AFLAG_SAND_ABUSER:
            rflags |= RFLAG_SAND_ABUSER
        if ab_union & AFLAG_SNOW_ABUSER:
            rflags |= RFLAG_SNOW_ABUSER
        if ab_union & AFLAG_ETERR_SETTER:
            rflags |= RFLAG_ETERR_SETTER
        if ab_union & AFLAG_GTERR_SETTER:
            rflags |= RFLAG_GTERR_SETTER
        if ab_union & AFLAG_PTERR_SETTER:
            rflags |= RFLAG_PTERR_SETTER
            rflags |= RFLAG_PRIORITY_BLOCKER
        if ab_union & AFLAG_MTERR_SETTER:
            rflags |= RFLAG_MTERR_SETTER
        if (ab_union & (AFLAG_ETERR_ABUSER | AFLAG_GTERR_ABUSER)) or (m_union & MFLAG_EXPANDING_FORCE) or "MOVE_GRASSY_GLIDE" in mset:
            rflags |= RFLAG_TERRAIN_ABUSER
        if m_union & MFLAG_EXPANDING_FORCE:
            rflags |= RFLAG_EXPANDING_FORCE

        # Commander duo (Dondozo + Tatsugiri).
        if enum_name == "SPECIES_DONDOZO":
            rflags |= RFLAG_DONDOZO
        if ab_union & AFLAG_COMMANDER:
            rflags |= RFLAG_TATSUGIRI

        # Pivot, bulk wall, hazard, priority, anti-disruption, TR sweeper.
        pivot_score = 0
        if m_union & MFLAG_PIVOT:
            rflags |= RFLAG_PIVOT_USER
            pivot_score = clamp_score(45 + (25 if (ab_union & (AFLAG_INTIMIDATE | AFLAG_DEFENSIVE_TRAIT)) else 0) + (15 if spe >= 90 else 0))
        if (phys_bulk >= 65 and spec_bulk >= 65) or ((hp + dfn + spd) >= 275 and (m_union & MFLAG_RECOVERY)):
            rflags |= RFLAG_WALL_BULKY
        if m_union & MFLAG_HAZARD:
            rflags |= RFLAG_HAZARD_USER
        if (m_union & MFLAG_PRIORITY_ATK) and max(atk, spa) >= 85:
            rflags |= RFLAG_PRIORITY_USER
        if ab_union & (AFLAG_ANTI_FLINCH | AFLAG_ANTI_TAUNT):
            rflags |= RFLAG_ANTI_FLINCH_TAUNT
        if ab_union & AFLAG_PRIORITY_BLOCK:
            rflags |= RFLAG_PRIORITY_BLOCKER
        if ab_union & AFLAG_DEFIANT_COMPETITIVE:
            rflags |= RFLAG_DEFIANT_COMPETITIVE
        if has_spread_stab and max(atk, spa) >= 95:
            rflags |= RFLAG_SPREAD_SWEEPER
        if spe <= 60 and max(atk, spa) >= 95:
            rflags |= RFLAG_TR_SWEEPER

        # Public item affinity hints (strictly inferred from species traits, never peeking opponent items).
        item_aff = 0
        if can_evolve and (hp + dfn + spd) >= 180:
            item_aff |= IFLAG_EVIOLITE
        if rflags & RFLAG_WP_RECEIVER:
            item_aff |= IFLAG_WEAKNESS_POLICY
        if max(atk, spa) >= 95 and spe >= 95 and (hp + dfn + spd) <= 215:
            item_aff |= IFLAG_FOCUS_SASH
        if max(atk, spa) >= 95 and 75 <= spe <= 110:
            item_aff |= IFLAG_CHOICE_SCARF
        if atk >= 110 and atk >= spa + 20:
            item_aff |= IFLAG_CHOICE_BAND
        if spa >= 110 and spa >= atk + 20:
            item_aff |= IFLAG_CHOICE_SPECS
        if (hp + dfn + spd) >= 250 and max(atk, spa) >= 85 and support_score < 50:
            item_aff |= IFLAG_ASSAULT_VEST
        if rflags & (RFLAG_TR_SETTER | RFLAG_REDIRECTOR):
            item_aff |= IFLAG_MENTAL_HERB | IFLAG_COVERT_CLOAK
        if atk >= 100 and not (ab_union & AFLAG_CLEAR_BODY_LIKE):
            item_aff |= IFLAG_CLEAR_AMULET
        if ab_union & (AFLAG_SUN_ABUSER | AFLAG_ETERR_ABUSER):
            if "ABILITY_PROTOSYNTHESIS" in ab_names or "ABILITY_QUARK_DRIVE" in ab_names:
                item_aff |= IFLAG_BOOSTER_ENERGY
        if rflags & RFLAG_SCREENS_USER:
            item_aff |= IFLAG_LIGHT_CLAY
        if max(atk, spa) >= 105:
            item_aff |= IFLAG_LIFE_ORB

        scores_csv = ",".join(str(x) for x in (
            phys_off, spec_off, phys_bulk, spec_bulk, speed_tier,
            tr_score, tw_score, support_score, disrupt_score,
            setup_score, wp_target_score, pivot_score,
        ))
        species_rows.append(
            f"{sid}\t{t1_id}\t{t2_id}\t{hp}\t{atk}\t{dfn}\t{spa}\t{spd}\t{spe}\t"
            f"{ab_ids[0]}\t{ab_ids[1]}\t{ab_ids[2]}\t{can_evolve}\t"
            f"{rflags:x}\t{item_aff:x}\t{scores_csv}"
        )

    with (out_dir / "species_battle_meta.tsv").open("w", encoding="utf-8", newline="\n") as f:
        for line in species_rows:
            f.write(line + "\n")

    # Step 5b: Auto-extract Mega, Z-A Mega, Primal, Ultra Burst, and Gigantamax metadata.
    form_rows, gmax_rows = extract_forms_gimmick_meta(
        cpp, emerald_root, species_entries, species_ids, item_ids, move_ids, type_ids, str_defs
    )
    with (out_dir / "forms_gimmick_meta.tsv").open("w", encoding="utf-8", newline="\n") as f:
        for base_id, kind_val, target_id, trigger_id, extra_flags in form_rows:
            f.write(f"FORM\t{base_id}\t{kind_val}\t{target_id}\t{trigger_id}\t{extra_flags:x}\n")
        for base_id, gmax_id, gmax_move_id, gmax_type_id, eff_class in gmax_rows:
            f.write(f"GMAX\t{base_id}\t{gmax_id}\t{gmax_move_id}\t{gmax_type_id}\t{eff_class}\n")

    # Step 6: Resolve optional competitive overrides (meta_overrides_src.tsv -> meta_overrides.tsv).
    overrides_count = 0
    pair_count = 0
    src_ov = assets_src_dir / "meta_overrides_src.tsv"
    dst_ov = out_dir / "meta_overrides.tsv"
    if src_ov.is_file():
        resolved_lines: list[str] = []
        seen_mon_sids: set[int] = set()
        seen_pairs: set[tuple[int, int]] = set()
        seen_tera_sids: set[int] = set()
        seen_ab_pref_sids: set[int] = set()
        unresolved_errors: list[str] = []
        for lineno, raw_line in enumerate(src_ov.read_text(encoding="utf-8").splitlines(), 1):
            line = raw_line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split("\t")
            kind = parts[0]
            if kind == "MON" and len(parts) >= 5:
                sp_sym = parts[1].strip()
                sid = species_ids.get(sp_sym)
                if sid is None:
                    unresolved_errors.append(f"line {lineno}: unknown MON species {sp_sym}")
                    continue
                if sid in seen_mon_sids:
                    unresolved_errors.append(f"line {lineno}: duplicate MON species {sp_sym} (id={sid})")
                    continue
                seen_mon_sids.add(sid)
                threat_bonus = int(parts[2])
                extra_rflags = eval_flag_expr(parts[3], globals(), "RFLAG_", strict=True, err_ctx=f"line {lineno}")
                extra_moves = []
                for ms in parts[4].split(","):
                    ms = ms.strip()
                    if not ms or ms == "-" or ms == "0":
                        continue
                    if ms not in move_ids:
                        unresolved_errors.append(f"line {lineno}: unknown MOVE {ms} on {sp_sym}")
                        continue
                    extra_moves.append(str(move_ids[ms]))
                resolved_lines.append(f"MON\t{sid}\t{threat_bonus}\t{extra_rflags:x}\t{','.join(extra_moves)}")
                overrides_count += 1
            elif kind == "PAIR" and len(parts) >= 5:
                s1_sym = parts[1].strip()
                s2_sym = parts[2].strip()
                s1 = species_ids.get(s1_sym)
                s2 = species_ids.get(s2_sym)
                if s1 is None:
                    unresolved_errors.append(f"line {lineno}: unknown PAIR speciesA {s1_sym}")
                    continue
                if s2 is None:
                    unresolved_errors.append(f"line {lineno}: unknown PAIR speciesB {s2_sym}")
                    continue
                pair_key = (min(s1, s2), max(s1, s2))
                if pair_key in seen_pairs:
                    unresolved_errors.append(f"line {lineno}: duplicate PAIR ({s1_sym}, {s2_sym})")
                    continue
                seen_pairs.add(pair_key)
                pair_bonus = int(parts[3])
                tag = parts[4].strip()
                resolved_lines.append(f"PAIR\t{s1}\t{s2}\t{pair_bonus}\t{tag}")
                overrides_count += 1
                pair_count += 1
            elif kind == "TERA" and len(parts) == 4:
                sp_sym = parts[1].strip()
                sid = species_ids.get(sp_sym)
                if sid is None or sid <= 0:
                    unresolved_errors.append(f"line {lineno}: unknown TERA species {sp_sym}")
                    continue
                if sid in seen_tera_sids:
                    unresolved_errors.append(f"line {lineno}: duplicate TERA species {sp_sym} (id={sid})")
                    continue
                t_syms = [t.strip() for t in parts[2].split(",") if t.strip()]
                if not (1 <= len(t_syms) <= 2):
                    unresolved_errors.append(f"line {lineno}: TERA expects 1..2 types on {sp_sym}, got {parts[2]!r}")
                    continue
                t_ids: list[str] = []
                bad_type = False
                for t_sym in t_syms:
                    tid = type_ids.get(t_sym)
                    if tid is None or tid <= 0:
                        unresolved_errors.append(f"line {lineno}: unknown TERA type {t_sym} on {sp_sym}")
                        bad_type = True
                        break
                    t_ids.append(str(tid))
                if bad_type:
                    continue
                try:
                    bonus = int(parts[3])
                except ValueError:
                    unresolved_errors.append(f"line {lineno}: invalid TERA bonus {parts[3]!r} on {sp_sym}")
                    continue
                if not (-20 <= bonus <= 30):
                    unresolved_errors.append(f"line {lineno}: TERA bonus {bonus} out of range [-20, 30] on {sp_sym}")
                    continue
                seen_tera_sids.add(sid)
                resolved_lines.append(f"TERA\t{sid}\t{','.join(t_ids)}\t{bonus}")
                overrides_count += 1
            elif kind == "AB_PREF" and len(parts) == 4:
                sp_sym = parts[1].strip()
                ab_sym = parts[2].strip()
                sid = species_ids.get(sp_sym)
                ab_id = ability_ids.get(ab_sym)
                if sid is None or sid <= 0:
                    unresolved_errors.append(f"line {lineno}: unknown AB_PREF species {sp_sym}")
                    continue
                if ab_id is None or ab_id <= 0:
                    unresolved_errors.append(f"line {lineno}: unknown AB_PREF ability {ab_sym} on {sp_sym}")
                    continue
                if sid in seen_ab_pref_sids:
                    unresolved_errors.append(f"line {lineno}: duplicate AB_PREF species {sp_sym} (id={sid})")
                    continue
                try:
                    bonus = int(parts[3])
                except ValueError:
                    unresolved_errors.append(f"line {lineno}: invalid AB_PREF bonus {parts[3]!r} on {sp_sym}")
                    continue
                if not (0 <= bonus <= 40):
                    unresolved_errors.append(f"line {lineno}: AB_PREF bonus {bonus} out of range [0, 40] on {sp_sym}")
                    continue
                seen_ab_pref_sids.add(sid)
                resolved_lines.append(f"AB_PREF\t{sid}\t{ab_id}\t{bonus}")
                overrides_count += 1
            else:
                unresolved_errors.append(f"line {lineno}: malformed override row: {line}")
        if pair_count > MAX_PAIR_OVERRIDES:
            unresolved_errors.append(f"PAIR override count {pair_count} exceeds POKE_AI_MAX_PAIR_OVERRIDES ({MAX_PAIR_OVERRIDES})")
        if unresolved_errors:
            raise ValueError("meta_overrides_src.tsv validation failed:\n  " + "\n  ".join(unresolved_errors))
        dst_ov.write_text("\n".join(resolved_lines) + ("\n" if resolved_lines else ""), encoding="utf-8")

    # Step 7: Copy weights_config.tsv if present.
    src_wt = assets_src_dir / "weights_config.tsv"
    if src_wt.is_file():
        shutil.copy2(src_wt, out_dir / "weights_config.tsv")

    return {
        "moves_ai": len(moves_rows),
        "abilities_ai": len(abilities_rows),
        "items_ai": len(items_rows),
        "species_ai": len(species_rows),
        "forms_ai": len(form_rows),
        "gmax_ai": len(gmax_rows),
        "meta_overrides": overrides_count,
    }


def eval_flag_expr(
    expr: str,
    ns: dict[str, object],
    prefix: str,
    *,
    strict: bool = False,
    err_ctx: str = "",
) -> int:
    """Resolve pipe-separated symbolic flag names (e.g. 'TR_SETTER|REDIRECTOR') into an int mask."""
    expr = expr.strip()
    if not expr or expr == "0" or expr == "-":
        return 0
    mask = 0
    for tok in expr.split("|"):
        tok = tok.strip()
        if not tok:
            continue
        key = tok if tok.startswith(prefix) else f"{prefix}{tok}"
        val = ns.get(key)
        if isinstance(val, int):
            mask |= val
        elif strict:
            raise ValueError(f"{err_ctx}: unknown flag {tok} (looked up {key})")
    return mask


def main() -> int:
    repo_root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description="Generate Poketopia AI team-selection metadata TSVs.")
    parser.add_argument("--emerald-root", type=Path, default=repo_root.parent / "emerald-poketopia")
    parser.add_argument("--out-dir", type=Path, default=repo_root / "build" / "poketopia_assets")
    args = parser.parse_args()

    counts = generate_ai_metadata(args.emerald_root.resolve(), args.out_dir.resolve(), Path(__file__).resolve().parent)
    print(
        "AI META DONE -> "
        f"species={counts['species_ai']} moves={counts['moves_ai']} "
        f"abilities={counts['abilities_ai']} items={counts['items_ai']} "
        f"forms={counts['forms_ai']} gmax={counts['gmax_ai']} "
        f"overrides={counts['meta_overrides']}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
