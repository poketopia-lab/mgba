/* Copyright (c) 2026 Poketopia Lab
 *
 * Host-side competitive Battle AI — Layer 1/2/3 set knowledge database and
 * public-observation Bayesian belief tracker for emerald-poketopia.
 *
 * Design guarantees:
 *   - Standalone ISO C11 module shared between mGBA (HPTL RPC worker) and
 *     offline CLI verification harnesses (tools/poketopia_assets/poketopia_battle_cli.c).
 *   - Reuses struct PoketopiaAiDatabase from poketopia_ai_select.h for base
 *     species/move/ability/item metadata, type chart, and Mega/Primal/G-Max forms.
 *   - Opponent hidden attributes (item, ability, moves, EVs, tera) are absent
 *     from PoketopiaAiBattleInitReq and PoketopiaAiBattleObsEvent by construction;
 *     beliefs are derived solely from Team Preview and public battle events.
 */
#ifndef GBA_POKETOPIA_AI_BATTLE_H
#define GBA_POKETOPIA_AI_BATTLE_H

#include <mgba/internal/gba/poketopia_ai_select.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define POKE_AIB_MAX_HYPOTHESES  16u
#define POKE_AIB_MAX_PARTY       6u
#define POKE_AIB_MAX_MOVES       4u
#define POKE_AIB_MAX_FLEX_MOVES  12u
#define POKE_AIB_POOL_ID_UNKNOWN 0xFFFFu

/* Format mask bits matching ai_battle_npc_sets.tsv / ai_battle_archetypes.tsv. */
#define POKE_AIB_FMT_MASK_SINGLES (1u << 0)
#define POKE_AIB_FMT_MASK_DOUBLES (1u << 1)

/* Layer 2 row kinds in ai_battle_archetypes.tsv. */
#define POKE_AIB_ARCH_KIND_ARCHETYPE     0u
#define POKE_AIB_ARCH_KIND_PARTNER_COMBO 1u

/* Public observation event IDs matching ROM enum CustomAiBattleEventType. */
#define POKE_AIB_EVT_SWITCH_IN        1u
#define POKE_AIB_EVT_MOVE_USED        2u
#define POKE_AIB_EVT_ABILITY_REVEALED 3u
#define POKE_AIB_EVT_ITEM_REVEALED    4u
#define POKE_AIB_EVT_ITEM_LOST        5u
#define POKE_AIB_EVT_GIMMICK_USED     6u
#define POKE_AIB_EVT_ILLUSION_BREAK   7u
#define POKE_AIB_EVT_FAINTED          8u

/* Event flag bits matching ROM CUSTOM_AIB_EVENT_FLAG_*. */
#define POKE_AIB_EVT_FLAG_PASSIVE (1u << 0)

/* Internal battle AI gimmick bitflags for hypotheses and reveal masks. */
#define POKE_AIB_GIMMICK_MEGA        (1u << 0)
#define POKE_AIB_GIMMICK_ZMOVE       (1u << 1)
#define POKE_AIB_GIMMICK_DYNAMAX     (1u << 2)
#define POKE_AIB_GIMMICK_TERA        (1u << 3)
#define POKE_AIB_GIMMICK_GMAX        (1u << 4)
#define POKE_AIB_GIMMICK_SPEED_ZERO  (1u << 5)
#define POKE_AIB_GIMMICK_ULTRA_BURST (1u << 6)

/* ROM enum Gimmick values passed in POKE_AIB_EVT_GIMMICK_USED arg0. */
#define POKE_AIB_ROM_GIMMICK_NONE        0u
#define POKE_AIB_ROM_GIMMICK_MEGA        1u
#define POKE_AIB_ROM_GIMMICK_ULTRA_BURST 2u
#define POKE_AIB_ROM_GIMMICK_Z_MOVE      3u
#define POKE_AIB_ROM_GIMMICK_DYNAMAX     4u
#define POKE_AIB_ROM_GIMMICK_TERA        5u

/* HPTL OP_INIT policy tiers and flags (mirrored in poketopia_ext.h). */
#ifndef POKE_AIB_POLICY_AUTO_MAX
#define POKE_AIB_POLICY_AUTO_MAX                  0u
#define POKE_AIB_POLICY_OPENING                   1u
#define POKE_AIB_POLICY_STANDARD                  2u
#define POKE_AIB_POLICY_OPTIMAL                   3u
#define POKE_AIB_POLICY_FLAG_NONE                 0u
#define POKE_AIB_POLICY_FLAG_DETERMINISTIC_SELECT (1u << 0)
#define POKE_AIB_POLICY_FLAG_DISABLE_HISTORY      (1u << 1)
#define POKE_AIB_SELF_FLAG_GMAX_FACTOR            (1u << 0)
#endif

/* HPTL OP_INIT initFlags bits (byte 0x00B of init payload; bit 0 = FAST_HEADLESS in poketopia_ext.h). */
#define POKE_AIB_INIT_FLAG_INVERSE       (1u << 1)
#define POKE_AIB_INIT_FLAG_OPEN_SHEET    (1u << 2) /* Symmetric Open Team Sheet (no EV/IV stats) */
#define POKE_AIB_INIT_FLAG_BO3_CARRYOVER (1u << 3) /* BO3 Game 2/3: preserve prior opp behavior history */
#define POKE_AIB_OTS_FLAG_VALID          (1u << 0)

/*
 * Regulation bucket tags for Layer 1 ai_battle_npc_sets.tsv rule_bucket column.
 * Used to weight cross-regulation priors during unknown-pool opponent inference.
 */
enum PoketopiaAiRuleBucket {
	POKE_AIB_RULE_NONE             = 0, /* Unspecified / legacy 14- or 17-column TSV */
	POKE_AIB_RULE_NO_GIMMICK       = 1, /* SUNSET_NO_GIMMICK */
	POKE_AIB_RULE_TERA             = 2, /* GATE_STD / SURVIVAL / NEON / FACTORY_LEADER */
	POKE_AIB_RULE_GS_TERA          = 3, /* CASTLE_GS */
	POKE_AIB_RULE_GIMMICK_ALL      = 4, /* Non-restricted 4-gimmick cup (GIMMICK_OPEN) */
	POKE_AIB_RULE_UNRESTRICTED_ALL = 5, /* STARVIEW_ALL */
	POKE_AIB_RULE_INVERSE          = 6, /* REVERSE_INVERSE */
	POKE_AIB_RULE_COUNT            = 7,
};

/* EV preset identifiers matching ai_battle_npc_sets.tsv ev_preset column (0..9). */
#define POKE_AIB_EV_BALANCED   0u
#define POKE_AIB_EV_FAST_ATK   1u
#define POKE_AIB_EV_FAST_SPA   2u
#define POKE_AIB_EV_BULKY_ATK  3u
#define POKE_AIB_EV_BULKY_SPA  4u
#define POKE_AIB_EV_PHYS_WALL  5u
#define POKE_AIB_EV_SPEC_WALL  6u
#define POKE_AIB_EV_MIXED_BULK 7u
#define POKE_AIB_EV_TR_ATK     8u
#define POKE_AIB_EV_TR_SPA     9u

#define POKE_AIB_WEIGHT_KEY_COUNT 38u

/*
 * Weight profile bucket selected from balanceModeMask (Passive x Balance 0..4).
 * Champions (bit 6) shares the base profile with bit 6 off.
 */
enum PoketopiaAiBattleWeightProfile {
	POKE_AIB_PROFILE_VANILLA = 0, /* Passive OFF, Balance 0..4 OFF (e.g. 0x00, 0x40) */
	POKE_AIB_PROFILE_PASSIVE = 1, /* Passive ON, Balance 0..4 OFF (e.g. 0x20, 0x60) */
	POKE_AIB_PROFILE_BALANCE = 2, /* Passive OFF, any Balance 0..4 ON (e.g. 0x0F, 0x1F, 0x5F) */
	POKE_AIB_PROFILE_FULL    = 3, /* Passive ON, any Balance 0..4 ON (e.g. 0x2F, 0x3F, 0x7F) */
	POKE_AIB_PROFILE_COUNT   = 4,
};

/*
 * Fixed-scale integer evaluation weights (100 = 1.0x baseline) matching all
 * 38 keys in battle_weights_singles.tsv and battle_weights_doubles.tsv.
 */
struct PoketopiaAiBattleWeights {
	/* Material & KO */
	int32_t koValue;
	int32_t hpPctDiff;
	int32_t expectedDamageWeight;
	int32_t killThreatBonus;
	int32_t faintRiskPenalty;
	int32_t speedAdvantageBonus;
	int32_t typeMatchupWeight;

	/* Switching & Anti-loop */
	int32_t switchBaseCost;
	int32_t switchStreakPenalty;
	int32_t switchSafeResistBonus;
	int32_t hazardSwitchPenalty;
	int32_t turnDecayPenalty;
	int32_t drawAvoidPenalty;

	/* Status & Boosts */
	int32_t boostOffenseWeight;
	int32_t boostDefenseWeight;
	int32_t boostSpeedWeight;
	int32_t burnPhysicalBonus;
	int32_t paraSpeedBonus;
	int32_t sleepFreezeBonus;
	int32_t toxicStallBonus;

	/* Field & Screens */
	int32_t weatherSynergyBonus;
	int32_t terrainSynergyBonus;
	int32_t trickRoomSynergyBonus;
	int32_t tailwindSynergyBonus;
	int32_t screenActiveBonus;
	int32_t hazardSetBonus;

	/* Gimmicks */
	int32_t gimmickSaveBonus;
	int32_t megaTempoBonus;
	int32_t zmoveKoBonus;
	int32_t dynamaxHpTempoBonus;
	int32_t teraDefensiveFlipBonus;
	int32_t teraStabBurstBonus;

	/* Doubles & Tactics */
	int32_t protectReadBonus;
	int32_t protectWastePenalty;
	int32_t fakeoutRespectWeight;
	int32_t spreadPressureWeight;
	int32_t redirectSupportBonus;
	int32_t partnerComboBonus;
};

/* Layer 1 entry parsed from ai_battle_npc_sets.tsv. */
struct PoketopiaAiNpcSetEntry {
	uint16_t species;
	uint16_t poolId;
	uint8_t formatMask;
	uint8_t nature;
	uint8_t teraType;
	uint8_t evPreset;
	uint16_t ability;
	uint16_t item;
	uint16_t moves[POKE_AIB_MAX_MOVES];
	uint8_t gimmickFlags;
	uint16_t weight;
	uint8_t slotId;
	uint8_t reqModeMask;
	uint8_t overlayPriority;
	uint8_t ruleBucket; /* enum PoketopiaAiRuleBucket (0 = legacy unspecified) */
};

/* Layer 2 entry parsed from ai_battle_archetypes.tsv (ARCHETYPE / PARTNER_COMBO). */
struct PoketopiaAiArchetypeEntry {
	uint8_t kind;
	uint8_t formatMask;
	uint16_t species;
	uint16_t partnerSpecies;
	uint16_t ability;
	uint16_t item;
	uint8_t teraType;
	uint8_t reqMoveCount;
	uint16_t reqMoves[POKE_AIB_MAX_MOVES];
	uint8_t flexMoveCount;
	uint16_t flexMoves[POKE_AIB_MAX_FLEX_MOVES];
	uint16_t partnerItem;
	uint16_t priorWeight;
	uint8_t reqModeMask;
};

/* Optional held-item balance override parsed from balance_items.tsv. */
struct PoketopiaAiBattleBalanceItem {
	bool valid;
	uint16_t holdEffectParam;
	uint8_t flags;
};

/* Optional curated bonus moves per species parsed from ai_battle_bonus_moves.tsv. */
struct PoketopiaAiBattleBonusMoves {
	uint8_t count;
	uint16_t moves[POKE_AIB_MAX_MOVES];
};

/* Layer 3 entry parsed from ai_battle_species_builds.tsv. */
struct PoketopiaAiSpeciesBuildEntry {
	uint16_t species;
	uint8_t formatMask;
	uint8_t teraType;
	uint16_t ability;
	uint16_t item;
	uint16_t moves[POKE_AIB_MAX_MOVES];
	uint32_t learnsetStart;
	uint16_t learnsetCount;
};

/*
 * Dynamically resolved ability IDs loaded optionally from abilities_symbols.tsv
 * so the simulator never hardcodes brittle numeric ability indices.
 */
struct PoketopiaAiSimAbilityIds {
	uint16_t unseenFist;
	uint16_t piercingDrill;
	uint16_t adaptability;
	uint16_t gorillaTactics;
	uint16_t multiscale;
	uint16_t shadowShield;
	uint16_t teraShell;
	uint16_t guts;
	uint16_t hugePower;
	uint16_t purePower;
	uint16_t furCoat;
	uint16_t iceScales;
	uint16_t technician;
	uint16_t toughClaws;
	uint16_t sheerForce;
	uint16_t magicGuard;
	uint16_t unaware;
	uint16_t levitate;
	uint16_t chlorophyll;
	uint16_t swiftSwim;
	uint16_t sandRush;
	uint16_t slushRush;
	uint16_t surgeSurfer;
	uint16_t quickFeet;
	uint16_t innerFocus;
	uint16_t oblivious;
	uint16_t ownTempo;
	uint16_t scrappy;
	uint16_t mindsEye;
	uint16_t infiltrator;
	uint16_t sturdy;
	uint16_t flashFire;
	uint16_t ironFist;
	uint16_t solarPower;
	uint16_t sandForce;
	uint16_t prankster;
	uint16_t intimidate;
	uint16_t contrary;
	uint16_t simple;
	/* Suppression, balance, and interaction abilities resolved from abilities_symbols.tsv. */
	uint16_t moldBreaker;
	uint16_t turboblaze;
	uint16_t teravolt;
	uint16_t neutralizingGas;
	uint16_t slowStart;
	uint16_t victoryStar;
	uint16_t unnerve;
	uint16_t asOneIceRider;
	uint16_t asOneShadowRider;
	uint16_t klutz;
	uint16_t ripen;
	uint16_t cloudNine;
	uint16_t airLock;
	uint16_t battleArmor;
	uint16_t shellArmor;
	uint16_t compoundEyes;
	uint16_t hustle;
	uint16_t thickFat;
	uint16_t waterAbsorb;
	uint16_t drySkin;
	uint16_t stormDrain;
	uint16_t voltAbsorb;
	uint16_t lightningRod;
	uint16_t motorDrive;
	uint16_t sapSipper;
	uint16_t earthEater;
	uint16_t stalwart;
	uint16_t propellerTail;
	uint16_t wonderGuard;
	uint16_t disguise;
	uint16_t superLuck;
	uint16_t sandVeil;
	uint16_t snowCloak;
	/* All 11 Poketopia original custom abilities. */
	uint16_t customFrostAura;
	uint16_t customTempestVeil;
	uint16_t customLunarGuard;
	uint16_t customChronoStep;
	uint16_t customIronWill;
	uint16_t customSolarBloom;
	uint16_t customArcaneLens;
	uint16_t customVenomCloak;
	uint16_t customMysticChorus;
	uint16_t customFastEater;
	uint16_t customLastSpark;
	/* Phase 3 parity abilities (dead-flag fixes, 792-pool synergies, and key passives). */
	uint16_t toxicBoost;
	uint16_t poisonHeal;
	uint16_t protosynthesis;
	uint16_t quarkDrive;
	uint16_t regenerator;
	uint16_t swordOfRuin;
	uint16_t beadsOfRuin;
	uint16_t tabletsOfRuin;
	uint16_t vesselOfRuin;
	uint16_t supremeOverlord;
	uint16_t goodAsGold;
	uint16_t armorTail;
	uint16_t dazzling;
	uint16_t queenlyMajesty;
	uint16_t filter;
	uint16_t prismArmor;
	uint16_t solidRock;
	uint16_t purifyingSalt;
	uint16_t thermalExchange;
	uint16_t hadronEngine;
	uint16_t orichalcumPulse;
	uint16_t intrepidSword;
	uint16_t dauntlessShield;
	uint16_t defiant;
	uint16_t competitive;
	uint16_t darkAura;
	uint16_t fairyAura;
	uint16_t friendGuard;
	uint16_t galeWings;
	uint16_t magicBounce;
	uint16_t stamina;
	uint16_t weakArmor;
	uint16_t sharpness;
	uint16_t strongJaw;
	uint16_t soulHeart;
	uint16_t moxie;
	uint16_t chillingNeigh;
	uint16_t grimNeigh;
	uint16_t beastBoost;
	uint16_t mirrorArmor;
	uint16_t toxicDebris;
	uint16_t download;
	uint16_t roughSkin;
	uint16_t ironBarbs;
	uint16_t skillLink;
	uint16_t rockHead;
	uint16_t seedSower;
	uint16_t staticAb;
	uint16_t flameBody;
	uint16_t naturalCure;
	uint16_t noGuard;
	uint16_t overgrow;
	uint16_t blaze;
	uint16_t torrent;
	uint16_t swarm;
	uint16_t zeroToHero;
	uint16_t shadowTag;
	uint16_t commander;
	uint16_t telepathy;
	uint16_t protean;
	uint16_t libero;
	uint16_t soundproof;
	uint16_t immunity;
	uint16_t limber;
	uint16_t waterVeil;
	uint16_t heatproof;
	uint16_t pastelVeil;
	uint16_t windRider;
	uint16_t corrosion;
	uint16_t analytic;
	uint16_t triage;
	uint16_t electromorphosis;
	uint16_t guardDog;
	uint16_t berserk;
	uint16_t pressure;
	uint16_t cursedBody;
	uint16_t badDreams;
	uint16_t emergencyExit;
	uint16_t wimpOut;
	uint16_t trace;
	uint16_t multitype;
	uint16_t teraShift;
	uint16_t unburden;
	uint16_t gluttony;
};

/*
 * Loaded 3-layer Battle AI knowledge database.
 * Ownership: baseDb is borrowed and must outlive bdb. All dynamic arrays are
 * owned by bdb and freed by PoketopiaAiBattleDbDeinit().
 */
struct PoketopiaAiBattleDatabase {
	const struct PoketopiaAiDatabase* baseDb;
	bool loaded;

	/* Layer 1: Colosseum NPC constructed sets grouped by species via CSR arrays. */
	struct PoketopiaAiNpcSetEntry* npcSets;
	uint32_t npcSetCount;
	uint32_t* npcSetStart;
	uint16_t* npcSetLen;

	/* Layer 2: Archetypes and partner-conditioned combos grouped by species. */
	struct PoketopiaAiArchetypeEntry* archetypes;
	uint32_t archetypeCount;
	uint32_t* archStart;
	uint16_t* archLen;

	/* Layer 3: Auto-derived 4-move builds and sorted legal learnsets per species/format. */
	struct PoketopiaAiSpeciesBuildEntry* speciesBuilds;
	uint32_t speciesBuildCount;
	uint16_t* learnsetPool;
	uint32_t learnsetPoolCount;
	int32_t* buildIdxSingles; /* [POKE_AI_MAX_SPECIES_CAP], -1 if absent */
	int32_t* buildIdxDoubles; /* [POKE_AI_MAX_SPECIES_CAP], -1 if absent */

	struct PoketopiaAiBattleWeights weightsSingles;
	struct PoketopiaAiBattleWeights weightsDoubles;
	struct PoketopiaAiBattleWeights weightsProfiles[2][POKE_AIB_PROFILE_COUNT];
	uint8_t profileLoadedMask[2]; /* Bit p set when profile p was loaded from TSV or reload API. */
	struct PoketopiaAiSimAbilityIds simAbilities;

	/* Optional mode-asset tables (NULL / count 0 when source TSVs are absent). */
	struct PoketopiaAiBattleBalanceItem* balanceItems; /* [POKE_AI_MAX_ITEMS_CAP] */
	uint16_t balanceItemCount;
	struct PoketopiaAiBattleBonusMoves* bonusMoves;    /* [POKE_AI_MAX_SPECIES_CAP] */
	uint16_t bonusMoveSpeciesCount;
};

/* One weighted candidate set hypothesis for an opponent party slot. */
struct PoketopiaAiSetHypothesis {
	uint16_t ability;
	uint16_t item;
	uint16_t moves[POKE_AIB_MAX_MOVES];
	uint8_t teraType;
	uint8_t nature;
	uint8_t evPreset;
	uint8_t gimmickFlags;
	uint8_t knownMoveMask;      /* Bit m set when moves[m] has been publicly revealed. */
	uint16_t posteriorPermille; /* Normalized across slot hypotheses to sum to 1000. */
	uint32_t priorScore;        /* Unnormalized prior weight preserved across updates. */
};

/* Per-slot Bayesian belief state derived strictly from public preview and events. */
struct PoketopiaAiOppBeliefSlot {
	uint16_t species;
	uint8_t level;
	uint8_t publicType1;
	uint8_t publicType2;
	uint8_t revealPolicy;
	uint16_t revealedAbility;
	uint16_t revealedPassiveAbility;
	uint16_t passivePriorPermille; /* 0..1000 passive prior: 0 off/none, 750 unrevealed, 1000 locked. */
	uint16_t revealedItem;     /* Active currently revealed item (0 when lost/unknown). */
	uint16_t everRevealedItem; /* Pre-loss revealed item retained for hypothesis consistency. */
	uint16_t revealedMoves[POKE_AIB_MAX_MOVES];
	uint8_t revealedMoveCount;
	uint8_t revealedTeraType;
	uint8_t revealedGimmickMask;
	uint8_t itemKnockedOrLost;
	uint8_t illusionBroken;
	uint8_t fainted;
	uint8_t seen;
	uint8_t fallbackTriggered;
	uint8_t hypCount;
	struct PoketopiaAiSetHypothesis hyps[POKE_AIB_MAX_HYPOTHESES];
};

/* Full-knowledge snapshot of one AI-controlled party member (mirrors HPTL SelfMon). */
struct PoketopiaAiBattleSelfSlot {
	uint16_t species;
	uint16_t item;
	uint16_t ability;
	uint16_t passiveAbility;
	uint16_t moves[POKE_AIB_MAX_MOVES];
	uint32_t status1;
	uint16_t curHp;
	uint16_t maxHp;
	uint16_t stats[5]; /* Atk, Def, SpA, SpD, Spe */
	uint8_t pp[POKE_AIB_MAX_MOVES];
	uint8_t level;
	uint8_t teraType;
	uint8_t nature;
	uint8_t gimmickFlags;
	uint8_t evPreset;
	uint8_t monFlags;
};

/* Public Open Team Sheet slot for one opponent mon (strictly NO EV/IV/stats). */
struct PoketopiaAiBattleOtsSlot {
	uint16_t item;
	uint16_t ability;
	uint16_t moves[POKE_AIB_MAX_MOVES];
	uint8_t teraType;
	uint8_t nature;
	uint8_t gimmickFlags;
	uint8_t flags;
};

/* Public session initialization request (no hidden opponent attributes). */
struct PoketopiaAiBattleInitReq {
	uint32_t battleSeed;
	uint8_t format; /* POKE_AI_FORMAT_SINGLES or POKE_AI_FORMAT_DOUBLES */
	uint8_t oppCount;
	uint8_t selfCount;
	uint8_t actingSide; /* 0 = player side, 1 = enemy/AI side */
	uint8_t balanceModeMask;
	uint8_t allowedGimmickMask;
	uint8_t policyTier;  /* POKE_AIB_POLICY_* (0 = AUTO_MAX -> OPTIMAL) */
	uint8_t aiStyleHint; /* 0..5 Colosseum archetype hint */
	uint8_t policyFlags; /* POKE_AIB_POLICY_FLAG_* (0 = strict non-peeking) */
	uint8_t initFlags;   /* POKE_AIB_INIT_FLAG_* (0 = normal non-inverse rules) */
	uint16_t poolId; /* POKE_AIB_POOL_ID_UNKNOWN (0xFFFF) when unknown */
	uint16_t oppSpecies[POKE_AIB_MAX_PARTY];
	uint8_t oppLevel[POKE_AIB_MAX_PARTY];
	uint8_t oppType1[POKE_AIB_MAX_PARTY];
	uint8_t oppType2[POKE_AIB_MAX_PARTY];
	uint8_t oppRevealPolicy[POKE_AIB_MAX_PARTY];
	uint16_t oppPublicPassive[POKE_AIB_MAX_PARTY];
	struct PoketopiaAiBattleOtsSlot oppOts[POKE_AIB_MAX_PARTY];
};

/* Public battle event input mirroring HPTL struct PoketopiaAiBattleEvent. */
struct PoketopiaAiBattleObsEvent {
	uint32_t eventSeq;
	uint8_t eventType; /* POKE_AIB_EVT_* */
	uint8_t battler;   /* GBA battler ID (0..3); 0xFF skips side check */
	uint8_t partySlot; /* Party slot index (0..5) */
	uint8_t flags;     /* POKE_AIB_EVT_FLAG_* */
	uint16_t arg0;
	uint16_t arg1;
	uint16_t arg2;
	uint16_t arg3;
};

/*
 * Per-battle public opponent behavior counters updated strictly from observed
 * MOVE_USED / SWITCH_IN / FAINTED events matched against pre-turn active threat
 * snapshots. Stored purely in host memory (zero ROM EWRAM / HPTL ABI cost).
 */
struct PoketopiaAiOppBehaviorHistory {
	uint8_t threatProtectOps;      /* Turns an opp flank faced fasterLethal with protectStreak == 0 */
	uint8_t threatProtectUses;     /* Subset of threatProtectOps where opp chose single-target Protect */
	uint8_t normalProtectOps;      /* Non-threat turns with protectStreak == 0 */
	uint8_t normalProtectUses;     /* Subset of normalProtectOps where opp chose single-target Protect */
	uint8_t doubleProtectOps;      /* Turns an opp flank had protectStreak == 1 */
	uint8_t doubleProtectUses;     /* Subset of doubleProtectOps where opp attempted 2x Protect */
	uint8_t voluntarySwitchCount;  /* Observed voluntary switches by opponent */
	uint8_t pendingThreatMask;     /* Bit f: opp flank f faced fasterLethal before current turn */
	uint8_t pendingStreak1Mask;    /* Bit f: opp flank f had protectStreak == 1 before current turn */
	uint8_t pendingResolvedMask;   /* Bit f: flank f already counted for current turn (anti double-count) */
	uint8_t pendingActiveSlot[2];  /* Party slot (0..5) or 0xFF when empty */
};

/*
 * Mutable per-battle host belief session.
 * Ownership: db is borrowed from PoketopiaAiBattleSessionInit() and must outlive sess.
 */
struct PoketopiaAiBattleSession {
	const struct PoketopiaAiBattleDatabase* db;
	uint32_t battleSeed;
	uint32_t lastEventSeq;
	uint8_t format;
	uint8_t actingSide;
	uint8_t oppCount;
	uint8_t selfCount;
	uint8_t balanceModeMask;
	uint8_t allowedGimmickMask;
	uint8_t policyTier;
	uint8_t aiStyleHint;
	uint8_t policyFlags;
	uint8_t initFlags;
	uint8_t openSheet; /* 1 when initialized from Open Team Sheet (no EV/IV stats) */
	uint8_t oppGimmickUsedMask;
	uint8_t selfGimmickUsedMask;
	uint16_t poolId;
	uint16_t lastThinkTurn;
	uint8_t lastThinkValid;
	uint8_t freshlySwitchedMask[2]; /* Bit partySlot set on SWITCH_IN until recorded on a THINK turn */
	uint8_t activeTurnsOnField[2][POKE_AIB_MAX_PARTY];
	uint8_t activePartySlotPrev[2][2]; /* [simSide][flank]; 0xFF when empty */
	uint8_t activeDynamaxTurns[2][POKE_AIB_MAX_PARTY]; /* 0 inactive, 1..3 remaining */
	struct PoketopiaAiOppBehaviorHistory oppBehavior;
	struct PoketopiaAiBattleSelfSlot self[POKE_AIB_MAX_PARTY];
	struct PoketopiaAiOppBeliefSlot opp[POKE_AIB_MAX_PARTY];
};

/* Determinized opponent Pokemon instance ready for the Task 8 combat simulator. */
struct PoketopiaSimOppMon {
	uint16_t species;
	uint16_t ability;
	uint16_t passiveAbility;
	uint16_t item; /* 0 when unknown/empty or cleared by itemKnockedOrLost */
	uint16_t moves[POKE_AIB_MAX_MOVES];
	uint16_t stats[6]; /* HP, Atk, Def, SpA, SpD, Spe */
	uint8_t level;
	uint8_t type1;
	uint8_t type2;
	uint8_t teraType;
	uint8_t nature;
	uint8_t evPreset;
	uint8_t gimmickFlags;
	uint8_t fainted;
};

/*
 * Populates outW with compiled baseline integer weights for the given format.
 *
 * Args:
 *   outW: Destination weight struct (ignored if NULL).
 *   format: POKE_AI_FORMAT_SINGLES or POKE_AI_FORMAT_DOUBLES.
 * Preconditions:
 *   outW != NULL for effect.
 * Postconditions:
 *   All 38 fields of *outW hold deterministic fixed-scale integer values.
 */
void PoketopiaAiBattleSetDefaultWeights(struct PoketopiaAiBattleWeights* outW, uint8_t format);

/*
 * Parses a 38-key <key>\t<int> battle weights TSV file atomically into outW.
 *
 * Args:
 *   outW: Destination struct, overwritten only when parsing succeeds completely.
 *   path: Filesystem path to the TSV file.
 * Returns:
 *   true when the file exists, has no malformed/duplicate/unknown lines, and
 *   defines all 38 weight keys; false otherwise (outW remains unchanged).
 */
bool PoketopiaAiBattleLoadWeightsTsv(struct PoketopiaAiBattleWeights* outW, const char* path);

/*
 * Classifies balanceModeMask into one of the four battle weight profiles.
 * Checks POKE_AI_BALANCE_MASK_PASSIVE for the passive axis and bits 0..4
 * (BALANCE_ALL | BONUS_MOVES) for the balance axis; bit 6 (CHAMPIONS) is ignored.
 */
enum PoketopiaAiBattleWeightProfile PoketopiaAiBattleResolveWeightProfile(uint8_t balanceModeMask);

/*
 * Returns the active weight vector for (format, balanceModeMask) using the
 * deterministic fallback chain:
 *   VANILLA -> VANILLA
 *   PASSIVE -> PASSIVE | VANILLA
 *   BALANCE -> BALANCE | VANILLA
 *   FULL    -> FULL | BALANCE | PASSIVE | VANILLA
 *
 * Args:
 *   bdb: Loaded Battle AI database (returns NULL when bdb == NULL).
 *   format: POKE_AI_FORMAT_SINGLES or POKE_AI_FORMAT_DOUBLES.
 *   balanceModeMask: POKE_AI_BALANCE_MASK_* bitmask.
 */
const struct PoketopiaAiBattleWeights* PoketopiaAiBattleGetWeightsForMode(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t format,
	uint8_t balanceModeMask);

/*
 * Loads the 3-layer Battle AI set knowledge TSVs and Singles/Doubles weights
 * from assetsDir into bdb, reusing baseDb for shared ROM metadata.
 *
 * Args:
 *   bdb: Destination database owned by caller; release via PoketopiaAiBattleDbDeinit.
 *   baseDb: Already-loaded PoketopiaAiDatabase (borrowed; must outlive bdb).
 *   assetsDir: Directory containing ai_battle_*.tsv and battle_weights_*.tsv.
 * Returns:
 *   true when baseDb->loaded is true, ai_battle_species_builds.tsv loads
 *   successfully, and any present Layer 1/2/weights files parse cleanly; false
 *   on invalid arguments, missing Layer 3 TSV, malformed present file, or OOM.
 */
bool PoketopiaAiBattleDbInit(
	struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiDatabase* baseDb,
	const char* assetsDir);

/*
 * Frees all heap allocations owned by bdb and zeroes the struct safely.
 * Does not free bdb->baseDb.
 *
 * Preconditions:
 *   bdb may be NULL, zero-initialized, or previously initialized.
 */
void PoketopiaAiBattleDbDeinit(struct PoketopiaAiBattleDatabase* bdb);

/*
 * Initializes a new battle belief session from public preview metadata only.
 * Generates 3-layer priors (Layer 2 partner combos & archetypes, Layer 1 NPC
 * constructed sets with pool-ID boost, Layer 3 fallback baseline) and normalizes
 * every valid slot's posteriorPermille to sum to exact 1000.
 * Safely skips species == 0 holes inside 0..POKE_AIB_MAX_PARTY-1.
 *
 * Args:
 *   sess: Caller-owned session to reset and populate (ignored if NULL).
 *   bdb: Loaded 3-layer database (borrowed; must outlive sess).
 *   req: Public initialization payload (no hidden opponent fields).
 */
void PoketopiaAiBattleSessionInit(
	struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleInitReq* req);

/*
 * Merges a chunk of AI-controlled party slots into sess->self[] without
 * disturbing slots outside [slotOffset, slotOffset + monCount).
 * Slots whose species == 0 clear the corresponding destination slot safely.
 *
 * Args:
 *   sess: Active session (ignored if NULL).
 *   slotOffset: Starting party index (0..POKE_AIB_MAX_PARTY-1).
 *   monCount: Number of elements in mons[] (clamped to remaining party slots).
 *   mons: Source array of monCount full-knowledge self snapshots.
 */
void PoketopiaAiBattleSessionSyncSelf(
	struct PoketopiaAiBattleSession* sess,
	uint8_t slotOffset,
	uint8_t monCount,
	const struct PoketopiaAiBattleSelfSlot* mons);

/*
 * Applies one public battle event idempotently to the session belief state.
 * Events with eventSeq != 0 && eventSeq <= sess->lastEventSeq are ignored.
 * Self-side battler events update only selfGimmickUsedMask (for GIMMICK_USED)
 * and never alter opponent belief slots. Empty species == 0 opponent slots are
 * skipped safely. If new evidence eliminates every prior hypothesis, rebuilds
 * 2..4 fallback hypotheses from Layer 3 while preserving all revealed facts
 * and renormalizing posteriorPermille to exact 1000.
 *
 * Args:
 *   sess: Active session initialized by PoketopiaAiBattleSessionInit.
 *   ev: Public event payload (ignored if NULL or eventType == 0).
 */
void PoketopiaAiBattleSessionObserve(
	struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleObsEvent* ev);

/*
 * Draws one determinized opponent roster sample from each slot's current
 * posterior distribution using xorshift32 on *rngState.
 * Guarantees revealed moves/ability/tera match exactly, clears active item to 0
 * when itemKnockedOrLost is set, and computes level-accurate Gen 3+ stats from
 * base stats, EV preset, nature, and optional Speed-0 IV flag.
 *
 * Args:
 *   sess: Active belief session.
 *   bdb: Loaded 3-layer database (may be NULL if sess->db is set).
 *   rngState: Mutable PRNG state advanced per sampled slot.
 *   outOpp: Output array of POKE_AIB_MAX_PARTY determinized opponent mons.
 */
void PoketopiaAiBattleBuildDeterminizedSample(
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleDatabase* bdb,
	uint32_t* rngState,
	struct PoketopiaSimOppMon outOpp[POKE_AIB_MAX_PARTY]);

/* =========================================================================
 * 4-Gimmick ROM-Parity Battle Simulator (zero heap allocation, value-copyable)
 * ========================================================================= */

#define POKE_SIM_MAX_FLANKS      2u
#define POKE_SIM_SLOT_NONE       0xFFu
#define POKE_SIM_DYNAMAX_TURNS   3u
#define POKE_SIM_MAX_TRACE_LOG   16u

/* Action types for PoketopiaSimSlotAction.actionType. */
#define POKE_SIM_ACT_MOVE        0u
#define POKE_SIM_ACT_SWITCH      1u
#define POKE_SIM_ACT_NONE        2u

/* Weather values matching Poketopia AI select engine. */
#define POKE_SIM_WEATHER_NONE    0u
#define POKE_SIM_WEATHER_SUN     1u
#define POKE_SIM_WEATHER_RAIN    2u
#define POKE_SIM_WEATHER_SAND    3u
#define POKE_SIM_WEATHER_SNOW    4u

/* Terrain values matching Poketopia AI select engine. */
#define POKE_SIM_TERRAIN_NONE     0u
#define POKE_SIM_TERRAIN_ELECTRIC 1u
#define POKE_SIM_TERRAIN_GRASSY   2u
#define POKE_SIM_TERRAIN_PSYCHIC  3u
#define POKE_SIM_TERRAIN_MISTY    4u

/* Status1 bitfield matching emerald-poketopia include/constants/battle.h. */
#define POKE_SIM_STATUS1_SLEEP_MASK   0x07u
#define POKE_SIM_STATUS1_POISON       (1u << 3)
#define POKE_SIM_STATUS1_BURN         (1u << 4)
#define POKE_SIM_STATUS1_FREEZE       (1u << 5)
#define POKE_SIM_STATUS1_PARALYSIS    (1u << 6)
#define POKE_SIM_STATUS1_TOXIC_POISON (1u << 7)

/*
 * Complete fixed-size simulation state for one party Pokemon.
 * stats[] holds {Atk, Def, SpA, SpD, Spe}; statStages[] holds signed -6..+6
 * stages for {Atk, Def, SpA, SpD, Spe, Acc, Eva} (0 = neutral).
 * canGimmickMask and hasUsedGimmick use POKE_AIB_GIMMICK_* bitflags.
 * activeGimmick uses POKE_AIB_ROM_GIMMICK_* values.
 */
struct PoketopiaSimMon {
	uint16_t species;
	uint16_t baseSpecies;
	uint16_t ability;
	uint16_t passiveAbility; /* Active passive ability ID (0 when OFF, inactive, or duplicate). */
	uint16_t item;
	uint16_t moves[POKE_AIB_MAX_MOVES];
	uint8_t pp[POKE_AIB_MAX_MOVES];
	uint8_t type1;
	uint8_t type2;
	uint8_t baseType1;
	uint8_t baseType2;
	uint8_t level;
	uint16_t curHp;
	uint16_t maxHp;
	uint16_t baseMaxHp;
	uint16_t stats[5];
	int8_t statStages[7];
	uint32_t status1;
	uint8_t teraType;
	uint8_t activeGimmick;
	uint8_t dynamaxTurns;
	uint8_t dynamaxLevel;
	uint8_t protectStreak;
	uint8_t tauntTurns;
	uint8_t encoreTurns;
	uint8_t disableTurns;
	uint16_t choicedMove;
	uint16_t substituteHp;
	uint8_t turnsOnField;
	uint8_t flinched;
	uint16_t protectedMove;
	uint8_t fainted;
	uint8_t canGimmickMask;
	uint8_t hasUsedGimmick;
	uint16_t encoredMove;
	uint16_t disabledMove;
	uint16_t lastMove;
	uint8_t toxicCounter;
	uint8_t throatChopTurns;
	uint8_t speedSwapped;
	uint8_t fastEaterCustap; /* Set when Fast Eater consumes Custap Berry; cleared after acting. */
	uint8_t gastroAcid;      /* Non-zero when normal and passive abilities are suppressed by Gastro Acid. */
	uint8_t slowStartTurns;  /* Remaining Slow Start turns (4 under Balance Abilities, 5 vanilla). */
	uint8_t yawnTurns;       /* 2 on turn Yawn lands -> 1 at EoT -> sleep next EoT. */
	uint8_t leechSeeded;     /* Non-zero while seeded by Leech Seed; cleared on switch-out. */
	uint8_t healBlockTurns;  /* Remaining Heal Block turns (e.g. Psychic Noise = 2). */
	uint8_t saltCured;       /* Non-zero while Salt Cure EoT chip is active; cleared on switch-out. */
	uint8_t destinyBond;     /* Set on Destiny Bond; cleared on mon's next action or switch-out. */
	uint8_t bloodMoonUsed;   /* Prevents consecutive Blood Moon selection. */
	uint8_t helpingHand;     /* 1.5x move power for current turn (cleared at EoT). */
	uint8_t redirectKind;    /* 1=Follow Me, 2=Rage Powder for current turn (cleared at EoT). */
	uint8_t paradoxBoostStat;/* 0=none, 1=Atk, 2=Def, 3=SpA, 4=SpD, 5=Spe (1.3x / 1.5x Spe). */
	uint8_t onceEntryUsed;   /* Bit 0=Intrepid Sword, bit 1=Dauntless Shield, bit 2=Palafin Hero. */
	uint8_t bonusCritStages; /* Persistent crit stage boost (e.g. G-Max Chi Strike, max 3). */
	uint8_t trapped;         /* Non-zero when trapped from voluntary switch (e.g. G-Max Terror). */
	uint8_t commanderBoosted;/* Non-zero when Dondozo has Commander +2 all-stat boost active. */
	uint8_t chargeBoost;     /* Non-zero when Electromorphosis doubles next Electric move. */
	uint8_t perishTurns;     /* Perish Song countdown (3 -> 2 -> 1 -> faint at EoT); cleared on switch. */
	uint8_t unburdenActive;  /* Non-zero after held item is lost/consumed while on field (2x Speed). */
	uint8_t ejectPackPending;/* Deferred self-switch triggered by Eject Pack stat drop. */
	uint8_t ejectButtonPending;/* Deferred self-switch triggered by Eject Button hit. */
	uint8_t stockpileCount;  /* Stockpile stacks [0..3]; cleared on switch. */
};

#define POKE_SIM_GMAX_RESIDUAL_MAX 4u

/*
 * Value-copyable battle simulator state containing zero pointers or heap buffers.
 * Side 0 is the AI side; side 1 is the opposing side.
 */
struct PoketopiaSimState {
	uint8_t format; /* POKE_AI_FORMAT_SINGLES (0) or POKE_AI_FORMAT_DOUBLES (1) */
	uint8_t balanceModeMask; /* POKE_AI_BALANCE_MASK_* bitmask (0 = vanilla). */
	uint8_t magicRoomTurns;  /* Non-zero when Magic Room suppresses held items. */
	uint16_t turnNumber;
	uint16_t turnsSimulated;
	uint8_t weather;
	uint8_t weatherTurns;
	uint8_t terrain;
	uint8_t terrainTurns;
	uint8_t trickRoomTurns;
	uint8_t gravityTurns;
	uint8_t sideReflect[2];
	uint8_t sideLightScreen[2];
	uint8_t sideAuroraVeil[2];
	uint8_t sideTailwind[2];
	uint8_t sideStealthRock[2];
	uint8_t sideSteelsurge[2];
	uint8_t sideSpikes[2];
	uint8_t sideToxicSpikes[2];
	uint8_t sideStickyWeb[2];
	/* Multi-slot FIFO queue matching ROM SIDE_STATUS_DAMAGE_NON_TYPES (Wildfire/Vine Lash/Cannonade/Volcalith). */
	uint8_t sideGmaxNonTypeType[2][POKE_SIM_GMAX_RESIDUAL_MAX];
	uint8_t sideGmaxNonTypeTimer[2][POKE_SIM_GMAX_RESIDUAL_MAX];
	uint8_t sideGmaxNonTypeCount[2];
	uint8_t sideWishTurns[2][POKE_SIM_MAX_FLANKS];
	uint16_t sideWishHeal[2][POKE_SIM_MAX_FLANKS];
	uint8_t sideZReplacementHeal[2]; /* Full HP (bit 0) + status (bit 1) heal on next switch-in (Z-Memento/Z-Parting Shot/Healing Wish). */
	uint8_t faintCount[2];
	uint8_t gimmickUsedMask[2];
	uint32_t stellarUsedTypeMask[2];
	uint8_t consecutiveSwitches[2];
	uint8_t totalSwitches[2];
	uint8_t activeIdx[2][POKE_SIM_MAX_FLANKS]; /* POKE_SIM_SLOT_NONE (0xFF) if empty */
	uint8_t partyCount[2];
	struct PoketopiaSimMon party[2][POKE_AIB_MAX_PARTY];
};

/* Single active flank decision (move or switch) for one turn. */
struct PoketopiaSimSlotAction {
	uint8_t actionType; /* POKE_SIM_ACT_* */
	uint8_t moveSlot;   /* 0..3 */
	uint8_t targetSide; /* 0..1 */
	uint8_t targetFlank;/* 0..1 */
	uint8_t switchPartySlot; /* 0..5 */
	uint8_t gimmickReq; /* POKE_AIB_ROM_GIMMICK_* */
};

/* Joint turn actions indexed by [side][flank]. */
struct PoketopiaSimJointAction {
	struct PoketopiaSimSlotAction actions[2][POKE_SIM_MAX_FLANKS];
};

/* Damage calculation output summary using exact Gen 9 integer floor math. */
struct PoketopiaSimDamageResult {
	uint16_t minDamage;
	uint16_t expectedDamage;
	uint16_t maxDamage;
	uint8_t typeEffX4;        /* 0, 1, 2, 4, 8, 16 */
	uint16_t protectScale256; /* 256 = 1.0x, 64 = 0.25x, 0 = 0x */
	uint16_t effectivePower;
	uint8_t isCrit;
	uint8_t hits;
};

/* Diagnostic trace entry for turn execution order (not stored in PoketopiaSimState). */
struct PoketopiaSimTurnOrderEntry {
	uint8_t side;
	uint8_t flank;
	uint16_t species;
	uint16_t speed;
	int8_t priority;
	uint8_t actionType;
	uint16_t moveId;
	uint8_t executed; /* 1 when move passed flinch/status/KO/AV/Taunt/Disable/Choice checks. */
};

/* Diagnostic trace entry for one executed hit or blocked attempt. */
struct PoketopiaSimDamageLogEntry {
	uint8_t atkSide;
	uint8_t atkFlank;
	uint8_t defSide;
	uint8_t defFlank;
	uint16_t moveId;
	uint16_t damage;
	uint8_t typeEffX4;
	uint16_t protectScale256;
	uint16_t effectivePower;
	uint8_t blocked;
};

/* Optional per-turn trace populated by PoketopiaSimStepTurnTrace(). */
struct PoketopiaSimStepTrace {
	uint8_t turnOrderCount;
	struct PoketopiaSimTurnOrderEntry turnOrder[4];
	uint8_t damageLogCount;
	struct PoketopiaSimDamageLogEntry damageLog[POKE_SIM_MAX_TRACE_LOG];
};

/*
 * Computes the ROM-parity Z-Move base power from a damaging move's base power.
 * Matches emerald-poketopia GetZMovePower() in src/battle_z_move.c.
 *
 * Args:
 *   basePower: Original move base power.
 *   isOhko: true for OHKO moves (always returns 180).
 * Returns:
 *   Z-Move base power (100..200).
 */
uint16_t PoketopiaSimGetZMovePower(uint16_t basePower, bool isOhko);

/*
 * Computes the ROM-parity Max Move base power from base power and move type.
 * Matches emerald-poketopia GetMaxMovePower() single-hit tiers in src/battle_dynamax.c.
 *
 * Args:
 *   basePower: Original move base power.
 *   moveType: Type ID (Fighting/Poison use reduced 70..100 tiers; others 90..150).
 * Returns:
 *   Max Move base power (70..150).
 */
uint16_t PoketopiaSimGetMaxMovePower(uint16_t basePower, uint8_t moveType);

/*
 * Computes effective battle Speed for the active Pokemon at (side, flank),
 * accounting for stat stages, Choice Scarf (disabled during Dynamax),
 * Paralysis (0.5x), Tailwind (2x), and weather/terrain speed abilities.
 *
 * Args:
 *   bdb: Loaded Battle AI database (used for item/ability metadata; NULL-safe fallback).
 *   st: Current immutable battle state.
 *   side: Side index (0 or 1).
 *   flank: Flank index (0 or 1).
 * Returns:
 *   Effective Speed (>= 1) for a living active Pokemon, or 0 if slot is empty/fainted.
 */
uint16_t PoketopiaSimCalcEffectiveSpeed(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank);

/*
 * Evaluates Gen 9 floor-arithmetic damage range for (atkSide, atkFlank) using
 * moveId (with optional gimmickReq preview) against (defSide, defFlank).
 * Zero heap allocation; does not mutate st.
 *
 * Args:
 *   bdb: Loaded Battle AI database (must be loaded for full ROM parity).
 *   st: Current battle state.
 *   atkSide, atkFlank: Attacker slot indices (0..1).
 *   defSide, defFlank: Defender slot indices (0..1).
 *   moveId: Base move ID being evaluated.
 *   gimmickReq: Optional POKE_AIB_ROM_GIMMICK_* preview (e.g. Z_MOVE/DYNAMAX/TERA).
 *   out: Output buffer receiving min/expected/max damage, effX4, protectScale256, and effPower.
 * Preconditions:
 *   out != NULL.
 * Postconditions:
 *   *out is completely overwritten; invalid/fainted slots zero *out.
 */
void PoketopiaSimCalcDamage(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t defSide,
	uint8_t defFlank,
	uint16_t moveId,
	uint8_t gimmickReq,
	struct PoketopiaSimDamageResult* out);

/*
 * Computes effective move accuracy (0 = never misses, 1..100 = percent hit chance)
 * for (atkSide, atkFlank) attacking (defSide, defFlank) with moveId, honoring
 * Balance Modes (MOVES, CHAMPIONS, ABILITIES, ITEMS), dual abilities (Arcane Lens,
 * Victory Star, Compound Eyes, Hustle, Sand Veil, Snow Cloak), ally Victory Star
 * in Doubles, Wide Lens, and Zoom Lens. Zero heap allocation; does not mutate st.
 */
uint16_t PoketopiaSimCalcAccuracy(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t defSide,
	uint8_t defFlank,
	uint16_t moveId);

/*
 * Applies switch-in Primal Reversion, optional entry hazards, and (if still
 * alive) entry abilities (Intimidate, weather setters, terrain setters) for
 * the active Pokemon at (side, flank).
 *
 * Args:
 *   bdb: Loaded Battle AI database (used for item/ability metadata; NULL-safe).
 *   st: Mutable battle state updated in place.
 *   side: Side index (0 or 1).
 *   flank: Flank index (0 or 1).
 *   applyHazards: When true, applies Stealth Rock/Spikes/Toxic Spikes/Sticky Web
 *     before entry abilities; pass false for Turn-0 initial leads.
 * Returns:
 *   true if the active Pokemon survived switch-in (and ran entry abilities);
 *   false if the slot is empty/fainted or fainted from entry hazards.
 */
bool PoketopiaSimApplySwitchIn(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	bool applyHazards);

/*
 * Advances battle state *st by one complete turn (switches, gimmick activation,
 * speed-sorted action execution, secondary effects, and end-of-turn lifecycle).
 * Zero heap allocation; deterministic given *rngState.
 *
 * Args:
 *   bdb: Loaded Battle AI database.
 *   st: Mutable battle state updated in place.
 *   act: Joint turn actions for both sides and flanks.
 *   rngState: Mutable xorshift32 state (NULL uses a deterministic seed derived from turnNumber).
 * Returns:
 *   true when the turn executed cleanly; false on NULL bdb/st/act or invalid format.
 */
bool PoketopiaSimStepTurn(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	const struct PoketopiaSimJointAction* act,
	uint32_t* rngState);

/*
 * Same as PoketopiaSimStepTurn(), while additionally filling optional *trace
 * with turn execution order and hit/block damage records for CLI verification.
 * Passing trace == NULL is identical to PoketopiaSimStepTurn().
 */
bool PoketopiaSimStepTurnTrace(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	const struct PoketopiaSimJointAction* act,
	uint32_t* rngState,
	struct PoketopiaSimStepTrace* trace);

/* =========================================================================
 * Interpretable 38-Weight Evaluator & Singles/Doubles Expectiminimax+PIMC
 * ========================================================================= */

/* Forward declaration; full 464 B wire ABI lives in poketopia_ext.h. */
struct PoketopiaAiBattlePacket;

/* Prompt types matching ROM CUSTOM_AIB_PROMPT_*. */
#define POKE_AIB_PROMPT_ACTION          0u
#define POKE_AIB_PROMPT_FORCED_SWITCH   1u
#define POKE_AIB_PROMPT_POST_KO_SWITCH  2u

/* Wall-clock search cutoffs (ms) keeping every NPC turn strictly under 60 s. */
#define POKE_AIB_TIME_SOFT_MAX_MS       50000u
#define POKE_AIB_TIME_HARD_MAX_MS       55000u

/* Interpretable decision reason codes reported in ThinkDecision.reasonCode. */
#define POKE_AIB_REASON_NONE            0u
#define POKE_AIB_REASON_KO_KILL         1u
#define POKE_AIB_REASON_DMG_TRADE       2u
#define POKE_AIB_REASON_SAFE_SWITCH     3u
#define POKE_AIB_REASON_FORCED_SWITCH   4u
#define POKE_AIB_REASON_PROTECT_TACTIC  5u
#define POKE_AIB_REASON_FAKEOUT_RESPECT 6u
#define POKE_AIB_REASON_GIMMICK_FINISH  7u
#define POKE_AIB_REASON_GIMMICK_TEMPO   8u
#define POKE_AIB_REASON_PARTNER_COMBO   9u
#define POKE_AIB_REASON_STATUS_SETUP    10u
#define POKE_AIB_REASON_ANTI_LOOP       11u
#define POKE_AIB_REASON_FALLBACK        0xFEu

/*
 * Input request for PoketopiaAiBattleDecide().
 * Side 0 inside baseState is always the AI-controlled side; side 1 is the opponent.
 * Setting timeBudgetMs == 0 uses POKE_AIB_TIME_SOFT_MAX_MS (50000 ms).
 */
struct PoketopiaAiBattleThinkReq {
	uint8_t format;                  /* POKE_AI_FORMAT_SINGLES or POKE_AI_FORMAT_DOUBLES */
	uint8_t promptType;              /* POKE_AIB_PROMPT_* */
	uint16_t turnNumber;
	uint16_t timeBudgetMs;
	uint8_t policyTier;  /* POKE_AIB_POLICY_* (0 = AUTO_MAX -> OPTIMAL) */
	uint8_t aiStyleHint; /* 0..5 Colosseum archetype hint */
	uint8_t policyFlags; /* POKE_AIB_POLICY_FLAG_* (0 = strict non-peeking) */
	uint8_t activeMask;
	uint8_t slotOrderNeeded;         /* Bit f set when AI flank f requires a decision */
	uint8_t selfSwitchForbiddenMask; /* Bit f set when AI flank f cannot switch voluntarily */
	uint16_t forcedSwitchSlotMask;   /* Bit f set when AI flank f must select a replacement */
	uint32_t searchSeed;
	const volatile bool* cancelRequested;
	const struct PoketopiaAiBattleWeights* weightsOverride; /* NULL uses bdb loaded weights */
	struct PoketopiaSimState baseState;
};

/*
 * One chosen action for an AI active flank.
 * targetBattler uses ROM battler position IDs (0=playerL, 1=oppL, 2=playerR, 3=oppR).
 * gimmickFlags uses ROM gimmick bitmask: (1u << POKE_AIB_ROM_GIMMICK_*), or 0 for none.
 */
struct PoketopiaAiBattleThinkDecision {
	uint8_t actionType;      /* POKE_SIM_ACT_MOVE (0) or POKE_SIM_ACT_SWITCH (1) */
	uint8_t moveSlot;        /* 0..3 */
	uint8_t targetBattler;   /* 0..3 ROM battler position ID */
	uint8_t switchPartySlot; /* 0..5, or 0xFF when actionType == POKE_SIM_ACT_MOVE */
	uint8_t gimmickFlags;    /* (1u << POKE_AIB_ROM_GIMMICK_*), 0 if none */
	uint8_t reasonCode;      /* POKE_AIB_REASON_* */
	uint8_t confidence;      /* 0..100 */
};

/* Search output populated by PoketopiaAiBattleDecide() / DecideFromPacket(). */
struct PoketopiaAiBattleThinkResult {
	bool ok;
	bool timedOut;
	bool fallbackUsed;
	struct PoketopiaAiBattleThinkDecision decisions[2];
	int32_t bestScore;
	uint32_t nodesEvaluated;
	uint16_t elapsedMs;
	uint8_t searchDepth;
};

/*
 * Evaluates a simulation state from selfSide's perspective using the interpretable
 * 38-weight linear feature model (scale: 100 = 1.0x baseline).
 * Higher scores strictly favor selfSide; includes exponential anti-loop penalty
 * when consecutiveSwitches[selfSide] >= 2.
 *
 * Args:
 *   bdb: Loaded Battle AI database (NULL-safe for metadata fallbacks).
 *   w: Weight vector to apply (if NULL, uses bdb format weights or compiled defaults).
 *   st: Battle state to evaluate.
 *   selfSide: Evaluated side index (0 or 1).
 * Returns:
 *   Signed integer evaluation score (0 if st == NULL or selfSide > 1).
 */
int32_t PoketopiaAiBattleEvalState(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimState* st,
	uint8_t selfSide);

/*
 * Selects optimal legal AI decision(s) using separate Singles (1v1 simultaneous
 * matrix) or Doubles (2v2 coordinated joint search) Expectiminimax + PIMC iterative
 * deepening with a hard wall-clock cutoff and cooperative cancellation polling.
 *
 * Args:
 *   bdb: Loaded Battle AI database (required).
 *   sess: Optional Bayesian belief session for PIMC opponent determinization.
 *   req: Think request describing prompt, baseState, budget, and cancel flag.
 *   out: Destination result struct completely overwritten on return.
 * Returns:
 *   true when *out contains valid legal decision(s); false on NULL args or invalid format.
 */
bool PoketopiaAiBattleDecide(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleThinkReq* req,
	struct PoketopiaAiBattleThinkResult* out);

/*
 * Decodes a 464-byte HPTL OP_THINK_START packet into a PoketopiaAiBattleThinkReq
 * (strictly gating gimmicks on ROM allowedGimmickMask, remapping weather/terrain/
 * positions/gimmicks, and applying tracked turnsOnField & Dynamax HP/turns) without
 * mutating sess.
 *
 * Args:
 *   bdb: Loaded Battle AI database (required).
 *   sess: Active host belief session (required).
 *   thinkPkt: 464-byte little-endian HPTL wire packet (required).
 *   cancelRequested: Optional cooperative cancellation flag pointer.
 *   outReq: Destination think request completely overwritten on return.
 * Returns:
 *   true on success; false on NULL arguments.
 */
bool PoketopiaAiBattleBuildThinkReqFromPacket(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattlePacket* thinkPkt,
	const volatile bool* cancelRequested,
	struct PoketopiaAiBattleThinkReq* outReq);

/*
 * Captures pre-turn opponent active slots, faster-lethal threat flags, and
 * protectStreak == 1 flags into sess->oppBehavior so subsequent observed
 * MOVE_USED / SWITCH_IN / FAINTED events update opponent Protect tendencies
 * accurately (at most once per opponent flank per turn).
 *
 * Args:
 *   sess: Mutable host belief session (ignored if NULL).
 *   bdb: Loaded Battle AI database used to evaluate lethal threats (ignored if NULL).
 *   st: Pre-turn simulation state with simSide 0 = self, simSide 1 = opponent (ignored if NULL).
 * Preconditions:
 *   sess was initialized by PoketopiaAiBattleSessionInit().
 * Postconditions:
 *   sess->oppBehavior.pending* holds the active opponent flank snapshot and
 *   pendingResolvedMask is cleared to 0.
 */
void PoketopiaAiBattleSessionRecordTurnContext(
	struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st);

/*
 * Persists active-slot turnsOnField and remaining Dynamax turns from an HPTL
 * OP_THINK_START packet onto sess. Idempotent for repeated calls on the same
 * turnNumber (e.g., Doubles multi-slot polls or retries). Also refreshes
 * sess->oppBehavior pre-turn threat context once per action turn.
 *
 * Args:
 *   sess: Mutable host belief session (ignored if NULL).
 *   thinkPkt: 464-byte little-endian HPTL wire packet (ignored if NULL).
 */
void PoketopiaAiBattleSessionRecordThinkState(
	struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattlePacket* thinkPkt);

/*
 * Decodes a 464-byte HPTL OP_THINK_START packet into PoketopiaAiBattleThinkReq
 * (remapping ROM weather, terrain, battler positions, and gimmick bitmasks),
 * executes PoketopiaAiBattleDecide(), and writes ROM-ready decisions to *out.
 *
 * Args:
 *   bdb: Loaded Battle AI database (required).
 *   sess: Active host belief session initialized from OP_INIT / SYNC_SELF / OBSERVE.
 *   thinkPkt: 464-byte little-endian HPTL wire packet.
 *   cancelRequested: Optional volatile flag polled inside every search loop iteration.
 *   out: Destination result struct.
 * Returns:
 *   true when *out contains valid legal decision(s); false on invalid input.
 */
bool PoketopiaAiBattleDecideFromPacket(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattlePacket* thinkPkt,
	const volatile bool* cancelRequested,
	struct PoketopiaAiBattleThinkResult* out);

#ifdef __cplusplus
}
#endif

#endif /* GBA_POKETOPIA_AI_BATTLE_H */
