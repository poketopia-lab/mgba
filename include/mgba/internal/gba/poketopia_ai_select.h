/* Copyright (c) 2026 Poketopia Lab
 *
 * Host-side competitive AI team-selection engine for emerald-poketopia.
 * Standalone C11 module shared between mGBA (Phase 2 HPTB RPC) and offline
 * CLI verification tools.
 *
 * Architecture flow:
 *   1. Analyze AI's own 6-mon roster from full runtime data (moves, ability,
 *      item, stats, tera) and extract exact 6x6 combo synergy & orphan risks.
 *   2. Analyze opponent's 6-mon roster strictly from public preview data
 *      (species + disclosed types only — hidden info is absent from the input
 *      struct by construction), inferring adoption context (combo pieces vs
 *      defensive type-complement pivots) for every species including minors.
 *   3. Project opponent's Top-K likely team-preview plans against AI's own
 *      public species/types (with plan-diversity enforcement).
 *   4. Exhaustively score every valid AI selection plan (up to 60 in Singles,
 *      90 in Doubles) against every projected opponent plan on lead pressure,
 *      team-level type complement, offensive coverage, combo viability vs
 *      disruption, and speed control.
 *   5. Blend Expected Value + Worst-Case (Minimax) score and deterministically
 *      return the rank-1 selection (exact tie-break by lexicographic indices).
 */
#ifndef GBA_POKETOPIA_AI_SELECT_H
#define GBA_POKETOPIA_AI_SELECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define POKE_AI_MAX_PARTY           6u
#define POKE_AI_MAX_MOVES           4u
#define POKE_AI_NUM_TYPES           21u
#define POKE_AI_MAX_SPECIES_CAP     2048u
#define POKE_AI_MAX_MOVES_CAP       1536u
#define POKE_AI_MAX_ABILITIES_CAP   512u
#define POKE_AI_MAX_ITEMS_CAP       1024u
#define POKE_AI_MAX_PAIR_OVERRIDES  128u
#define POKE_AI_MAX_OPP_TOP_K       8u
#define POKE_AI_MAX_PLANS           90u
#define POKE_AI_MAX_VARIANTS        3u

/* Selection variety contexts mirrored in HPTB offset 0x02F. */
#define POKE_AI_SELECT_CTX_DETERMINISTIC   0u /* Always pick rank-1 (legacy / tests) */
#define POKE_AI_SELECT_CTX_FIRST_MEETING   1u /* First encounter: 0x alt weight (rank-1) */
#define POKE_AI_SELECT_CTX_LOSS_RETRY      2u /* Post-loss retry: 0.6x alt weight */
#define POKE_AI_SELECT_CTX_REMATCH_VARIETY 3u /* Post-clear / rematch: 1.0x alt weight */

/* Disclosure policy mirroring include/custom/mgba_ext.h (enum TypeDisplayPolicy). */
#define POKE_AI_POLICY_PUBLIC       0u
#define POKE_AI_POLICY_BASE_ONLY    1u
#define POKE_AI_POLICY_HIDDEN       2u

/* Balance mode mask bits mirroring ROM CustomBalance_GetActiveModeMask(). */
#define POKE_AI_BALANCE_MASK_STATS_TYPES  (1u << 0)
#define POKE_AI_BALANCE_MASK_ABILITIES    (1u << 1)
#define POKE_AI_BALANCE_MASK_ITEMS        (1u << 2)
#define POKE_AI_BALANCE_MASK_MOVES        (1u << 3)
#define POKE_AI_BALANCE_MASK_BONUS_MOVES  (1u << 4)
#define POKE_AI_BALANCE_MASK_PASSIVE      (1u << 5)
#define POKE_AI_BALANCE_MASK_CHAMPIONS    (1u << 6)
#define POKE_AI_BALANCE_MASK_BALANCE_ALL  0x0Fu

/* Battle format constants. */
#define POKE_AI_FORMAT_SINGLES      0u
#define POKE_AI_FORMAT_DOUBLES      1u

/* Damage category constants matching emerald-poketopia include/constants/pokemon.h. */
#define POKE_AI_CAT_NONE            0u
#define POKE_AI_CAT_PHYSICAL        1u
#define POKE_AI_CAT_SPECIAL         2u
#define POKE_AI_CAT_STATUS          3u

/* Move target categories matching tools/poketopia_assets/ai_meta_gen.py. */
#define POKE_AI_MTARGET_SINGLE_FOE    0u
#define POKE_AI_MTARGET_ALL_FOES      1u
#define POKE_AI_MTARGET_FOES_AND_ALLY 2u
#define POKE_AI_MTARGET_ALLY_OR_SELF  3u
#define POKE_AI_MTARGET_SELF          4u
#define POKE_AI_MTARGET_FIELD_OR_SIDE 5u
#define POKE_AI_MTARGET_OTHER         6u

/* -------------------------------------------------------------------------
 * Bitmask constants — MUST stay bit-exact with ai_meta_gen.py
 * ------------------------------------------------------------------------- */

/* Move flags (uint64_t) */
#define POKE_AI_MFLAG_BEAT_UP            (1ULL << 0)
#define POKE_AI_MFLAG_MULTI_HIT          (1ULL << 1)
#define POKE_AI_MFLAG_ALWAYS_CRIT        (1ULL << 2)
#define POKE_AI_MFLAG_LOW_POW_WP_TRIGGER (1ULL << 3)
#define POKE_AI_MFLAG_SIMPLE_BEAM        (1ULL << 4)
#define POKE_AI_MFLAG_ABILITY_SWAP       (1ULL << 5)
#define POKE_AI_MFLAG_TRICK_ROOM         (1ULL << 6)
#define POKE_AI_MFLAG_TAILWIND           (1ULL << 7)
#define POKE_AI_MFLAG_SPEED_DROP         (1ULL << 8)
#define POKE_AI_MFLAG_REDIRECT           (1ULL << 9)
#define POKE_AI_MFLAG_FAKE_OUT           (1ULL << 10)
#define POKE_AI_MFLAG_PRIORITY_ATK       (1ULL << 11)
#define POKE_AI_MFLAG_TAUNT_DISRUPT      (1ULL << 12)
#define POKE_AI_MFLAG_WIDE_GUARD         (1ULL << 13)
#define POKE_AI_MFLAG_QUICK_GUARD        (1ULL << 14)
#define POKE_AI_MFLAG_PROTECT            (1ULL << 15)
#define POKE_AI_MFLAG_SETUP_ATK          (1ULL << 16)
#define POKE_AI_MFLAG_SETUP_SPA          (1ULL << 17)
#define POKE_AI_MFLAG_SETUP_BULK         (1ULL << 18)
#define POKE_AI_MFLAG_SCREENS            (1ULL << 19)
#define POKE_AI_MFLAG_WEATHER_SUN        (1ULL << 20)
#define POKE_AI_MFLAG_WEATHER_RAIN       (1ULL << 21)
#define POKE_AI_MFLAG_WEATHER_SAND       (1ULL << 22)
#define POKE_AI_MFLAG_WEATHER_SNOW       (1ULL << 23)
#define POKE_AI_MFLAG_TERRAIN_ELECTRIC   (1ULL << 24)
#define POKE_AI_MFLAG_TERRAIN_GRASSY     (1ULL << 25)
#define POKE_AI_MFLAG_TERRAIN_PSYCHIC    (1ULL << 26)
#define POKE_AI_MFLAG_TERRAIN_MISTY      (1ULL << 27)
#define POKE_AI_MFLAG_PIVOT              (1ULL << 28)
#define POKE_AI_MFLAG_PERISH_SONG        (1ULL << 29)
#define POKE_AI_MFLAG_TRAP               (1ULL << 30)
#define POKE_AI_MFLAG_SLEEP              (1ULL << 31)
#define POKE_AI_MFLAG_BURN               (1ULL << 32)
#define POKE_AI_MFLAG_HAZARD             (1ULL << 33)
#define POKE_AI_MFLAG_RECOVERY           (1ULL << 34)
#define POKE_AI_MFLAG_SPREAD_ATK         (1ULL << 35)
#define POKE_AI_MFLAG_ALLY_BOOST         (1ULL << 36)
#define POKE_AI_MFLAG_HAZE_PHAZE         (1ULL << 37)
#define POKE_AI_MFLAG_RAGE_FIST          (1ULL << 38)
#define POKE_AI_MFLAG_EXPANDING_FORCE    (1ULL << 39)
#define POKE_AI_MFLAG_HITS_ALLY          (1ULL << 40)
#define POKE_AI_MFLAG_STORED_POWER       (1ULL << 41)
#define POKE_AI_MFLAG_BODY_PRESS         (1ULL << 42)
#define POKE_AI_MFLAG_FOUL_PLAY          (1ULL << 43)
#define POKE_AI_MFLAG_CONTACT            (1ULL << 44)
#define POKE_AI_MFLAG_SOUND              (1ULL << 45)

/* Ability flags (uint64_t) */
#define POKE_AI_AFLAG_INTIMIDATE          (1ULL << 0)
#define POKE_AI_AFLAG_PRANKSTER           (1ULL << 1)
#define POKE_AI_AFLAG_SUN_SETTER          (1ULL << 2)
#define POKE_AI_AFLAG_RAIN_SETTER         (1ULL << 3)
#define POKE_AI_AFLAG_SAND_SETTER         (1ULL << 4)
#define POKE_AI_AFLAG_SNOW_SETTER         (1ULL << 5)
#define POKE_AI_AFLAG_SUN_ABUSER          (1ULL << 6)
#define POKE_AI_AFLAG_RAIN_ABUSER         (1ULL << 7)
#define POKE_AI_AFLAG_SAND_ABUSER         (1ULL << 8)
#define POKE_AI_AFLAG_SNOW_ABUSER         (1ULL << 9)
#define POKE_AI_AFLAG_ETERR_SETTER        (1ULL << 10)
#define POKE_AI_AFLAG_GTERR_SETTER        (1ULL << 11)
#define POKE_AI_AFLAG_PTERR_SETTER        (1ULL << 12)
#define POKE_AI_AFLAG_MTERR_SETTER        (1ULL << 13)
#define POKE_AI_AFLAG_ETERR_ABUSER        (1ULL << 14)
#define POKE_AI_AFLAG_GTERR_ABUSER        (1ULL << 15)
#define POKE_AI_AFLAG_JUSTIFIED_LIKE      (1ULL << 16)
#define POKE_AI_AFLAG_STEAM_ENGINE        (1ULL << 17)
#define POKE_AI_AFLAG_ANGER_POINT         (1ULL << 18)
#define POKE_AI_AFLAG_COMMANDER           (1ULL << 19)
#define POKE_AI_AFLAG_NEGATIVE_ABILITY    (1ULL << 20)
#define POKE_AI_AFLAG_NEUTRALIZING_GAS    (1ULL << 21)
#define POKE_AI_AFLAG_HIGH_VALUE_SWAP     (1ULL << 22)
#define POKE_AI_AFLAG_SIMPLE              (1ULL << 23)
#define POKE_AI_AFLAG_TELEPATHY           (1ULL << 24)
#define POKE_AI_AFLAG_ANTI_FLINCH         (1ULL << 25)
#define POKE_AI_AFLAG_ANTI_TAUNT          (1ULL << 26)
#define POKE_AI_AFLAG_PRIORITY_BLOCK      (1ULL << 27)
#define POKE_AI_AFLAG_SHADOW_TRAP         (1ULL << 28)
#define POKE_AI_AFLAG_GALE_WINGS          (1ULL << 29)
#define POKE_AI_AFLAG_DEFENSIVE_TRAIT     (1ULL << 30)
#define POKE_AI_AFLAG_OFFENSIVE_BOOST     (1ULL << 31)
#define POKE_AI_AFLAG_SURVIVE_OHKO        (1ULL << 32)
#define POKE_AI_AFLAG_UNSEEN_FIST         (1ULL << 33)
#define POKE_AI_AFLAG_REDIRECT_ABILITY    (1ULL << 34)
#define POKE_AI_AFLAG_CONTRARY            (1ULL << 35)
#define POKE_AI_AFLAG_CLEAR_BODY_LIKE     (1ULL << 36)
#define POKE_AI_AFLAG_DEFIANT_COMPETITIVE (1ULL << 37)
#define POKE_AI_AFLAG_POWDER_IMMUNE       (1ULL << 38)
#define POKE_AI_AFLAG_TYPE_IMMUNE         (1ULL << 39)
#define POKE_AI_AFLAG_WEATHER_SPEED       (1ULL << 40)

/* Item flags (uint32_t) */
#define POKE_AI_IFLAG_WEAKNESS_POLICY     (1u << 0)
#define POKE_AI_IFLAG_CHOICE_SCARF        (1u << 1)
#define POKE_AI_IFLAG_CHOICE_BAND         (1u << 2)
#define POKE_AI_IFLAG_CHOICE_SPECS        (1u << 3)
#define POKE_AI_IFLAG_FOCUS_SASH          (1u << 4)
#define POKE_AI_IFLAG_ASSAULT_VEST        (1u << 5)
#define POKE_AI_IFLAG_EVIOLITE            (1u << 6)
#define POKE_AI_IFLAG_MENTAL_HERB         (1u << 7)
#define POKE_AI_IFLAG_COVERT_CLOAK        (1u << 8)
#define POKE_AI_IFLAG_CLEAR_AMULET        (1u << 9)
#define POKE_AI_IFLAG_LIGHT_CLAY          (1u << 10)
#define POKE_AI_IFLAG_POWER_HERB          (1u << 11)
#define POKE_AI_IFLAG_LIFE_ORB            (1u << 12)
#define POKE_AI_IFLAG_BOOSTER_ENERGY      (1u << 13)
#define POKE_AI_IFLAG_TERRAIN_SEED        (1u << 14)
#define POKE_AI_IFLAG_AIR_BALLOON         (1u << 15)
#define POKE_AI_IFLAG_SAFETY_GOGGLES      (1u << 16)
#define POKE_AI_IFLAG_SLOW_ITEM           (1u << 17)
#define POKE_AI_IFLAG_MEGA_STONE          (1u << 18)
#define POKE_AI_IFLAG_Z_CRYSTAL           (1u << 19)

/* Species Role flags (uint64_t) */
#define POKE_AI_RFLAG_TR_SETTER           (1ULL << 0)
#define POKE_AI_RFLAG_TW_SETTER           (1ULL << 1)
#define POKE_AI_RFLAG_BEAT_UP_USER        (1ULL << 2)
#define POKE_AI_RFLAG_JUSTIFIED_TARGET    (1ULL << 3)
#define POKE_AI_RFLAG_CRIT_TRIGGER_USER   (1ULL << 4)
#define POKE_AI_RFLAG_ANGER_POINT_TARGET  (1ULL << 5)
#define POKE_AI_RFLAG_WP_TRIGGER_USER     (1ULL << 6)
#define POKE_AI_RFLAG_WP_RECEIVER         (1ULL << 7)
#define POKE_AI_RFLAG_SIMPLE_BEAM_USER    (1ULL << 8)
#define POKE_AI_RFLAG_ABILITY_SWAP_USER   (1ULL << 9)
#define POKE_AI_RFLAG_NEG_ABILITY_MON     (1ULL << 10)
#define POKE_AI_RFLAG_NEUTRALIZING_GAS    (1ULL << 11)
#define POKE_AI_RFLAG_SETUP_SWEEPER       (1ULL << 12)
#define POKE_AI_RFLAG_REDIRECTOR          (1ULL << 13)
#define POKE_AI_RFLAG_FAKE_OUT_USER       (1ULL << 14)
#define POKE_AI_RFLAG_INTIMIDATE          (1ULL << 15)
#define POKE_AI_RFLAG_SUN_SETTER          (1ULL << 16)
#define POKE_AI_RFLAG_RAIN_SETTER         (1ULL << 17)
#define POKE_AI_RFLAG_SAND_SETTER         (1ULL << 18)
#define POKE_AI_RFLAG_SNOW_SETTER         (1ULL << 19)
#define POKE_AI_RFLAG_SUN_ABUSER          (1ULL << 20)
#define POKE_AI_RFLAG_RAIN_ABUSER         (1ULL << 21)
#define POKE_AI_RFLAG_SAND_ABUSER         (1ULL << 22)
#define POKE_AI_RFLAG_SNOW_ABUSER         (1ULL << 23)
#define POKE_AI_RFLAG_ETERR_SETTER        (1ULL << 24)
#define POKE_AI_RFLAG_GTERR_SETTER        (1ULL << 25)
#define POKE_AI_RFLAG_PTERR_SETTER        (1ULL << 26)
#define POKE_AI_RFLAG_MTERR_SETTER        (1ULL << 27)
#define POKE_AI_RFLAG_TERRAIN_ABUSER      (1ULL << 28)
#define POKE_AI_RFLAG_DONDOZO             (1ULL << 29)
#define POKE_AI_RFLAG_TATSUGIRI           (1ULL << 30)
#define POKE_AI_RFLAG_TAUNT_USER          (1ULL << 31)
#define POKE_AI_RFLAG_WIDE_GUARD_USER     (1ULL << 32)
#define POKE_AI_RFLAG_QUICK_GUARD_USER    (1ULL << 33)
#define POKE_AI_RFLAG_SLEEP_USER          (1ULL << 34)
#define POKE_AI_RFLAG_SCREENS_USER        (1ULL << 35)
#define POKE_AI_RFLAG_PERISH_TRAPPER      (1ULL << 36)
#define POKE_AI_RFLAG_PIVOT_USER          (1ULL << 37)
#define POKE_AI_RFLAG_WALL_BULKY          (1ULL << 38)
#define POKE_AI_RFLAG_HAZARD_USER         (1ULL << 39)
#define POKE_AI_RFLAG_PRANKSTER           (1ULL << 40)
#define POKE_AI_RFLAG_PRIORITY_USER       (1ULL << 41)
#define POKE_AI_RFLAG_ANTI_FLINCH_TAUNT   (1ULL << 42)
#define POKE_AI_RFLAG_PRIORITY_BLOCKER    (1ULL << 43)
#define POKE_AI_RFLAG_DEFIANT_COMPETITIVE (1ULL << 44)
#define POKE_AI_RFLAG_SPREAD_SWEEPER      (1ULL << 45)
#define POKE_AI_RFLAG_TR_SWEEPER          (1ULL << 46)
#define POKE_AI_RFLAG_HIGH_VALUE_SWAP     (1ULL << 47)
#define POKE_AI_RFLAG_EXPANDING_FORCE     (1ULL << 48)
#define POKE_AI_RFLAG_STORED_POWER_USER   (1ULL << 49)
#define POKE_AI_RFLAG_ALLY_BOOST_USER     (1ULL << 50)
#define POKE_AI_RFLAG_WEATHER_MOVE_SETTER (1ULL << 51)

/* Detected pair-combo bitmask (uint32_t) used in both self & opponent analysis. */
#define POKE_AI_COMBO_BEAT_UP         (1u << 0)
#define POKE_AI_COMBO_CRIT_ANGER      (1u << 1)
#define POKE_AI_COMBO_SELF_WP         (1u << 2)
#define POKE_AI_COMBO_SIMPLE_BEAM     (1u << 3)
#define POKE_AI_COMBO_ABILITY_SWAP    (1u << 4)
#define POKE_AI_COMBO_COMMANDER       (1u << 5)
#define POKE_AI_COMBO_TRICK_ROOM      (1u << 6)
#define POKE_AI_COMBO_TAILWIND        (1u << 7)
#define POKE_AI_COMBO_WEATHER         (1u << 8)
#define POKE_AI_COMBO_TERRAIN         (1u << 9)
#define POKE_AI_COMBO_REDIRECT_SETUP  (1u << 10)
#define POKE_AI_COMBO_FAKE_OUT_SETUP  (1u << 11)
#define POKE_AI_COMBO_SCREENS_SETUP   (1u << 12)
#define POKE_AI_COMBO_PERISH_TRAP     (1u << 13)
#define POKE_AI_COMBO_SPREAD_IMMUNE   (1u << 14)
#define POKE_AI_COMBO_PIVOT_CYCLE     (1u << 15)
#define POKE_AI_COMBO_ALLY_BOOST      (1u << 16)
#define POKE_AI_COMBO_PAIR_OVERRIDE   (1u << 17)

/* Role score indices in PoketopiaAiSpeciesMeta.roleScores[]. */
enum PoketopiaAiRoleScoreIdx {
	POKE_AI_RS_PHYS_OFF = 0,
	POKE_AI_RS_SPEC_OFF = 1,
	POKE_AI_RS_PHYS_BULK = 2,
	POKE_AI_RS_SPEC_BULK = 3,
	POKE_AI_RS_SPEED_TIER = 4,
	POKE_AI_RS_TR_SCORE = 5,
	POKE_AI_RS_TW_SCORE = 6,
	POKE_AI_RS_SUPPORT = 7,
	POKE_AI_RS_DISRUPT = 8,
	POKE_AI_RS_SETUP = 9,
	POKE_AI_RS_WP_TARGET = 10,
	POKE_AI_RS_PIVOT = 11,
	POKE_AI_RS_COUNT = 12,
};

struct PoketopiaAiMoveMeta {
	uint8_t valid;
	uint8_t type;
	uint8_t category;
	uint8_t power;
	uint8_t accuracy;
	int8_t priority;
	uint8_t targetKind;
	uint64_t flags;
};

struct PoketopiaAiAbilityMeta {
	uint8_t valid;
	uint8_t immuneType;
	uint64_t flags;
};

struct PoketopiaAiItemMeta {
	uint8_t valid;
	uint32_t flags;
};

#define POKE_AI_MAX_FORM_ENTRIES    256u
#define POKE_AI_FORM_MEGA_ITEM      1u
#define POKE_AI_FORM_MEGA_MOVE      2u
#define POKE_AI_FORM_PRIMAL         3u
#define POKE_AI_FORM_ULTRA_BURST    4u
#define POKE_AI_FORM_FLAG_NO_ITEM_COST (1u << 0)

#define POKE_AI_GMAX_NONE           0u
#define POKE_AI_GMAX_AURORA_VEIL    1u
#define POKE_AI_GMAX_RESIDUAL_DOT   2u
#define POKE_AI_GMAX_PIERCE_PROTECT 3u
#define POKE_AI_GMAX_TEAM_HEAL_BUFF 4u
#define POKE_AI_GMAX_TRAP_STATUS    5u
#define POKE_AI_GMAX_HAZARD_FIELD   6u
#define POKE_AI_GMAX_OTHER          7u

/* Auto-extracted in-battle form-change metadata (Mega/Primal/Ultra Burst). */
struct PoketopiaAiFormMeta {
	uint16_t baseSpecies;
	uint16_t targetSpecies;
	uint16_t triggerId; /* Item ID for MEGA_ITEM/PRIMAL/ULTRA_BURST; Move ID for MEGA_MOVE */
	uint8_t kind;       /* POKE_AI_FORM_* */
	uint8_t flags;      /* POKE_AI_FORM_FLAG_* */
};

/* Auto-extracted Gigantamax signature move metadata indexed by base species ID. */
struct PoketopiaAiGmaxMeta {
	uint8_t valid;
	uint8_t moveType;
	uint8_t effectClass; /* POKE_AI_GMAX_* */
	uint16_t gmaxSpecies;
	uint16_t gmaxMoveId;
};

struct PoketopiaAiSpeciesMeta {
	uint8_t valid;
	uint8_t type1;
	uint8_t type2;
	uint8_t baseStats[6]; /* HP, Atk, Def, SpA, SpD, Spe */
	uint16_t abilities[3];
	uint8_t canEvolve;
	uint64_t roleFlags;
	uint32_t itemAffFlags;
	uint8_t roleScores[POKE_AI_RS_COUNT];

	/* Optional competitive meta override overlay (zero when not overridden). */
	int8_t metaThreatBonus;
	uint64_t metaExtraRoleFlags;
	uint16_t metaMoves[POKE_AI_MAX_MOVES];
	uint8_t metaMoveCount;
	uint8_t metaTeraTypes[2];
	int8_t metaTeraBonus;
	uint16_t metaPrefAbility;
	int8_t metaPrefAbilityBonus;
};

/*
 * Sparse balance-mode species override with precomputed role/stat views so
 * PoketopiaAiSelectTeam() remains strictly const and O(1) per lookup.
 */
struct PoketopiaAiBalanceSpeciesOverride {
	uint8_t valid;
	uint8_t baseStats[6];  /* 0 = keep vanilla base stat */
	uint8_t type1;         /* 0 = keep vanilla primary type */
	uint8_t type2;         /* 0 = keep vanilla secondary type */
	uint16_t abilities[3]; /* 0xFFFF = keep vanilla; 0 = ABILITY_NONE clears slot */
	struct PoketopiaAiSpeciesMeta statsOnlyMeta;     /* POKE_AI_BALANCE_MASK_STATS_TYPES */
	struct PoketopiaAiSpeciesMeta abilitiesOnlyMeta; /* POKE_AI_BALANCE_MASK_ABILITIES */
	struct PoketopiaAiSpeciesMeta fullBalanceMeta;   /* STATS_TYPES | ABILITIES */
};

struct PoketopiaAiPairOverride {
	uint16_t speciesA;
	uint16_t speciesB;
	int16_t bonus;
	char tag[32];
};

struct PoketopiaAiWeights {
	int32_t expectedWeightPct;
	int32_t worstCaseWeightPct;
	int32_t oppTopK;
	int32_t oppDiversityPenalty;

	int32_t leadDamageWeight;
	int32_t leadSpeedWeight;
	int32_t leadDisruptWeight;

	int32_t sharedWeaknessAllPenalty;
	int32_t sharedWeaknessMostPenalty;
	int32_t defensiveResistBonus;
	int32_t offenseWallStuckPenalty;
	int32_t offenseCoverageBonus;
	int32_t physSpecSkewPenalty;

	int32_t selfComboFullWeight;
	int32_t selfComboLeadBonusPct;
	int32_t selfComboOrphanPenalty;
	int32_t comboDisruptDampenPct;
	int32_t comboAntiDisruptRestorePct;

	int32_t noSpeedAnswerPenalty;
	int32_t speedControlMatchBonus;

	int32_t rosterHintBonus;

	int32_t singlesDeadDoublesMovePenalty;
	int32_t singlesLeadMatchupWeight;
};

struct PoketopiaAiDatabase {
	bool loaded;
	struct PoketopiaAiMoveMeta* moves;
	struct PoketopiaAiAbilityMeta* abilities;
	struct PoketopiaAiItemMeta* items;
	struct PoketopiaAiSpeciesMeta* species;
	struct PoketopiaAiPairOverride pairOverrides[POKE_AI_MAX_PAIR_OVERRIDES];
	uint16_t pairOverrideCount;
	struct PoketopiaAiFormMeta forms[POKE_AI_MAX_FORM_ENTRIES];
	uint16_t formCount;
	struct PoketopiaAiGmaxMeta* gmax; /* calloc(POKE_AI_MAX_SPECIES_CAP) */
	struct PoketopiaAiWeights weights;

	/* Optional sparse balance-mode overlays (NULL / count 0 when balance TSVs are absent). */
	uint16_t* balanceSpeciesIdx; /* 0 = none, else balanceSpeciesPool index + 1 */
	struct PoketopiaAiBalanceSpeciesOverride* balanceSpeciesPool;
	uint16_t balanceSpeciesCount;

	uint16_t* championsMoveIdx; /* 0 = none, else championsMovePool index + 1 */
	struct PoketopiaAiMoveMeta* championsMovePool;
	uint16_t championsMoveCount;

	uint16_t* balanceMoveIdx; /* 0 = none, else balanceMovePool index + 1 */
	struct PoketopiaAiMoveMeta* balanceMovePool;
	uint16_t balanceMoveCount;

	uint16_t* combinedMoveIdx; /* 0 = none, else combinedMovePool index + 1 (Champions + Balance overlap) */
	struct PoketopiaAiMoveMeta* combinedMovePool;
	uint16_t combinedMoveCount;

	/* Optional species passive ability table (NULL when passive_abilities.tsv is absent). */
	uint16_t* passiveAbilities; /* calloc(POKE_AI_MAX_SPECIES_CAP, sizeof(uint16_t)); 0 = ABILITY_NONE */
};

#define POKE_AI_GIMMICK_MASK_EXPLICIT  (1u << 0)
#define POKE_AI_GIMMICK_MEGA           (1u << 1)
#define POKE_AI_GIMMICK_ULTRA_BURST    (1u << 2)
#define POKE_AI_GIMMICK_Z_MOVE         (1u << 3)
#define POKE_AI_GIMMICK_DYNAMAX        (1u << 4)
#define POKE_AI_GIMMICK_TERA           (1u << 5)
#define POKE_AI_GIMMICK_ALL            0x3Eu

#define POKE_AI_SELF_GFLAG_GIGANTAMAX  (1u << 0)
#define POKE_AI_SELF_GFLAG_CAN_DYNAMAX (1u << 1)
#define POKE_AI_SLOT_NONE              0xFFu

#define POKE_AI_TERA_INTENT_AUTO       0u
#define POKE_AI_TERA_INTENT_DEFENSIVE  1u
#define POKE_AI_TERA_INTENT_OFFENSIVE  2u
#define POKE_AI_TERA_INTENT_STATUS     3u

struct PoketopiaAiGimmickPlan {
	uint8_t recMegaSlot;       /* 0..outCount-1 in selected party, or 0xFF */
	uint8_t recDmaxSlot;       /* 0..outCount-1 in selected party, or 0xFF */
	uint8_t recTeraSlot;       /* 0..outCount-1 in selected party, or 0xFF */
	uint8_t recZSlot;          /* 0..outCount-1 in selected party, or 0xFF */
	uint8_t recTeraIntent;     /* POKE_AI_TERA_INTENT_* */
	uint8_t oppPrimaryMegaIdx; /* 0..5 in oppParty, or 0xFF */
	uint8_t oppPrimaryDmaxIdx; /* 0..5 in oppParty, or 0xFF */
	uint8_t oppPrimaryTeraIdx; /* 0..5 in oppParty, or 0xFF */
};

/*
 * AI's own roster member (full runtime truth known to the AI trainer).
 */
struct PoketopiaAiMonFull {
	uint16_t species;
	uint16_t item;
	uint16_t ability;
	uint16_t moves[POKE_AI_MAX_MOVES];
	uint8_t teraType;
	uint8_t level;
	uint8_t type1;       /* Optional override; 0 falls back to species_battle_meta */
	uint8_t type2;       /* Optional override; 0 falls back to species_battle_meta */
	uint16_t stats[6];   /* HP, Atk, Def, SpA, SpD, Spe; 0 falls back to Lv50 standard */
	uint8_t gimmickFlags;/* POKE_AI_SELF_GFLAG_* */
};

/*
 * Opponent's roster member (STRICTLY public Team Preview info only).
 * Hidden fields (item, ability, moves, stats, tera) are intentionally excluded.
 */
struct PoketopiaAiMonPublic {
	uint16_t species;
	uint8_t type1;
	uint8_t type2;
	uint8_t typeDisplayPolicy; /* POKE_AI_POLICY_* */
	uint8_t level;
};

#define POKE_AI_PASSIVE_MASK_EXPLICIT (1u << 7)
#define POKE_AI_DECOY_MASK_EXPLICIT   (1u << 7)

#define POKE_AI_SELECT_SHEET_OPEN       (1u << 0)
#define POKE_AI_SELECT_SHEET_BO3        (1u << 1)
#define POKE_AI_SELECT_SHEET_GAME_SHIFT 2u
#define POKE_AI_SELECT_OTS_FLAG_VALID   (1u << 0)

struct PoketopiaAiMonOts {
	uint16_t item;
	uint16_t ability;
	uint16_t moves[POKE_AI_MAX_MOVES];
	uint8_t teraType;
	uint8_t nature;
	uint8_t gimmickFlags;
	uint8_t flags;
};

struct PoketopiaAiSelectRequest {
	uint8_t format;                  /* POKE_AI_FORMAT_SINGLES or POKE_AI_FORMAT_DOUBLES */
	uint8_t selfCount;               /* 1..6 valid entries in selfParty[] */
	uint8_t oppCount;                /* 1..6 valid entries in oppParty[] */
	uint8_t pickCount;               /* Desired picks (e.g. 3 for Singles, 4 for Doubles, clamped to selfCount) */
	uint8_t hintCoreMask;            /* Optional soft hint bitmask for fixed Colosseum cores; 0 if none */
	uint8_t aceReserveLast;          /* Non-zero in Singles to place highest-value closer in final slot when appropriate */
	uint8_t allowedGimmickMask;      /* POKE_AI_GIMMICK_* bitmask (0 = legacy ROM) */
	uint8_t balanceModeMask;         /* POKE_AI_BALANCE_MASK_* bitmask (0 = vanilla) */
	uint8_t selectionContext;        /* POKE_AI_SELECT_CTX_* (0 = strict rank-1 determinism) */
	uint8_t selfPassiveEligibleMask; /* Bit 7 = explicit mask active; bits 0..5 = eligible AI passive slots */
	uint8_t oppPassiveEligibleMask;  /* Bit 7 = explicit mask active; bits 0..5 = eligible player passive slots */
	uint8_t selfDecoyMask;           /* Bit 7 = explicit mask active; bits 0..5 = bluff/decoy AI slots */
	uint8_t sheetFlags;              /* POKE_AI_SELECT_SHEET_* (0 = Closed BO1) */
	uint8_t bo3PrevOppPickedMask;    /* Publicly observed opp slots brought in prior BO3 game(s) */
	uint8_t bo3PrevOppLeadMask;      /* Publicly observed opp slots led in prior BO3 game */
	uint32_t selectionSeed;          /* Non-zero RNG seed for close-margin top-3 weighted pick; 0 = rank-1 */
	struct PoketopiaAiMonFull selfParty[POKE_AI_MAX_PARTY];
	struct PoketopiaAiMonPublic oppParty[POKE_AI_MAX_PARTY];
	struct PoketopiaAiMonOts oppOts[POKE_AI_MAX_PARTY];
};

struct PoketopiaAiPlanSummary {
	uint8_t indices[POKE_AI_MAX_PARTY];
	uint8_t count;
	int32_t finalScore;
	int32_t expectedScore;
	int32_t worstCaseScore;
	int32_t leadAvg;
	int32_t defenseAvg;
	int32_t offenseAvg;
	int32_t comboAvg;
	uint32_t activeComboMask;
};

struct PoketopiaAiOppPlanSummary {
	uint8_t indices[POKE_AI_MAX_PARTY];
	uint8_t count;
	int32_t planScore;
	int32_t weightPermille; /* Probability weight out of 1000 */
	uint32_t comboMask;
};

struct PoketopiaAiSelectResult {
	bool ok;
	uint8_t outCount;
	uint8_t outIndices[POKE_AI_MAX_PARTY];
	struct PoketopiaAiGimmickPlan gimmickPlan;

	/* Diagnostic details for CLI inspection and offline tuning. */
	uint32_t detectedSelfComboMask;
	uint32_t detectedOppComboMask;
	int32_t oppContextThreat[POKE_AI_MAX_PARTY];
	int32_t oppComplementScore[POKE_AI_MAX_PARTY];
	uint16_t oppPrimaryAbility[POKE_AI_MAX_PARTY];
	uint8_t oppPredTera[POKE_AI_MAX_PARTY][2];
	uint8_t oppTopPlanCount;
	struct PoketopiaAiOppPlanSummary oppTopPlans[POKE_AI_MAX_OPP_TOP_K];
	uint8_t rankedSelfPlanCount;
	struct PoketopiaAiPlanSummary topSelfPlans[5];
	uint16_t totalSelfPlansEvaluated;
	uint8_t selectedVariantRank;                    /* 0 = rank-1, 1 = alt #1, 2 = alt #2 */
	uint8_t variantCandidateCount;                  /* Eligible close-margin variants (1..3) */
	uint16_t variantWeights[POKE_AI_MAX_VARIANTS];  /* Effective quadratic-decay weights */
};

/*
 * Populates outWeights with deterministic baseline scoring parameters.
 * Precondition: outWeights != NULL.
 */
void PoketopiaAiSetDefaultWeights(struct PoketopiaAiWeights* outWeights);

/*
 * Loads AI metadata TSVs (moves, abilities, items, species, weights, and
 * optionally forms_gimmick_meta.tsv, meta_overrides.tsv, abilities_symbols.tsv,
 * balance_species.tsv, balance_moves.tsv, and passive_abilities.tsv) from
 * assetsDir into db.
 *
 * Args:
 *   db: Target database struct owned by caller; must be released via PoketopiaAiDbDeinit.
 *   assetsDir: Directory containing generated TSV files.
 *   loadOverrides: Pass false to test pure automatic species derivation without meta_overrides.tsv.
 * Returns:
 *   true when species_battle_meta.tsv and moves_ai_meta.tsv load successfully; false on I/O or OOM error.
 *   Missing optional balance/passive TSVs leave their overlay pointers NULL without failing init.
 */
bool PoketopiaAiDbInit(struct PoketopiaAiDatabase* db, const char* assetsDir, bool loadOverrides);

/*
 * Releases heap buffers owned by db and zeroes the struct safely.
 * Precondition: db may be NULL or previously initialized/zeroed.
 */
void PoketopiaAiDbDeinit(struct PoketopiaAiDatabase* db);

/*
 * Runs deterministic rank-1 team selection using 3-stage role/context analysis
 * and Minimax + Expected-Value evaluation over opponent's Top-K projected plans.
 *
 * Args:
 *   db: Loaded AI database (must have db->loaded == true).
 *   req: Selection request containing AI's full party and opponent's public preview only.
 *   out: Output buffer receiving deterministic rank-1 indices and diagnostic breakdown.
 * Returns:
 *   true on success (out->ok == true and out->outCount > 0); false on invalid arguments or unloaded db.
 */
bool PoketopiaAiSelectTeam(
	const struct PoketopiaAiDatabase* db,
	const struct PoketopiaAiSelectRequest* req,
	struct PoketopiaAiSelectResult* out);

/*
 * Returns the Gen 6+ defensive type multiplier scaled by 4:
 *   0 = 0x, 1 = 0.25x, 2 = 0.5x, 4 = 1x, 8 = 2x, 16 = 4x.
 * Unknown/hidden defender types (type1 == 0) return neutral 4 (1x).
 */
uint8_t PoketopiaAiTypeEffX4(uint8_t atkType, uint8_t defType1, uint8_t defType2);

/*
 * Formats a detected POKE_AI_COMBO_* bitmask into a concise comma-separated ASCII label.
 * Always NUL-terminates buf when bufSize > 0.
 */
void PoketopiaAiFormatComboMask(uint32_t comboMask, char* buf, size_t bufSize);

/*
 * Returns species metadata matching balanceModeMask in O(1) without mutating db.
 *
 * Args:
 *   db: Loaded AI database (read-only; NULL-safe).
 *   balanceModeMask: POKE_AI_BALANCE_MASK_* bitmask (STATS_TYPES / ABILITIES select overlays).
 *   species: Numeric species ID.
 * Returns:
 *   Pointer to valid species metadata, or NULL when db/db->species is NULL or species is invalid.
 */
const struct PoketopiaAiSpeciesMeta* PoketopiaAiGetSpeciesMetaForMask(
	const struct PoketopiaAiDatabase* db,
	uint8_t balanceModeMask,
	uint16_t species);

/*
 * Returns move metadata matching balanceModeMask in O(1) without mutating db.
 *
 * Args:
 *   db: Loaded AI database (read-only; NULL-safe).
 *   balanceModeMask: POKE_AI_BALANCE_MASK_* bitmask (CHAMPIONS / MOVES select overlays).
 *   move: Numeric move ID.
 * Returns:
 *   Pointer to valid move metadata, or NULL when db/db->moves is NULL or move is invalid.
 */
const struct PoketopiaAiMoveMeta* PoketopiaAiGetMoveMetaForMask(
	const struct PoketopiaAiDatabase* db,
	uint8_t balanceModeMask,
	uint16_t move);

/*
 * Returns the active passive ability ID for species under balanceModeMask in O(1),
 * suppressing duplicate stacking when passive equals normalAbility.
 *
 * Args:
 *   db: Loaded AI database (read-only; NULL-safe).
 *   balanceModeMask: POKE_AI_BALANCE_MASK_* bitmask (bit 5 PASSIVE enables lookup).
 *   species: Numeric species ID.
 *   normalAbility: Runtime normal ability ID (pass 0u for species-level lookup).
 * Returns:
 *   Active passive ability ID (> 0), or 0u when disabled, absent, invalid, or duplicate.
 */
uint16_t PoketopiaAiGetPassiveForMask(
	const struct PoketopiaAiDatabase* db,
	uint8_t balanceModeMask,
	uint16_t species,
	uint16_t normalAbility);

#ifdef __cplusplus
}
#endif

#endif /* GBA_POKETOPIA_AI_SELECT_H */
