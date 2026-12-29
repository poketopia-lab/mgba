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
	uint16_t poolId; /* POKE_AIB_POOL_ID_UNKNOWN (0xFFFF) when unknown */
	uint16_t oppSpecies[POKE_AIB_MAX_PARTY];
	uint8_t oppLevel[POKE_AIB_MAX_PARTY];
	uint8_t oppType1[POKE_AIB_MAX_PARTY];
	uint8_t oppType2[POKE_AIB_MAX_PARTY];
	uint8_t oppRevealPolicy[POKE_AIB_MAX_PARTY];
	uint16_t oppPublicPassive[POKE_AIB_MAX_PARTY];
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
	uint8_t oppGimmickUsedMask;
	uint8_t selfGimmickUsedMask;
	uint16_t poolId;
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

#ifdef __cplusplus
}
#endif

#endif /* GBA_POKETOPIA_AI_BATTLE_H */
