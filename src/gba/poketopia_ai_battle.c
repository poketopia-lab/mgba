/* Copyright (c) 2026 Poketopia Lab
 *
 * Host-side Battle AI — 3-layer set knowledge loader and public-observation
 * Bayesian belief tracker implementation.
 * See include/mgba/internal/gba/poketopia_ai_battle.h for API contracts.
 */
#if !defined(_WIN32) && (!defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 199309L)
#define _POSIX_C_SOURCE 200809L
#endif
#include <mgba/internal/gba/poketopia_ai_battle.h>

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define POKE_AIB_MAX_CANDIDATES 96u
#define POKE_AIB_SRC_LAYER3     0u
#define POKE_AIB_SRC_LAYER1     1u
#define POKE_AIB_SRC_LAYER2     2u
#define POKE_AIB_SRC_COMBO      3u

/* EV spreads matching ai_battle_npc_sets.tsv ev_preset enum (0..9). */
static const uint16_t sEvPresets[10][6] = {
	/* 0 BALANCED   */ { 84,  84,  84,  84,  84,  84 },
	/* 1 FAST_ATK   */ {  4, 252,   0,   0,   0, 252 },
	/* 2 FAST_SPA   */ {  4,   0,   0, 252,   0, 252 },
	/* 3 BULKY_ATK  */ {252, 252,   0,   0,   4,   0 },
	/* 4 BULKY_SPA  */ {252,   0,   0, 252,   4,   0 },
	/* 5 PHYS_WALL  */ {252,   0, 252,   0,   4,   0 },
	/* 6 SPEC_WALL  */ {252,   0,   4,   0, 252,   0 },
	/* 7 MIXED_BULK */ {252,   0, 124,   0, 132,   0 },
	/* 8 TR_ATK     */ {252, 252,   0,   0,   4,   0 },
	/* 9 TR_SPA     */ {252,   0,   0, 252,   4,   0 },
};

/* Default integer weight tables matching battle_weights_{singles,doubles}.tsv. */
static const struct PoketopiaAiBattleWeights sDefaultWeightsSingles = {
	1200, 115, 110, 155, 145, 90, 125,
	45, 90, 95, 110, 14, 260,
	135, 115, 125, 130, 110, 195, 135,
	85, 85, 75, 65, 80, 120,
	55, 125, 150, 110, 120, 135,
	45, 60, 25, 15, 0, 0,
};

static const struct PoketopiaAiBattleWeights sDefaultWeightsDoubles = {
	1350, 105, 115, 170, 135, 115, 100,
	75, 105, 65, 40, 16, 280,
	110, 95, 130, 110, 125, 220, 50,
	120, 120, 145, 140, 105, 35,
	45, 135, 155, 145, 130, 140,
	125, 120, 140, 135, 145, 165,
};

struct WeightKeyMap {
	const char* key;
	size_t offset;
};

#define WKEY(name, field) { name, offsetof(struct PoketopiaAiBattleWeights, field) }
static const struct WeightKeyMap sWeightKeyMap[POKE_AIB_WEIGHT_KEY_COUNT] = {
	WKEY("ko_value", koValue),
	WKEY("hp_pct_diff", hpPctDiff),
	WKEY("expected_damage_weight", expectedDamageWeight),
	WKEY("kill_threat_bonus", killThreatBonus),
	WKEY("faint_risk_penalty", faintRiskPenalty),
	WKEY("speed_advantage_bonus", speedAdvantageBonus),
	WKEY("type_matchup_weight", typeMatchupWeight),
	WKEY("switch_base_cost", switchBaseCost),
	WKEY("switch_streak_penalty", switchStreakPenalty),
	WKEY("switch_safe_resist_bonus", switchSafeResistBonus),
	WKEY("hazard_switch_penalty", hazardSwitchPenalty),
	WKEY("turn_decay_penalty", turnDecayPenalty),
	WKEY("draw_avoid_penalty", drawAvoidPenalty),
	WKEY("boost_offense_weight", boostOffenseWeight),
	WKEY("boost_defense_weight", boostDefenseWeight),
	WKEY("boost_speed_weight", boostSpeedWeight),
	WKEY("burn_physical_bonus", burnPhysicalBonus),
	WKEY("para_speed_bonus", paraSpeedBonus),
	WKEY("sleep_freeze_bonus", sleepFreezeBonus),
	WKEY("toxic_stall_bonus", toxicStallBonus),
	WKEY("weather_synergy_bonus", weatherSynergyBonus),
	WKEY("terrain_synergy_bonus", terrainSynergyBonus),
	WKEY("trick_room_synergy_bonus", trickRoomSynergyBonus),
	WKEY("tailwind_synergy_bonus", tailwindSynergyBonus),
	WKEY("screen_active_bonus", screenActiveBonus),
	WKEY("hazard_set_bonus", hazardSetBonus),
	WKEY("gimmick_save_bonus", gimmickSaveBonus),
	WKEY("mega_tempo_bonus", megaTempoBonus),
	WKEY("zmove_ko_bonus", zmoveKoBonus),
	WKEY("dynamax_hp_tempo_bonus", dynamaxHpTempoBonus),
	WKEY("tera_defensive_flip_bonus", teraDefensiveFlipBonus),
	WKEY("tera_stab_burst_bonus", teraStabBurstBonus),
	WKEY("protect_read_bonus", protectReadBonus),
	WKEY("protect_waste_penalty", protectWastePenalty),
	WKEY("fakeout_respect_weight", fakeoutRespectWeight),
	WKEY("spread_pressure_weight", spreadPressureWeight),
	WKEY("redirect_support_bonus", redirectSupportBonus),
	WKEY("partner_combo_bonus", partnerComboBonus),
};
#undef WKEY

/* Intermediate candidate accumulated during SessionInit prior generation. */
struct HypothesisCandidate {
	uint16_t ability;
	uint16_t item;
	uint16_t moves[POKE_AIB_MAX_MOVES]; /* Sorted ascending with zeros last */
	uint8_t teraType;
	uint8_t nature;
	uint8_t evPreset;
	uint8_t gimmickFlags;
	uint8_t sourcePriority; /* POKE_AIB_SRC_* */
	uint32_t layerMax[4];   /* Max weight per source layer to avoid NPC-pool duplication skew */
	uint32_t rawWeight;     /* Sum of layerMax[0..3] */
};

/* ---------- Portable string & dynamic line helpers ---------- */

static char* TrimWhitespaceInPlace(char* s) {
	while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
		++s;
	}
	size_t len = strlen(s);
	while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t'
			|| s[len - 1] == '\r' || s[len - 1] == '\n')) {
		s[--len] = '\0';
	}
	return s;
}

/*
 * Reads one full line of arbitrary length from fp into a reusable heap buffer.
 * Returns false on EOF or allocation error (sets *outOom on OOM).
 */
static bool ReadDynamicLine(FILE* fp, char** bufPtr, size_t* capPtr, bool* outOom) {
	if (*bufPtr == NULL || *capPtr == 0) {
		size_t initCap = 1024u;
		char* nb = (char*) malloc(initCap);
		if (!nb) {
			if (outOom) *outOom = true;
			return false;
		}
		*bufPtr = nb;
		*capPtr = initCap;
	}
	char* buf = *bufPtr;
	size_t cap = *capPtr;
	size_t len = 0u;
	for (;;) {
		if (len + 2u >= cap) {
			if (cap > (SIZE_MAX / 2u)) {
				if (outOom) *outOom = true;
				return false;
			}
			size_t newCap = cap * 2u;
			char* nb = (char*) realloc(buf, newCap);
			if (!nb) {
				if (outOom) *outOom = true;
				return false;
			}
			buf = nb;
			cap = newCap;
			*bufPtr = buf;
			*capPtr = cap;
		}
		if (!fgets(buf + len, (int) (cap - len), fp)) {
			if (len == 0u) {
				return false;
			}
			return true;
		}
		len += strlen(buf + len);
		if (len > 0u && buf[len - 1u] == '\n') {
			return true;
		}
	}
}

/*
 * Splits a line on TAB delimiters without collapsing empty columns.
 * Returns the number of columns found (up to maxCols).
 */
static size_t SplitTabColumns(char* line, char** cols, size_t maxCols) {
	size_t count = 0u;
	char* p = line;
	while (count < maxCols) {
		cols[count++] = p;
		char* tab = strchr(p, '\t');
		if (!tab) {
			break;
		}
		*tab = '\0';
		p = tab + 1;
	}
	return count;
}

static bool ParseUint32Strict(const char* s, uint32_t* outVal) {
	if (!s || !outVal) {
		return false;
	}
	while (*s == ' ' || *s == '\t') {
		++s;
	}
	if (*s < '0' || *s > '9') {
		return false;
	}
	errno = 0;
	char* endp = NULL;
	unsigned long v = strtoul(s, &endp, 10);
	if (errno != 0 || endp == s || v > UINT32_MAX) {
		return false;
	}
	while (*endp == ' ' || *endp == '\t' || *endp == '\r' || *endp == '\n') {
		++endp;
	}
	if (*endp != '\0') {
		return false;
	}
	*outVal = (uint32_t) v;
	return true;
}

static bool ParseInt32Strict(const char* s, int32_t* outVal) {
	if (!s || !outVal) {
		return false;
	}
	while (*s == ' ' || *s == '\t') {
		++s;
	}
	if (*s == '\0') {
		return false;
	}
	errno = 0;
	char* endp = NULL;
	long v = strtol(s, &endp, 10);
	if (errno != 0 || endp == s || v < INT32_MIN || v > INT32_MAX) {
		return false;
	}
	while (*endp == ' ' || *endp == '\t' || *endp == '\r' || *endp == '\n') {
		++endp;
	}
	if (*endp != '\0') {
		return false;
	}
	*outVal = (int32_t) v;
	return true;
}

/* Converts TSV gimmick_flags (1=MEGA,2=ZMOVE,4=DYNAMAX,8=GMAX,16=SPEED_ZERO,32=TERA). */
static uint8_t ConvertTsvGimmickFlags(uint32_t tsvFlags) {
	uint8_t out = 0u;
	if (tsvFlags & (1u << 0)) out |= POKE_AIB_GIMMICK_MEGA;
	if (tsvFlags & (1u << 1)) out |= POKE_AIB_GIMMICK_ZMOVE;
	if (tsvFlags & (1u << 2)) out |= POKE_AIB_GIMMICK_DYNAMAX;
	if (tsvFlags & (1u << 3)) out |= POKE_AIB_GIMMICK_GMAX;
	if (tsvFlags & (1u << 4)) out |= POKE_AIB_GIMMICK_SPEED_ZERO;
	if (tsvFlags & (1u << 5)) out |= POKE_AIB_GIMMICK_TERA;
	return out;
}

static uint8_t FormatToMaskBit(uint8_t format) {
	return (format == POKE_AI_FORMAT_DOUBLES) ? POKE_AIB_FMT_MASK_DOUBLES : POKE_AIB_FMT_MASK_SINGLES;
}

static uint8_t RomGimmickToBit(uint16_t romGimmick) {
	switch (romGimmick) {
	case POKE_AIB_ROM_GIMMICK_MEGA:
		return POKE_AIB_GIMMICK_MEGA;
	case POKE_AIB_ROM_GIMMICK_ULTRA_BURST:
		return POKE_AIB_GIMMICK_ULTRA_BURST;
	case POKE_AIB_ROM_GIMMICK_Z_MOVE:
		return POKE_AIB_GIMMICK_ZMOVE;
	case POKE_AIB_ROM_GIMMICK_DYNAMAX:
		return POKE_AIB_GIMMICK_DYNAMAX;
	case POKE_AIB_ROM_GIMMICK_TERA:
		return POKE_AIB_GIMMICK_TERA;
	default:
		return 0u;
	}
}

static int CompareU16(const void* a, const void* b) {
	uint16_t ua = *(const uint16_t*) a;
	uint16_t ub = *(const uint16_t*) b;
	return (ua > ub) - (ua < ub);
}

/* Sorts move IDs ascending while keeping zeros at the end for canonical dedup. */
static void SortMovesCanonical(uint16_t moves[POKE_AIB_MAX_MOVES]) {
	for (uint8_t i = 0; i < POKE_AIB_MAX_MOVES; ++i) {
		for (uint8_t j = (uint8_t) (i + 1u); j < POKE_AIB_MAX_MOVES; ++j) {
			uint16_t a = moves[i];
			uint16_t b = moves[j];
			bool swap = false;
			if (a == 0u && b != 0u) {
				swap = true;
			} else if (a != 0u && b != 0u && b < a) {
				swap = true;
			}
			if (swap) {
				moves[i] = b;
				moves[j] = a;
			}
		}
	}
}

static bool MovesContain(const uint16_t moves[POKE_AIB_MAX_MOVES], uint16_t mv) {
	if (mv == 0u) {
		return false;
	}
	for (uint8_t i = 0; i < POKE_AIB_MAX_MOVES; ++i) {
		if (moves[i] == mv) {
			return true;
		}
	}
	return false;
}

static bool AppendUniqueMove(uint16_t moves[POKE_AIB_MAX_MOVES], uint8_t* count, uint16_t mv) {
	if (mv == 0u || *count >= POKE_AIB_MAX_MOVES) {
		return false;
	}
	if (MovesContain(moves, mv)) {
		return false;
	}
	moves[(*count)++] = mv;
	return true;
}

/* Returns true if a file exists and can be opened for reading. */
static bool FileExistsReadable(const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	fclose(fp);
	return true;
}

static bool JoinPath(char* dst, size_t dstSize, const char* dir, const char* leaf) {
	int n = snprintf(dst, dstSize, "%s/%s", dir, leaf);
	return n > 0 && (size_t) n < dstSize;
}

/* ---------- Weight loading ---------- */

void PoketopiaAiBattleSetDefaultWeights(struct PoketopiaAiBattleWeights* outW, uint8_t format) {
	if (!outW) {
		return;
	}
	if (format == POKE_AI_FORMAT_DOUBLES) {
		*outW = sDefaultWeightsDoubles;
	} else {
		*outW = sDefaultWeightsSingles;
	}
}

bool PoketopiaAiBattleLoadWeightsTsv(struct PoketopiaAiBattleWeights* outW, const char* path) {
	if (!outW || !path) {
		return false;
	}
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}

	struct PoketopiaAiBattleWeights tmp;
	PoketopiaAiBattleSetDefaultWeights(&tmp, POKE_AI_FORMAT_SINGLES);

	uint64_t seenMask = 0ULL;
	const uint64_t allMask = (1ULL << POKE_AIB_WEIGHT_KEY_COUNT) - 1ULL;
	char* line = NULL;
	size_t cap = 0u;
	bool oom = false;
	bool ok = true;

	while (ReadDynamicLine(fp, &line, &cap, &oom)) {
		char* s = TrimWhitespaceInPlace(line);
		if (*s == '\0' || *s == '#') {
			continue;
		}
		char* cols[3];
		size_t ncols = SplitTabColumns(s, cols, 3u);
		if (ncols != 2u) {
			ok = false;
			break;
		}
		const char* key = TrimWhitespaceInPlace(cols[0]);
		int32_t val = 0;
		if (!ParseInt32Strict(cols[1], &val)) {
			ok = false;
			break;
		}
		size_t matched = POKE_AIB_WEIGHT_KEY_COUNT;
		for (size_t i = 0; i < POKE_AIB_WEIGHT_KEY_COUNT; ++i) {
			if (strcmp(key, sWeightKeyMap[i].key) == 0) {
				matched = i;
				break;
			}
		}
		if (matched >= POKE_AIB_WEIGHT_KEY_COUNT) {
			ok = false;
			break;
		}
		uint64_t bit = 1ULL << matched;
		if (seenMask & bit) {
			ok = false;
			break;
		}
		seenMask |= bit;
		int32_t* field = (int32_t*) ((uint8_t*) &tmp + sWeightKeyMap[matched].offset);
		*field = val;
	}

	free(line);
	fclose(fp);
	if (oom || !ok || seenMask != allMask) {
		return false;
	}
	*outW = tmp;
	return true;
}

/* ---------- TSV parsing helpers for Layers 1, 2, 3 ---------- */

static bool ParseMoveCsvIntoArray(
	const char* cell,
	bool allowEmpty,
	uint16_t** outMoves,
	uint32_t* outCount,
	bool* outOom) {
	*outMoves = NULL;
	*outCount = 0u;
	if (!cell) {
		return allowEmpty;
	}
	while (*cell == ' ' || *cell == '\t') {
		++cell;
	}
	if (*cell == '\0' || (*cell == '-' && (cell[1] == '\0' || cell[1] == ' ' || cell[1] == '\t'))) {
		return allowEmpty;
	}
	size_t cap = 16u;
	uint16_t* arr = (uint16_t*) malloc(cap * sizeof(uint16_t));
	if (!arr) {
		if (outOom) *outOom = true;
		return false;
	}
	uint32_t cnt = 0u;
	const char* p = cell;
	while (*p != '\0') {
		while (*p == ' ' || *p == '\t' || *p == ',') {
			++p;
		}
		if (*p == '\0') {
			break;
		}
		if (*p < '0' || *p > '9') {
			free(arr);
			return false;
		}
		errno = 0;
		char* endp = NULL;
		unsigned long v = strtoul(p, &endp, 10);
		if (errno != 0 || endp == p || v == 0ul || v >= POKE_AI_MAX_MOVES_CAP) {
			free(arr);
			return false;
		}
		if (cnt == cap) {
			if (cap > SIZE_MAX / 2u) {
				free(arr);
				if (outOom) *outOom = true;
				return false;
			}
			size_t newCap = cap * 2u;
			uint16_t* na = (uint16_t*) realloc(arr, newCap * sizeof(uint16_t));
			if (!na) {
				free(arr);
				if (outOom) *outOom = true;
				return false;
			}
			arr = na;
			cap = newCap;
		}
		arr[cnt++] = (uint16_t) v;
		p = endp;
		while (*p == ' ' || *p == '\t') {
			++p;
		}
		if (*p == ',') {
			++p;
		} else if (*p != '\0') {
			free(arr);
			return false;
		}
	}
	if (cnt == 0u) {
		free(arr);
		return allowEmpty;
	}
	*outMoves = arr;
	*outCount = cnt;
	return true;
}

static bool LoadNpcSetsTsv(struct PoketopiaAiBattleDatabase* bdb, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	struct PoketopiaAiNpcSetEntry* raw = NULL;
	uint32_t count = 0u;
	uint32_t cap = 0u;
	char* line = NULL;
	size_t lineCap = 0u;
	bool oom = false;
	bool sawHeader = false;
	bool ok = true;

	while (ReadDynamicLine(fp, &line, &lineCap, &oom)) {
		char* s = TrimWhitespaceInPlace(line);
		if (*s == '\0' || *s == '#') {
			continue;
		}
		if (!sawHeader) {
			sawHeader = true;
			continue;
		}
		char* cols[19];
		size_t ncols = SplitTabColumns(s, cols, 19u);
		if (ncols != 14u && ncols != 17u && ncols != 18u) {
			ok = false;
			break;
		}
		uint32_t v[18];
		memset(v, 0, sizeof(v));
		for (size_t i = 0; i < ncols; ++i) {
			if (!ParseUint32Strict(cols[i], &v[i])) {
				ok = false;
				break;
			}
		}
		if (!ok) {
			break;
		}
		if (v[0] == 0u || v[0] >= POKE_AI_MAX_SPECIES_CAP || v[2] == 0u || v[2] > 3u
				|| v[3] >= POKE_AI_MAX_ABILITIES_CAP || v[4] >= POKE_AI_MAX_ITEMS_CAP
				|| v[5] > 24u || v[6] >= POKE_AI_NUM_TYPES || v[13] == 0u
				|| v[14] > 0xFFu || v[15] > 0xFFu || v[16] > 0xFFu
				|| v[17] >= POKE_AIB_RULE_COUNT) {
			ok = false;
			break;
		}
		if (count == cap) {
			uint32_t newCap = (cap == 0u) ? 512u : (cap * 2u);
			struct PoketopiaAiNpcSetEntry* nr = (struct PoketopiaAiNpcSetEntry*)
				realloc(raw, (size_t) newCap * sizeof(*raw));
			if (!nr) {
				oom = true;
				break;
			}
			raw = nr;
			cap = newCap;
		}
		struct PoketopiaAiNpcSetEntry* e = &raw[count++];
		memset(e, 0, sizeof(*e));
		e->species = (uint16_t) v[0];
		e->poolId = (uint16_t) (v[1] > 0xFFFFu ? 0xFFFFu : v[1]);
		e->formatMask = (uint8_t) v[2];
		e->ability = (uint16_t) v[3];
		e->item = (uint16_t) v[4];
		e->nature = (uint8_t) v[5];
		e->teraType = (uint8_t) v[6];
		e->evPreset = (uint8_t) (v[7] <= 9u ? v[7] : 0u);
		for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
			if (v[8u + m] >= POKE_AI_MAX_MOVES_CAP) {
				ok = false;
				break;
			}
			e->moves[m] = (uint16_t) v[8u + m];
		}
		if (!ok) {
			break;
		}
		e->gimmickFlags = ConvertTsvGimmickFlags(v[12]);
		e->weight = (uint16_t) (v[13] > 0xFFFFu ? 0xFFFFu : v[13]);
		e->slotId = (uint8_t) v[14];
		e->reqModeMask = (uint8_t) v[15];
		e->overlayPriority = (uint8_t) v[16];
		e->ruleBucket = (ncols == 18u) ? (uint8_t) v[17] : (uint8_t) POKE_AIB_RULE_NONE;
	}

	free(line);
	fclose(fp);
	if (oom || !ok || !sawHeader) {
		free(raw);
		return false;
	}
	if (count == 0u) {
		free(raw);
		return true;
	}

	/* Stable counting sort by species ID to build O(1) CSR lookup tables. */
	struct PoketopiaAiNpcSetEntry* sorted = (struct PoketopiaAiNpcSetEntry*)
		malloc((size_t) count * sizeof(*sorted));
	if (!sorted) {
		free(raw);
		return false;
	}
	for (uint32_t i = 0; i < count; ++i) {
		bdb->npcSetLen[raw[i].species]++;
	}
	uint32_t offset = 0u;
	for (uint32_t sp = 0; sp < POKE_AI_MAX_SPECIES_CAP; ++sp) {
		bdb->npcSetStart[sp] = offset;
		offset += bdb->npcSetLen[sp];
	}
	uint32_t* cursor = (uint32_t*) malloc(POKE_AI_MAX_SPECIES_CAP * sizeof(uint32_t));
	if (!cursor) {
		free(sorted);
		free(raw);
		return false;
	}
	memcpy(cursor, bdb->npcSetStart, POKE_AI_MAX_SPECIES_CAP * sizeof(uint32_t));
	for (uint32_t i = 0; i < count; ++i) {
		uint16_t sp = raw[i].species;
		sorted[cursor[sp]++] = raw[i];
	}
	free(cursor);
	free(raw);
	bdb->npcSets = sorted;
	bdb->npcSetCount = count;
	return true;
}

static bool LoadArchetypesTsv(struct PoketopiaAiBattleDatabase* bdb, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	struct PoketopiaAiArchetypeEntry* raw = NULL;
	uint32_t count = 0u;
	uint32_t cap = 0u;
	char* line = NULL;
	size_t lineCap = 0u;
	bool oom = false;
	bool sawHeader = false;
	bool ok = true;

	while (ReadDynamicLine(fp, &line, &lineCap, &oom)) {
		char* s = TrimWhitespaceInPlace(line);
		if (*s == '\0' || *s == '#') {
			continue;
		}
		if (!sawHeader) {
			sawHeader = true;
			continue;
		}
		char* cols[13];
		size_t ncols = SplitTabColumns(s, cols, 13u);
		if (ncols != 11u && ncols != 12u) {
			ok = false;
			break;
		}
		uint8_t kind = 0u;
		const char* kindStr = TrimWhitespaceInPlace(cols[0]);
		if (strcmp(kindStr, "ARCHETYPE") == 0) {
			kind = POKE_AIB_ARCH_KIND_ARCHETYPE;
		} else if (strcmp(kindStr, "PARTNER_COMBO") == 0) {
			kind = POKE_AIB_ARCH_KIND_PARTNER_COMBO;
		} else {
			ok = false;
			break;
		}
		uint32_t sid = 0, psid = 0, fmt = 0, ab = 0, it = 0, tera = 0, pit = 0, wt = 0, reqMask = 0;
		if (!ParseUint32Strict(cols[1], &sid)
				|| !ParseUint32Strict(cols[2], &psid)
				|| !ParseUint32Strict(cols[3], &fmt)
				|| !ParseUint32Strict(cols[4], &ab)
				|| !ParseUint32Strict(cols[5], &it)
				|| !ParseUint32Strict(cols[6], &tera)
				|| !ParseUint32Strict(cols[9], &pit)
				|| !ParseUint32Strict(cols[10], &wt)
				|| (ncols == 12u && !ParseUint32Strict(cols[11], &reqMask))) {
			ok = false;
			break;
		}
		if (sid == 0u || sid >= POKE_AI_MAX_SPECIES_CAP
				|| psid >= POKE_AI_MAX_SPECIES_CAP
				|| (kind == POKE_AIB_ARCH_KIND_PARTNER_COMBO && psid == 0u)
				|| fmt == 0u || fmt > 3u
				|| ab >= POKE_AI_MAX_ABILITIES_CAP
				|| it >= POKE_AI_MAX_ITEMS_CAP
				|| pit >= POKE_AI_MAX_ITEMS_CAP
				|| tera >= POKE_AI_NUM_TYPES
				|| wt == 0u
				|| reqMask > 0xFFu) {
			ok = false;
			break;
		}
		uint16_t* reqArr = NULL;
		uint32_t reqCnt = 0u;
		uint16_t* flexArr = NULL;
		uint32_t flexCnt = 0u;
		if (!ParseMoveCsvIntoArray(cols[7], false, &reqArr, &reqCnt, &oom)
				|| !ParseMoveCsvIntoArray(cols[8], true, &flexArr, &flexCnt, &oom)) {
			free(reqArr);
			free(flexArr);
			ok = false;
			break;
		}
		if (count == cap) {
			uint32_t newCap = (cap == 0u) ? 64u : (cap * 2u);
			struct PoketopiaAiArchetypeEntry* nr = (struct PoketopiaAiArchetypeEntry*)
				realloc(raw, (size_t) newCap * sizeof(*raw));
			if (!nr) {
				free(reqArr);
				free(flexArr);
				oom = true;
				break;
			}
			raw = nr;
			cap = newCap;
		}
		struct PoketopiaAiArchetypeEntry* e = &raw[count++];
		memset(e, 0, sizeof(*e));
		e->kind = kind;
		e->formatMask = (uint8_t) fmt;
		e->species = (uint16_t) sid;
		e->partnerSpecies = (uint16_t) psid;
		e->ability = (uint16_t) ab;
		e->item = (uint16_t) it;
		e->teraType = (uint8_t) tera;
		e->partnerItem = (uint16_t) pit;
		e->priorWeight = (uint16_t) (wt > 0xFFFFu ? 0xFFFFu : wt);
		e->reqModeMask = (uint8_t) reqMask;
		for (uint32_t i = 0; i < reqCnt && e->reqMoveCount < POKE_AIB_MAX_MOVES; ++i) {
			e->reqMoves[e->reqMoveCount++] = reqArr[i];
		}
		for (uint32_t i = 0; i < flexCnt && e->flexMoveCount < POKE_AIB_MAX_FLEX_MOVES; ++i) {
			bool dup = false;
			for (uint8_t r = 0; r < e->reqMoveCount; ++r) {
				if (e->reqMoves[r] == flexArr[i]) {
					dup = true;
					break;
				}
			}
			if (!dup) {
				e->flexMoves[e->flexMoveCount++] = flexArr[i];
			}
		}
		free(reqArr);
		free(flexArr);
	}

	free(line);
	fclose(fp);
	if (oom || !ok || !sawHeader) {
		free(raw);
		return false;
	}
	if (count == 0u) {
		free(raw);
		return true;
	}

	struct PoketopiaAiArchetypeEntry* sorted = (struct PoketopiaAiArchetypeEntry*)
		malloc((size_t) count * sizeof(*sorted));
	if (!sorted) {
		free(raw);
		return false;
	}
	for (uint32_t i = 0; i < count; ++i) {
		bdb->archLen[raw[i].species]++;
	}
	uint32_t offset = 0u;
	for (uint32_t sp = 0; sp < POKE_AI_MAX_SPECIES_CAP; ++sp) {
		bdb->archStart[sp] = offset;
		offset += bdb->archLen[sp];
	}
	uint32_t* cursor = (uint32_t*) malloc(POKE_AI_MAX_SPECIES_CAP * sizeof(uint32_t));
	if (!cursor) {
		free(sorted);
		free(raw);
		return false;
	}
	memcpy(cursor, bdb->archStart, POKE_AI_MAX_SPECIES_CAP * sizeof(uint32_t));
	for (uint32_t i = 0; i < count; ++i) {
		uint16_t sp = raw[i].species;
		sorted[cursor[sp]++] = raw[i];
	}
	free(cursor);
	free(raw);
	bdb->archetypes = sorted;
	bdb->archetypeCount = count;
	return true;
}

static bool LoadSpeciesBuildsTsv(struct PoketopiaAiBattleDatabase* bdb, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	struct PoketopiaAiSpeciesBuildEntry* builds = NULL;
	uint32_t buildCount = 0u;
	uint32_t buildCap = 0u;
	uint16_t* lsPool = NULL;
	uint32_t lsCount = 0u;
	uint32_t lsCap = 0u;
	char* line = NULL;
	size_t lineCap = 0u;
	bool oom = false;
	bool sawHeader = false;
	bool ok = true;

	while (ReadDynamicLine(fp, &line, &lineCap, &oom)) {
		char* s = TrimWhitespaceInPlace(line);
		if (*s == '\0' || *s == '#') {
			continue;
		}
		if (!sawHeader) {
			sawHeader = true;
			continue;
		}
		char* cols[11];
		size_t ncols = SplitTabColumns(s, cols, 11u);
		if (ncols != 10u) {
			ok = false;
			break;
		}
		uint32_t sid = 0, fmt = 0, ab = 0, it = 0, tera = 0, mv[4] = {0, 0, 0, 0};
		if (!ParseUint32Strict(cols[0], &sid)
				|| !ParseUint32Strict(cols[1], &fmt)
				|| !ParseUint32Strict(cols[2], &ab)
				|| !ParseUint32Strict(cols[3], &it)
				|| !ParseUint32Strict(cols[4], &tera)
				|| !ParseUint32Strict(cols[5], &mv[0])
				|| !ParseUint32Strict(cols[6], &mv[1])
				|| !ParseUint32Strict(cols[7], &mv[2])
				|| !ParseUint32Strict(cols[8], &mv[3])) {
			ok = false;
			break;
		}
		if (sid == 0u || sid >= POKE_AI_MAX_SPECIES_CAP
				|| (fmt != POKE_AIB_FMT_MASK_SINGLES && fmt != POKE_AIB_FMT_MASK_DOUBLES)
				|| ab >= POKE_AI_MAX_ABILITIES_CAP
				|| it >= POKE_AI_MAX_ITEMS_CAP
				|| tera >= POKE_AI_NUM_TYPES
				|| mv[0] >= POKE_AI_MAX_MOVES_CAP || mv[1] >= POKE_AI_MAX_MOVES_CAP
				|| mv[2] >= POKE_AI_MAX_MOVES_CAP || mv[3] >= POKE_AI_MAX_MOVES_CAP) {
			ok = false;
			break;
		}
		uint16_t* lsArr = NULL;
		uint32_t lsLen = 0u;
		if (!ParseMoveCsvIntoArray(cols[9], false, &lsArr, &lsLen, &oom)) {
			free(lsArr);
			ok = false;
			break;
		}
		/* Keep learnset sorted for O(log N) binary search even on synthetic inputs. */
		qsort(lsArr, (size_t) lsLen, sizeof(uint16_t), CompareU16);
		if (buildCount == buildCap) {
			uint32_t newCap = (buildCap == 0u) ? 2048u : (buildCap * 2u);
			struct PoketopiaAiSpeciesBuildEntry* nb = (struct PoketopiaAiSpeciesBuildEntry*)
				realloc(builds, (size_t) newCap * sizeof(*builds));
			if (!nb) {
				free(lsArr);
				oom = true;
				break;
			}
			builds = nb;
			buildCap = newCap;
		}
		/* Reuse the previous row's learnset slice when Singles/Doubles share identical moves. */
		uint32_t start = 0u;
		bool reused = false;
		if (buildCount > 0u) {
			const struct PoketopiaAiSpeciesBuildEntry* prev = &builds[buildCount - 1u];
			if (prev->species == (uint16_t) sid && prev->learnsetCount == (uint16_t) lsLen
					&& memcmp(lsPool + prev->learnsetStart, lsArr, (size_t) lsLen * sizeof(uint16_t)) == 0) {
				start = prev->learnsetStart;
				reused = true;
			}
		}
		if (!reused) {
			while (lsCount + lsLen > lsCap) {
				uint32_t newCap = (lsCap == 0u) ? 65536u : (lsCap * 2u);
				uint16_t* np = (uint16_t*) realloc(lsPool, (size_t) newCap * sizeof(uint16_t));
				if (!np) {
					free(lsArr);
					oom = true;
					break;
				}
				lsPool = np;
				lsCap = newCap;
			}
			if (oom) {
				break;
			}
			start = lsCount;
			memcpy(lsPool + lsCount, lsArr, (size_t) lsLen * sizeof(uint16_t));
			lsCount += lsLen;
		}
		free(lsArr);

		uint32_t idx = buildCount++;
		struct PoketopiaAiSpeciesBuildEntry* b = &builds[idx];
		memset(b, 0, sizeof(*b));
		b->species = (uint16_t) sid;
		b->formatMask = (uint8_t) fmt;
		b->teraType = (uint8_t) tera;
		b->ability = (uint16_t) ab;
		b->item = (uint16_t) it;
		for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
			b->moves[m] = (uint16_t) mv[m];
		}
		b->learnsetStart = start;
		b->learnsetCount = (uint16_t) (lsLen > 0xFFFFu ? 0xFFFFu : lsLen);
		if (fmt == POKE_AIB_FMT_MASK_SINGLES) {
			bdb->buildIdxSingles[sid] = (int32_t) idx;
		} else {
			bdb->buildIdxDoubles[sid] = (int32_t) idx;
		}
	}

	free(line);
	fclose(fp);
	if (oom || !ok || !sawHeader || buildCount == 0u) {
		free(builds);
		free(lsPool);
		return false;
	}
	bdb->speciesBuilds = builds;
	bdb->speciesBuildCount = buildCount;
	bdb->learnsetPool = lsPool;
	bdb->learnsetPoolCount = lsCount;
	return true;
}

static void MatchSimAbilitySymbol(struct PoketopiaAiSimAbilityIds* ids, const char* sym, uint16_t id) {
	if (strcmp(sym, "ABILITY_UNSEEN_FIST") == 0) ids->unseenFist = id;
	else if (strcmp(sym, "ABILITY_PIERCING_DRILL") == 0) ids->piercingDrill = id;
	else if (strcmp(sym, "ABILITY_ADAPTABILITY") == 0) ids->adaptability = id;
	else if (strcmp(sym, "ABILITY_GORILLA_TACTICS") == 0) ids->gorillaTactics = id;
	else if (strcmp(sym, "ABILITY_MULTISCALE") == 0) ids->multiscale = id;
	else if (strcmp(sym, "ABILITY_SHADOW_SHIELD") == 0) ids->shadowShield = id;
	else if (strcmp(sym, "ABILITY_TERA_SHELL") == 0) ids->teraShell = id;
	else if (strcmp(sym, "ABILITY_GUTS") == 0) ids->guts = id;
	else if (strcmp(sym, "ABILITY_HUGE_POWER") == 0) ids->hugePower = id;
	else if (strcmp(sym, "ABILITY_PURE_POWER") == 0) ids->purePower = id;
	else if (strcmp(sym, "ABILITY_FUR_COAT") == 0) ids->furCoat = id;
	else if (strcmp(sym, "ABILITY_ICE_SCALES") == 0) ids->iceScales = id;
	else if (strcmp(sym, "ABILITY_TECHNICIAN") == 0) ids->technician = id;
	else if (strcmp(sym, "ABILITY_TOUGH_CLAWS") == 0) ids->toughClaws = id;
	else if (strcmp(sym, "ABILITY_SHEER_FORCE") == 0) ids->sheerForce = id;
	else if (strcmp(sym, "ABILITY_MAGIC_GUARD") == 0) ids->magicGuard = id;
	else if (strcmp(sym, "ABILITY_UNAWARE") == 0) ids->unaware = id;
	else if (strcmp(sym, "ABILITY_LEVITATE") == 0) ids->levitate = id;
	else if (strcmp(sym, "ABILITY_CHLOROPHYLL") == 0) ids->chlorophyll = id;
	else if (strcmp(sym, "ABILITY_SWIFT_SWIM") == 0) ids->swiftSwim = id;
	else if (strcmp(sym, "ABILITY_SAND_RUSH") == 0) ids->sandRush = id;
	else if (strcmp(sym, "ABILITY_SLUSH_RUSH") == 0) ids->slushRush = id;
	else if (strcmp(sym, "ABILITY_SURGE_SURFER") == 0) ids->surgeSurfer = id;
	else if (strcmp(sym, "ABILITY_QUICK_FEET") == 0) ids->quickFeet = id;
	else if (strcmp(sym, "ABILITY_INNER_FOCUS") == 0) ids->innerFocus = id;
	else if (strcmp(sym, "ABILITY_OBLIVIOUS") == 0) ids->oblivious = id;
	else if (strcmp(sym, "ABILITY_OWN_TEMPO") == 0) ids->ownTempo = id;
	else if (strcmp(sym, "ABILITY_SCRAPPY") == 0) ids->scrappy = id;
	else if (strcmp(sym, "ABILITY_MINDS_EYE") == 0) ids->mindsEye = id;
	else if (strcmp(sym, "ABILITY_INFILTRATOR") == 0) ids->infiltrator = id;
	else if (strcmp(sym, "ABILITY_STURDY") == 0) ids->sturdy = id;
	else if (strcmp(sym, "ABILITY_FLASH_FIRE") == 0) ids->flashFire = id;
	else if (strcmp(sym, "ABILITY_IRON_FIST") == 0) ids->ironFist = id;
	else if (strcmp(sym, "ABILITY_SOLAR_POWER") == 0) ids->solarPower = id;
	else if (strcmp(sym, "ABILITY_SAND_FORCE") == 0) ids->sandForce = id;
	else if (strcmp(sym, "ABILITY_PRANKSTER") == 0) ids->prankster = id;
	else if (strcmp(sym, "ABILITY_INTIMIDATE") == 0) ids->intimidate = id;
	else if (strcmp(sym, "ABILITY_CONTRARY") == 0) ids->contrary = id;
	else if (strcmp(sym, "ABILITY_SIMPLE") == 0) ids->simple = id;
	else if (strcmp(sym, "ABILITY_MOLD_BREAKER") == 0) ids->moldBreaker = id;
	else if (strcmp(sym, "ABILITY_TURBOBLAZE") == 0) ids->turboblaze = id;
	else if (strcmp(sym, "ABILITY_TERAVOLT") == 0) ids->teravolt = id;
	else if (strcmp(sym, "ABILITY_NEUTRALIZING_GAS") == 0) ids->neutralizingGas = id;
	else if (strcmp(sym, "ABILITY_SLOW_START") == 0) ids->slowStart = id;
	else if (strcmp(sym, "ABILITY_VICTORY_STAR") == 0) ids->victoryStar = id;
	else if (strcmp(sym, "ABILITY_UNNERVE") == 0) ids->unnerve = id;
	else if (strcmp(sym, "ABILITY_AS_ONE_ICE_RIDER") == 0) ids->asOneIceRider = id;
	else if (strcmp(sym, "ABILITY_AS_ONE_SHADOW_RIDER") == 0) ids->asOneShadowRider = id;
	else if (strcmp(sym, "ABILITY_KLUTZ") == 0) ids->klutz = id;
	else if (strcmp(sym, "ABILITY_RIPEN") == 0) ids->ripen = id;
	else if (strcmp(sym, "ABILITY_CLOUD_NINE") == 0) ids->cloudNine = id;
	else if (strcmp(sym, "ABILITY_AIR_LOCK") == 0) ids->airLock = id;
	else if (strcmp(sym, "ABILITY_BATTLE_ARMOR") == 0) ids->battleArmor = id;
	else if (strcmp(sym, "ABILITY_SHELL_ARMOR") == 0) ids->shellArmor = id;
	else if (strcmp(sym, "ABILITY_COMPOUND_EYES") == 0) ids->compoundEyes = id;
	else if (strcmp(sym, "ABILITY_HUSTLE") == 0) ids->hustle = id;
	else if (strcmp(sym, "ABILITY_THICK_FAT") == 0) ids->thickFat = id;
	else if (strcmp(sym, "ABILITY_WATER_ABSORB") == 0) ids->waterAbsorb = id;
	else if (strcmp(sym, "ABILITY_DRY_SKIN") == 0) ids->drySkin = id;
	else if (strcmp(sym, "ABILITY_STORM_DRAIN") == 0) ids->stormDrain = id;
	else if (strcmp(sym, "ABILITY_VOLT_ABSORB") == 0) ids->voltAbsorb = id;
	else if (strcmp(sym, "ABILITY_LIGHTNING_ROD") == 0) ids->lightningRod = id;
	else if (strcmp(sym, "ABILITY_MOTOR_DRIVE") == 0) ids->motorDrive = id;
	else if (strcmp(sym, "ABILITY_SAP_SIPPER") == 0) ids->sapSipper = id;
	else if (strcmp(sym, "ABILITY_EARTH_EATER") == 0) ids->earthEater = id;
	else if (strcmp(sym, "ABILITY_STALWART") == 0) ids->stalwart = id;
	else if (strcmp(sym, "ABILITY_PROPELLER_TAIL") == 0) ids->propellerTail = id;
	else if (strcmp(sym, "ABILITY_WONDER_GUARD") == 0) ids->wonderGuard = id;
	else if (strcmp(sym, "ABILITY_DISGUISE") == 0) ids->disguise = id;
	else if (strcmp(sym, "ABILITY_SUPER_LUCK") == 0) ids->superLuck = id;
	else if (strcmp(sym, "ABILITY_SAND_VEIL") == 0) ids->sandVeil = id;
	else if (strcmp(sym, "ABILITY_SNOW_CLOAK") == 0) ids->snowCloak = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_FROST_AURA") == 0) ids->customFrostAura = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_TEMPEST_VEIL") == 0) ids->customTempestVeil = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_LUNAR_GUARD") == 0) ids->customLunarGuard = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_CHRONO_STEP") == 0) ids->customChronoStep = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_IRON_WILL") == 0) ids->customIronWill = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_SOLAR_BLOOM") == 0) ids->customSolarBloom = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_ARCANE_LENS") == 0) ids->customArcaneLens = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_VENOM_CLOAK") == 0) ids->customVenomCloak = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_MYSTIC_CHORUS") == 0) ids->customMysticChorus = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_FAST_EATER") == 0) ids->customFastEater = id;
	else if (strcmp(sym, "ABILITY_CUSTOM_LAST_SPARK") == 0) ids->customLastSpark = id;
	else if (strcmp(sym, "ABILITY_TOXIC_BOOST") == 0) ids->toxicBoost = id;
	else if (strcmp(sym, "ABILITY_POISON_HEAL") == 0) ids->poisonHeal = id;
	else if (strcmp(sym, "ABILITY_PROTOSYNTHESIS") == 0) ids->protosynthesis = id;
	else if (strcmp(sym, "ABILITY_QUARK_DRIVE") == 0) ids->quarkDrive = id;
	else if (strcmp(sym, "ABILITY_REGENERATOR") == 0) ids->regenerator = id;
	else if (strcmp(sym, "ABILITY_SWORD_OF_RUIN") == 0) ids->swordOfRuin = id;
	else if (strcmp(sym, "ABILITY_BEADS_OF_RUIN") == 0) ids->beadsOfRuin = id;
	else if (strcmp(sym, "ABILITY_TABLETS_OF_RUIN") == 0) ids->tabletsOfRuin = id;
	else if (strcmp(sym, "ABILITY_VESSEL_OF_RUIN") == 0) ids->vesselOfRuin = id;
	else if (strcmp(sym, "ABILITY_SUPREME_OVERLORD") == 0) ids->supremeOverlord = id;
	else if (strcmp(sym, "ABILITY_GOOD_AS_GOLD") == 0) ids->goodAsGold = id;
	else if (strcmp(sym, "ABILITY_ARMOR_TAIL") == 0) ids->armorTail = id;
	else if (strcmp(sym, "ABILITY_DAZZLING") == 0) ids->dazzling = id;
	else if (strcmp(sym, "ABILITY_QUEENLY_MAJESTY") == 0) ids->queenlyMajesty = id;
	else if (strcmp(sym, "ABILITY_FILTER") == 0) ids->filter = id;
	else if (strcmp(sym, "ABILITY_PRISM_ARMOR") == 0) ids->prismArmor = id;
	else if (strcmp(sym, "ABILITY_SOLID_ROCK") == 0) ids->solidRock = id;
	else if (strcmp(sym, "ABILITY_PURIFYING_SALT") == 0) ids->purifyingSalt = id;
	else if (strcmp(sym, "ABILITY_THERMAL_EXCHANGE") == 0) ids->thermalExchange = id;
	else if (strcmp(sym, "ABILITY_HADRON_ENGINE") == 0) ids->hadronEngine = id;
	else if (strcmp(sym, "ABILITY_ORICHALCUM_PULSE") == 0) ids->orichalcumPulse = id;
	else if (strcmp(sym, "ABILITY_INTREPID_SWORD") == 0) ids->intrepidSword = id;
	else if (strcmp(sym, "ABILITY_DAUNTLESS_SHIELD") == 0) ids->dauntlessShield = id;
	else if (strcmp(sym, "ABILITY_DEFIANT") == 0) ids->defiant = id;
	else if (strcmp(sym, "ABILITY_COMPETITIVE") == 0) ids->competitive = id;
	else if (strcmp(sym, "ABILITY_DARK_AURA") == 0) ids->darkAura = id;
	else if (strcmp(sym, "ABILITY_FAIRY_AURA") == 0) ids->fairyAura = id;
	else if (strcmp(sym, "ABILITY_FRIEND_GUARD") == 0) ids->friendGuard = id;
	else if (strcmp(sym, "ABILITY_GALE_WINGS") == 0) ids->galeWings = id;
	else if (strcmp(sym, "ABILITY_MAGIC_BOUNCE") == 0) ids->magicBounce = id;
	else if (strcmp(sym, "ABILITY_STAMINA") == 0) ids->stamina = id;
	else if (strcmp(sym, "ABILITY_WEAK_ARMOR") == 0) ids->weakArmor = id;
	else if (strcmp(sym, "ABILITY_SHARPNESS") == 0) ids->sharpness = id;
	else if (strcmp(sym, "ABILITY_STRONG_JAW") == 0) ids->strongJaw = id;
	else if (strcmp(sym, "ABILITY_SOUL_HEART") == 0) ids->soulHeart = id;
	else if (strcmp(sym, "ABILITY_MOXIE") == 0) ids->moxie = id;
	else if (strcmp(sym, "ABILITY_CHILLING_NEIGH") == 0) ids->chillingNeigh = id;
	else if (strcmp(sym, "ABILITY_GRIM_NEIGH") == 0) ids->grimNeigh = id;
	else if (strcmp(sym, "ABILITY_BEAST_BOOST") == 0) ids->beastBoost = id;
	else if (strcmp(sym, "ABILITY_MIRROR_ARMOR") == 0) ids->mirrorArmor = id;
	else if (strcmp(sym, "ABILITY_TOXIC_DEBRIS") == 0) ids->toxicDebris = id;
	else if (strcmp(sym, "ABILITY_DOWNLOAD") == 0) ids->download = id;
	else if (strcmp(sym, "ABILITY_ROUGH_SKIN") == 0) ids->roughSkin = id;
	else if (strcmp(sym, "ABILITY_IRON_BARBS") == 0) ids->ironBarbs = id;
	else if (strcmp(sym, "ABILITY_SKILL_LINK") == 0) ids->skillLink = id;
	else if (strcmp(sym, "ABILITY_ROCK_HEAD") == 0) ids->rockHead = id;
	else if (strcmp(sym, "ABILITY_SEED_SOWER") == 0) ids->seedSower = id;
	else if (strcmp(sym, "ABILITY_STATIC") == 0) ids->staticAb = id;
	else if (strcmp(sym, "ABILITY_FLAME_BODY") == 0) ids->flameBody = id;
	else if (strcmp(sym, "ABILITY_NATURAL_CURE") == 0) ids->naturalCure = id;
	else if (strcmp(sym, "ABILITY_NO_GUARD") == 0) ids->noGuard = id;
	else if (strcmp(sym, "ABILITY_OVERGROW") == 0) ids->overgrow = id;
	else if (strcmp(sym, "ABILITY_BLAZE") == 0) ids->blaze = id;
	else if (strcmp(sym, "ABILITY_TORRENT") == 0) ids->torrent = id;
	else if (strcmp(sym, "ABILITY_SWARM") == 0) ids->swarm = id;
	else if (strcmp(sym, "ABILITY_ZERO_TO_HERO") == 0) ids->zeroToHero = id;
	else if (strcmp(sym, "ABILITY_SHADOW_TAG") == 0) ids->shadowTag = id;
	else if (strcmp(sym, "ABILITY_COMMANDER") == 0) ids->commander = id;
	else if (strcmp(sym, "ABILITY_TELEPATHY") == 0) ids->telepathy = id;
	else if (strcmp(sym, "ABILITY_PROTEAN") == 0) ids->protean = id;
	else if (strcmp(sym, "ABILITY_LIBERO") == 0) ids->libero = id;
	else if (strcmp(sym, "ABILITY_SOUNDPROOF") == 0) ids->soundproof = id;
	else if (strcmp(sym, "ABILITY_IMMUNITY") == 0) ids->immunity = id;
	else if (strcmp(sym, "ABILITY_LIMBER") == 0) ids->limber = id;
	else if (strcmp(sym, "ABILITY_WATER_VEIL") == 0) ids->waterVeil = id;
	else if (strcmp(sym, "ABILITY_HEATPROOF") == 0) ids->heatproof = id;
	else if (strcmp(sym, "ABILITY_PASTEL_VEIL") == 0) ids->pastelVeil = id;
	else if (strcmp(sym, "ABILITY_WIND_RIDER") == 0) ids->windRider = id;
	else if (strcmp(sym, "ABILITY_CORROSION") == 0) ids->corrosion = id;
	else if (strcmp(sym, "ABILITY_ANALYTIC") == 0) ids->analytic = id;
	else if (strcmp(sym, "ABILITY_TRIAGE") == 0) ids->triage = id;
	else if (strcmp(sym, "ABILITY_ELECTROMORPHOSIS") == 0) ids->electromorphosis = id;
	else if (strcmp(sym, "ABILITY_GUARD_DOG") == 0) ids->guardDog = id;
	else if (strcmp(sym, "ABILITY_BERSERK") == 0) ids->berserk = id;
	else if (strcmp(sym, "ABILITY_PRESSURE") == 0) ids->pressure = id;
	else if (strcmp(sym, "ABILITY_CURSED_BODY") == 0) ids->cursedBody = id;
	else if (strcmp(sym, "ABILITY_BAD_DREAMS") == 0) ids->badDreams = id;
	else if (strcmp(sym, "ABILITY_EMERGENCY_EXIT") == 0) ids->emergencyExit = id;
	else if (strcmp(sym, "ABILITY_WIMP_OUT") == 0) ids->wimpOut = id;
	else if (strcmp(sym, "ABILITY_TRACE") == 0) ids->trace = id;
	else if (strcmp(sym, "ABILITY_MULTITYPE") == 0) ids->multitype = id;
	else if (strcmp(sym, "ABILITY_TERA_SHIFT") == 0) ids->teraShift = id;
	else if (strcmp(sym, "ABILITY_UNBURDEN") == 0) ids->unburden = id;
	else if (strcmp(sym, "ABILITY_GLUTTONY") == 0) ids->gluttony = id;
	else if (strcmp(sym, "ABILITY_MEGA_LAUNCHER") == 0) ids->megaLauncher = id;
	else if (strcmp(sym, "ABILITY_PUNK_ROCK") == 0) ids->punkRock = id;
	else if (strcmp(sym, "ABILITY_TINTED_LENS") == 0) ids->tintedLens = id;
	else if (strcmp(sym, "ABILITY_RECKLESS") == 0) ids->reckless = id;
	else if (strcmp(sym, "ABILITY_SNIPER") == 0) ids->sniper = id;
	else if (strcmp(sym, "ABILITY_MERCILESS") == 0) ids->merciless = id;
	else if (strcmp(sym, "ABILITY_PIXILATE") == 0) ids->pixilate = id;
	else if (strcmp(sym, "ABILITY_GALVANIZE") == 0) ids->galvanize = id;
	else if (strcmp(sym, "ABILITY_AERILATE") == 0) ids->aerilate = id;
	else if (strcmp(sym, "ABILITY_REFRIGERATE") == 0) ids->refrigerate = id;
	else if (strcmp(sym, "ABILITY_LIQUID_VOICE") == 0) ids->liquidVoice = id;
	else if (strcmp(sym, "ABILITY_FLARE_BOOST") == 0) ids->flareBoost = id;
	else if (strcmp(sym, "ABILITY_WATER_BUBBLE") == 0) ids->waterBubble = id;
	else if (strcmp(sym, "ABILITY_STEELWORKER") == 0) ids->steelworker = id;
	else if (strcmp(sym, "ABILITY_STEELY_SPIRIT") == 0) ids->steelySpirit = id;
	else if (strcmp(sym, "ABILITY_TRANSISTOR") == 0) ids->transistor = id;
	else if (strcmp(sym, "ABILITY_DRAGONS_MAW") == 0) ids->dragonsMaw = id;
	else if (strcmp(sym, "ABILITY_ROCKY_PAYLOAD") == 0) ids->rockyPayload = id;
}

static bool LoadSimAbilitySymbols(struct PoketopiaAiBattleDatabase* bdb, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	char* line = NULL;
	size_t lineCap = 0u;
	bool oom = false;
	while (ReadDynamicLine(fp, &line, &lineCap, &oom)) {
		char* s = TrimWhitespaceInPlace(line);
		if (*s == '\0' || *s == '#') {
			continue;
		}
		char* cols[3];
		if (SplitTabColumns(s, cols, 3u) < 2u) {
			continue;
		}
		uint32_t id = 0u;
		if (!ParseUint32Strict(cols[0], &id) || id == 0u || id >= POKE_AI_MAX_ABILITIES_CAP) {
			continue;
		}
		MatchSimAbilitySymbol(&bdb->simAbilities, TrimWhitespaceInPlace(cols[1]), (uint16_t) id);
	}
	free(line);
	fclose(fp);
	return !oom;
}

/*
 * Loads optional balance_items.tsv (item_id, item, holdEffect, holdEffectParam, flags)
 * into a dense POKE_AI_MAX_ITEMS_CAP table indexed by numeric item ID.
 */
static bool LoadBalanceItemsTsv(struct PoketopiaAiBattleDatabase* bdb, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	struct PoketopiaAiBattleBalanceItem* table = (struct PoketopiaAiBattleBalanceItem*)
		calloc(POKE_AI_MAX_ITEMS_CAP, sizeof(*table));
	if (!table) {
		fclose(fp);
		return false;
	}
	char* line = NULL;
	size_t lineCap = 0u;
	bool oom = false;
	bool sawHeader = false;
	bool ok = true;
	uint16_t count = 0u;

	while (ReadDynamicLine(fp, &line, &lineCap, &oom)) {
		char* s = TrimWhitespaceInPlace(line);
		if (*s == '\0' || *s == '#') {
			continue;
		}
		if (!sawHeader) {
			sawHeader = true;
			continue;
		}
		char* cols[6];
		size_t ncols = SplitTabColumns(s, cols, 6u);
		if (ncols != 5u) {
			ok = false;
			break;
		}
		uint32_t itemId = 0u, param = 0u, flags = 0u;
		if (!ParseUint32Strict(cols[0], &itemId)
				|| !ParseUint32Strict(cols[3], &param)
				|| !ParseUint32Strict(cols[4], &flags)
				|| itemId == 0u || itemId >= POKE_AI_MAX_ITEMS_CAP
				|| param > 0xFFFFu || flags > 0xFFu) {
			ok = false;
			break;
		}
		if (!table[itemId].valid) {
			count++;
		}
		table[itemId].valid = true;
		table[itemId].holdEffectParam = (uint16_t) param;
		table[itemId].flags = (uint8_t) flags;
	}

	free(line);
	fclose(fp);
	if (oom || !ok || !sawHeader) {
		free(table);
		return false;
	}
	if (count == 0u) {
		free(table);
		return true;
	}
	bdb->balanceItems = table;
	bdb->balanceItemCount = count;
	return true;
}

/*
 * Loads optional ai_battle_bonus_moves.tsv (species_id, count, move1..move4)
 * into a dense POKE_AI_MAX_SPECIES_CAP table indexed by numeric species ID.
 */
static bool LoadBonusMovesTsv(struct PoketopiaAiBattleDatabase* bdb, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	struct PoketopiaAiBattleBonusMoves* table = (struct PoketopiaAiBattleBonusMoves*)
		calloc(POKE_AI_MAX_SPECIES_CAP, sizeof(*table));
	if (!table) {
		fclose(fp);
		return false;
	}
	char* line = NULL;
	size_t lineCap = 0u;
	bool oom = false;
	bool sawHeader = false;
	bool ok = true;
	uint16_t count = 0u;

	while (ReadDynamicLine(fp, &line, &lineCap, &oom)) {
		char* s = TrimWhitespaceInPlace(line);
		if (*s == '\0' || *s == '#') {
			continue;
		}
		if (!sawHeader) {
			sawHeader = true;
			continue;
		}
		char* cols[7];
		size_t ncols = SplitTabColumns(s, cols, 7u);
		if (ncols != 6u) {
			ok = false;
			break;
		}
		uint32_t sid = 0u, mvCnt = 0u, mv[POKE_AIB_MAX_MOVES] = {0, 0, 0, 0};
		if (!ParseUint32Strict(cols[0], &sid)
				|| !ParseUint32Strict(cols[1], &mvCnt)
				|| sid == 0u || sid >= POKE_AI_MAX_SPECIES_CAP
				|| mvCnt > POKE_AIB_MAX_MOVES) {
			ok = false;
			break;
		}
		for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
			if (!ParseUint32Strict(cols[2u + m], &mv[m]) || mv[m] >= POKE_AI_MAX_MOVES_CAP) {
				ok = false;
				break;
			}
		}
		if (!ok) {
			break;
		}
		if (table[sid].count == 0u && mvCnt > 0u) {
			count++;
		}
		table[sid].count = (uint8_t) mvCnt;
		for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
			table[sid].moves[m] = (uint16_t) mv[m];
		}
	}

	free(line);
	fclose(fp);
	if (oom || !ok || !sawHeader) {
		free(table);
		return false;
	}
	if (count == 0u) {
		free(table);
		return true;
	}
	bdb->bonusMoves = table;
	bdb->bonusMoveSpeciesCount = count;
	return true;
}

enum PoketopiaAiBattleWeightProfile PoketopiaAiBattleResolveWeightProfile(uint8_t balanceModeMask) {
	bool hasPassive = (balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) != 0u;
	bool hasBalance = (balanceModeMask & (POKE_AI_BALANCE_MASK_BALANCE_ALL | POKE_AI_BALANCE_MASK_BONUS_MOVES)) != 0u;
	if (hasPassive && hasBalance) {
		return POKE_AIB_PROFILE_FULL;
	}
	if (hasBalance) {
		return POKE_AIB_PROFILE_BALANCE;
	}
	if (hasPassive) {
		return POKE_AIB_PROFILE_PASSIVE;
	}
	return POKE_AIB_PROFILE_VANILLA;
}

const struct PoketopiaAiBattleWeights* PoketopiaAiBattleGetWeightsForMode(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t format,
	uint8_t balanceModeMask) {
	if (!bdb) {
		return NULL;
	}
	uint8_t fmt = (format == POKE_AI_FORMAT_DOUBLES) ? 1u : 0u;
	/* Keep legacy direct mutations of weightsSingles/weightsDoubles visible as Vanilla fallback. */
	const struct PoketopiaAiBattleWeights* vanilla =
		(fmt == 1u) ? &bdb->weightsDoubles : &bdb->weightsSingles;
	uint8_t mask = bdb->profileLoadedMask[fmt];
	enum PoketopiaAiBattleWeightProfile p = PoketopiaAiBattleResolveWeightProfile(balanceModeMask);

	switch (p) {
	case POKE_AIB_PROFILE_FULL:
		if (mask & (1u << POKE_AIB_PROFILE_FULL)) {
			return &bdb->weightsProfiles[fmt][POKE_AIB_PROFILE_FULL];
		}
		if (mask & (1u << POKE_AIB_PROFILE_BALANCE)) {
			return &bdb->weightsProfiles[fmt][POKE_AIB_PROFILE_BALANCE];
		}
		if (mask & (1u << POKE_AIB_PROFILE_PASSIVE)) {
			return &bdb->weightsProfiles[fmt][POKE_AIB_PROFILE_PASSIVE];
		}
		return vanilla;
	case POKE_AIB_PROFILE_BALANCE:
		if (mask & (1u << POKE_AIB_PROFILE_BALANCE)) {
			return &bdb->weightsProfiles[fmt][POKE_AIB_PROFILE_BALANCE];
		}
		return vanilla;
	case POKE_AIB_PROFILE_PASSIVE:
		if (mask & (1u << POKE_AIB_PROFILE_PASSIVE)) {
			return &bdb->weightsProfiles[fmt][POKE_AIB_PROFILE_PASSIVE];
		}
		return vanilla;
	case POKE_AIB_PROFILE_VANILLA:
	default:
		return vanilla;
	}
}

bool PoketopiaAiBattleDbInit(
	struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiDatabase* baseDb,
	const char* assetsDir) {
	if (!bdb || !baseDb || !baseDb->loaded || !assetsDir) {
		return false;
	}
	memset(bdb, 0, sizeof(*bdb));
	bdb->baseDb = baseDb;
	PoketopiaAiBattleSetDefaultWeights(&bdb->weightsSingles, POKE_AI_FORMAT_SINGLES);
	PoketopiaAiBattleSetDefaultWeights(&bdb->weightsDoubles, POKE_AI_FORMAT_DOUBLES);
	for (uint8_t p = 0u; p < POKE_AIB_PROFILE_COUNT; ++p) {
		bdb->weightsProfiles[0][p] = bdb->weightsSingles;
		bdb->weightsProfiles[1][p] = bdb->weightsDoubles;
	}

	bdb->npcSetStart = (uint32_t*) calloc(POKE_AI_MAX_SPECIES_CAP, sizeof(uint32_t));
	bdb->npcSetLen = (uint16_t*) calloc(POKE_AI_MAX_SPECIES_CAP, sizeof(uint16_t));
	bdb->archStart = (uint32_t*) calloc(POKE_AI_MAX_SPECIES_CAP, sizeof(uint32_t));
	bdb->archLen = (uint16_t*) calloc(POKE_AI_MAX_SPECIES_CAP, sizeof(uint16_t));
	bdb->buildIdxSingles = (int32_t*) malloc(POKE_AI_MAX_SPECIES_CAP * sizeof(int32_t));
	bdb->buildIdxDoubles = (int32_t*) malloc(POKE_AI_MAX_SPECIES_CAP * sizeof(int32_t));
	if (!bdb->npcSetStart || !bdb->npcSetLen || !bdb->archStart || !bdb->archLen
			|| !bdb->buildIdxSingles || !bdb->buildIdxDoubles) {
		PoketopiaAiBattleDbDeinit(bdb);
		return false;
	}
	for (uint32_t sp = 0; sp < POKE_AI_MAX_SPECIES_CAP; ++sp) {
		bdb->buildIdxSingles[sp] = -1;
		bdb->buildIdxDoubles[sp] = -1;
	}

	char path[1024];
	if (!JoinPath(path, sizeof(path), assetsDir, "ai_battle_species_builds.tsv")
			|| !LoadSpeciesBuildsTsv(bdb, path)) {
		PoketopiaAiBattleDbDeinit(bdb);
		return false;
	}

	if (JoinPath(path, sizeof(path), assetsDir, "ai_battle_npc_sets.tsv")
			&& FileExistsReadable(path) && !LoadNpcSetsTsv(bdb, path)) {
		PoketopiaAiBattleDbDeinit(bdb);
		return false;
	}
	if (JoinPath(path, sizeof(path), assetsDir, "ai_battle_archetypes.tsv")
			&& FileExistsReadable(path) && !LoadArchetypesTsv(bdb, path)) {
		PoketopiaAiBattleDbDeinit(bdb);
		return false;
	}
	if (JoinPath(path, sizeof(path), assetsDir, "battle_weights_singles.tsv")
			&& FileExistsReadable(path)) {
		if (!PoketopiaAiBattleLoadWeightsTsv(&bdb->weightsSingles, path)) {
			PoketopiaAiBattleDbDeinit(bdb);
			return false;
		}
		bdb->weightsProfiles[0][POKE_AIB_PROFILE_VANILLA] = bdb->weightsSingles;
		bdb->profileLoadedMask[0] |= (uint8_t) (1u << POKE_AIB_PROFILE_VANILLA);
	}
	if (JoinPath(path, sizeof(path), assetsDir, "battle_weights_doubles.tsv")
			&& FileExistsReadable(path)) {
		if (!PoketopiaAiBattleLoadWeightsTsv(&bdb->weightsDoubles, path)) {
			PoketopiaAiBattleDbDeinit(bdb);
			return false;
		}
		bdb->weightsProfiles[1][POKE_AIB_PROFILE_VANILLA] = bdb->weightsDoubles;
		bdb->profileLoadedMask[1] |= (uint8_t) (1u << POKE_AIB_PROFILE_VANILLA);
	}
	/* Optional mode-specific override TSVs: missing files are silent; malformed files warn without corrupting loaded profiles. */
	static const char* const kOptWeightFiles[2][3] = {
		{
			"battle_weights_singles_passive.tsv",
			"battle_weights_singles_balance.tsv",
			"battle_weights_singles_full.tsv",
		},
		{
			"battle_weights_doubles_passive.tsv",
			"battle_weights_doubles_balance.tsv",
			"battle_weights_doubles_full.tsv",
		},
	};
	for (uint8_t fmt = 0u; fmt < 2u; ++fmt) {
		for (uint8_t p = 1u; p < POKE_AIB_PROFILE_COUNT; ++p) {
			if (JoinPath(path, sizeof(path), assetsDir, kOptWeightFiles[fmt][p - 1u])
					&& FileExistsReadable(path)) {
				struct PoketopiaAiBattleWeights tmp;
				if (PoketopiaAiBattleLoadWeightsTsv(&tmp, path)) {
					bdb->weightsProfiles[fmt][p] = tmp;
					bdb->profileLoadedMask[fmt] |= (uint8_t) (1u << p);
				} else {
					fprintf(stderr,
						"[poketopia_ai_battle] warning: failed to load optional weights TSV '%s'; ignoring override\n",
						path);
				}
			}
		}
	}
	if (JoinPath(path, sizeof(path), assetsDir, "abilities_symbols.tsv")
			&& FileExistsReadable(path) && !LoadSimAbilitySymbols(bdb, path)) {
		PoketopiaAiBattleDbDeinit(bdb);
		return false;
	}
	if (JoinPath(path, sizeof(path), assetsDir, "balance_items.tsv")
			&& FileExistsReadable(path) && !LoadBalanceItemsTsv(bdb, path)) {
		PoketopiaAiBattleDbDeinit(bdb);
		return false;
	}
	if (JoinPath(path, sizeof(path), assetsDir, "ai_battle_bonus_moves.tsv")
			&& FileExistsReadable(path) && !LoadBonusMovesTsv(bdb, path)) {
		PoketopiaAiBattleDbDeinit(bdb);
		return false;
	}

	bdb->loaded = true;
	return true;
}

void PoketopiaAiBattleDbDeinit(struct PoketopiaAiBattleDatabase* bdb) {
	if (!bdb) {
		return;
	}
	free(bdb->npcSets);
	free(bdb->npcSetStart);
	free(bdb->npcSetLen);
	free(bdb->archetypes);
	free(bdb->archStart);
	free(bdb->archLen);
	free(bdb->speciesBuilds);
	free(bdb->learnsetPool);
	free(bdb->buildIdxSingles);
	free(bdb->buildIdxDoubles);
	free(bdb->balanceItems);
	free(bdb->bonusMoves);
	memset(bdb, 0, sizeof(*bdb));
}

/* ---------- Layer 3 / ROM metadata lookups ---------- */

static const struct PoketopiaAiSpeciesBuildEntry* LookupSpeciesBuild(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint16_t species,
	uint8_t format) {
	if (!bdb || !bdb->loaded || !bdb->buildIdxSingles || !bdb->buildIdxDoubles
			|| species == 0u || species >= POKE_AI_MAX_SPECIES_CAP) {
		return NULL;
	}
	int32_t idx = (format == POKE_AI_FORMAT_DOUBLES)
		? bdb->buildIdxDoubles[species] : bdb->buildIdxSingles[species];
	if (idx < 0) {
		idx = (format == POKE_AI_FORMAT_DOUBLES)
			? bdb->buildIdxSingles[species] : bdb->buildIdxDoubles[species];
	}
	if (idx < 0 || (uint32_t) idx >= bdb->speciesBuildCount) {
		return NULL;
	}
	return &bdb->speciesBuilds[idx];
}

static uint8_t PopcountU8(uint8_t x) {
	uint8_t count = 0u;
	while (x != 0u) {
		count = (uint8_t) (count + (x & 1u));
		x >>= 1;
	}
	return count;
}

/*
 * Returns true when candidate deterministic overlay (overlayPriority > 0) strictly
 * outranks current by (priority, popcount(reqModeMask)).
 * Weighted set variants sharing overlayPriority == 0 (e.g. vanilla base set + mode-gated
 * variant set in the same pool slot) never supersede each other so both remain in belief.
 */
static bool NpcOverlayBeats(
	const struct PoketopiaAiNpcSetEntry* cand,
	const struct PoketopiaAiNpcSetEntry* cur) {
	if (cand->overlayPriority == 0u) {
		return false;
	}
	if (cand->overlayPriority != cur->overlayPriority) {
		return cand->overlayPriority > cur->overlayPriority;
	}
	return PopcountU8(cand->reqModeMask) > PopcountU8(cur->reqModeMask);
}

/*
 * Returns true if row relIdx within [nStart, nStart + nLen) is superseded by
 * another format- and mode-matching row sharing the same (poolId, slotId).
 */
static bool IsNpcRowSuperseded(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint32_t nStart,
	uint16_t nLen,
	uint16_t relIdx,
	uint8_t fmtBit,
	uint8_t balanceModeMask) {
	const struct PoketopiaAiNpcSetEntry* cur = &bdb->npcSets[nStart + relIdx];
	for (uint16_t j = 0; j < nLen; ++j) {
		if (j == relIdx) {
			continue;
		}
		const struct PoketopiaAiNpcSetEntry* other = &bdb->npcSets[nStart + j];
		if (other->poolId != cur->poolId || other->slotId != cur->slotId) {
			continue;
		}
		if ((other->formatMask & fmtBit) == 0u) {
			continue;
		}
		if ((other->reqModeMask & ~balanceModeMask) != 0u) {
			continue;
		}
		if (NpcOverlayBeats(other, cur)) {
			return true;
		}
	}
	return false;
}

/* Returns true when BONUS_MOVES mode is active and species lists moveId in bonusMoves. */
static bool SpeciesHasBonusMove(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t balanceModeMask,
	uint16_t species,
	uint16_t moveId) {
	if (!bdb || !bdb->bonusMoves || moveId == 0u
			|| (balanceModeMask & POKE_AI_BALANCE_MASK_BONUS_MOVES) == 0u
			|| species == 0u || species >= POKE_AI_MAX_SPECIES_CAP) {
		return false;
	}
	const struct PoketopiaAiBattleBonusMoves* bm = &bdb->bonusMoves[species];
	for (uint8_t i = 0; i < bm->count && i < POKE_AIB_MAX_MOVES; ++i) {
		if (bm->moves[i] == moveId) {
			return true;
		}
	}
	return false;
}

/*
 * Checks Layer 3 move legality against sorted learnsetPool and (only when
 * POKE_AI_BALANCE_MASK_BONUS_MOVES is active) curated bonusMoves.
 */
static bool IsMoveLegalForLayer3(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t balanceModeMask,
	const struct PoketopiaAiSpeciesBuildEntry* build,
	uint16_t species,
	uint16_t moveId) {
	if (moveId == 0u) {
		return false;
	}
	if (bdb && bdb->learnsetPool && build && build->learnsetCount > 0u) {
		const uint16_t* base = bdb->learnsetPool + build->learnsetStart;
		if (bsearch(&moveId, base, (size_t) build->learnsetCount, sizeof(uint16_t), CompareU16) != NULL) {
			return true;
		}
	}
	return SpeciesHasBonusMove(bdb, balanceModeMask, species, moveId);
}

static uint16_t ResolveFallbackAbility(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiSpeciesBuildEntry* build,
	uint16_t species,
	uint8_t balanceModeMask) {
	const struct PoketopiaAiDatabase* baseDb = bdb ? bdb->baseDb : NULL;
	const struct PoketopiaAiSpeciesMeta* effSp = PoketopiaAiGetSpeciesMetaForMask(
		baseDb, balanceModeMask, species);
	if ((balanceModeMask & POKE_AI_BALANCE_MASK_ABILITIES) != 0u && effSp) {
		/* Keep build->ability only if it remains valid under balanced abilities. */
		if (build && build->ability != 0u) {
			for (uint8_t i = 0; i < 3u; ++i) {
				if (effSp->abilities[i] == build->ability) {
					return build->ability;
				}
			}
		}
		for (uint8_t i = 0; i < 3u; ++i) {
			if (effSp->abilities[i] != 0u) {
				return effSp->abilities[i];
			}
		}
	}
	if (build && build->ability != 0u) {
		return build->ability;
	}
	if (effSp) {
		for (uint8_t i = 0; i < 3u; ++i) {
			if (effSp->abilities[i] != 0u) {
				return effSp->abilities[i];
			}
		}
	}
	return 0u;
}

/*
 * Resolves a Layer 1 or Layer 2 candidate ability against the active
 * balanceModeMask so NPC sets authored against vanilla ability slots map
 * deterministically onto their corresponding Balance Mode ability slot.
 *
 * Params:
 *   bdb              - Loaded battle AI database (must be non-NULL for lookup).
 *   build            - Optional Layer 3 species build used as fallback.
 *   species          - Species ID to inspect.
 *   candidateAbility - Authored vanilla/overlay ability ID (0 means unspecified).
 *   balanceModeMask  - Active HPTL balanceModeMask bitfield.
 * Returns:
 *   Valid ability ID for species under balanceModeMask, or 0 if unavailable.
 */
static uint16_t ResolveAbilityForMode(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiSpeciesBuildEntry* build,
	uint16_t species,
	uint16_t candidateAbility,
	uint8_t balanceModeMask) {
	// Unspecified ability falls back directly to species/build default.
	if (candidateAbility == 0u) {
		return ResolveFallbackAbility(bdb, build, species, balanceModeMask);
	}
	const struct PoketopiaAiDatabase* baseDb = bdb ? bdb->baseDb : NULL;
	const struct PoketopiaAiSpeciesMeta* effSp = PoketopiaAiGetSpeciesMetaForMask(
		baseDb, balanceModeMask, species);
	if ((balanceModeMask & POKE_AI_BALANCE_MASK_ABILITIES) != 0u && effSp) {
		// Keep candidateAbility directly if it remains legal under Balance Abilities.
		for (uint8_t i = 0; i < 3u; ++i) {
			if (effSp->abilities[i] == candidateAbility) {
				return candidateAbility;
			}
		}
		// Remap vanilla ability slot index onto the corresponding Balance Abilities slot.
		const struct PoketopiaAiSpeciesMeta* vanSp = PoketopiaAiGetSpeciesMetaForMask(
			baseDb, 0u, species);
		if (vanSp) {
			for (uint8_t i = 0; i < 3u; ++i) {
				if (vanSp->abilities[i] == candidateAbility && effSp->abilities[i] != 0u) {
					return effSp->abilities[i];
				}
			}
		}
		return ResolveFallbackAbility(bdb, build, species, balanceModeMask);
	}
	return candidateAbility;
}

static uint16_t FindMegaStoneForSpecies(const struct PoketopiaAiBattleDatabase* bdb, uint16_t species) {
	if (!bdb || !bdb->baseDb || species == 0u) {
		return 0u;
	}
	for (uint16_t i = 0; i < bdb->baseDb->formCount; ++i) {
		const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
		if (fm->baseSpecies == species && fm->kind == POKE_AI_FORM_MEGA_ITEM && fm->triggerId != 0u) {
			return fm->triggerId;
		}
	}
	return 0u;
}

static bool IsHypothesisMegaCompatible(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint16_t species,
	const struct PoketopiaAiSetHypothesis* h) {
	if (!bdb || !bdb->baseDb) {
		return true;
	}
	bool hasAnyFormEntry = false;
	for (uint16_t i = 0; i < bdb->baseDb->formCount; ++i) {
		const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
		if (fm->baseSpecies != species) {
			continue;
		}
		if (fm->kind == POKE_AI_FORM_MEGA_ITEM) {
			hasAnyFormEntry = true;
			if (h->item == fm->triggerId) {
				return true;
			}
		} else if (fm->kind == POKE_AI_FORM_MEGA_MOVE) {
			hasAnyFormEntry = true;
			if (MovesContain(h->moves, fm->triggerId)) {
				return true;
			}
		}
	}
	if (hasAnyFormEntry) {
		return false;
	}
	if (bdb->baseDb->items && h->item > 0u && h->item < POKE_AI_MAX_ITEMS_CAP) {
		return (bdb->baseDb->items[h->item].flags & POKE_AI_IFLAG_MEGA_STONE) != 0u;
	}
	return true;
}

/* ---------- Largest-remainder exact normalization to 1000 ---------- */

static void NormalizePermille(uint32_t* weights, uint16_t* outPermille, uint8_t count) {
	uint64_t sum = 0ULL;
	for (uint8_t i = 0; i < count; ++i) {
		outPermille[i] = 0u;
		sum += weights[i];
	}
	if (sum == 0ULL || count == 0u) {
		return;
	}
	uint64_t rem[POKE_AIB_MAX_HYPOTHESES];
	bool used[POKE_AIB_MAX_HYPOTHESES];
	uint32_t total = 0u;
	for (uint8_t i = 0; i < count; ++i) {
		uint64_t num = (uint64_t) weights[i] * 1000ULL;
		outPermille[i] = (uint16_t) (num / sum);
		rem[i] = num % sum;
		used[i] = false;
		total += outPermille[i];
	}
	while (total < 1000u) {
		uint8_t best = count;
		for (uint8_t i = 0; i < count; ++i) {
			if (used[i] || weights[i] == 0u) {
				continue;
			}
			if (best == count
					|| rem[i] > rem[best]
					|| (rem[i] == rem[best] && weights[i] > weights[best])) {
				best = i;
			}
		}
		if (best == count) {
			break;
		}
		outPermille[best]++;
		used[best] = true;
		total++;
	}
}

static void RecomputeKnownMoveMask(struct PoketopiaAiOppBeliefSlot* slot) {
	for (uint8_t i = 0; i < slot->hypCount; ++i) {
		uint8_t mask = 0u;
		for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
			uint16_t mv = slot->hyps[i].moves[m];
			if (mv == 0u) {
				continue;
			}
			for (uint8_t r = 0; r < slot->revealedMoveCount; ++r) {
				if (slot->revealedMoves[r] == mv) {
					mask |= (uint8_t) (1u << m);
					break;
				}
			}
		}
		slot->hyps[i].knownMoveMask = mask;
	}
}

/* ---------- Candidate buffer & Layer 2 expansion ---------- */

static uint32_t SumLayerWeights(const uint32_t layerMax[4]) {
	uint64_t sum = (uint64_t) layerMax[0] + layerMax[1] + layerMax[2] + layerMax[3];
	return (sum > 1000000ULL) ? 1000000u : (uint32_t) sum;
}

static void AddOrMergeCandidate(
	struct HypothesisCandidate* cands,
	uint8_t* candCount,
	const struct HypothesisCandidate* incoming) {
	struct HypothesisCandidate norm = *incoming;
	SortMovesCanonical(norm.moves);
	if (norm.moves[0] == 0u || norm.rawWeight == 0u) {
		return;
	}
	uint8_t src = (norm.sourcePriority < 4u) ? norm.sourcePriority : POKE_AIB_SRC_LAYER3;
	memset(norm.layerMax, 0, sizeof(norm.layerMax));
	norm.layerMax[src] = norm.rawWeight;
	norm.rawWeight = SumLayerWeights(norm.layerMax);

	for (uint8_t i = 0; i < *candCount; ++i) {
		struct HypothesisCandidate* existing = &cands[i];
		if (existing->ability == norm.ability
				&& existing->item == norm.item
				&& memcmp(existing->moves, norm.moves, sizeof(norm.moves)) == 0) {
			/* Keep distinct Layer 1 EV/nature/tera variants separate when both rows are concrete Layer 1 builds. */
			if (src == POKE_AIB_SRC_LAYER1 && existing->layerMax[POKE_AIB_SRC_LAYER1] > 0u
					&& (existing->nature != norm.nature
						|| existing->evPreset != norm.evPreset
						|| existing->teraType != norm.teraType)) {
				continue;
			}
			/* Keep max per layer so duplicated NPC pools do not drown out archetypes. */
			if (norm.layerMax[src] > existing->layerMax[src]) {
				existing->layerMax[src] = norm.layerMax[src];
			}
			existing->rawWeight = SumLayerWeights(existing->layerMax);
			if (norm.sourcePriority > existing->sourcePriority) {
				existing->sourcePriority = norm.sourcePriority;
				if (norm.teraType != 0u) existing->teraType = norm.teraType;
				if (norm.nature != 0u) existing->nature = norm.nature;
				if (norm.evPreset != 0u) existing->evPreset = norm.evPreset;
			} else {
				if (existing->teraType == 0u) existing->teraType = norm.teraType;
				if (existing->nature == 0u) existing->nature = norm.nature;
				if (existing->evPreset == 0u) existing->evPreset = norm.evPreset;
			}
			existing->gimmickFlags |= norm.gimmickFlags;
			return;
		}
	}
	if (*candCount < POKE_AIB_MAX_CANDIDATES) {
		cands[(*candCount)++] = norm;
	} else {
		/* Replace lowest-weight candidate when incoming has strictly higher priority weight. */
		uint8_t worst = 0u;
		for (uint8_t i = 1; i < *candCount; ++i) {
			if (cands[i].rawWeight < cands[worst].rawWeight) {
				worst = i;
			}
		}
		if (norm.rawWeight > cands[worst].rawWeight) {
			cands[worst] = norm;
		}
	}
}

static void FillMovesFromBuild(
	uint16_t moves[POKE_AIB_MAX_MOVES],
	uint8_t* count,
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiSpeciesBuildEntry* build) {
	if (build) {
		for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES && *count < POKE_AIB_MAX_MOVES; ++m) {
			AppendUniqueMove(moves, count, build->moves[m]);
		}
		if (bdb && bdb->learnsetPool) {
			for (uint32_t i = 0; i < build->learnsetCount && *count < POKE_AIB_MAX_MOVES; ++i) {
				AppendUniqueMove(moves, count, bdb->learnsetPool[build->learnsetStart + i]);
			}
		}
	}
}

static uint32_t TaperWeight(uint32_t base, uint8_t rankIdx) {
	uint32_t pct = (rankIdx >= 6u) ? 52u : (100u - (uint32_t) rankIdx * 8u);
	uint32_t out = (base * pct) / 100u;
	return out > 0u ? out : 1u;
}

/*
 * Expands one Layer 2 ARCHETYPE or PARTNER_COMBO row into distinct 4-move
 * hypotheses covering req_moves_csv + top combinations of flex_moves_csv.
 */
static void ExpandArchetypeCandidates(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiArchetypeEntry* arch,
	const struct PoketopiaAiSpeciesBuildEntry* build,
	uint8_t balanceModeMask,
	uint32_t baseWeight,
	uint8_t sourcePriority,
	uint8_t maxVariants,
	struct HypothesisCandidate* cands,
	uint8_t* candCount) {
	uint16_t ab = ResolveAbilityForMode(bdb, build, arch->species, arch->ability, balanceModeMask);
	uint16_t it = arch->item != 0u ? arch->item : (build ? build->item : 0u);
	uint8_t tera = arch->teraType != 0u ? arch->teraType : (build ? build->teraType : 0u);
	uint8_t gflags = (tera != 0u) ? POKE_AIB_GIMMICK_TERA : 0u;
	uint8_t nreq = arch->reqMoveCount;
	uint8_t nflex = arch->flexMoveCount;
	uint8_t emitted = 0u;

	if (nreq >= POKE_AIB_MAX_MOVES || nflex == 0u) {
		struct HypothesisCandidate c;
		memset(&c, 0, sizeof(c));
		c.ability = ab;
		c.item = it;
		c.teraType = tera;
		c.gimmickFlags = gflags;
		c.sourcePriority = sourcePriority;
		c.rawWeight = baseWeight;
		uint8_t cnt = 0u;
		for (uint8_t r = 0; r < nreq && cnt < POKE_AIB_MAX_MOVES; ++r) {
			AppendUniqueMove(c.moves, &cnt, arch->reqMoves[r]);
		}
		for (uint8_t f = 0; f < nflex && cnt < POKE_AIB_MAX_MOVES; ++f) {
			AppendUniqueMove(c.moves, &cnt, arch->flexMoves[f]);
		}
		FillMovesFromBuild(c.moves, &cnt, bdb, build);
		AddOrMergeCandidate(cands, candCount, &c);
		return;
	}

	uint8_t need = (uint8_t) (POKE_AIB_MAX_MOVES - nreq);
	if (need == 1u) {
		for (uint8_t a = 0; a < nflex && emitted < maxVariants; ++a) {
			struct HypothesisCandidate c;
			memset(&c, 0, sizeof(c));
			c.ability = ab;
			c.item = it;
			c.teraType = tera;
			c.gimmickFlags = gflags;
			c.sourcePriority = sourcePriority;
			c.rawWeight = TaperWeight(baseWeight, emitted);
			uint8_t cnt = 0u;
			for (uint8_t r = 0; r < nreq; ++r) {
				AppendUniqueMove(c.moves, &cnt, arch->reqMoves[r]);
			}
			AppendUniqueMove(c.moves, &cnt, arch->flexMoves[a]);
			FillMovesFromBuild(c.moves, &cnt, bdb, build);
			AddOrMergeCandidate(cands, candCount, &c);
			emitted++;
		}
	} else if (need == 2u) {
		for (uint8_t a = 0; a < nflex && emitted < maxVariants; ++a) {
			for (uint8_t b = (uint8_t) (a + 1u); b < nflex && emitted < maxVariants; ++b) {
				struct HypothesisCandidate c;
				memset(&c, 0, sizeof(c));
				c.ability = ab;
				c.item = it;
				c.teraType = tera;
				c.gimmickFlags = gflags;
				c.sourcePriority = sourcePriority;
				c.rawWeight = TaperWeight(baseWeight, emitted);
				uint8_t cnt = 0u;
				for (uint8_t r = 0; r < nreq; ++r) {
					AppendUniqueMove(c.moves, &cnt, arch->reqMoves[r]);
				}
				AppendUniqueMove(c.moves, &cnt, arch->flexMoves[a]);
				AppendUniqueMove(c.moves, &cnt, arch->flexMoves[b]);
				FillMovesFromBuild(c.moves, &cnt, bdb, build);
				AddOrMergeCandidate(cands, candCount, &c);
				emitted++;
			}
		}
	} else {
		/* need == 3: emit diverse 3-move subsets from flex_moves_csv. */
		for (uint8_t a = 0; a < nflex && emitted < maxVariants; ++a) {
			for (uint8_t b = (uint8_t) (a + 1u); b < nflex && emitted < maxVariants; ++b) {
				for (uint8_t d = (uint8_t) (b + 1u); d < nflex && emitted < maxVariants; ++d) {
					struct HypothesisCandidate c;
					memset(&c, 0, sizeof(c));
					c.ability = ab;
					c.item = it;
					c.teraType = tera;
					c.gimmickFlags = gflags;
					c.sourcePriority = sourcePriority;
					c.rawWeight = TaperWeight(baseWeight, emitted);
					uint8_t cnt = 0u;
					for (uint8_t r = 0; r < nreq; ++r) {
						AppendUniqueMove(c.moves, &cnt, arch->reqMoves[r]);
					}
					AppendUniqueMove(c.moves, &cnt, arch->flexMoves[a]);
					AppendUniqueMove(c.moves, &cnt, arch->flexMoves[b]);
					AppendUniqueMove(c.moves, &cnt, arch->flexMoves[d]);
					FillMovesFromBuild(c.moves, &cnt, bdb, build);
					AddOrMergeCandidate(cands, candCount, &c);
					emitted++;
				}
			}
		}
	}

	if (emitted == 0u) {
		struct HypothesisCandidate c;
		memset(&c, 0, sizeof(c));
		c.ability = ab;
		c.item = it;
		c.teraType = tera;
		c.gimmickFlags = gflags;
		c.sourcePriority = sourcePriority;
		c.rawWeight = baseWeight;
		uint8_t cnt = 0u;
		for (uint8_t r = 0; r < nreq; ++r) {
			AppendUniqueMove(c.moves, &cnt, arch->reqMoves[r]);
		}
		for (uint8_t f = 0; f < nflex; ++f) {
			AppendUniqueMove(c.moves, &cnt, arch->flexMoves[f]);
		}
		FillMovesFromBuild(c.moves, &cnt, bdb, build);
		AddOrMergeCandidate(cands, candCount, &c);
	}
}

static int CompareCandidatesDesc(const void* a, const void* b) {
	const struct HypothesisCandidate* ca = (const struct HypothesisCandidate*) a;
	const struct HypothesisCandidate* cb = (const struct HypothesisCandidate*) b;
	if (ca->rawWeight != cb->rawWeight) {
		return (ca->rawWeight > cb->rawWeight) ? -1 : 1;
	}
	if (ca->sourcePriority != cb->sourcePriority) {
		return (ca->sourcePriority > cb->sourcePriority) ? -1 : 1;
	}
	if (ca->ability != cb->ability) return (ca->ability < cb->ability) ? -1 : 1;
	if (ca->item != cb->item) return (ca->item < cb->item) ? -1 : 1;
	for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
		if (ca->moves[m] != cb->moves[m]) {
			return (ca->moves[m] < cb->moves[m]) ? -1 : 1;
		}
	}
	if (ca->teraType != cb->teraType) {
		return (ca->teraType < cb->teraType) ? -1 : 1;
	}
	if (ca->nature != cb->nature) {
		return (ca->nature < cb->nature) ? -1 : 1;
	}
	return (ca->evPreset > cb->evPreset) - (ca->evPreset < cb->evPreset);
}

/*
 * Synthesizes partner_item_id hypotheses on slot partnerSlot by cloning up to
 * two top existing candidates (or Layer 3 build) with partnerItem equipped.
 */
static void ApplyPartnerItemBoost(
	struct PoketopiaAiOppBeliefSlot* partnerSlot,
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t format,
	uint8_t balanceModeMask,
	uint16_t partnerItem,
	uint16_t priorWeight,
	struct HypothesisCandidate* partnerCands,
	uint8_t* partnerCandCount) {
	if (!partnerSlot || partnerItem == 0u) {
		return;
	}
	uint32_t boost = (uint32_t) priorWeight * 24u;
	uint8_t boostedExisting = 0u;
	for (uint8_t i = 0; i < *partnerCandCount; ++i) {
		if (partnerCands[i].item == partnerItem) {
			if (boost > partnerCands[i].layerMax[POKE_AIB_SRC_COMBO]) {
				partnerCands[i].layerMax[POKE_AIB_SRC_COMBO] = boost;
			}
			partnerCands[i].rawWeight = SumLayerWeights(partnerCands[i].layerMax);
			partnerCands[i].sourcePriority = POKE_AIB_SRC_COMBO;
			boostedExisting++;
		}
	}
	if (boostedExisting > 0u) {
		return;
	}

	/* Sort a snapshot copy of current partner candidates to clone its top 2 movesets. */
	if (*partnerCandCount > 0u) {
		struct HypothesisCandidate tmp[POKE_AIB_MAX_CANDIDATES];
		uint8_t n = *partnerCandCount;
		memcpy(tmp, partnerCands, (size_t) n * sizeof(tmp[0]));
		qsort(tmp, (size_t) n, sizeof(tmp[0]), CompareCandidatesDesc);
		uint8_t clones = (n >= 2u) ? 2u : 1u;
		for (uint8_t k = 0; k < clones; ++k) {
			struct HypothesisCandidate c = tmp[k];
			c.item = partnerItem;
			c.sourcePriority = POKE_AIB_SRC_COMBO;
			c.rawWeight = (k == 0u) ? boost : ((boost * 88u) / 100u);
			AddOrMergeCandidate(partnerCands, partnerCandCount, &c);
		}
		return;
	}

	const struct PoketopiaAiSpeciesBuildEntry* build = LookupSpeciesBuild(bdb, partnerSlot->species, format);
	if (build) {
		struct HypothesisCandidate c;
		memset(&c, 0, sizeof(c));
		c.ability = ResolveFallbackAbility(bdb, build, partnerSlot->species, balanceModeMask);
		c.item = partnerItem;
		c.teraType = build->teraType;
		c.gimmickFlags = (build->teraType != 0u) ? POKE_AIB_GIMMICK_TERA : 0u;
		c.sourcePriority = POKE_AIB_SRC_COMBO;
		c.rawWeight = boost;
		memcpy(c.moves, build->moves, sizeof(c.moves));
		AddOrMergeCandidate(partnerCands, partnerCandCount, &c);
	}
}

/* Forward declarations for passive/bonus helpers used during SessionInit. */
static uint32_t ScoreLearnsetMoveUtility(
	const struct PoketopiaAiDatabase* baseDb,
	uint8_t balanceModeMask,
	uint8_t type1,
	uint8_t type2,
	uint8_t format,
	uint16_t moveId);
static int CompareRankedMovesDesc(const void* a, const void* b);
static void RefilterSlotHypotheses(
	struct PoketopiaAiBattleSession* sess,
	struct PoketopiaAiOppBeliefSlot* slot);

struct RankedMove {
	uint16_t moveId;
	uint32_t score;
};

#define POKE_AIB_BONUS_MOVE_UTILITY_BUMP 90u

/* Builds a Layer 3 bonus-augmented move list when BONUS_MOVES is enabled. */
static bool BuildBonusLayer3Moves(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiSpeciesBuildEntry* build,
	uint16_t species,
	uint8_t format,
	uint8_t balanceModeMask,
	uint16_t outMoves[POKE_AIB_MAX_MOVES]) {
	if (!bdb || !bdb->bonusMoves || !build
			|| (balanceModeMask & POKE_AI_BALANCE_MASK_BONUS_MOVES) == 0u
			|| species == 0u || species >= POKE_AI_MAX_SPECIES_CAP) {
		return false;
	}
	const struct PoketopiaAiBattleBonusMoves* bm = &bdb->bonusMoves[species];
	if (bm->count == 0u) {
		return false;
	}
	const struct PoketopiaAiDatabase* baseDb = bdb->baseDb;
	const struct PoketopiaAiSpeciesMeta* effSp = PoketopiaAiGetSpeciesMetaForMask(
		baseDb, balanceModeMask, species);
	uint8_t t1 = effSp ? effSp->type1 : 0u;
	uint8_t t2 = effSp ? effSp->type2 : 0u;

	struct RankedMove pool[POKE_AIB_MAX_MOVES * 2u];
	uint8_t pCount = 0u;
	for (uint8_t i = 0; i < bm->count && i < POKE_AIB_MAX_MOVES; ++i) {
		uint16_t mv = bm->moves[i];
		if (mv == 0u) continue;
		bool dup = false;
		for (uint8_t j = 0; j < pCount; ++j) {
			if (pool[j].moveId == mv) { dup = true; break; }
		}
		if (dup) continue;
		pool[pCount].moveId = mv;
		pool[pCount].score = ScoreLearnsetMoveUtility(baseDb, balanceModeMask, t1, t2, format, mv)
			+ POKE_AIB_BONUS_MOVE_UTILITY_BUMP;
		pCount++;
	}
	if (pCount == 0u) {
		return false;
	}
	qsort(pool, (size_t) pCount, sizeof(pool[0]), CompareRankedMovesDesc);
	memset(outMoves, 0, sizeof(uint16_t) * POKE_AIB_MAX_MOVES);
	uint8_t mc = 0u;
	/* Take top 2 bonus moves, then fill remaining slots with best build moves. */
	for (uint8_t i = 0; i < pCount && mc < 2u; ++i) {
		AppendUniqueMove(outMoves, &mc, pool[i].moveId);
	}
	for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES && mc < POKE_AIB_MAX_MOVES; ++m) {
		AppendUniqueMove(outMoves, &mc, build->moves[m]);
	}
	for (uint8_t i = 0; i < pCount && mc < POKE_AIB_MAX_MOVES; ++i) {
		AppendUniqueMove(outMoves, &mc, pool[i].moveId);
	}
	return mc > 0u;
}

/*
 * Infers the active battle regulation bucket from ROM gimmick mask and init flags.
 *
 * Params:
 *   allowedGimmickMask: ROM gimmick permission bitmask (bits 1..5).
 *   initFlags: HPTL OP_INIT flags (POKE_AIB_INIT_FLAG_INVERSE = bit 1).
 * Returns:
 *   Active enum PoketopiaAiRuleBucket value for cross-regulation prior weighting.
 */
static uint8_t InferActiveRuleBucket(uint8_t allowedGimmickMask, uint8_t initFlags) {
	if ((initFlags & POKE_AIB_INIT_FLAG_INVERSE) != 0u) {
		return POKE_AIB_RULE_INVERSE;
	}
	uint8_t multiGimmickBits = (uint8_t) (
		(1u << POKE_AIB_ROM_GIMMICK_MEGA)
		| (1u << POKE_AIB_ROM_GIMMICK_ULTRA_BURST)
		| (1u << POKE_AIB_ROM_GIMMICK_Z_MOVE)
		| (1u << POKE_AIB_ROM_GIMMICK_DYNAMAX));
	if ((allowedGimmickMask & multiGimmickBits) != 0u) {
		return POKE_AIB_RULE_GIMMICK_ALL;
	}
	if ((allowedGimmickMask & (1u << POKE_AIB_ROM_GIMMICK_TERA)) != 0u) {
		return POKE_AIB_RULE_TERA;
	}
	return POKE_AIB_RULE_NO_GIMMICK;
}

/*
 * Computes regulation-weighted unknown-pool Layer 1 prior weight.
 * Prevents Inverse or 4-gimmick (Dynamax/Z/Mega) builds from polluting standard
 * Tera or No-Gimmick inference while keeping closely correlated rules informative.
 *
 * Params:
 *   baseWeight: Layer 1 set weight (>0).
 *   allowedGimmickMask: ROM gimmick permission bitmask (0 = no-gimmick or unset).
 *   activeRule: Active regulation from InferActiveRuleBucket().
 *   setRuleBucket: Source set's PoketopiaAiRuleBucket (0 = legacy TSV).
 *   setGimmickFlags: Source set's POKE_AIB_GIMMICK_* bitmask.
 * Returns:
 *   Positive prior weight (>= 1).
 */
static uint32_t ComputeRulePriorWeight(
	uint16_t baseWeight,
	uint8_t allowedGimmickMask,
	uint8_t activeRule,
	uint8_t setRuleBucket,
	uint8_t setGimmickFlags) {
	uint32_t w = baseWeight > 0u ? (uint32_t) baseWeight : 1u;
	if (setRuleBucket == POKE_AIB_RULE_NONE) {
		return w * 3u;
	}
	/* Sets requiring Mega or Z-Crystal cannot use their core gimmick outside multi-gimmick cups. */
	bool needsMegaOrZ = (setGimmickFlags & (POKE_AIB_GIMMICK_MEGA | POKE_AIB_GIMMICK_ZMOVE)) != 0u;
	bool allowsMegaOrZ = (allowedGimmickMask
		& ((1u << POKE_AIB_ROM_GIMMICK_MEGA) | (1u << POKE_AIB_ROM_GIMMICK_Z_MOVE))) != 0u;
	if (needsMegaOrZ && !allowsMegaOrZ) {
		uint32_t low = w / 4u;
		return low > 0u ? low : 1u;
	}

	uint32_t scaled = w * 3u;
	switch (activeRule) {
	case POKE_AIB_RULE_INVERSE:
		if (setRuleBucket == POKE_AIB_RULE_INVERSE) {
			scaled = w * 4u;
		} else if (setRuleBucket == POKE_AIB_RULE_TERA
				|| setRuleBucket == POKE_AIB_RULE_GS_TERA
				|| setRuleBucket == POKE_AIB_RULE_NO_GIMMICK) {
			scaled = w;
		} else {
			scaled = w / 4u;
		}
		break;
	case POKE_AIB_RULE_GIMMICK_ALL:
		if (setRuleBucket == POKE_AIB_RULE_GIMMICK_ALL
				|| setRuleBucket == POKE_AIB_RULE_UNRESTRICTED_ALL) {
			scaled = w * 3u;
		} else if (setRuleBucket == POKE_AIB_RULE_TERA
				|| setRuleBucket == POKE_AIB_RULE_GS_TERA) {
			scaled = w * 2u;
		} else if (setRuleBucket == POKE_AIB_RULE_NO_GIMMICK) {
			scaled = w;
		} else {
			scaled = w / 4u;
		}
		break;
	case POKE_AIB_RULE_TERA:
		if (setRuleBucket == POKE_AIB_RULE_TERA
				|| setRuleBucket == POKE_AIB_RULE_GS_TERA) {
			scaled = w * 3u;
		} else if (setRuleBucket == POKE_AIB_RULE_NO_GIMMICK) {
			scaled = w * 2u;
		} else if (setRuleBucket == POKE_AIB_RULE_GIMMICK_ALL
				|| setRuleBucket == POKE_AIB_RULE_UNRESTRICTED_ALL) {
			scaled = w;
		} else {
			scaled = w / 4u;
		}
		break;
	case POKE_AIB_RULE_NO_GIMMICK:
	default:
		if (setRuleBucket == POKE_AIB_RULE_NO_GIMMICK
				|| setRuleBucket == POKE_AIB_RULE_TERA
				|| setRuleBucket == POKE_AIB_RULE_GS_TERA) {
			scaled = w * 3u;
		} else if (setRuleBucket == POKE_AIB_RULE_GIMMICK_ALL
				|| setRuleBucket == POKE_AIB_RULE_UNRESTRICTED_ALL) {
			scaled = w;
		} else {
			scaled = w / 4u;
		}
		break;
	}
	return scaled > 0u ? scaled : 1u;
}

/* ---------- Public session lifecycle ---------- */

void PoketopiaAiBattleSessionInit(
	struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleInitReq* req) {
	if (!sess) {
		return;
	}
	memset(sess, 0, sizeof(*sess));
	if (!req) {
		return;
	}
	sess->battleSeed = req->battleSeed;
	sess->format = req->format;
	sess->actingSide = req->actingSide;
	sess->oppCount = req->oppCount <= POKE_AIB_MAX_PARTY ? req->oppCount : POKE_AIB_MAX_PARTY;
	sess->selfCount = req->selfCount <= POKE_AIB_MAX_PARTY ? req->selfCount : POKE_AIB_MAX_PARTY;
	sess->balanceModeMask = req->balanceModeMask;
	sess->allowedGimmickMask = req->allowedGimmickMask;
	sess->policyTier = req->policyTier;
	sess->aiStyleHint = req->aiStyleHint;
	sess->policyFlags = req->policyFlags;
	sess->initFlags = req->initFlags;
	sess->poolId = req->poolId;
	for (uint8_t s = 0u; s < 2u; ++s) {
		sess->activePartySlotPrev[s][0] = POKE_SIM_SLOT_NONE;
		sess->activePartySlotPrev[s][1] = POKE_SIM_SLOT_NONE;
	}
	sess->oppBehavior.pendingActiveSlot[0] = POKE_SIM_SLOT_NONE;
	sess->oppBehavior.pendingActiveSlot[1] = POKE_SIM_SLOT_NONE;

	uint8_t fmtBit = FormatToMaskBit(req->format);

	/* Collect per-slot candidate pools first so PARTNER_COMBO can boost both paired slots. */
	struct HypothesisCandidate candPools[POKE_AIB_MAX_PARTY][POKE_AIB_MAX_CANDIDATES];
	uint8_t candCounts[POKE_AIB_MAX_PARTY];
	memset(candCounts, 0, sizeof(candCounts));

	/* Initialize public slot fields while skipping species == 0 holes safely. */
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		uint16_t sp = req->oppSpecies[i];
		if (sp == 0u || sp >= POKE_AI_MAX_SPECIES_CAP) {
			continue;
		}
		struct PoketopiaAiOppBeliefSlot* slot = &sess->opp[i];
		slot->species = sp;
		slot->level = req->oppLevel[i] ? req->oppLevel[i] : 50u;
		slot->publicType1 = req->oppType1[i];
		slot->publicType2 = req->oppType2[i];
		slot->revealPolicy = req->oppRevealPolicy[i];
		if ((sess->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) != 0u) {
			slot->revealedPassiveAbility = req->oppPublicPassive[i];
			slot->passivePriorPermille = req->oppPublicPassive[i] != 0u ? 1000u : 0u;
		} else {
			slot->revealedPassiveAbility = 0u;
			slot->passivePriorPermille = 0u;
		}
	}

	if (!bdb || !bdb->loaded) {
		return;
	}
	sess->db = bdb;

	/* Pass 1: Layer 2 base ARCHETYPE, Layer 1 NPC sets, and Layer 3 baseline per slot. */
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		uint16_t sp = sess->opp[i].species;
		if (sp == 0u) {
			continue;
		}
		const struct PoketopiaAiSpeciesBuildEntry* build = LookupSpeciesBuild(bdb, sp, req->format);

		uint32_t aStart = bdb->archStart[sp];
		uint16_t aLen = bdb->archLen[sp];
		for (uint16_t k = 0; k < aLen; ++k) {
			const struct PoketopiaAiArchetypeEntry* arch = &bdb->archetypes[aStart + k];
			if (arch->kind != POKE_AIB_ARCH_KIND_ARCHETYPE) {
				continue;
			}
			if ((arch->formatMask & fmtBit) == 0u) {
				continue;
			}
			if ((arch->reqModeMask & ~sess->balanceModeMask) != 0u) {
				continue;
			}
			ExpandArchetypeCandidates(
				bdb, arch, build, sess->balanceModeMask,
				(uint32_t) arch->priorWeight * 10u,
				POKE_AIB_SRC_LAYER2, 6u,
				candPools[i], &candCounts[i]);
		}

		uint32_t nStart = bdb->npcSetStart[sp];
		uint16_t nLen = bdb->npcSetLen[sp];
		for (uint16_t k = 0; k < nLen; ++k) {
			const struct PoketopiaAiNpcSetEntry* ns = &bdb->npcSets[nStart + k];
			if ((ns->formatMask & fmtBit) == 0u) {
				continue;
			}
			if ((ns->reqModeMask & ~sess->balanceModeMask) != 0u) {
				continue;
			}
			/* Keep only the highest-ranked matching overlay per (poolId, slotId). */
			if (IsNpcRowSuperseded(bdb, nStart, nLen, k, fmtBit, sess->balanceModeMask)) {
				continue;
			}
			struct HypothesisCandidate c;
			memset(&c, 0, sizeof(c));
			c.ability = ResolveAbilityForMode(bdb, build, sp, ns->ability, sess->balanceModeMask);
			c.item = ns->item;
			c.teraType = ns->teraType;
			c.nature = ns->nature;
			c.evPreset = ns->evPreset;
			c.gimmickFlags = ns->gimmickFlags;
			c.sourcePriority = POKE_AIB_SRC_LAYER1;
			memcpy(c.moves, ns->moves, sizeof(c.moves));
			if (req->poolId != 0u && req->poolId != POKE_AIB_POOL_ID_UNKNOWN) {
				c.rawWeight = (ns->poolId == req->poolId)
					? ((uint32_t) ns->weight * 20u)
					: (uint32_t) ns->weight;
			} else {
				/* Unknown opponent pool (player party, poolId=0 or 0xFFFF): weight Layer 1
				 * priors by regulation correlation so Inverse/Dynamax sets do not pollute
				 * standard Tera/No-Gimmick inference. */
				uint8_t activeRule = InferActiveRuleBucket(sess->allowedGimmickMask, sess->initFlags);
				c.rawWeight = ComputeRulePriorWeight(
					ns->weight, sess->allowedGimmickMask, activeRule, ns->ruleBucket, ns->gimmickFlags);
			}
			AddOrMergeCandidate(candPools[i], &candCounts[i], &c);
		}

		if (build) {
			uint16_t bonusMoves[POKE_AIB_MAX_MOVES];
			bool hasBonusCand = BuildBonusLayer3Moves(
				bdb, build, sp, req->format, sess->balanceModeMask, bonusMoves);
			bool noHigherPriors = (candCounts[i] == 0u);
			struct HypothesisCandidate c;
			memset(&c, 0, sizeof(c));
			c.ability = ResolveFallbackAbility(bdb, build, sp, sess->balanceModeMask);
			c.item = build->item;
			c.teraType = build->teraType;
			c.gimmickFlags = (build->teraType != 0u) ? POKE_AIB_GIMMICK_TERA : 0u;
			c.sourcePriority = POKE_AIB_SRC_LAYER3;
			c.rawWeight = noHigherPriors ? (hasBonusCand ? 600u : 1000u) : 150u;
			memcpy(c.moves, build->moves, sizeof(c.moves));
			AddOrMergeCandidate(candPools[i], &candCounts[i], &c);
			if (hasBonusCand) {
				struct HypothesisCandidate bc = c;
				bc.rawWeight = noHigherPriors ? 400u : 120u;
				memcpy(bc.moves, bonusMoves, sizeof(bc.moves));
				AddOrMergeCandidate(candPools[i], &candCounts[i], &bc);
			}
		}
	}

	/* Pass 2: Activate Layer 2 PARTNER_COMBO rows only when partner species is present. */
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		uint16_t sp = sess->opp[i].species;
		if (sp == 0u) {
			continue;
		}
		const struct PoketopiaAiSpeciesBuildEntry* build = LookupSpeciesBuild(bdb, sp, req->format);
		uint32_t aStart = bdb->archStart[sp];
		uint16_t aLen = bdb->archLen[sp];
		for (uint16_t k = 0; k < aLen; ++k) {
			const struct PoketopiaAiArchetypeEntry* arch = &bdb->archetypes[aStart + k];
			if (arch->kind != POKE_AIB_ARCH_KIND_PARTNER_COMBO) {
				continue;
			}
			if ((arch->formatMask & fmtBit) == 0u) {
				continue;
			}
			if ((arch->reqModeMask & ~sess->balanceModeMask) != 0u) {
				continue;
			}
			bool partnerFound = false;
			for (uint8_t j = 0; j < POKE_AIB_MAX_PARTY; ++j) {
				if (j != i && sess->opp[j].species == arch->partnerSpecies) {
					partnerFound = true;
					break;
				}
			}
			if (!partnerFound) {
				continue;
			}
			/* Boost/synthesize trigger user's combo hypotheses. */
			ExpandArchetypeCandidates(
				bdb, arch, build, sess->balanceModeMask,
				(uint32_t) arch->priorWeight * 16u,
				POKE_AIB_SRC_COMBO, 6u,
				candPools[i], &candCounts[i]);

			/* Boost/synthesize partner_item_id on every matching partner slot. */
			if (arch->partnerItem != 0u) {
				for (uint8_t j = 0; j < POKE_AIB_MAX_PARTY; ++j) {
					if (j != i && sess->opp[j].species == arch->partnerSpecies) {
						ApplyPartnerItemBoost(
							&sess->opp[j], bdb, req->format, sess->balanceModeMask,
							arch->partnerItem, arch->priorWeight,
							candPools[j], &candCounts[j]);
					}
				}
			}
		}
	}

	/* Pass 3: Sort, keep top POKE_AIB_MAX_HYPOTHESES, and normalize to exact 1000. */
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		struct PoketopiaAiOppBeliefSlot* slot = &sess->opp[i];
		if (slot->species == 0u) {
			continue;
		}
		if (candCounts[i] == 0u) {
			/* Guarantee >= 1 valid hypothesis even when Layer 1/2/3 all lack this species. */
			struct PoketopiaAiSetHypothesis* h = &slot->hyps[0];
			memset(h, 0, sizeof(*h));
			h->ability = ResolveFallbackAbility(bdb, NULL, slot->species, sess->balanceModeMask);
			h->priorScore = 1000u;
			h->posteriorPermille = 1000u;
			slot->hypCount = 1u;
		} else {
			qsort(candPools[i], (size_t) candCounts[i], sizeof(candPools[i][0]), CompareCandidatesDesc);
			uint8_t keep = candCounts[i] > POKE_AIB_MAX_HYPOTHESES ? POKE_AIB_MAX_HYPOTHESES : candCounts[i];
			uint32_t priors[POKE_AIB_MAX_HYPOTHESES];
			uint16_t perms[POKE_AIB_MAX_HYPOTHESES];
			for (uint8_t k = 0; k < keep; ++k) {
				struct PoketopiaAiSetHypothesis* h = &slot->hyps[k];
				h->ability = candPools[i][k].ability;
				h->item = candPools[i][k].item;
				memcpy(h->moves, candPools[i][k].moves, sizeof(h->moves));
				h->teraType = candPools[i][k].teraType;
				h->nature = candPools[i][k].nature;
				h->evPreset = candPools[i][k].evPreset;
				h->gimmickFlags = candPools[i][k].gimmickFlags;
				h->knownMoveMask = 0u;
				h->priorScore = candPools[i][k].rawWeight;
				priors[k] = h->priorScore;
			}
			slot->hypCount = keep;
			NormalizePermille(priors, perms, keep);
			for (uint8_t k = 0; k < keep; ++k) {
				slot->hyps[k].posteriorPermille = perms[k];
			}
		}

		/* Initialize fair-play passive belief prior (never peeking runtime state). */
		if ((sess->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) == 0u) {
			slot->revealedPassiveAbility = 0u;
			slot->passivePriorPermille = 0u;
		} else if (slot->revealedPassiveAbility != 0u) {
			slot->passivePriorPermille = 1000u;
			RefilterSlotHypotheses(sess, slot);
		} else {
			bool anyNonDupPassive = false;
			for (uint8_t k = 0; k < slot->hypCount; ++k) {
				if (PoketopiaAiGetPassiveForMask(
						bdb->baseDb, sess->balanceModeMask,
						slot->species, slot->hyps[k].ability) != 0u) {
					anyNonDupPassive = true;
					break;
				}
			}
			slot->passivePriorPermille = anyNonDupPassive ? 750u : 0u;
		}
	}
}

void PoketopiaAiBattleSessionSyncSelf(
	struct PoketopiaAiBattleSession* sess,
	uint8_t slotOffset,
	uint8_t monCount,
	const struct PoketopiaAiBattleSelfSlot* mons) {
	if (!sess || (monCount > 0u && !mons)) {
		return;
	}
	for (uint8_t k = 0; k < monCount; ++k) {
		uint32_t dst = (uint32_t) slotOffset + k;
		if (dst >= POKE_AIB_MAX_PARTY) {
			break;
		}
		if (mons[k].species == 0u || mons[k].species >= POKE_AI_MAX_SPECIES_CAP) {
			memset(&sess->self[dst], 0, sizeof(sess->self[dst]));
			continue;
		}
		sess->self[dst] = mons[k];
	}
}

/* ---------- Bayesian update & Layer 3 OOD fallback ---------- */

static uint32_t ScoreLearnsetMoveUtility(
	const struct PoketopiaAiDatabase* baseDb,
	uint8_t balanceModeMask,
	uint8_t type1,
	uint8_t type2,
	uint8_t format,
	uint16_t moveId) {
	const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(baseDb, balanceModeMask, moveId);
	if (!mm) {
		return 1u;
	}
	uint32_t score = 10u;
	if (mm->category == POKE_AI_CAT_STATUS) {
		if (mm->flags & POKE_AI_MFLAG_PROTECT) {
			score += (format == POKE_AI_FORMAT_DOUBLES) ? 140u : 60u;
		}
		if (mm->flags & (POKE_AI_MFLAG_FAKE_OUT | POKE_AI_MFLAG_PIVOT | POKE_AI_MFLAG_RECOVERY
				| POKE_AI_MFLAG_SLEEP | POKE_AI_MFLAG_SETUP_ATK | POKE_AI_MFLAG_SETUP_SPA
				| POKE_AI_MFLAG_TRICK_ROOM | POKE_AI_MFLAG_TAILWIND | POKE_AI_MFLAG_TAUNT_DISRUPT)) {
			score += 80u;
		}
		return score;
	}
	score += mm->power;
	if (mm->type != 0u && (mm->type == type1 || mm->type == type2)) {
		score += 45u;
	}
	if (mm->flags & (POKE_AI_MFLAG_FAKE_OUT | POKE_AI_MFLAG_PRIORITY_ATK | POKE_AI_MFLAG_PIVOT)) {
		score += 35u;
	}
	if (mm->accuracy > 0u && mm->accuracy < 80u) {
		score = (score * 70u) / 100u;
	}
	return score > 0u ? score : 1u;
}

static int CompareRankedMovesDesc(const void* a, const void* b) {
	const struct RankedMove* ma = (const struct RankedMove*) a;
	const struct RankedMove* mb = (const struct RankedMove*) b;
	if (ma->score != mb->score) {
		return (ma->score > mb->score) ? -1 : 1;
	}
	return (ma->moveId > mb->moveId) - (ma->moveId < mb->moveId);
}

static void InsertRankedCandidate(
	struct RankedMove ranked[64],
	uint8_t* rCount,
	uint16_t moveId,
	uint32_t score) {
	for (uint8_t i = 0; i < *rCount; ++i) {
		if (ranked[i].moveId == moveId) {
			if (score > ranked[i].score) {
				ranked[i].score = score;
			}
			return;
		}
	}
	if (*rCount < 64u) {
		ranked[*rCount].moveId = moveId;
		ranked[*rCount].score = score;
		(*rCount)++;
	} else {
		uint8_t worst = 0u;
		for (uint8_t w = 1u; w < 64u; ++w) {
			if (ranked[w].score < ranked[worst].score) {
				worst = w;
			}
		}
		if (score > ranked[worst].score) {
			ranked[worst].moveId = moveId;
			ranked[worst].score = score;
		}
	}
}

/*
 * Rebuilds 2..4 fallback hypotheses from Layer 3 + learnset_csv (+ bonusMoves
 * when BONUS_MOVES is active) when observed evidence zeroes out every existing
 * hypothesis, preserving all revealed facts and passive duplicate suppression.
 */
static void RebuildFallbackFromLayer3(
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaAiOppBeliefSlot* slot) {
	const struct PoketopiaAiSpeciesBuildEntry* build = LookupSpeciesBuild(bdb, slot->species, sess->format);
	const struct PoketopiaAiDatabase* baseDb = bdb ? bdb->baseDb : NULL;
	const struct PoketopiaAiSpeciesMeta* effSp = PoketopiaAiGetSpeciesMetaForMask(
		baseDb, sess->balanceModeMask, slot->species);

	uint8_t t1 = slot->publicType1;
	uint8_t t2 = slot->publicType2;
	if (t1 == 0u && effSp) {
		t1 = effSp->type1;
		t2 = effSp->type2;
	}

	uint16_t baseAb = slot->revealedAbility != 0u
		? slot->revealedAbility : ResolveFallbackAbility(bdb, build, slot->species, sess->balanceModeMask);
	/* Avoid contradicting a revealed passive when normal ability is still unknown. */
	if (slot->revealedAbility == 0u && slot->revealedPassiveAbility != 0u
			&& baseAb == slot->revealedPassiveAbility && effSp) {
		for (uint8_t a = 0; a < 3u; ++a) {
			if (effSp->abilities[a] != 0u && effSp->abilities[a] != slot->revealedPassiveAbility) {
				baseAb = effSp->abilities[a];
				break;
			}
		}
	}
	uint16_t baseItem = slot->everRevealedItem;
	if (baseItem == 0u) {
		if (slot->revealedGimmickMask & POKE_AIB_GIMMICK_MEGA) {
			baseItem = FindMegaStoneForSpecies(bdb, slot->species);
		}
		if (baseItem == 0u && build) {
			baseItem = build->item;
		}
	}
	uint8_t baseTera = slot->revealedTeraType != 0u
		? slot->revealedTeraType : (build ? build->teraType : 0u);
	uint8_t baseGimmicks = slot->revealedGimmickMask | (baseTera != 0u ? POKE_AIB_GIMMICK_TERA : 0u);

	/* Collect a prioritized filler pool starting with Layer 3 build moves, then top learnset/bonus moves. */
	uint16_t filler[32];
	uint8_t fillerCount = 0u;
	if (build) {
		for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES && fillerCount < 32u; ++m) {
			uint16_t mv = build->moves[m];
			if (mv == 0u) continue;
			bool dup = false;
			for (uint8_t r = 0; r < slot->revealedMoveCount; ++r) {
				if (slot->revealedMoves[r] == mv) { dup = true; break; }
			}
			for (uint8_t f = 0; f < fillerCount; ++f) {
				if (filler[f] == mv) { dup = true; break; }
			}
			if (!dup) filler[fillerCount++] = mv;
		}
	}

	struct RankedMove ranked[64];
	uint8_t rCount = 0u;
	/* Scan full learnset keeping top 64 moves by mode-aware utility score without VLAs. */
	if (build && bdb && bdb->learnsetPool && build->learnsetCount > 0u) {
		for (uint32_t i = 0; i < build->learnsetCount; ++i) {
			uint16_t mv = bdb->learnsetPool[build->learnsetStart + i];
			bool skip = false;
			for (uint8_t r = 0; r < slot->revealedMoveCount; ++r) {
				if (slot->revealedMoves[r] == mv) { skip = true; break; }
			}
			for (uint8_t f = 0; f < fillerCount; ++f) {
				if (filler[f] == mv) { skip = true; break; }
			}
			if (skip || !IsMoveLegalForLayer3(bdb, sess->balanceModeMask, build, slot->species, mv)) {
				continue;
			}
			uint32_t sc = ScoreLearnsetMoveUtility(baseDb, sess->balanceModeMask, t1, t2, sess->format, mv);
			InsertRankedCandidate(ranked, &rCount, mv, sc);
		}
	}
	/* Include curated bonus moves with a utility bump strictly when BONUS_MOVES is enabled. */
	if (bdb && bdb->bonusMoves
			&& (sess->balanceModeMask & POKE_AI_BALANCE_MASK_BONUS_MOVES) != 0u
			&& slot->species > 0u && slot->species < POKE_AI_MAX_SPECIES_CAP) {
		const struct PoketopiaAiBattleBonusMoves* bm = &bdb->bonusMoves[slot->species];
		for (uint8_t i = 0; i < bm->count && i < POKE_AIB_MAX_MOVES; ++i) {
			uint16_t mv = bm->moves[i];
			if (mv == 0u) continue;
			bool skip = false;
			for (uint8_t r = 0; r < slot->revealedMoveCount; ++r) {
				if (slot->revealedMoves[r] == mv) { skip = true; break; }
			}
			for (uint8_t f = 0; f < fillerCount; ++f) {
				if (filler[f] == mv) { skip = true; break; }
			}
			if (skip) continue;
			uint32_t sc = ScoreLearnsetMoveUtility(baseDb, sess->balanceModeMask, t1, t2, sess->format, mv)
				+ POKE_AIB_BONUS_MOVE_UTILITY_BUMP;
			InsertRankedCandidate(ranked, &rCount, mv, sc);
		}
	}
	if (rCount > 0u) {
		qsort(ranked, (size_t) rCount, sizeof(ranked[0]), CompareRankedMovesDesc);
		for (uint8_t i = 0; i < rCount && fillerCount < 32u; ++i) {
			filler[fillerCount++] = ranked[i].moveId;
		}
	}

	static const uint32_t kFallbackWeights[4] = { 450u, 250u, 180u, 120u };
	struct PoketopiaAiSetHypothesis rebuilt[4];
	uint32_t priors[4];
	uint8_t count = 0u;
	uint8_t need = (uint8_t) (POKE_AIB_MAX_MOVES - (slot->revealedMoveCount <= 4u ? slot->revealedMoveCount : 4u));

	if (need == 0u) {
		/* All 4 moves already revealed: keep exact moves, vary unrevealed ability if alternatives exist. */
		uint16_t abChoices[4] = { baseAb, 0u, 0u, 0u };
		uint8_t abCount = 1u;
		if (slot->revealedAbility == 0u && effSp) {
			for (uint8_t a = 0; a < 3u && abCount < 3u; ++a) {
				uint16_t candAb = effSp->abilities[a];
				if (candAb == 0u || candAb == slot->revealedPassiveAbility) continue;
				bool dup = false;
				for (uint8_t e = 0; e < abCount; ++e) {
					if (abChoices[e] == candAb) { dup = true; break; }
				}
				if (!dup) abChoices[abCount++] = candAb;
			}
		}
		for (uint8_t v = 0; v < abCount; ++v) {
			memset(&rebuilt[v], 0, sizeof(rebuilt[v]));
			rebuilt[v].ability = abChoices[v];
			rebuilt[v].item = baseItem;
			rebuilt[v].teraType = baseTera;
			rebuilt[v].gimmickFlags = baseGimmicks;
			memcpy(rebuilt[v].moves, slot->revealedMoves, sizeof(rebuilt[v].moves));
			SortMovesCanonical(rebuilt[v].moves);
			rebuilt[v].priorScore = kFallbackWeights[v];
			priors[v] = rebuilt[v].priorScore;
		}
		count = abCount;
	} else {
		for (uint8_t v = 0; v < 4u; ++v) {
			struct PoketopiaAiSetHypothesis h;
			memset(&h, 0, sizeof(h));
			h.ability = baseAb;
			h.item = baseItem;
			h.teraType = baseTera;
			h.gimmickFlags = baseGimmicks;
			uint8_t mc = 0u;
			for (uint8_t r = 0; r < slot->revealedMoveCount && mc < POKE_AIB_MAX_MOVES; ++r) {
				AppendUniqueMove(h.moves, &mc, slot->revealedMoves[r]);
			}
			/* Shift filler offset by v so variants explore distinct legal learnset complements. */
			for (uint8_t off = 0u; off < fillerCount && mc < POKE_AIB_MAX_MOVES; ++off) {
				uint8_t idx = (uint8_t) ((v + off) % fillerCount);
				AppendUniqueMove(h.moves, &mc, filler[idx]);
			}
			SortMovesCanonical(h.moves);
			bool dup = false;
			for (uint8_t e = 0; e < count; ++e) {
				if (rebuilt[e].ability == h.ability && rebuilt[e].item == h.item
						&& memcmp(rebuilt[e].moves, h.moves, sizeof(h.moves)) == 0) {
					dup = true;
					break;
				}
			}
			if (dup) {
				continue;
			}
			h.priorScore = kFallbackWeights[count];
			rebuilt[count] = h;
			priors[count] = h.priorScore;
			count++;
		}
	}

	memset(slot->hyps, 0, sizeof(slot->hyps));
	slot->hypCount = count;
	uint16_t perms[4] = { 0u, 0u, 0u, 0u };
	NormalizePermille(priors, perms, count);
	for (uint8_t i = 0; i < count; ++i) {
		slot->hyps[i] = rebuilt[i];
		slot->hyps[i].posteriorPermille = perms[i];
	}
	slot->fallbackTriggered = 1u;
	RecomputeKnownMoveMask(slot);
}

static bool HypothesisMatchesCoreReveals(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiOppBeliefSlot* slot,
	const struct PoketopiaAiSetHypothesis* h) {
	for (uint8_t r = 0; r < slot->revealedMoveCount; ++r) {
		if (!MovesContain(h->moves, slot->revealedMoves[r])) {
			return false;
		}
	}
	if (slot->revealedAbility != 0u && h->ability != slot->revealedAbility) {
		return false;
	}
	/* Duplicate-suppression inference: active passive cannot duplicate normal ability. */
	if (slot->revealedPassiveAbility != 0u
			&& slot->revealedAbility != slot->revealedPassiveAbility
			&& h->ability == slot->revealedPassiveAbility) {
		return false;
	}
	if (slot->everRevealedItem != 0u && h->item != slot->everRevealedItem) {
		return false;
	}
	if ((slot->revealedGimmickMask & POKE_AIB_GIMMICK_MEGA) != 0u
			&& !IsHypothesisMegaCompatible(bdb, slot->species, h)) {
		return false;
	}
	return true;
}

static void RefilterSlotHypotheses(
	struct PoketopiaAiBattleSession* sess,
	struct PoketopiaAiOppBeliefSlot* slot) {
	if (slot->hypCount == 0u) {
		RebuildFallbackFromLayer3(sess, sess->db, slot);
		return;
	}
	uint32_t coreWeights[POKE_AIB_MAX_HYPOTHESES];
	uint32_t teraWeights[POKE_AIB_MAX_HYPOTHESES];
	uint64_t coreSum = 0ULL;
	uint64_t teraSum = 0ULL;

	for (uint8_t i = 0; i < slot->hypCount; ++i) {
		const struct PoketopiaAiSetHypothesis* h = &slot->hyps[i];
		if (HypothesisMatchesCoreReveals(sess->db, slot, h)) {
			uint32_t w = h->priorScore > 0u ? h->priorScore : 1u;
			coreWeights[i] = w;
			coreSum += w;
			if (slot->revealedTeraType == 0u || h->teraType == slot->revealedTeraType) {
				teraWeights[i] = w;
				teraSum += w;
			} else {
				teraWeights[i] = 0u;
			}
		} else {
			coreWeights[i] = 0u;
			teraWeights[i] = 0u;
		}
	}

	if (coreSum == 0ULL) {
		RebuildFallbackFromLayer3(sess, sess->db, slot);
		return;
	}

	uint16_t perms[POKE_AIB_MAX_HYPOTHESES];
	if (slot->revealedTeraType != 0u && teraSum > 0ULL) {
		NormalizePermille(teraWeights, perms, slot->hypCount);
	} else {
		/* Preserve surviving move/ability/item beliefs when only Tera type surprises. */
		if (slot->revealedTeraType != 0u) {
			for (uint8_t i = 0; i < slot->hypCount; ++i) {
				if (coreWeights[i] > 0u) {
					slot->hyps[i].teraType = slot->revealedTeraType;
				}
			}
		}
		NormalizePermille(coreWeights, perms, slot->hypCount);
	}
	for (uint8_t i = 0; i < slot->hypCount; ++i) {
		slot->hyps[i].posteriorPermille = perms[i];
	}
	RecomputeKnownMoveMask(slot);
}

static bool SimIsSingleProtectMove(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint16_t moveId);

/*
 * Increments a compact behavior counter up to 250 so long battles never wrap
 * uint8_t arithmetic in beta-smoothed ratios.
 */
static void SessionSatIncU8(uint8_t* counter) {
	if (counter && *counter < 250u) {
		(*counter)++;
	}
}

/*
 * Records one observed opponent flank action (Protect vs non-Protect) against
 * the pre-turn threat snapshot captured in PoketopiaAiBattleSessionRecordTurnContext.
 * Guarantees at most one count per opponent flank per turn via pendingResolvedMask.
 */
static void SessionRecordOppFlankAction(
	struct PoketopiaAiOppBehaviorHistory* h,
	uint8_t flank,
	bool usedProtect,
	bool isVoluntarySwitch) {
	if (!h || flank >= 2u) {
		return;
	}
	uint8_t bit = (uint8_t) (1u << flank);
	/* Guard against double-counting repeated or redirected events on the same turn. */
	if ((h->pendingResolvedMask & bit) != 0u) {
		return;
	}
	h->pendingResolvedMask |= bit;
	if (isVoluntarySwitch) {
		SessionSatIncU8(&h->voluntarySwitchCount);
	}
	if ((h->pendingStreak1Mask & bit) != 0u) {
		SessionSatIncU8(&h->doubleProtectOps);
		if (usedProtect) {
			SessionSatIncU8(&h->doubleProtectUses);
		}
	} else if ((h->pendingThreatMask & bit) != 0u) {
		SessionSatIncU8(&h->threatProtectOps);
		if (usedProtect) {
			SessionSatIncU8(&h->threatProtectUses);
		}
	} else {
		SessionSatIncU8(&h->normalProtectOps);
		if (usedProtect) {
			SessionSatIncU8(&h->normalProtectUses);
		}
	}
}

void PoketopiaAiBattleSessionObserve(
	struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleObsEvent* ev) {
	if (!sess || !ev || ev->eventType == 0u) {
		return;
	}
	if (ev->eventSeq != 0u && ev->eventSeq <= sess->lastEventSeq) {
		return;
	}
	if (ev->eventSeq != 0u) {
		sess->lastEventSeq = ev->eventSeq;
	}

	/* Track self-side live state (gimmick mask, fresh switch-in, Dynamax timer) separately from opp beliefs. */
	if (ev->battler < 4u) {
		bool isOpponent = ((ev->battler & 1u) != (sess->actingSide & 1u));
		if (!isOpponent) {
			if (ev->partySlot < POKE_AIB_MAX_PARTY) {
				if (ev->eventType == POKE_AIB_EVT_SWITCH_IN) {
					sess->freshlySwitchedMask[0] |= (uint8_t) (1u << ev->partySlot);
					sess->activeTurnsOnField[0][ev->partySlot] = 0u;
					sess->activeDynamaxTurns[0][ev->partySlot] = 0u;
				} else if (ev->eventType == POKE_AIB_EVT_GIMMICK_USED
						&& ev->arg0 == POKE_AIB_ROM_GIMMICK_DYNAMAX) {
					sess->activeDynamaxTurns[0][ev->partySlot] = POKE_SIM_DYNAMAX_TURNS;
				} else if (ev->eventType == POKE_AIB_EVT_FAINTED) {
					sess->activeDynamaxTurns[0][ev->partySlot] = 0u;
				}
			}
			if (ev->eventType == POKE_AIB_EVT_GIMMICK_USED) {
				sess->selfGimmickUsedMask |= RomGimmickToBit(ev->arg0);
			}
			return;
		}
	}

	if (ev->partySlot >= POKE_AIB_MAX_PARTY) {
		return;
	}
	struct PoketopiaAiOppBeliefSlot* slot = &sess->opp[ev->partySlot];
	if (slot->species == 0u) {
		return;
	}

	bool needsRefilter = false;
	struct PoketopiaAiOppBehaviorHistory* beh = &sess->oppBehavior;
	switch (ev->eventType) {
	case POKE_AIB_EVT_SWITCH_IN:
		slot->seen = 1u;
		sess->freshlySwitchedMask[1] |= (uint8_t) (1u << ev->partySlot);
		sess->activeTurnsOnField[1][ev->partySlot] = 0u;
		sess->activeDynamaxTurns[1][ev->partySlot] = 0u;
		/* Count a voluntary switch only when a living pre-turn occupant was replaced. */
		if (ev->battler < 4u) {
			uint8_t flank = (uint8_t) (ev->battler >> 1);
			if (flank < 2u && (sess->format == POKE_AI_FORMAT_DOUBLES || flank == 0u)) {
				uint8_t prevSlot = beh->pendingActiveSlot[flank];
				if (prevSlot < POKE_AIB_MAX_PARTY && prevSlot != ev->partySlot
						&& !sess->opp[prevSlot].fainted) {
					SessionRecordOppFlankAction(beh, flank, false, true);
				}
			}
		}
		break;
	case POKE_AIB_EVT_MOVE_USED:
		slot->seen = 1u;
		if (ev->arg0 != 0u && ev->arg0 < POKE_AI_MAX_MOVES_CAP) {
			bool already = false;
			for (uint8_t r = 0; r < slot->revealedMoveCount; ++r) {
				if (slot->revealedMoves[r] == ev->arg0) {
					already = true;
					break;
				}
			}
			if (!already && slot->revealedMoveCount < POKE_AIB_MAX_MOVES) {
				slot->revealedMoves[slot->revealedMoveCount++] = ev->arg0;
				needsRefilter = true;
			}
			/* Match move observation to the pre-turn active opponent flank (max once per turn). */
			uint8_t matchedFlank = 0xFFu;
			if (ev->battler < 4u) {
				uint8_t hinted = (uint8_t) (ev->battler >> 1);
				if (hinted < 2u && beh->pendingActiveSlot[hinted] == ev->partySlot) {
					matchedFlank = hinted;
				}
			}
			if (matchedFlank == 0xFFu) {
				for (uint8_t f = 0u; f < 2u; ++f) {
					if (beh->pendingActiveSlot[f] == ev->partySlot
							&& (beh->pendingResolvedMask & (1u << f)) == 0u) {
						matchedFlank = f;
						break;
					}
				}
			}
			if (matchedFlank < 2u) {
				bool isProt = SimIsSingleProtectMove(sess->db, NULL, ev->arg0);
				SessionRecordOppFlankAction(beh, matchedFlank, isProt, false);
			}
		}
		break;
	case POKE_AIB_EVT_ABILITY_REVEALED:
		slot->seen = 1u;
		if (ev->arg0 != 0u && ev->arg0 < POKE_AI_MAX_ABILITIES_CAP) {
			if (ev->flags & POKE_AIB_EVT_FLAG_PASSIVE) {
				if ((sess->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) != 0u) {
					slot->revealedPassiveAbility = ev->arg0;
					slot->passivePriorPermille = 1000u;
					needsRefilter = true;
				}
			} else if (slot->revealedAbility != ev->arg0) {
				slot->revealedAbility = ev->arg0;
				/* Clear passive prior if revealed normal ability duplicate-suppresses the species passive. */
				if ((sess->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) != 0u
						&& slot->revealedPassiveAbility == 0u
						&& sess->db && sess->db->baseDb
						&& PoketopiaAiGetPassiveForMask(
							sess->db->baseDb, sess->balanceModeMask,
							slot->species, slot->revealedAbility) == 0u) {
					slot->passivePriorPermille = 0u;
				}
				needsRefilter = true;
			}
		}
		break;
	case POKE_AIB_EVT_ITEM_REVEALED:
		slot->seen = 1u;
		if (ev->arg0 != 0u && ev->arg0 < POKE_AI_MAX_ITEMS_CAP) {
			slot->revealedItem = ev->arg0;
			slot->itemKnockedOrLost = 0u;
			if (slot->everRevealedItem != ev->arg0) {
				slot->everRevealedItem = ev->arg0;
				needsRefilter = true;
			}
		}
		break;
	case POKE_AIB_EVT_ITEM_LOST:
		slot->seen = 1u;
		slot->itemKnockedOrLost = 1u;
		slot->revealedItem = 0u;
		/* Keep prior move/ability evidence intact; item clearance takes effect on sampling. */
		break;
	case POKE_AIB_EVT_GIMMICK_USED: {
		slot->seen = 1u;
		uint8_t gbit = RomGimmickToBit(ev->arg0);
		if (gbit != 0u) {
			slot->revealedGimmickMask |= gbit;
			sess->oppGimmickUsedMask |= gbit;
			if (ev->arg0 == POKE_AIB_ROM_GIMMICK_TERA
					&& ev->arg1 > 0u && ev->arg1 < POKE_AI_NUM_TYPES) {
				slot->revealedTeraType = (uint8_t) ev->arg1;
			} else if (ev->arg0 == POKE_AIB_ROM_GIMMICK_DYNAMAX) {
				sess->activeDynamaxTurns[1][ev->partySlot] = POKE_SIM_DYNAMAX_TURNS;
			}
			needsRefilter = true;
		}
		break;
	}
	case POKE_AIB_EVT_ILLUSION_BREAK:
		slot->seen = 1u;
		slot->illusionBroken = 1u;
		break;
	case POKE_AIB_EVT_FAINTED:
		slot->seen = 1u;
		slot->fainted = 1u;
		sess->activeDynamaxTurns[1][ev->partySlot] = 0u;
		/* Mark fainted flank resolved so the subsequent replacement switch-in is not counted as voluntary. */
		for (uint8_t f = 0u; f < 2u; ++f) {
			if (beh->pendingActiveSlot[f] == ev->partySlot) {
				beh->pendingResolvedMask |= (uint8_t) (1u << f);
			}
		}
		break;
	default:
		break;
	}

	if (needsRefilter) {
		RefilterSlotHypotheses(sess, slot);
	}
}

/* ---------- Determinized sampling & Gen 3+ stat calculation ---------- */

static uint32_t NextXorshift32(uint32_t* state) {
	uint32_t x = *state;
	if (x == 0u) {
		x = 0x6D2B79F5u;
	}
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;
	return x;
}

/*
 * Computes Gen 3+ stat value from base stat, IV (0 or 31), EV (0..252), level,
 * and Emerald nature ID (0..24; row = +10%, col = -10% over Atk/Def/Spe/SpA/SpD).
 */
static void ComputeMonStats(
	const uint8_t baseStats[6],
	uint8_t level,
	uint8_t nature,
	uint8_t evPreset,
	uint8_t gimmickFlags,
	uint16_t outStats[6]) {
	static const uint8_t kNatureStatIdx[5] = { 1u, 2u, 5u, 3u, 4u }; /* Atk, Def, Spe, SpA, SpD */
	uint8_t lv = level ? level : 50u;
	uint8_t preset = (evPreset <= 9u) ? evPreset : 0u;
	bool speedZero = ((gimmickFlags & POKE_AIB_GIMMICK_SPEED_ZERO) != 0u)
		|| (preset == POKE_AIB_EV_TR_ATK) || (preset == POKE_AIB_EV_TR_SPA);
	uint8_t nat = (nature <= 24u) ? nature : 0u;
	uint8_t plusStat = kNatureStatIdx[nat / 5u];
	uint8_t minusStat = kNatureStatIdx[nat % 5u];

	for (uint8_t s = 0; s < 6u; ++s) {
		uint32_t base = baseStats[s];
		if (s == 0u) {
			if (base <= 1u) {
				outStats[0] = 1u;
			} else {
				uint32_t hp = ((2u * base + 31u + sEvPresets[preset][0] / 4u) * lv) / 100u + lv + 10u;
				outStats[0] = (uint16_t) (hp > 0xFFFFu ? 0xFFFFu : hp);
			}
		} else {
			uint32_t iv = (s == 5u && speedZero) ? 0u : 31u;
			uint32_t st = ((2u * base + iv + sEvPresets[preset][s] / 4u) * lv) / 100u + 5u;
			if (plusStat != minusStat) {
				if (s == plusStat) st = (st * 110u) / 100u;
				else if (s == minusStat) st = (st * 90u) / 100u;
			}
			outStats[s] = (uint16_t) (st == 0u ? 1u : (st > 0xFFFFu ? 0xFFFFu : st));
		}
	}
}

void PoketopiaAiBattleBuildDeterminizedSample(
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleDatabase* bdb,
	uint32_t* rngState,
	struct PoketopiaSimOppMon outOpp[POKE_AIB_MAX_PARTY]) {
	if (!outOpp) {
		return;
	}
	memset(outOpp, 0, sizeof(struct PoketopiaSimOppMon) * POKE_AIB_MAX_PARTY);
	if (!sess) {
		return;
	}
	const struct PoketopiaAiBattleDatabase* effDb = bdb ? bdb : sess->db;
	const struct PoketopiaAiDatabase* baseDb = effDb ? effDb->baseDb : NULL;
	uint32_t localSeed = sess->battleSeed ? sess->battleSeed : 0xA511E9B3u;
	uint32_t* prng = rngState ? rngState : &localSeed;

	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaAiOppBeliefSlot* slot = &sess->opp[i];
		if (slot->species == 0u || slot->hypCount == 0u) {
			continue;
		}
		uint32_t totalPost = 0u;
		for (uint8_t k = 0; k < slot->hypCount; ++k) {
			totalPost += slot->hyps[k].posteriorPermille;
		}
		uint8_t chosen = 0u;
		if (totalPost > 0u) {
			uint32_t roll = NextXorshift32(prng) % totalPost;
			uint32_t acc = 0u;
			for (uint8_t k = 0; k < slot->hypCount; ++k) {
				acc += slot->hyps[k].posteriorPermille;
				if (roll < acc) {
					chosen = k;
					break;
				}
			}
		}
		const struct PoketopiaAiSetHypothesis* h = &slot->hyps[chosen];
		const struct PoketopiaAiSpeciesMeta* effSp = PoketopiaAiGetSpeciesMetaForMask(
			baseDb, sess->balanceModeMask, slot->species);
		struct PoketopiaSimOppMon* m = &outOpp[i];
		m->species = slot->species;
		m->level = slot->level ? slot->level : 50u;
		m->type1 = slot->publicType1;
		m->type2 = slot->publicType2;
		if (m->type1 == 0u && slot->revealPolicy == POKE_AI_POLICY_PUBLIC && effSp) {
			m->type1 = effSp->type1;
			m->type2 = effSp->type2;
		}
		m->ability = slot->revealedAbility != 0u ? slot->revealedAbility : h->ability;
		if ((sess->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) == 0u) {
			m->passiveAbility = 0u;
		} else if (slot->revealedPassiveAbility != 0u) {
			m->passiveAbility = (slot->revealedPassiveAbility == m->ability)
				? 0u : slot->revealedPassiveAbility;
		} else if (slot->passivePriorPermille > 0u) {
			uint16_t spPassive = PoketopiaAiGetPassiveForMask(
				baseDb, sess->balanceModeMask, slot->species, m->ability);
			if (spPassive == 0u) {
				m->passiveAbility = 0u;
			} else if (slot->passivePriorPermille >= 1000u) {
				m->passiveAbility = spPassive;
			} else {
				uint32_t pRoll = NextXorshift32(prng) % 1000u;
				m->passiveAbility = (pRoll < slot->passivePriorPermille) ? spPassive : 0u;
			}
		} else {
			m->passiveAbility = 0u;
		}
		m->item = slot->itemKnockedOrLost ? 0u
			: (slot->revealedItem != 0u ? slot->revealedItem : h->item);
		m->teraType = slot->revealedTeraType != 0u ? slot->revealedTeraType : h->teraType;
		m->nature = h->nature;
		m->evPreset = h->evPreset;
		m->gimmickFlags = h->gimmickFlags | slot->revealedGimmickMask;
		m->fainted = slot->fainted;
		memcpy(m->moves, h->moves, sizeof(m->moves));

		if (effSp) {
			ComputeMonStats(
				effSp->baseStats,
				m->level, m->nature, m->evPreset, m->gimmickFlags, m->stats);
		} else {
			static const uint8_t kDefaultBase[6] = { 80, 80, 80, 80, 80, 80 };
			ComputeMonStats(kDefaultBase, m->level, m->nature, m->evPreset, m->gimmickFlags, m->stats);
		}
	}
}

/* =========================================================================
 * 4-Gimmick ROM-Parity Battle Simulator (zero heap allocation)
 * ========================================================================= */

/* Type ID constants matching emerald-poketopia include/constants/pokemon.h. */
#define SIM_T_NONE     0u
#define SIM_T_NORMAL   1u
#define SIM_T_FIGHTING 2u
#define SIM_T_FLYING   3u
#define SIM_T_POISON   4u
#define SIM_T_GROUND   5u
#define SIM_T_ROCK     6u
#define SIM_T_BUG      7u
#define SIM_T_GHOST    8u
#define SIM_T_STEEL    9u
#define SIM_T_MYSTERY  10u
#define SIM_T_FIRE     11u
#define SIM_T_WATER    12u
#define SIM_T_GRASS    13u
#define SIM_T_ELECTRIC 14u
#define SIM_T_PSYCHIC  15u
#define SIM_T_ICE      16u
#define SIM_T_DRAGON   17u
#define SIM_T_DARK     18u
#define SIM_T_FAIRY    19u
#define SIM_T_STELLAR  20u

/* Specific ROM move IDs not uniquely identified by POKE_AI_MFLAG_* alone. */
#define SIM_MOVE_COMET_PUNCH      4u
#define SIM_MOVE_MEGA_PUNCH       5u
#define SIM_MOVE_FIRE_PUNCH       7u
#define SIM_MOVE_ICE_PUNCH        8u
#define SIM_MOVE_THUNDER_PUNCH    9u
#define SIM_MOVE_GUILLOTINE       12u
#define SIM_MOVE_SWORDS_DANCE     14u
#define SIM_MOVE_WHIRLWIND        18u
#define SIM_MOVE_HORN_DRILL       32u
#define SIM_MOVE_ROAR             46u
#define SIM_MOVE_DISABLE          50u
#define SIM_MOVE_LOW_KICK         67u
#define SIM_MOVE_SLEEP_POWDER     79u
#define SIM_MOVE_THUNDER_WAVE     86u
#define SIM_MOVE_EARTHQUAKE       89u
#define SIM_MOVE_FISSURE          90u
#define SIM_MOVE_TOXIC            92u
#define SIM_MOVE_AGILITY          97u
#define SIM_MOVE_RECOVER          105u
#define SIM_MOVE_LIGHT_SCREEN     113u
#define SIM_MOVE_HAZE             114u
#define SIM_MOVE_REFLECT          115u
#define SIM_MOVE_AMNESIA          133u
#define SIM_MOVE_SOFT_BOILED      135u
#define SIM_MOVE_DIZZY_PUNCH      146u
#define SIM_MOVE_SPORE            147u
#define SIM_MOVE_SUBSTITUTE       164u
#define SIM_MOVE_STRUGGLE         165u
#define SIM_MOVE_FLAIL            175u
#define SIM_MOVE_REVERSAL         179u
#define SIM_MOVE_PROTECT          182u
#define SIM_MOVE_MACH_PUNCH       183u
#define SIM_MOVE_SPIKES           191u
#define SIM_MOVE_DETECT           197u
#define SIM_MOVE_DYNAMIC_PUNCH    223u
#define SIM_MOVE_ENCORE           227u
#define SIM_MOVE_RAPID_SPIN       229u
#define SIM_MOVE_MORNING_SUN      234u
#define SIM_MOVE_SYNTHESIS        235u
#define SIM_MOVE_MOONLIGHT        236u
#define SIM_MOVE_HIDDEN_POWER     237u
#define SIM_MOVE_FAKE_OUT         252u
#define SIM_MOVE_WILL_O_WISP      261u
#define SIM_MOVE_FOCUS_PUNCH      264u
#define SIM_MOVE_TAUNT            269u
#define SIM_MOVE_KNOCK_OFF        282u
#define SIM_MOVE_ERUPTION         284u
#define SIM_MOVE_SLACK_OFF        303u
#define SIM_MOVE_METEOR_MASH      309u
#define SIM_MOVE_WATER_SPOUT      323u
#define SIM_MOVE_SHADOW_PUNCH     325u
#define SIM_MOVE_SKY_UPPERCUT     327u
#define SIM_MOVE_SHEER_COLD       329u
#define SIM_MOVE_IRON_DEFENSE     334u
#define SIM_MOVE_BULK_UP          339u
#define SIM_MOVE_CALM_MIND        347u
#define SIM_MOVE_DRAGON_DANCE     349u
#define SIM_MOVE_ROOST            355u
#define SIM_MOVE_GRAVITY          356u
#define SIM_MOVE_HAMMER_ARM       359u
#define SIM_MOVE_TAILWIND         366u
#define SIM_MOVE_U_TURN           369u
#define SIM_MOVE_WRING_OUT        378u
#define SIM_MOVE_TOXIC_SPIKES     390u
#define SIM_MOVE_DRAIN_PUNCH      409u
#define SIM_MOVE_NASTY_PLOT       417u
#define SIM_MOVE_BULLET_PUNCH     418u
#define SIM_MOVE_DEFOG            432u
#define SIM_MOVE_TRICK_ROOM       433u
#define SIM_MOVE_STEALTH_ROCK     446u
#define SIM_MOVE_GRASS_KNOT       447u
#define SIM_MOVE_CRUSH_GRIP       462u
#define SIM_MOVE_WIDE_GUARD       469u
#define SIM_MOVE_QUICK_GUARD      501u
#define SIM_MOVE_CIRCLE_THROW     509u
#define SIM_MOVE_VOLT_SWITCH      521u
#define SIM_MOVE_DRAGON_TAIL      525u
#define SIM_MOVE_STICKY_WEB       564u
#define SIM_MOVE_PARTING_SHOT     575u
#define SIM_MOVE_KINGS_SHIELD     588u
#define SIM_MOVE_SPIKY_SHIELD     596u
#define SIM_MOVE_POWER_UP_PUNCH   612u
#define SIM_MOVE_BANEFUL_BUNKER   624u
#define SIM_MOVE_ICE_HAMMER       628u
#define SIM_MOVE_AURORA_VEIL      657u
#define SIM_MOVE_PLASMA_FISTS     674u
#define SIM_MOVE_DOUBLE_IRON_BASH 689u
#define SIM_MOVE_OBSTRUCT         720u
#define SIM_MOVE_GRASSY_GLIDE     731u
#define SIM_MOVE_FLIP_TURN        740u
#define SIM_MOVE_WICKED_BLOW      745u
#define SIM_MOVE_SURGING_STRIKES  746u
#define SIM_MOVE_DRAGON_ENERGY    748u
#define SIM_MOVE_HEADLONG_RUSH    766u
#define SIM_MOVE_TERA_BLAST       779u
#define SIM_MOVE_SILK_TRAP        780u
#define SIM_MOVE_JET_PUNCH        785u
#define SIM_MOVE_RAGE_FIST        815u
#define SIM_MOVE_BURNING_BULWARK  836u
#define SIM_MOVE_MAX_GUARD        883u
/* Phase 3 priority A+B status & attacking move IDs (verified against ROM constants/moves.h). */
#define SIM_MOVE_DOUBLE_EDGE      38u
#define SIM_MOVE_PIN_MISSILE      42u
#define SIM_MOVE_SEISMIC_TOSS     69u
#define SIM_MOVE_LEECH_SEED       73u
#define SIM_MOVE_SOLAR_BEAM       76u
#define SIM_MOVE_NIGHT_SHADE      101u
#define SIM_MOVE_GLARE            137u
#define SIM_MOVE_LEECH_LIFE       141u
#define SIM_MOVE_SKY_ATTACK       143u
#define SIM_MOVE_REST             156u
#define SIM_MOVE_SUPER_FANG       162u
#define SIM_MOVE_CURSE            174u
#define SIM_MOVE_DESTINY_BOND     194u
#define SIM_MOVE_ICY_WIND         196u
#define SIM_MOVE_GIGA_DRAIN       202u
#define SIM_MOVE_PAIN_SPLIT       220u
#define SIM_MOVE_RAIN_DANCE       240u
#define SIM_MOVE_SUNNY_DAY        241u
#define SIM_MOVE_FACADE           263u
#define SIM_MOVE_FOLLOW_ME        266u
#define SIM_MOVE_HELPING_HAND     270u
#define SIM_MOVE_TRICK            271u
#define SIM_MOVE_WISH             273u
#define SIM_MOVE_SUPERPOWER       276u
#define SIM_MOVE_YAWN             281u
#define SIM_MOVE_OVERHEAT         315u
#define SIM_MOVE_BULLET_SEED      331u
#define SIM_MOVE_ICICLE_SPEAR     333u
#define SIM_MOVE_VOLT_TACKLE      344u
#define SIM_MOVE_ROCK_BLAST       350u
#define SIM_MOVE_PSYCHO_BOOST     354u
#define SIM_MOVE_CLOSE_COMBAT     370u
#define SIM_MOVE_SUCKER_PUNCH     389u
#define SIM_MOVE_FLARE_BLITZ      394u
#define SIM_MOVE_BRAVE_BIRD       413u
#define SIM_MOVE_SWITCHEROO       415u
#define SIM_MOVE_DRACO_METEOR     434u
#define SIM_MOVE_LEAF_STORM       437u
#define SIM_MOVE_JUDGMENT         449u
#define SIM_MOVE_WOOD_HAMMER      452u
#define SIM_MOVE_HEAD_SMASH       457u
#define SIM_MOVE_DOUBLE_HIT       458u
#define SIM_MOVE_RAGE_POWDER      476u
#define SIM_MOVE_QUIVER_DANCE     483u
#define SIM_MOVE_AFTER_YOU        495u
#define SIM_MOVE_CLEAR_SMOG       499u
#define SIM_MOVE_STRUGGLE_BUG     522u
#define SIM_MOVE_ELECTROWEB       527u
#define SIM_MOVE_WILD_CHARGE      528u
#define SIM_MOVE_HORN_LEECH       532u
#define SIM_MOVE_SNARL            555u
#define SIM_MOVE_V_CREATE         557u
#define SIM_MOVE_PARABOLIC_CHARGE 570u
#define SIM_MOVE_FREEZE_DRY       573u
#define SIM_MOVE_DRAINING_KISS    577u
#define SIM_MOVE_WATER_SHURIKEN   594u
#define SIM_MOVE_MYSTICAL_FIRE    595u
#define SIM_MOVE_GEOMANCY         601u
#define SIM_MOVE_OBLIVION_WING    613u
#define SIM_MOVE_LIGHT_OF_RUIN    617u
#define SIM_MOVE_STRENGTH_SAP     631u
#define SIM_MOVE_SOLAR_BLADE      632u
#define SIM_MOVE_SPOTLIGHT        634u
#define SIM_MOVE_INSTRUCT         652u
#define SIM_MOVE_FLEUR_CANNON     659u
#define SIM_MOVE_NATURES_MADNESS  671u
#define SIM_MOVE_SNIPE_SHOT       691u
#define SIM_MOVE_DRAGON_DARTS     697u
#define SIM_MOVE_BREAKING_SWIPE   712u
#define SIM_MOVE_SPIRIT_BREAK     717u
#define SIM_MOVE_EXPANDING_FORCE  725u
#define SIM_MOVE_SCALE_SHOT       727u
#define SIM_MOVE_METEOR_BEAM      728u
#define SIM_MOVE_TRIPLE_AXEL      741u
#define SIM_MOVE_DUAL_WINGBEAT    742u
#define SIM_MOVE_WAVE_CRASH       762u
#define SIM_MOVE_VICTORY_DANCE    765u
#define SIM_MOVE_LUNAR_BLESSING   777u
#define SIM_MOVE_POPULATION_BOMB  788u
#define SIM_MOVE_SALT_CURE        792u
#define SIM_MOVE_MORTAL_SPIN      794u
#define SIM_MOVE_MAKE_IT_RAIN     802u
#define SIM_MOVE_RUINATION        803u
#define SIM_MOVE_CHILLY_RECEPTION 807u
#define SIM_MOVE_CHILLING_WATER   812u
#define SIM_MOVE_ARMOR_CANNON     816u
#define SIM_MOVE_BITTER_BLADE     817u
#define SIM_MOVE_BLOOD_MOON       829u
#define SIM_MOVE_MATCHA_GOTCHA    830u
#define SIM_MOVE_IVY_CUDGEL       832u
#define SIM_MOVE_ELECTRO_SHOT     833u
#define SIM_MOVE_TERA_STARSTORM   834u
#define SIM_MOVE_THUNDERCLAP      837u
#define SIM_MOVE_PSYCHIC_NOISE    845u
/* Slicing, biting, and wind move IDs (verified against ROM constants/moves.h). */
#define SIM_MOVE_BITE             44u
#define SIM_MOVE_BLIZZARD         59u
#define SIM_MOVE_CRUNCH           242u
#define SIM_MOVE_HEAT_WAVE        257u
#define SIM_MOVE_NIGHT_SLASH      400u
#define SIM_MOVE_AIR_SLASH        403u
#define SIM_MOVE_X_SCISSOR        404u
#define SIM_MOVE_THUNDER_FANG     422u
#define SIM_MOVE_ICE_FANG         423u
#define SIM_MOVE_FIRE_FANG        424u
#define SIM_MOVE_PSYCHO_CUT       427u
#define SIM_MOVE_SACRED_SWORD     533u
#define SIM_MOVE_RAZOR_SHELL      534u
#define SIM_MOVE_HURRICANE        542u
#define SIM_MOVE_PSYCHIC_FANGS    660u
#define SIM_MOVE_FISHIOUS_REND    701u
#define SIM_MOVE_SPRINGTIDE_STORM 759u
#define SIM_MOVE_CEASELESS_EDGE   773u
#define SIM_MOVE_BLEAKWIND_STORM  774u
#define SIM_MOVE_WILDBOLT_STORM   775u
#define SIM_MOVE_SANDSEAR_STORM   776u
#define SIM_MOVE_KOWTOW_CLEAVE    797u
#define SIM_MOVE_AQUA_CUTTER      821u
#define SIM_MOVE_MIGHTY_CLEAVE    838u
/* Status Z-Move, Exclusive Z-Move, Dynamax media, and tactical support move IDs. */
#define SIM_MOVE_FLY              19u
#define SIM_MOVE_SING             47u
#define SIM_MOVE_PECK             64u
#define SIM_MOVE_THUNDERBOLT      85u
#define SIM_MOVE_PSYCHIC          94u
#define SIM_MOVE_HYPNOSIS         95u
#define SIM_MOVE_FOCUS_ENERGY     116u
#define SIM_MOVE_SELF_DESTRUCT    120u
#define SIM_MOVE_SPLASH           150u
#define SIM_MOVE_EXPLOSION        153u
#define SIM_MOVE_CONVERSION       160u
#define SIM_MOVE_BELLY_DRUM       187u
#define SIM_MOVE_PERISH_SONG      195u
#define SIM_MOVE_SANDSTORM        201u
#define SIM_MOVE_BATON_PASS       226u
#define SIM_MOVE_STOCKPILE        254u
#define SIM_MOVE_HAIL             258u
#define SIM_MOVE_TORMENT          259u
#define SIM_MOVE_MEMENTO          262u
#define SIM_MOVE_TAIL_GLOW        294u
#define SIM_MOVE_BOUNCE           340u
#define SIM_MOVE_HEALING_WISH     361u
#define SIM_MOVE_FLING            374u
#define SIM_MOVE_ME_FIRST         382u
#define SIM_MOVE_COPYCAT          383u
#define SIM_MOVE_LAST_RESORT      387u
#define SIM_MOVE_GIGA_IMPACT      416u
#define SIM_MOVE_STONE_EDGE       444u
#define SIM_MOVE_SHELL_SMASH      504u
#define SIM_MOVE_QUASH            511u
#define SIM_MOVE_ACROBATICS       512u
#define SIM_MOVE_WORK_UP          526u
#define SIM_MOVE_TRICK_OR_TREAT   567u
#define SIM_MOVE_FORESTS_CURSE    571u
#define SIM_MOVE_GRASSY_TERRAIN   580u
#define SIM_MOVE_MISTY_TERRAIN    581u
#define SIM_MOVE_PLAY_ROUGH       583u
#define SIM_MOVE_HAPPY_HOUR       603u
#define SIM_MOVE_ELECTRIC_TERRAIN 604u
#define SIM_MOVE_CELEBRATE        606u
#define SIM_MOVE_HOLD_HANDS       607u
#define SIM_MOVE_SPIRIT_SHACKLE   625u
#define SIM_MOVE_DARKEST_LARIAT   626u
#define SIM_MOVE_SPARKLING_ARIA   627u
#define SIM_MOVE_PSYCHIC_TERRAIN  641u
#define SIM_MOVE_PURIFY           648u
#define SIM_MOVE_CLANGING_SCALES  654u
#define SIM_MOVE_SPECTRAL_THIEF   666u
#define SIM_MOVE_SUNSTEEL_STRIKE  667u
#define SIM_MOVE_MOONGEIST_BEAM   668u
#define SIM_MOVE_PHOTON_GEYSER    675u
#define SIM_MOVE_CLANGOROUS_SOUL  703u
#define SIM_MOVE_DECORATE         705u
#define SIM_MOVE_STEEL_BEAM       724u
#define SIM_MOVE_COACHING         739u
#define SIM_MOVE_SNOWSCAPE        809u
/* Pulse, complete slicing/biting, recoil/crash, and -ate-exempt moves (ROM constants/moves.h). */
#define SIM_MOVE_CUT              15u
#define SIM_MOVE_JUMP_KICK        26u
#define SIM_MOVE_TAKE_DOWN        36u
#define SIM_MOVE_SUBMISSION       66u
#define SIM_MOVE_RAZOR_LEAF       75u
#define SIM_MOVE_HIGH_JUMP_KICK   136u
#define SIM_MOVE_HYPER_FANG       158u
#define SIM_MOVE_SLASH            163u
#define SIM_MOVE_FURY_CUTTER      210u
#define SIM_MOVE_POISON_FANG      305u
#define SIM_MOVE_WEATHER_BALL     311u
#define SIM_MOVE_AIR_CUTTER       314u
#define SIM_MOVE_AERIAL_ACE       332u
#define SIM_MOVE_LEAF_BLADE       348u
#define SIM_MOVE_WATER_PULSE      352u
#define SIM_MOVE_NATURAL_GIFT     363u
#define SIM_MOVE_AURA_SPHERE      396u
#define SIM_MOVE_DARK_PULSE       399u
#define SIM_MOVE_DRAGON_PULSE     406u
#define SIM_MOVE_CROSS_POISON     440u
#define SIM_MOVE_HEAL_PULSE       505u
#define SIM_MOVE_HEAD_CHARGE      543u
#define SIM_MOVE_TECHNO_BLAST     546u
#define SIM_MOVE_SECRET_SWORD     548u
#define SIM_MOVE_ORIGIN_PULSE     618u
#define SIM_MOVE_REVELATION_DANCE 649u
#define SIM_MOVE_MULTI_ATTACK     672u
#define SIM_MOVE_JAW_LOCK         692u
#define SIM_MOVE_BEHEMOTH_BLADE   709u
#define SIM_MOVE_TERRAIN_PULSE    733u
#define SIM_MOVE_STONE_AXE        758u
#define SIM_MOVE_AXE_KICK         781u
#define SIM_MOVE_PSYBLADE         827u
#define SIM_MOVE_TACHYON_CUTTER   839u
#define SIM_MOVE_SUPERCELL_SLAM   844u

/* Specific ROM item IDs not uniquely identified by POKE_AI_IFLAG_* alone. */
#define SIM_ITEM_FLAME_PLATE      250u
#define SIM_ITEM_PIXIE_PLATE      266u
#define SIM_ITEM_RUSTED_SWORD     288u
#define SIM_ITEM_RUSTED_SHIELD    289u
#define SIM_ITEM_RED_ORB          290u
#define SIM_ITEM_BLUE_ORB         291u
#define SIM_ITEM_NORMALIUM_Z      357u
#define SIM_ITEM_FIRIUM_Z         358u
#define SIM_ITEM_WATERIUM_Z       359u
#define SIM_ITEM_ELECTRIUM_Z      360u
#define SIM_ITEM_GRASSIUM_Z       361u
#define SIM_ITEM_ICIUM_Z          362u
#define SIM_ITEM_FIGHTINIUM_Z     363u
#define SIM_ITEM_POISONIUM_Z      364u
#define SIM_ITEM_GROUNDIUM_Z      365u
#define SIM_ITEM_FLYINIUM_Z       366u
#define SIM_ITEM_PSYCHIUM_Z       367u
#define SIM_ITEM_BUGINIUM_Z       368u
#define SIM_ITEM_ROCKIUM_Z        369u
#define SIM_ITEM_GHOSTIUM_Z       370u
#define SIM_ITEM_DRAGONIUM_Z      371u
#define SIM_ITEM_DARKINIUM_Z      372u
#define SIM_ITEM_STEELIUM_Z       373u
#define SIM_ITEM_FAIRIUM_Z        374u
#define SIM_ITEM_PIKANIUM_Z       375u
#define SIM_ITEM_EEVIUM_Z         376u
#define SIM_ITEM_SNORLIUM_Z       377u
#define SIM_ITEM_MEWNIUM_Z        378u
#define SIM_ITEM_DECIDIUM_Z       379u
#define SIM_ITEM_INCINIUM_Z       380u
#define SIM_ITEM_PRIMARIUM_Z      381u
#define SIM_ITEM_LYCANIUM_Z       382u
#define SIM_ITEM_MIMIKIUM_Z       383u
#define SIM_ITEM_KOMMONIUM_Z      384u
#define SIM_ITEM_TAPUNIUM_Z       385u
#define SIM_ITEM_SOLGANIUM_Z      386u
#define SIM_ITEM_LUNALIUM_Z       387u
#define SIM_ITEM_MARSHADIUM_Z     388u
#define SIM_ITEM_ALORAICHIUM_Z    389u
#define SIM_ITEM_PIKASHUNIUM_Z    390u
#define SIM_ITEM_ULTRANECROZIUM_Z 391u
#define SIM_ITEM_DEEP_SEA_SCALE   398u
#define SIM_ITEM_DEEP_SEA_TOOTH   399u
#define SIM_ITEM_SOUL_DEW         400u
#define SIM_ITEM_ADAMANT_ORB      401u
#define SIM_ITEM_LUSTROUS_ORB     402u
#define SIM_ITEM_GRISEOUS_ORB     403u
#define SIM_ITEM_SILK_SCARF       425u
#define SIM_ITEM_CHARCOAL         426u
#define SIM_ITEM_MYSTIC_WATER     427u
#define SIM_ITEM_MAGNET           428u
#define SIM_ITEM_MIRACLE_SEED     429u
#define SIM_ITEM_NEVER_MELT_ICE   430u
#define SIM_ITEM_BLACK_BELT       431u
#define SIM_ITEM_POISON_BARB      432u
#define SIM_ITEM_SOFT_SAND        433u
#define SIM_ITEM_SHARP_BEAK       434u
#define SIM_ITEM_TWISTED_SPOON    435u
#define SIM_ITEM_SILVER_POWDER    436u
#define SIM_ITEM_HARD_STONE       437u
#define SIM_ITEM_SPELL_TAG        438u
#define SIM_ITEM_DRAGON_FANG      439u
#define SIM_ITEM_BLACK_GLASSES    440u
#define SIM_ITEM_METAL_COAT       441u
#define SIM_ITEM_FLAME_ORB        445u
#define SIM_ITEM_TOXIC_ORB        446u
#define SIM_ITEM_DAMP_ROCK        447u
#define SIM_ITEM_HEAT_ROCK        448u
#define SIM_ITEM_SMOOTH_ROCK      449u
#define SIM_ITEM_ICY_ROCK         450u
#define SIM_ITEM_ELECTRIC_SEED    451u
#define SIM_ITEM_PSYCHIC_SEED     452u
#define SIM_ITEM_MISTY_SEED       453u
#define SIM_ITEM_GRASSY_SEED      454u
#define SIM_ITEM_ABSORB_BULB      455u
#define SIM_ITEM_CELL_BATTERY     456u
#define SIM_ITEM_LUMINOUS_MOSS    457u
#define SIM_ITEM_SNOWBALL         458u
#define SIM_ITEM_WHITE_HERB       460u
#define SIM_ITEM_SCOPE_LENS       471u
#define SIM_ITEM_LEFTOVERS        472u
#define SIM_ITEM_SHELL_BELL       473u
#define SIM_ITEM_WIDE_LENS        474u
#define SIM_ITEM_MUSCLE_BAND      475u
#define SIM_ITEM_WISE_GLASSES     476u
#define SIM_ITEM_EXPERT_BELT      477u
#define SIM_ITEM_ZOOM_LENS        482u
#define SIM_ITEM_IRON_BALL        484u
#define SIM_ITEM_LAGGING_TAIL     485u
#define SIM_ITEM_BLACK_SLUDGE     487u
#define SIM_ITEM_BIG_ROOT         491u
#define SIM_ITEM_RAZOR_CLAW       492u
#define SIM_ITEM_ROCKY_HELMET     496u
#define SIM_ITEM_RED_CARD         498u
#define SIM_ITEM_RING_TARGET      499u
#define SIM_ITEM_EJECT_BUTTON     501u
#define SIM_ITEM_ADRENALINE_ORB   505u
#define SIM_ITEM_THROAT_SPRAY     508u
#define SIM_ITEM_EJECT_PACK       509u
#define SIM_ITEM_HEAVY_DUTY_BOOTS 510u
#define SIM_ITEM_BLUNDER_POLICY   511u
#define SIM_ITEM_ROOM_SERVICE     512u
#define SIM_ITEM_UTILITY_UMBRELLA 513u
#define SIM_ITEM_ORAN_BERRY       520u
#define SIM_ITEM_LUM_BERRY        522u
#define SIM_ITEM_SITRUS_BERRY     523u
#define SIM_ITEM_FIGY_BERRY       524u
#define SIM_ITEM_WIKI_BERRY       525u
#define SIM_ITEM_MAGO_BERRY       526u
#define SIM_ITEM_AGUAV_BERRY      527u
#define SIM_ITEM_IAPAPA_BERRY     528u
#define SIM_ITEM_CHILAN_BERRY     549u
#define SIM_ITEM_OCCA_BERRY       550u
#define SIM_ITEM_ROSELI_BERRY     566u
#define SIM_ITEM_LIECHI_BERRY     567u
#define SIM_ITEM_GANLON_BERRY     568u
#define SIM_ITEM_SALAC_BERRY      569u
#define SIM_ITEM_PETAYA_BERRY     570u
#define SIM_ITEM_APICOT_BERRY     571u
#define SIM_ITEM_STARF_BERRY      573u
#define SIM_ITEM_CUSTAP_BERRY     576u
#define SIM_ITEM_JABOCA_BERRY     577u
#define SIM_ITEM_ROWAP_BERRY      578u
#define SIM_ITEM_ABILITY_SHIELD   758u
#define SIM_ITEM_PUNCHING_GLOVE   760u
#define SIM_ITEM_LOADED_DICE      762u
#define SIM_ITEM_MIRROR_HERB      769u
#define SIM_ITEM_ADAMANT_CRYSTAL  792u
#define SIM_ITEM_GRISEOUS_CORE    793u
#define SIM_ITEM_LUSTROUS_GLOBE   794u
#define SIM_ITEM_BERSERK_GENE     798u
#define SIM_ITEM_FAIRY_FEATHER    799u
#define SIM_ITEM_CORNERSTONE_MASK 803u
#define SIM_ITEM_WELLSPRING_MASK  804u
#define SIM_ITEM_HEARTHFLAME_MASK 805u
#define SIM_ITEM_LEGEND_PLATE     876u

/* Species constants for invariant exceptions in Dynamax/G-Max, Stellar Tera, and Balance Items/Moves. */
#define SIM_SPECIES_VENUSAUR          3u
#define SIM_SPECIES_CHARIZARD         6u
#define SIM_SPECIES_BLASTOISE         9u
#define SIM_SPECIES_BUTTERFREE        12u
#define SIM_SPECIES_PIKACHU           25u
#define SIM_SPECIES_MEOWTH            52u
#define SIM_SPECIES_MACHAMP           68u
#define SIM_SPECIES_GENGAR            94u
#define SIM_SPECIES_KINGLER           99u
#define SIM_SPECIES_LAPRAS            131u
#define SIM_SPECIES_EEVEE             133u
#define SIM_SPECIES_SNORLAX           143u
#define SIM_SPECIES_UNOWN             201u
#define SIM_SPECIES_SHEDINJA          292u
#define SIM_SPECIES_CLAMPERL          366u
#define SIM_SPECIES_HUNTAIL           367u
#define SIM_SPECIES_GOREBYSS          368u
#define SIM_SPECIES_LATIAS            380u
#define SIM_SPECIES_LATIOS            381u
#define SIM_SPECIES_DIALGA            483u
#define SIM_SPECIES_PALKIA            484u
#define SIM_SPECIES_GIRATINA          487u
#define SIM_SPECIES_ARCEUS_NORMAL     493u
#define SIM_SPECIES_GARBODOR          569u
#define SIM_SPECIES_MELMETAL          809u
#define SIM_SPECIES_RILLABOOM         812u
#define SIM_SPECIES_CINDERACE         815u
#define SIM_SPECIES_INTELEON          818u
#define SIM_SPECIES_CORVIKNIGHT       823u
#define SIM_SPECIES_ORBEETLE          826u
#define SIM_SPECIES_DREDNAW           834u
#define SIM_SPECIES_COALOSSAL         839u
#define SIM_SPECIES_FLAPPLE           841u
#define SIM_SPECIES_APPLETUN          842u
#define SIM_SPECIES_SANDACONDA        844u
#define SIM_SPECIES_TOXTRICITY_AMPED  849u
#define SIM_SPECIES_CENTISKORCH       851u
#define SIM_SPECIES_HATTERENE         858u
#define SIM_SPECIES_GRIMMSNARL        861u
#define SIM_SPECIES_ALCREMIE          869u
#define SIM_SPECIES_COPPERAJAH        879u
#define SIM_SPECIES_DURALUDON         884u
#define SIM_SPECIES_URSHIFU_SINGLE_STRIKE 892u
#define SIM_SPECIES_UNOWN_B           1024u
#define SIM_SPECIES_UNOWN_QUESTION    1050u
#define SIM_SPECIES_DIALGA_ORIGIN     1069u
#define SIM_SPECIES_PALKIA_ORIGIN     1070u
#define SIM_SPECIES_GIRATINA_ORIGIN   1071u
#define SIM_SPECIES_TOXTRICITY_LOW_KEY 1213u
#define SIM_SPECIES_URSHIFU_RAPID_STRIKE 1230u
#define SIM_SPECIES_PALAFIN           1352u
#define SIM_SPECIES_PALAFIN_HERO      1353u
#define SIM_SPECIES_DONDOZO           1366u
#define SIM_SPECIES_TATSUGIRI         1367u
#define SIM_SPECIES_OGERPON_WELLSPRING 1417u
#define SIM_SPECIES_OGERPON_HEARTHFLAME 1418u
#define SIM_SPECIES_OGERPON_CORNERSTONE 1419u
#define SIM_SPECIES_TERAPAGOS_STELLAR 1433u
/* Exclusive Z-Crystal species IDs (verified against ROM constants/species.h). */
#define SIM_SPECIES_MEW               151u
#define SIM_SPECIES_DECIDUEYE         724u
#define SIM_SPECIES_INCINEROAR        727u
#define SIM_SPECIES_PRIMARINA         730u
#define SIM_SPECIES_LYCANROC_MIDDAY   745u
#define SIM_SPECIES_MIMIKYU_DISGUISED 778u
#define SIM_SPECIES_KOMMO_O           784u
#define SIM_SPECIES_TAPU_KOKO         785u
#define SIM_SPECIES_TAPU_LELE         786u
#define SIM_SPECIES_TAPU_BULU         787u
#define SIM_SPECIES_TAPU_FINI         788u
#define SIM_SPECIES_SOLGALEO          791u
#define SIM_SPECIES_LUNALA            792u
#define SIM_SPECIES_MARSHADOW         802u
#define SIM_SPECIES_RAICHU_ALOLA      958u
#define SIM_SPECIES_PIKACHU_ORIGINAL  1015u
#define SIM_SPECIES_PIKACHU_HOENN     1016u
#define SIM_SPECIES_PIKACHU_SINNOH    1017u
#define SIM_SPECIES_PIKACHU_UNOVA     1018u
#define SIM_SPECIES_PIKACHU_KALOS     1019u
#define SIM_SPECIES_PIKACHU_ALOLA     1020u
#define SIM_SPECIES_PIKACHU_PARTNER   1021u
#define SIM_SPECIES_PIKACHU_WORLD     1022u
#define SIM_SPECIES_LYCANROC_MIDNIGHT 1173u
#define SIM_SPECIES_LYCANROC_DUSK     1174u
#define SIM_SPECIES_MIMIKYU_BUSTED    1206u
#define SIM_SPECIES_NECROZMA_DUSK_MANE  1207u
#define SIM_SPECIES_NECROZMA_DAWN_WINGS 1208u
#define SIM_SPECIES_NECROZMA_ULTRA      1209u

static const struct PoketopiaAiMoveMeta* SimGetMoveMeta(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint16_t moveId) {
	if (!bdb || !bdb->baseDb) {
		return NULL;
	}
	return PoketopiaAiGetMoveMetaForMask(bdb->baseDb, st ? st->balanceModeMask : 0u, moveId);
}

static uint32_t SimGetItemFlags(const struct PoketopiaAiBattleDatabase* bdb, uint16_t itemId) {
	if (!bdb || !bdb->baseDb || !bdb->baseDb->items
			|| itemId == 0u || itemId >= POKE_AI_MAX_ITEMS_CAP) {
		return 0u;
	}
	return bdb->baseDb->items[itemId].flags;
}

static uint16_t SimGetBalanceItemParam(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint16_t itemId) {
	if (!bdb || !st || !bdb->balanceItems
			|| (st->balanceModeMask & POKE_AI_BALANCE_MASK_ITEMS) == 0u
			|| itemId == 0u || itemId >= POKE_AI_MAX_ITEMS_CAP
			|| !bdb->balanceItems[itemId].valid) {
		return 0u;
	}
	return bdb->balanceItems[itemId].holdEffectParam;
}

static uint64_t SimGetAbilityFlags(const struct PoketopiaAiBattleDatabase* bdb, uint16_t abId) {
	if (!bdb || !bdb->baseDb || !bdb->baseDb->abilities
			|| abId == 0u || abId >= POKE_AI_MAX_ABILITIES_CAP) {
		return 0ULL;
	}
	return bdb->baseDb->abilities[abId].flags;
}

static uint8_t SimGetAbilityImmuneType(const struct PoketopiaAiBattleDatabase* bdb, uint16_t abId) {
	if (!bdb || !bdb->baseDb || !bdb->baseDb->abilities
			|| abId == 0u || abId >= POKE_AI_MAX_ABILITIES_CAP) {
		return 0u;
	}
	return bdb->baseDb->abilities[abId].immuneType;
}

static const struct PoketopiaAiSpeciesMeta* SimGetSpeciesMeta(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint16_t species) {
	if (!bdb || !bdb->baseDb) {
		return NULL;
	}
	return PoketopiaAiGetSpeciesMetaForMask(bdb->baseDb, st ? st->balanceModeMask : 0u, species);
}

static bool SimIsAbility(uint16_t abId, uint16_t targetId) {
	return targetId != 0u && abId == targetId;
}

static bool SimIsPunchingMove(uint16_t moveId) {
	switch (moveId) {
	case SIM_MOVE_COMET_PUNCH:
	case SIM_MOVE_MEGA_PUNCH:
	case SIM_MOVE_FIRE_PUNCH:
	case SIM_MOVE_ICE_PUNCH:
	case SIM_MOVE_THUNDER_PUNCH:
	case SIM_MOVE_DIZZY_PUNCH:
	case SIM_MOVE_MACH_PUNCH:
	case SIM_MOVE_DYNAMIC_PUNCH:
	case SIM_MOVE_FOCUS_PUNCH:
	case SIM_MOVE_METEOR_MASH:
	case SIM_MOVE_SHADOW_PUNCH:
	case SIM_MOVE_SKY_UPPERCUT:
	case SIM_MOVE_HAMMER_ARM:
	case SIM_MOVE_DRAIN_PUNCH:
	case SIM_MOVE_BULLET_PUNCH:
	case SIM_MOVE_POWER_UP_PUNCH:
	case SIM_MOVE_ICE_HAMMER:
	case SIM_MOVE_PLASMA_FISTS:
	case SIM_MOVE_DOUBLE_IRON_BASH:
	case SIM_MOVE_WICKED_BLOW:
	case SIM_MOVE_SURGING_STRIKES:
	case SIM_MOVE_HEADLONG_RUSH:
	case SIM_MOVE_JET_PUNCH:
	case SIM_MOVE_RAGE_FIST:
		return true;
	default:
		return false;
	}
}

static bool SimIsUnownSpecies(uint16_t species) {
	return species == SIM_SPECIES_UNOWN
		|| (species >= SIM_SPECIES_UNOWN_B && species <= SIM_SPECIES_UNOWN_QUESTION);
}

static bool SimIsOhkoMove(uint16_t moveId) {
	return moveId == SIM_MOVE_GUILLOTINE || moveId == SIM_MOVE_HORN_DRILL
		|| moveId == SIM_MOVE_FISSURE || moveId == SIM_MOVE_SHEER_COLD;
}

static bool SimIsPhazeMove(uint16_t moveId) {
	return moveId == SIM_MOVE_ROAR || moveId == SIM_MOVE_WHIRLWIND
		|| moveId == SIM_MOVE_DRAGON_TAIL || moveId == SIM_MOVE_CIRCLE_THROW;
}

static bool SimIsHpDependentMove(uint16_t moveId) {
	return moveId == SIM_MOVE_ERUPTION || moveId == SIM_MOVE_WATER_SPOUT
		|| moveId == SIM_MOVE_DRAGON_ENERGY || moveId == SIM_MOVE_FLAIL
		|| moveId == SIM_MOVE_REVERSAL || moveId == SIM_MOVE_LOW_KICK
		|| moveId == SIM_MOVE_GRASS_KNOT || moveId == SIM_MOVE_CRUSH_GRIP
		|| moveId == SIM_MOVE_WRING_OUT;
}

static bool SimIsSingleProtectMove(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint16_t moveId) {
	if (moveId == SIM_MOVE_MAX_GUARD) {
		return false;
	}
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, moveId);
	if (mm && (mm->flags & POKE_AI_MFLAG_PROTECT) != 0ULL) {
		return true;
	}
	return moveId == SIM_MOVE_PROTECT || moveId == SIM_MOVE_DETECT
		|| moveId == SIM_MOVE_SPIKY_SHIELD || moveId == SIM_MOVE_KINGS_SHIELD
		|| moveId == SIM_MOVE_BANEFUL_BUNKER || moveId == SIM_MOVE_OBSTRUCT
		|| moveId == SIM_MOVE_SILK_TRAP || moveId == SIM_MOVE_BURNING_BULWARK;
}

/* ---------- Phase 3 parity helpers (items, move categories, G-Max, Paradox, status) ---------- */

enum SimGmaxKind {
	SIM_GMAX_NONE = 0,
	SIM_GMAX_WILDFIRE,
	SIM_GMAX_VINE_LASH,
	SIM_GMAX_CANNONADE,
	SIM_GMAX_VOLCALITH,
	SIM_GMAX_RESONANCE,
	SIM_GMAX_ONE_BLOW,
	SIM_GMAX_RAPID_FLOW,
	SIM_GMAX_STEELSURGE,
	SIM_GMAX_DRUM_SOLO,
	SIM_GMAX_FIREBALL,
	SIM_GMAX_HYDROSNIPE,
	SIM_GMAX_WIND_RAGE,
	SIM_GMAX_STONESURGE,
	SIM_GMAX_VOLT_CRASH,
	SIM_GMAX_CHI_STRIKE,
	SIM_GMAX_TERROR,
	SIM_GMAX_FINALE,
	SIM_GMAX_GRAVITAS,
	SIM_GMAX_SNOOZE,
	SIM_GMAX_FOAM_BURST,
	SIM_GMAX_BEFUDDLE,
	SIM_GMAX_STUN_SHOCK,
	SIM_GMAX_GOLD_RUSH,
	SIM_GMAX_CUDDLE,
	SIM_GMAX_REPLENISH,
	SIM_GMAX_MALODOR,
	SIM_GMAX_MELTDOWN,
	SIM_GMAX_TARTNESS,
	SIM_GMAX_SWEETNESS,
	SIM_GMAX_SANDBLAST,
	SIM_GMAX_CENTIFERNO,
	SIM_GMAX_SMITE,
	SIM_GMAX_DEPLETION
};

static const uint8_t sPlateAndBerryTypes[17] = {
	SIM_T_FIRE, SIM_T_WATER, SIM_T_ELECTRIC, SIM_T_GRASS, SIM_T_ICE,
	SIM_T_FIGHTING, SIM_T_POISON, SIM_T_GROUND, SIM_T_FLYING, SIM_T_PSYCHIC,
	SIM_T_BUG, SIM_T_ROCK, SIM_T_GHOST, SIM_T_DRAGON, SIM_T_DARK,
	SIM_T_STEEL, SIM_T_FAIRY
};

static uint8_t SimGetPlateType(uint16_t itemId) {
	if (itemId >= SIM_ITEM_FLAME_PLATE && itemId <= SIM_ITEM_PIXIE_PLATE) {
		return sPlateAndBerryTypes[itemId - SIM_ITEM_FLAME_PLATE];
	}
	return SIM_T_NONE;
}

static uint8_t SimGetOgerponMaskType(uint16_t itemId) {
	switch (itemId) {
	case SIM_ITEM_WELLSPRING_MASK:  return SIM_T_WATER;
	case SIM_ITEM_HEARTHFLAME_MASK: return SIM_T_FIRE;
	case SIM_ITEM_CORNERSTONE_MASK: return SIM_T_ROCK;
	default:                        return SIM_T_NONE;
	}
}

static uint8_t SimGetTypeBoostItemType(uint16_t itemId) {
	uint8_t pt = SimGetPlateType(itemId);
	if (pt != SIM_T_NONE) {
		return pt;
	}
	uint8_t mt = SimGetOgerponMaskType(itemId);
	if (mt != SIM_T_NONE) {
		return mt;
	}
	switch (itemId) {
	case SIM_ITEM_SILK_SCARF:     return SIM_T_NORMAL;
	case SIM_ITEM_CHARCOAL:       return SIM_T_FIRE;
	case SIM_ITEM_MYSTIC_WATER:   return SIM_T_WATER;
	case SIM_ITEM_MAGNET:         return SIM_T_ELECTRIC;
	case SIM_ITEM_MIRACLE_SEED:   return SIM_T_GRASS;
	case SIM_ITEM_NEVER_MELT_ICE: return SIM_T_ICE;
	case SIM_ITEM_BLACK_BELT:     return SIM_T_FIGHTING;
	case SIM_ITEM_POISON_BARB:    return SIM_T_POISON;
	case SIM_ITEM_SOFT_SAND:      return SIM_T_GROUND;
	case SIM_ITEM_SHARP_BEAK:     return SIM_T_FLYING;
	case SIM_ITEM_TWISTED_SPOON:  return SIM_T_PSYCHIC;
	case SIM_ITEM_SILVER_POWDER:  return SIM_T_BUG;
	case SIM_ITEM_HARD_STONE:     return SIM_T_ROCK;
	case SIM_ITEM_SPELL_TAG:      return SIM_T_GHOST;
	case SIM_ITEM_DRAGON_FANG:    return SIM_T_DRAGON;
	case SIM_ITEM_BLACK_GLASSES:  return SIM_T_DARK;
	case SIM_ITEM_METAL_COAT:     return SIM_T_STEEL;
	case SIM_ITEM_FAIRY_FEATHER:  return SIM_T_FAIRY;
	default:                      return SIM_T_NONE;
	}
}

static uint8_t SimGetResistBerryType(uint16_t itemId) {
	if (itemId == SIM_ITEM_CHILAN_BERRY) {
		return SIM_T_NORMAL;
	}
	if (itemId >= SIM_ITEM_OCCA_BERRY && itemId <= SIM_ITEM_ROSELI_BERRY) {
		return sPlateAndBerryTypes[itemId - SIM_ITEM_OCCA_BERRY];
	}
	return SIM_T_NONE;
}

static bool SimIsUnknockableItem(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimMon* mon) {
	if (!mon || mon->item == 0u) {
		return true;
	}
	uint32_t dif = SimGetItemFlags(bdb, mon->item);
	if ((dif & (POKE_AI_IFLAG_MEGA_STONE | POKE_AI_IFLAG_Z_CRYSTAL)) != 0u) {
		return true;
	}
	if (mon->item == SIM_ITEM_RUSTED_SWORD || mon->item == SIM_ITEM_RUSTED_SHIELD
			|| mon->item == SIM_ITEM_RED_ORB || mon->item == SIM_ITEM_BLUE_ORB
			|| mon->item == SIM_ITEM_WELLSPRING_MASK
			|| mon->item == SIM_ITEM_HEARTHFLAME_MASK
			|| mon->item == SIM_ITEM_CORNERSTONE_MASK
			|| mon->item == SIM_ITEM_LEGEND_PLATE) {
		return true;
	}
	if (mon->species == SIM_SPECIES_ARCEUS_NORMAL && SimGetPlateType(mon->item) != SIM_T_NONE) {
		return true;
	}
	if ((dif & POKE_AI_IFLAG_BOOSTER_ENERGY) != 0u && bdb) {
		const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
		if (SimIsAbility(mon->ability, sa->protosynthesis) || SimIsAbility(mon->ability, sa->quarkDrive)
				|| SimIsAbility(mon->passiveAbility, sa->protosynthesis)
				|| SimIsAbility(mon->passiveAbility, sa->quarkDrive)) {
			return true;
		}
	}
	return false;
}

static bool SimIsPulseMove(uint16_t moveId) {
	switch (moveId) {
	case SIM_MOVE_WATER_PULSE:
	case SIM_MOVE_AURA_SPHERE:
	case SIM_MOVE_DARK_PULSE:
	case SIM_MOVE_DRAGON_PULSE:
	case SIM_MOVE_HEAL_PULSE:
	case SIM_MOVE_ORIGIN_PULSE:
	case SIM_MOVE_TERRAIN_PULSE:
		return true;
	default:
		return false;
	}
}

static bool SimIsSlicingMove(uint16_t moveId) {
	switch (moveId) {
	case SIM_MOVE_CUT:
	case SIM_MOVE_RAZOR_LEAF:
	case SIM_MOVE_SLASH:
	case SIM_MOVE_FURY_CUTTER:
	case SIM_MOVE_AIR_CUTTER:
	case SIM_MOVE_AERIAL_ACE:
	case SIM_MOVE_LEAF_BLADE:
	case SIM_MOVE_NIGHT_SLASH:
	case SIM_MOVE_AIR_SLASH:
	case SIM_MOVE_X_SCISSOR:
	case SIM_MOVE_PSYCHO_CUT:
	case SIM_MOVE_CROSS_POISON:
	case SIM_MOVE_SACRED_SWORD:
	case SIM_MOVE_RAZOR_SHELL:
	case SIM_MOVE_SECRET_SWORD:
	case SIM_MOVE_SOLAR_BLADE:
	case SIM_MOVE_BEHEMOTH_BLADE:
	case SIM_MOVE_STONE_AXE:
	case SIM_MOVE_CEASELESS_EDGE:
	case SIM_MOVE_POPULATION_BOMB:
	case SIM_MOVE_KOWTOW_CLEAVE:
	case SIM_MOVE_BITTER_BLADE:
	case SIM_MOVE_AQUA_CUTTER:
	case SIM_MOVE_PSYBLADE:
	case SIM_MOVE_MIGHTY_CLEAVE:
	case SIM_MOVE_TACHYON_CUTTER:
		return true;
	default:
		return false;
	}
}

static bool SimIsBitingMove(uint16_t moveId) {
	switch (moveId) {
	case SIM_MOVE_BITE:
	case SIM_MOVE_HYPER_FANG:
	case SIM_MOVE_CRUNCH:
	case SIM_MOVE_POISON_FANG:
	case SIM_MOVE_THUNDER_FANG:
	case SIM_MOVE_ICE_FANG:
	case SIM_MOVE_FIRE_FANG:
	case SIM_MOVE_PSYCHIC_FANGS:
	case SIM_MOVE_JAW_LOCK:
	case SIM_MOVE_FISHIOUS_REND:
		return true;
	default:
		return false;
	}
}

static bool SimIsAteConvertibleNormalMove(uint16_t moveId) {
	switch (moveId) {
	case SIM_MOVE_HIDDEN_POWER:
	case SIM_MOVE_WEATHER_BALL:
	case SIM_MOVE_NATURAL_GIFT:
	case SIM_MOVE_JUDGMENT:
	case SIM_MOVE_TECHNO_BLAST:
	case SIM_MOVE_REVELATION_DANCE:
	case SIM_MOVE_MULTI_ATTACK:
	case SIM_MOVE_TERRAIN_PULSE:
	case SIM_MOVE_TERA_BLAST:
	case SIM_MOVE_TERA_STARSTORM:
	case SIM_MOVE_STRUGGLE:
		return false;
	default:
		return true;
	}
}

static bool SimIsWindMove(uint16_t moveId) {
	switch (moveId) {
	case SIM_MOVE_BLIZZARD:
	case SIM_MOVE_ICY_WIND:
	case SIM_MOVE_HEAT_WAVE:
	case SIM_MOVE_HURRICANE:
	case SIM_MOVE_SPRINGTIDE_STORM:
	case SIM_MOVE_BLEAKWIND_STORM:
	case SIM_MOVE_WILDBOLT_STORM:
	case SIM_MOVE_SANDSEAR_STORM:
		return true;
	default:
		return false;
	}
}

static uint8_t SimGetMoveRecoilDiv(uint16_t moveId) {
	switch (moveId) {
	case SIM_MOVE_HEAD_SMASH:
	case SIM_MOVE_LIGHT_OF_RUIN:
		return 2u;
	case SIM_MOVE_DOUBLE_EDGE:
	case SIM_MOVE_VOLT_TACKLE:
	case SIM_MOVE_FLARE_BLITZ:
	case SIM_MOVE_BRAVE_BIRD:
	case SIM_MOVE_WOOD_HAMMER:
	case SIM_MOVE_WAVE_CRASH:
		return 3u;
	case SIM_MOVE_WILD_CHARGE:
	case SIM_MOVE_TAKE_DOWN:
	case SIM_MOVE_SUBMISSION:
	case SIM_MOVE_HEAD_CHARGE:
		return 4u;
	default:
		return 0u;
	}
}

static bool SimIsRecklessBoostedMove(uint16_t moveId) {
	if (SimGetMoveRecoilDiv(moveId) > 0u) {
		return true;
	}
	switch (moveId) {
	case SIM_MOVE_JUMP_KICK:
	case SIM_MOVE_HIGH_JUMP_KICK:
	case SIM_MOVE_AXE_KICK:
	case SIM_MOVE_SUPERCELL_SLAM:
		return true;
	default:
		return false;
	}
}

static uint8_t SimGetMoveDrainPct(uint16_t moveId) {
	switch (moveId) {
	case SIM_MOVE_DRAINING_KISS:
	case SIM_MOVE_OBLIVION_WING:
		return 75u;
	case SIM_MOVE_LEECH_LIFE:
	case SIM_MOVE_GIGA_DRAIN:
	case SIM_MOVE_DRAIN_PUNCH:
	case SIM_MOVE_HORN_LEECH:
	case SIM_MOVE_PARABOLIC_CHARGE:
	case SIM_MOVE_BITTER_BLADE:
	case SIM_MOVE_MATCHA_GOTCHA:
		return 50u;
	default:
		return 0u;
	}
}

static bool SimIsHealingMove(uint16_t moveId) {
	if (SimGetMoveDrainPct(moveId) > 0u) {
		return true;
	}
	switch (moveId) {
	case SIM_MOVE_RECOVER:
	case SIM_MOVE_ROOST:
	case SIM_MOVE_SLACK_OFF:
	case SIM_MOVE_SOFT_BOILED:
	case SIM_MOVE_SYNTHESIS:
	case SIM_MOVE_MOONLIGHT:
	case SIM_MOVE_MORNING_SUN:
	case SIM_MOVE_REST:
	case SIM_MOVE_WISH:
	case SIM_MOVE_STRENGTH_SAP:
	case SIM_MOVE_LUNAR_BLESSING:
		return true;
	default:
		return false;
	}
}

static enum SimGmaxKind SimResolveGmaxKind(
	const struct PoketopiaSimMon* atk,
	uint8_t moveType) {
	if (!atk || (atk->canGimmickMask & POKE_AIB_GIMMICK_GMAX) == 0u) {
		return SIM_GMAX_NONE;
	}
	uint16_t sp = atk->baseSpecies ? atk->baseSpecies : atk->species;
	switch (sp) {
	case SIM_SPECIES_CHARIZARD:      return (moveType == SIM_T_FIRE) ? SIM_GMAX_WILDFIRE : SIM_GMAX_NONE;
	case SIM_SPECIES_VENUSAUR:       return (moveType == SIM_T_GRASS) ? SIM_GMAX_VINE_LASH : SIM_GMAX_NONE;
	case SIM_SPECIES_BLASTOISE:      return (moveType == SIM_T_WATER) ? SIM_GMAX_CANNONADE : SIM_GMAX_NONE;
	case SIM_SPECIES_COALOSSAL:      return (moveType == SIM_T_ROCK) ? SIM_GMAX_VOLCALITH : SIM_GMAX_NONE;
	case SIM_SPECIES_LAPRAS:         return (moveType == SIM_T_ICE) ? SIM_GMAX_RESONANCE : SIM_GMAX_NONE;
	case SIM_SPECIES_URSHIFU_SINGLE_STRIKE: return (moveType == SIM_T_DARK) ? SIM_GMAX_ONE_BLOW : SIM_GMAX_NONE;
	case SIM_SPECIES_URSHIFU_RAPID_STRIKE:  return (moveType == SIM_T_WATER) ? SIM_GMAX_RAPID_FLOW : SIM_GMAX_NONE;
	case SIM_SPECIES_COPPERAJAH:     return (moveType == SIM_T_STEEL) ? SIM_GMAX_STEELSURGE : SIM_GMAX_NONE;
	case SIM_SPECIES_RILLABOOM:      return (moveType == SIM_T_GRASS) ? SIM_GMAX_DRUM_SOLO : SIM_GMAX_NONE;
	case SIM_SPECIES_CINDERACE:      return (moveType == SIM_T_FIRE) ? SIM_GMAX_FIREBALL : SIM_GMAX_NONE;
	case SIM_SPECIES_INTELEON:       return (moveType == SIM_T_WATER) ? SIM_GMAX_HYDROSNIPE : SIM_GMAX_NONE;
	case SIM_SPECIES_CORVIKNIGHT:    return (moveType == SIM_T_FLYING) ? SIM_GMAX_WIND_RAGE : SIM_GMAX_NONE;
	case SIM_SPECIES_DREDNAW:        return (moveType == SIM_T_WATER) ? SIM_GMAX_STONESURGE : SIM_GMAX_NONE;
	case SIM_SPECIES_PIKACHU:        return (moveType == SIM_T_ELECTRIC) ? SIM_GMAX_VOLT_CRASH : SIM_GMAX_NONE;
	case SIM_SPECIES_MACHAMP:        return (moveType == SIM_T_FIGHTING) ? SIM_GMAX_CHI_STRIKE : SIM_GMAX_NONE;
	case SIM_SPECIES_GENGAR:         return (moveType == SIM_T_GHOST) ? SIM_GMAX_TERROR : SIM_GMAX_NONE;
	case SIM_SPECIES_ALCREMIE:       return (moveType == SIM_T_FAIRY) ? SIM_GMAX_FINALE : SIM_GMAX_NONE;
	case SIM_SPECIES_ORBEETLE:       return (moveType == SIM_T_PSYCHIC) ? SIM_GMAX_GRAVITAS : SIM_GMAX_NONE;
	case SIM_SPECIES_GRIMMSNARL:     return (moveType == SIM_T_DARK) ? SIM_GMAX_SNOOZE : SIM_GMAX_NONE;
	case SIM_SPECIES_KINGLER:        return (moveType == SIM_T_WATER) ? SIM_GMAX_FOAM_BURST : SIM_GMAX_NONE;
	case SIM_SPECIES_BUTTERFREE:     return (moveType == SIM_T_BUG) ? SIM_GMAX_BEFUDDLE : SIM_GMAX_NONE;
	case SIM_SPECIES_TOXTRICITY_AMPED:
	case SIM_SPECIES_TOXTRICITY_LOW_KEY:
		return (moveType == SIM_T_ELECTRIC) ? SIM_GMAX_STUN_SHOCK : SIM_GMAX_NONE;
	case SIM_SPECIES_MEOWTH:         return (moveType == SIM_T_NORMAL) ? SIM_GMAX_GOLD_RUSH : SIM_GMAX_NONE;
	case SIM_SPECIES_EEVEE:          return (moveType == SIM_T_NORMAL) ? SIM_GMAX_CUDDLE : SIM_GMAX_NONE;
	case SIM_SPECIES_SNORLAX:        return (moveType == SIM_T_NORMAL) ? SIM_GMAX_REPLENISH : SIM_GMAX_NONE;
	case SIM_SPECIES_GARBODOR:       return (moveType == SIM_T_POISON) ? SIM_GMAX_MALODOR : SIM_GMAX_NONE;
	case SIM_SPECIES_MELMETAL:       return (moveType == SIM_T_STEEL) ? SIM_GMAX_MELTDOWN : SIM_GMAX_NONE;
	case SIM_SPECIES_FLAPPLE:        return (moveType == SIM_T_GRASS) ? SIM_GMAX_TARTNESS : SIM_GMAX_NONE;
	case SIM_SPECIES_APPLETUN:       return (moveType == SIM_T_GRASS) ? SIM_GMAX_SWEETNESS : SIM_GMAX_NONE;
	case SIM_SPECIES_SANDACONDA:     return (moveType == SIM_T_GROUND) ? SIM_GMAX_SANDBLAST : SIM_GMAX_NONE;
	case SIM_SPECIES_CENTISKORCH:    return (moveType == SIM_T_FIRE) ? SIM_GMAX_CENTIFERNO : SIM_GMAX_NONE;
	case SIM_SPECIES_HATTERENE:      return (moveType == SIM_T_FAIRY) ? SIM_GMAX_SMITE : SIM_GMAX_NONE;
	case SIM_SPECIES_DURALUDON:      return (moveType == SIM_T_DRAGON) ? SIM_GMAX_DEPLETION : SIM_GMAX_NONE;
	default:                         return SIM_GMAX_NONE;
	}
}

static bool SimGmaxIgnoresAbilities(enum SimGmaxKind gmax) {
	return gmax == SIM_GMAX_DRUM_SOLO || gmax == SIM_GMAX_FIREBALL || gmax == SIM_GMAX_HYDROSNIPE;
}

static void SimPushGmaxNonTypeResidual(
	struct PoketopiaSimState* st,
	uint8_t foeSide,
	uint8_t moveType) {
	if (!st || foeSide >= 2u || moveType == SIM_T_NONE) {
		return;
	}
	uint8_t count = st->sideGmaxNonTypeCount[foeSide];
	if (count > POKE_SIM_GMAX_RESIDUAL_MAX) {
		count = POKE_SIM_GMAX_RESIDUAL_MAX;
	}
	for (uint8_t i = 0u; i < count; ++i) {
		if (st->sideGmaxNonTypeType[foeSide][i] == moveType && st->sideGmaxNonTypeTimer[foeSide][i] > 0u) {
			return;
		}
	}
	if (count < POKE_SIM_GMAX_RESIDUAL_MAX) {
		st->sideGmaxNonTypeType[foeSide][count] = moveType;
		st->sideGmaxNonTypeTimer[foeSide][count] = 5u;
		st->sideGmaxNonTypeCount[foeSide] = (uint8_t) (count + 1u);
	}
}

static uint8_t SimCountSideFainted(const struct PoketopiaSimState* st, uint8_t side) {
	if (!st || side >= 2u) {
		return 0u;
	}
	uint8_t cnt = 0u;
	for (uint8_t i = 0u; i < POKE_AIB_MAX_PARTY; ++i) {
		if (st->party[side][i].species != 0u && st->party[side][i].fainted) {
			cnt++;
		}
	}
	return (cnt > st->faintCount[side]) ? cnt : st->faintCount[side];
}

static bool SimIsFlankValid(const struct PoketopiaSimState* st, uint8_t side, uint8_t flank) {
	if (!st || side >= 2u || flank >= POKE_SIM_MAX_FLANKS) {
		return false;
	}
	if (st->format == POKE_AI_FORMAT_SINGLES && flank > 0u) {
		return false;
	}
	return true;
}

static struct PoketopiaSimMon* SimGetActiveMonMut(
	struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank) {
	if (!SimIsFlankValid(st, side, flank)) {
		return NULL;
	}
	uint8_t slot = st->activeIdx[side][flank];
	if (slot >= POKE_AIB_MAX_PARTY) {
		return NULL;
	}
	struct PoketopiaSimMon* mon = &st->party[side][slot];
	if (mon->species == 0u || mon->fainted || mon->curHp == 0u) {
		return NULL;
	}
	return mon;
}

static const struct PoketopiaSimMon* SimGetActiveMon(
	const struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank) {
	if (!SimIsFlankValid(st, side, flank)) {
		return NULL;
	}
	uint8_t slot = st->activeIdx[side][flank];
	if (slot >= POKE_AIB_MAX_PARTY) {
		return NULL;
	}
	const struct PoketopiaSimMon* mon = &st->party[side][slot];
	if (mon->species == 0u || mon->fainted || mon->curHp == 0u) {
		return NULL;
	}
	return mon;
}

/* Returns mon's active passive ability when PASSIVE mode (bit 5) is ON and distinct from normal. */
static uint16_t SimGetEffectivePassive(
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* mon) {
	if (!st || !mon || (st->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) == 0u) {
		return 0u;
	}
	if (mon->passiveAbility == 0u || mon->passiveAbility == mon->ability) {
		return 0u;
	}
	return mon->passiveAbility;
}

/* True when any living active battler exposes unsuppressed Neutralizing Gas (normal or passive). */
static bool SimNeutralizingGasActive(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st) {
	if (!bdb || !st || bdb->simAbilities.neutralizingGas == 0u) {
		return false;
	}
	uint16_t ng = bdb->simAbilities.neutralizingGas;
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	for (uint8_t s = 0; s < 2u; ++s) {
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			const struct PoketopiaSimMon* m = SimGetActiveMon(st, s, f);
			if (!m || m->gastroAcid) {
				continue;
			}
			if (m->ability == ng || SimGetEffectivePassive(st, m) == ng) {
				return true;
			}
		}
	}
	return false;
}

/* True when mon holds an active Ability Shield (checked without klutz recursion). */
static bool SimMonHasAbilityShield(
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* mon) {
	if (!mon || mon->item != SIM_ITEM_ABILITY_SHIELD) {
		return false;
	}
	if (st && st->magicRoomTurns > 0u) {
		return false;
	}
	return true;
}

/* Populates up to 2 active unsuppressed ability slots (Pass 0 normal, Pass 1 distinct passive). */
static uint8_t SimGetActiveAbilitySlots(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* mon,
	bool suppressible,
	uint16_t outSlots[2]) {
	outSlots[0] = 0u;
	outSlots[1] = 0u;
	bool shielded = SimMonHasAbilityShield(st, mon);
	if (!mon || (mon->gastroAcid && !shielded)) {
		return 0u;
	}
	uint16_t ng = bdb ? bdb->simAbilities.neutralizingGas : 0u;
	bool ngActive = suppressible && !shielded && SimNeutralizingGasActive(bdb, st);
	uint8_t count = 0u;
	if (mon->ability != 0u && (!ngActive || mon->ability == ng)) {
		outSlots[count++] = mon->ability;
	}
	uint16_t pas = SimGetEffectivePassive(st, mon);
	if (pas != 0u && (!ngActive || pas == ng)) {
		outSlots[count++] = pas;
	}
	return count;
}

/* Checks whether mon holds abId in normal or distinct passive slot, honoring NG/Gastro Acid/Ability Shield. */
static bool SimMonHasAbility(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* mon,
	uint16_t abId,
	bool suppressible) {
	bool shielded = SimMonHasAbilityShield(st, mon);
	if (!mon || abId == 0u || (mon->gastroAcid && !shielded)) {
		return false;
	}
	if (suppressible && !shielded && (!bdb || abId != bdb->simAbilities.neutralizingGas)
			&& SimNeutralizingGasActive(bdb, st)) {
		return false;
	}
	return mon->ability == abId || SimGetEffectivePassive(st, mon) == abId;
}

/* Checks whether mon holds any unsuppressed ability with the given POKE_AI_AFLAG_* bit(s). */
static bool SimMonHasAbilityFlag(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* mon,
	uint64_t flagMask,
	bool suppressible) {
	if (!bdb || !mon || flagMask == 0ULL) {
		return false;
	}
	uint16_t slots[2];
	uint8_t n = SimGetActiveAbilitySlots(bdb, st, mon, suppressible, slots);
	for (uint8_t i = 0; i < n; ++i) {
		if ((SimGetAbilityFlags(bdb, slots[i]) & flagMask) != 0ULL) {
			return true;
		}
	}
	return false;
}

/* True when atk has Mold Breaker, Turboblaze, or Teravolt in either active slot. */
static bool SimAttackerBreaksMold(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk) {
	if (!bdb || !atk) {
		return false;
	}
	const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
	return SimMonHasAbility(bdb, st, atk, sa->moldBreaker, true)
		|| SimMonHasAbility(bdb, st, atk, sa->turboblaze, true)
		|| SimMonHasAbility(bdb, st, atk, sa->teravolt, true);
}

/* Matches ROM .breakable = TRUE table (abilities.h / custom_abilities.h). */
static bool SimIsMoldBreakable(const struct PoketopiaAiBattleDatabase* bdb, uint16_t abId) {
	if (!bdb || abId == 0u) {
		return false;
	}
	const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
	return abId == sa->levitate
		|| abId == sa->customTempestVeil
		|| abId == sa->customVenomCloak
		|| abId == sa->customLunarGuard
		|| abId == sa->customLastSpark
		|| abId == sa->customIronWill
		|| abId == sa->thickFat
		|| abId == sa->furCoat
		|| abId == sa->iceScales
		|| abId == sa->punkRock
		|| abId == sa->waterBubble
		|| abId == sa->waterAbsorb
		|| abId == sa->drySkin
		|| abId == sa->stormDrain
		|| abId == sa->flashFire
		|| abId == sa->voltAbsorb
		|| abId == sa->lightningRod
		|| abId == sa->motorDrive
		|| abId == sa->sapSipper
		|| abId == sa->earthEater
		|| abId == sa->sturdy
		|| abId == sa->wonderGuard
		|| abId == sa->disguise
		|| abId == sa->multiscale
		|| abId == sa->teraShell
		|| abId == sa->innerFocus
		|| abId == sa->oblivious
		|| abId == sa->ownTempo
		|| abId == sa->battleArmor
		|| abId == sa->shellArmor
		|| abId == sa->sandVeil
		|| abId == sa->snowCloak
		|| abId == sa->unaware
		|| abId == sa->simple
		|| abId == sa->contrary;
}

/* Defender ability query that ignores breakable abilities when atk has Mold Breaker (honoring Ability Shield). */
static bool SimDefHasAbility(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	const struct PoketopiaSimMon* def,
	uint16_t abId) {
	if (!def || abId == 0u) {
		return false;
	}
	if (atk && !SimMonHasAbilityShield(st, def)
			&& SimAttackerBreaksMold(bdb, st, atk) && SimIsMoldBreakable(bdb, abId)) {
		return false;
	}
	return SimMonHasAbility(bdb, st, def, abId, true);
}

/* Returns effective field weather (POKE_SIM_WEATHER_NONE when suppressed by Cloud Nine / Air Lock). */
static uint8_t SimEffectiveWeather(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st) {
	if (!st || st->weather == POKE_SIM_WEATHER_NONE) {
		return POKE_SIM_WEATHER_NONE;
	}
	if (!bdb) {
		return st->weather;
	}
	const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	for (uint8_t s = 0; s < 2u; ++s) {
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			const struct PoketopiaSimMon* m = SimGetActiveMon(st, s, f);
			if (m && (SimMonHasAbility(bdb, st, m, sa->cloudNine, true)
					|| SimMonHasAbility(bdb, st, m, sa->airLock, true))) {
				return POKE_SIM_WEATHER_NONE;
			}
		}
	}
	return st->weather;
}

/* Returns true when mon's held item is not suppressed by Magic Room or Klutz. */
static bool SimIsItemActive(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* mon) {
	if (!mon || mon->item == 0u) {
		return false;
	}
	if (st && st->magicRoomTurns > 0u) {
		return false;
	}
	if (bdb && SimMonHasAbility(bdb, st, mon, bdb->simAbilities.klutz, true)) {
		return false;
	}
	return true;
}

static bool SimMonHasItem(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* mon,
	uint16_t itemId) {
	return itemId != 0u && mon && mon->item == itemId && SimIsItemActive(bdb, st, mon);
}

static uint32_t SimGetActiveItemFlags(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* mon) {
	if (!SimIsItemActive(bdb, st, mon)) {
		return 0u;
	}
	return SimGetItemFlags(bdb, mon->item);
}

/* True when any living opposing active battler blocks Berry use via Unnerve / As One. */
static bool SimIsUnnerveBlocked(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t monSide) {
	if (!bdb || !st || monSide >= 2u) {
		return false;
	}
	const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
	uint8_t foeSide = (uint8_t) (monSide ^ 1u);
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	for (uint8_t f = 0; f < maxFlanks; ++f) {
		const struct PoketopiaSimMon* foe = SimGetActiveMon(st, foeSide, f);
		if (!foe) {
			continue;
		}
		if (SimMonHasAbility(bdb, st, foe, sa->unnerve, true)
				|| SimMonHasAbility(bdb, st, foe, sa->asOneIceRider, true)
				|| SimMonHasAbility(bdb, st, foe, sa->asOneShadowRider, true)) {
			return true;
		}
	}
	return false;
}

/* Counts living team members on side (active + healthy bench), capped at 5 for Mystic Chorus. */
static uint8_t SimCountAliveTeamCap5(const struct PoketopiaSimState* st, uint8_t side) {
	if (!st || side >= 2u) {
		return 0u;
	}
	uint8_t alive = 0u;
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaSimMon* m = &st->party[side][i];
		if (m->species != 0u && !m->fainted && m->curHp > 0u) {
			alive++;
			if (alive >= 5u) {
				return 5u;
			}
		}
	}
	return alive;
}

/* Exact Q4.12 multiplier table matching CustomAbilities_GetMysticChorusModifier(). */
static uint32_t SimGetMysticChorusQ12(const struct PoketopiaSimState* st, uint8_t side) {
	static const uint32_t kMcQ12[6] = { 4096u, 4506u, 4915u, 5325u, 5734u, 6144u };
	uint8_t alive = SimCountAliveTeamCap5(st, side);
	return kMcQ12[alive];
}

/* True when Ring Target strips immunities (defender always; attacker only under Balance Items). */
static bool SimHasActiveRingTarget(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	const struct PoketopiaSimMon* def) {
	if (SimMonHasItem(bdb, st, def, SIM_ITEM_RING_TARGET)) {
		return true;
	}
	if (st && (st->balanceModeMask & POKE_AI_BALANCE_MASK_ITEMS) != 0u
			&& SimMonHasItem(bdb, st, atk, SIM_ITEM_RING_TARGET)) {
		return true;
	}
	return false;
}

static bool SimMonHasType(const struct PoketopiaSimMon* mon, uint8_t t) {
	return mon->type1 == t || mon->type2 == t;
}

static bool SimMonHasBaseType(const struct PoketopiaSimMon* mon, uint8_t t) {
	uint8_t bt1 = mon->baseType1 ? mon->baseType1 : mon->type1;
	uint8_t bt2 = mon->baseType2 ? mon->baseType2 : mon->type2;
	return bt1 == t || bt2 == t;
}

/* Grounded check honoring Gravity, Iron Ball, Mold Breaker, Tempest Veil, Levitate, and Air Balloon. */
static bool SimIsUngroundedByAbOrItem(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	const struct PoketopiaSimMon* def) {
	if (!def) {
		return false;
	}
	if (bdb && (SimDefHasAbility(bdb, st, atk, def, bdb->simAbilities.levitate)
			|| SimDefHasAbility(bdb, st, atk, def, bdb->simAbilities.customTempestVeil))) {
		return true;
	}
	if (SimGetActiveItemFlags(bdb, st, def) & POKE_AI_IFLAG_AIR_BALLOON) {
		return true;
	}
	return false;
}

static bool SimIsGrounded(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	const struct PoketopiaSimMon* def) {
	if (!def) {
		return true;
	}
	if (st && st->gravityTurns > 0u) {
		return true;
	}
	if (SimMonHasItem(bdb, st, def, SIM_ITEM_IRON_BALL)) {
		return true;
	}
	if (SimMonHasType(def, SIM_T_FLYING)) {
		return false;
	}
	if (SimIsUngroundedByAbOrItem(bdb, st, atk, def)) {
		return false;
	}
	return true;
}

/* Gen 3+ stat-stage multiplier using exact numerator/denominator integers. */
static uint32_t SimApplyStage(uint32_t baseVal, int8_t stage) {
	int8_t s = stage;
	if (s < -6) s = -6;
	if (s > 6) s = 6;
	uint32_t num = (s >= 0) ? (uint32_t) (2 + s) : 2u;
	uint32_t den = (s < 0) ? (uint32_t) (2 - s) : 2u;
	uint32_t out = (baseVal * num) / den;
	return out > 0u ? out : 1u;
}

/* Q12 (4096 = 1.0x) half-down multiply matching emerald-poketopia damage math. */
static uint32_t SimMulQ12(uint32_t val, uint32_t q12) {
	uint64_t prod = (uint64_t) val * (uint64_t) q12;
	uint32_t rem = (uint32_t) (prod & 4095ULL);
	uint32_t q = (uint32_t) (prod >> 12);
	if (rem > 2048u) {
		q++;
	}
	return q;
}

static uint8_t SimCalcMoveHitCount(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	uint16_t moveId,
	bool isZMove,
	bool isMaxMove,
	uint32_t* rng) {
	if (isZMove || isMaxMove || !atk) {
		return 1u;
	}
	switch (moveId) {
	case SIM_MOVE_SURGING_STRIKES:
	case SIM_MOVE_TRIPLE_AXEL:
		return 3u;
	case SIM_MOVE_DRAGON_DARTS:
	case SIM_MOVE_DUAL_WINGBEAT:
	case SIM_MOVE_DOUBLE_IRON_BASH:
	case SIM_MOVE_DOUBLE_HIT:
		return 2u;
	case SIM_MOVE_POPULATION_BOMB: {
		bool full10 = (bdb && SimMonHasAbility(bdb, st, atk, bdb->simAbilities.skillLink, true))
			|| SimMonHasItem(bdb, st, atk, SIM_ITEM_WIDE_LENS);
		if (full10) {
			return 10u;
		}
		if (!rng) {
			return 7u; /* ~6.5 expected hits at 90% per-hit accuracy */
		}
		uint8_t hits = 1u;
		while (hits < 10u && (NextXorshift32(rng) % 10u) != 0u) {
			hits++;
		}
		return hits;
	}
	default:
		break;
	}
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, moveId);
	bool is2to5 = (moveId == SIM_MOVE_BULLET_SEED || moveId == SIM_MOVE_ICICLE_SPEAR
		|| moveId == SIM_MOVE_ROCK_BLAST || moveId == SIM_MOVE_SCALE_SHOT
		|| moveId == SIM_MOVE_WATER_SHURIKEN || moveId == SIM_MOVE_PIN_MISSILE
		|| (mm && (mm->flags & POKE_AI_MFLAG_MULTI_HIT) != 0ULL));
	if (!is2to5) {
		return 1u;
	}
	if (bdb && SimMonHasAbility(bdb, st, atk, bdb->simAbilities.skillLink, true)) {
		return 5u;
	}
	if (SimMonHasItem(bdb, st, atk, SIM_ITEM_LOADED_DICE)) {
		return rng ? (uint8_t) (4u + (NextXorshift32(rng) & 1u)) : 4u;
	}
	if (!rng) {
		return 3u; /* Gen 5+ expected 3.167 hits */
	}
	uint32_t r = NextXorshift32(rng) % 20u;
	if (r < 7u) return 2u;
	if (r < 14u) return 3u;
	if (r < 17u) return 4u;
	return 5u;
}

static bool SimMoveHasSheerForceBoost(uint16_t moveId, const struct PoketopiaAiMoveMeta* mm) {
	if (!mm || mm->category == POKE_AI_CAT_STATUS || mm->power == 0u) {
		return false;
	}
	/* Exclude known zero-secondary / recoil / self-drop / fixed moves. */
	switch (moveId) {
	case SIM_MOVE_EARTHQUAKE:
	case SIM_MOVE_CLOSE_COMBAT:
	case SIM_MOVE_DRACO_METEOR:
	case SIM_MOVE_LEAF_STORM:
	case SIM_MOVE_OVERHEAT:
	case SIM_MOVE_SUPERPOWER:
	case SIM_MOVE_PSYCHO_BOOST:
	case SIM_MOVE_FLEUR_CANNON:
	case SIM_MOVE_MAKE_IT_RAIN:
	case SIM_MOVE_ARMOR_CANNON:
	case SIM_MOVE_V_CREATE:
	case SIM_MOVE_U_TURN:
	case SIM_MOVE_VOLT_SWITCH:
	case SIM_MOVE_FLIP_TURN:
	case SIM_MOVE_KNOCK_OFF:
	case SIM_MOVE_LOW_KICK:
	case SIM_MOVE_GRASS_KNOT:
	case SIM_MOVE_SEISMIC_TOSS:
	case SIM_MOVE_NIGHT_SHADE:
	case SIM_MOVE_RUINATION:
	case SIM_MOVE_SUPER_FANG:
	case SIM_MOVE_NATURES_MADNESS:
	case SIM_MOVE_DOUBLE_EDGE:
	case SIM_MOVE_BRAVE_BIRD:
	case SIM_MOVE_WAVE_CRASH:
	case SIM_MOVE_WOOD_HAMMER:
	case SIM_MOVE_HEAD_SMASH:
	case SIM_MOVE_WILD_CHARGE:
	case SIM_MOVE_LIGHT_OF_RUIN:
	case SIM_MOVE_SUCKER_PUNCH:
	case SIM_MOVE_THUNDERCLAP:
	case SIM_MOVE_FACADE:
	case SIM_MOVE_BLOOD_MOON:
	case SIM_MOVE_TERA_BLAST:
	case SIM_MOVE_TERA_STARSTORM:
	case SIM_MOVE_EXPANDING_FORCE:
	case SIM_MOVE_JUDGMENT:
	case SIM_MOVE_IVY_CUDGEL:
	case SIM_MOVE_SCALE_SHOT:
	case SIM_MOVE_WICKED_BLOW:
	case SIM_MOVE_SURGING_STRIKES:
	case SIM_MOVE_DRAGON_DARTS:
	case SIM_MOVE_DUAL_WINGBEAT:
	case SIM_MOVE_POPULATION_BOMB:
	case SIM_MOVE_BULLET_SEED:
	case SIM_MOVE_ICICLE_SPEAR:
	case SIM_MOVE_ROCK_BLAST:
	case SIM_MOVE_PIN_MISSILE:
	case SIM_MOVE_WATER_SHURIKEN:
	case SIM_MOVE_TRIPLE_AXEL:
		return false;
	default:
		break;
	}
	if ((mm->flags & (POKE_AI_MFLAG_BODY_PRESS | POKE_AI_MFLAG_FOUL_PLAY | POKE_AI_MFLAG_STORED_POWER)) != 0ULL) {
		return false;
	}
	return true;
}

static bool SimActiveFieldHasAbility(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint16_t targetAbId) {
	if (!bdb || !st || targetAbId == 0u) {
		return false;
	}
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	for (uint8_t s = 0u; s < 2u; ++s) {
		for (uint8_t f = 0u; f < maxFlanks; ++f) {
			const struct PoketopiaSimMon* m = SimGetActiveMon(st, s, f);
			if (m && SimMonHasAbility(bdb, st, m, targetAbId, true)) {
				return true;
			}
		}
	}
	return false;
}

static bool SimFieldHasOppPriorityBlocker(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	const struct PoketopiaSimMon* atk) {
	if (!bdb || !st) {
		return false;
	}
	const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
	uint8_t foeSide = (uint8_t) (atkSide ^ 1u);
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	for (uint8_t f = 0u; f < maxFlanks; ++f) {
		const struct PoketopiaSimMon* foe = SimGetActiveMon(st, foeSide, f);
		if (!foe) continue;
		if (SimDefHasAbility(bdb, st, atk, foe, sa->armorTail)
				|| SimDefHasAbility(bdb, st, atk, foe, sa->dazzling)
				|| SimDefHasAbility(bdb, st, atk, foe, sa->queenlyMajesty)) {
			return true;
		}
	}
	return false;
}

static bool SimIsImmuneToStatus1(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	const struct PoketopiaSimMon* def,
	uint32_t statusBit,
	bool isPowder) {
	if (!def || def->fainted || def->status1 != 0u) {
		return true;
	}
	const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;
	if (sa && SimDefHasAbility(bdb, st, atk, def, sa->purifyingSalt)) {
		return true;
	}
	if (isPowder) {
		if (SimMonHasType(def, SIM_T_GRASS)
				|| (SimGetActiveItemFlags(bdb, st, def) & POKE_AI_IFLAG_SAFETY_GOGGLES) != 0u
				|| (bdb && !SimAttackerBreaksMold(bdb, st, atk)
					&& SimMonHasAbilityFlag(bdb, st, def, POKE_AI_AFLAG_POWDER_IMMUNE, true))) {
			return true;
		}
	}
	if (st && st->terrain == POKE_SIM_TERRAIN_MISTY && SimIsGrounded(bdb, st, atk, def)) {
		return true;
	}
	if ((statusBit & POKE_SIM_STATUS1_SLEEP_MASK) != 0u) {
		if (st && st->terrain == POKE_SIM_TERRAIN_ELECTRIC && SimIsGrounded(bdb, st, atk, def)) {
			return true;
		}
	}
	if ((statusBit & POKE_SIM_STATUS1_BURN) != 0u) {
		if (SimMonHasType(def, SIM_T_FIRE)) return true;
		if (sa && (SimDefHasAbility(bdb, st, atk, def, sa->waterVeil)
				|| SimDefHasAbility(bdb, st, atk, def, sa->thermalExchange)
				|| SimDefHasAbility(bdb, st, atk, def, sa->waterBubble))) {
			return true;
		}
	}
	if ((statusBit & (POKE_SIM_STATUS1_POISON | POKE_SIM_STATUS1_TOXIC_POISON)) != 0u) {
		bool corrosion = sa && atk && SimMonHasAbility(bdb, st, atk, sa->corrosion, true);
		if (!corrosion && (SimMonHasType(def, SIM_T_POISON) || SimMonHasType(def, SIM_T_STEEL))) {
			return true;
		}
		if (sa && (SimDefHasAbility(bdb, st, atk, def, sa->immunity)
				|| SimDefHasAbility(bdb, st, atk, def, sa->pastelVeil)
				|| SimDefHasAbility(bdb, st, atk, def, sa->customVenomCloak))) {
			return true;
		}
	}
	if ((statusBit & POKE_SIM_STATUS1_PARALYSIS) != 0u) {
		if (SimMonHasType(def, SIM_T_ELECTRIC)) return true;
		if (sa && SimDefHasAbility(bdb, st, atk, def, sa->limber)) return true;
	}
	return false;
}

/*
 * Consumes or removes a Pokemon's held item and activates Unburden when present.
 *
 * Params:
 *   bdb: Loaded AI battle database (may be NULL).
 *   st: Active battle simulator state (may be NULL).
 *   mon: Battler losing its held item.
 */
static void SimConsumeMonItem(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon) {
	if (!mon || mon->item == 0u) {
		return;
	}
	mon->item = 0u;
	if (bdb && SimMonHasAbility(bdb, st, mon, bdb->simAbilities.unburden, true)) {
		mon->unburdenActive = 1u;
	}
}

static void SimTryLumBerry(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t side,
	struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted || mon->status1 == 0u) {
		return;
	}
	if (SimMonHasItem(bdb, st, mon, SIM_ITEM_LUM_BERRY) && !SimIsUnnerveBlocked(bdb, st, side)) {
		mon->status1 = 0u;
		mon->toxicCounter = 0u;
		SimConsumeMonItem(bdb, st, mon);
	}
}

static void SimTryMentalHerb(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted) {
		return;
	}
	if ((mon->tauntTurns > 0u || mon->encoreTurns > 0u || mon->disableTurns > 0u)
			&& (SimGetActiveItemFlags(bdb, st, mon) & POKE_AI_IFLAG_MENTAL_HERB) != 0u) {
		mon->tauntTurns = 0u;
		mon->encoreTurns = 0u;
		mon->encoredMove = 0u;
		mon->disableTurns = 0u;
		mon->disabledMove = 0u;
		SimConsumeMonItem(bdb, st, mon);
	}
}

static bool SimApplyStatStageChange(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon,
	uint8_t stageIdx,
	int8_t delta,
	bool fromSelf);

static void SimTryTerrainSeed(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted || !st || !SimIsItemActive(bdb, st, mon)) {
		return;
	}
	if (mon->item == SIM_ITEM_ELECTRIC_SEED && st->terrain == POKE_SIM_TERRAIN_ELECTRIC) {
		if (SimApplyStatStageChange(bdb, st, mon, 1u, 1, true)) SimConsumeMonItem(bdb, st, mon);
	} else if (mon->item == SIM_ITEM_GRASSY_SEED && st->terrain == POKE_SIM_TERRAIN_GRASSY) {
		if (SimApplyStatStageChange(bdb, st, mon, 1u, 1, true)) SimConsumeMonItem(bdb, st, mon);
	} else if (mon->item == SIM_ITEM_PSYCHIC_SEED && st->terrain == POKE_SIM_TERRAIN_PSYCHIC) {
		if (SimApplyStatStageChange(bdb, st, mon, 3u, 1, true)) SimConsumeMonItem(bdb, st, mon);
	} else if (mon->item == SIM_ITEM_MISTY_SEED && st->terrain == POKE_SIM_TERRAIN_MISTY) {
		if (SimApplyStatStageChange(bdb, st, mon, 3u, 1, true)) SimConsumeMonItem(bdb, st, mon);
	}
}

/* Consumes Room Service (-1 Spe) when Trick Room is active. */
static void SimTryRoomService(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted || !st || st->trickRoomTurns == 0u) {
		return;
	}
	if (SimMonHasItem(bdb, st, mon, SIM_ITEM_ROOM_SERVICE)) {
		if (SimApplyStatStageChange(bdb, st, mon, 4u, -1, true)) {
			SimConsumeMonItem(bdb, st, mon);
		}
	}
}

static void SimTryParadoxBoost(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon) {
	if (!bdb || !st || !mon || mon->fainted || mon->paradoxBoostStat != 0u) {
		return;
	}
	const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
	bool isProto = SimMonHasAbility(bdb, st, mon, sa->protosynthesis, true);
	bool isQuark = SimMonHasAbility(bdb, st, mon, sa->quarkDrive, true);
	if (!isProto && !isQuark) {
		return;
	}
	uint8_t effWeather = SimEffectiveWeather(bdb, st);
	bool fieldTrigger = (isProto && effWeather == POKE_SIM_WEATHER_SUN
			&& !SimMonHasItem(bdb, st, mon, SIM_ITEM_UTILITY_UMBRELLA))
		|| (isQuark && st->terrain == POKE_SIM_TERRAIN_ELECTRIC);
	bool itemTrigger = !fieldTrigger
		&& (SimGetActiveItemFlags(bdb, st, mon) & POKE_AI_IFLAG_BOOSTER_ENERGY) != 0u;
	if (!fieldTrigger && !itemTrigger) {
		return;
	}
	uint8_t bestIdx = 0u;
	uint32_t bestVal = 0u;
	for (uint8_t k = 0u; k < 5u; ++k) {
		uint32_t v = SimApplyStage(mon->stats[k] ? mon->stats[k] : 1u, mon->statStages[k]);
		if (v > bestVal) {
			bestVal = v;
			bestIdx = k;
		}
	}
	mon->paradoxBoostStat = (uint8_t) (bestIdx + 1u);
	if (itemTrigger) {
		SimConsumeMonItem(bdb, st, mon);
	}
}

static bool SimApplyStatStageChangeInternal(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	struct PoketopiaSimMon* source,
	struct PoketopiaSimMon* mon,
	uint8_t stageIdx,
	int8_t delta,
	bool fromSelf,
	bool allowMirror,
	bool allowDropItem);

/* Copies opposing stat increases to any living active foe holding Mirror Herb. */
static void SimTriggerMirrorHerb(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* boostedMon,
	const int8_t gains[7]) {
	if (!bdb || !st || !boostedMon) {
		return;
	}
	bool anyGain = false;
	for (uint8_t k = 0u; k < 7u; ++k) {
		if (gains[k] > 0) {
			anyGain = true;
			break;
		}
	}
	if (!anyGain) {
		return;
	}
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	uint8_t boostedSide = 2u;
	for (uint8_t s = 0u; s < 2u && boostedSide == 2u; ++s) {
		for (uint8_t f = 0u; f < maxFlanks; ++f) {
			if (SimGetActiveMon(st, s, f) == boostedMon) {
				boostedSide = s;
				break;
			}
		}
	}
	if (boostedSide >= 2u) {
		return;
	}
	uint8_t oppSide = (uint8_t) (boostedSide ^ 1u);
	for (uint8_t f = 0u; f < maxFlanks; ++f) {
		struct PoketopiaSimMon* foe = SimGetActiveMonMut(st, oppSide, f);
		if (!foe || !SimMonHasItem(bdb, st, foe, SIM_ITEM_MIRROR_HERB)) {
			continue;
		}
		SimConsumeMonItem(bdb, st, foe);
		for (uint8_t k = 0u; k < 7u; ++k) {
			if (gains[k] > 0) {
				SimApplyStatStageChangeInternal(bdb, st, NULL, foe, k, gains[k], true, false, true);
			}
		}
	}
}

static void SimTryPostDropItems(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted || !SimIsItemActive(bdb, st, mon)) {
		return;
	}
	if (mon->item == SIM_ITEM_WHITE_HERB) {
		bool anyNeg = false;
		for (uint8_t k = 0u; k < 7u; ++k) {
			if (mon->statStages[k] < 0) {
				mon->statStages[k] = 0;
				anyNeg = true;
			}
		}
		if (anyNeg) {
			SimConsumeMonItem(bdb, st, mon);
		}
	} else if (mon->item == SIM_ITEM_EJECT_PACK) {
		mon->ejectPackPending = 1u;
	}
}

static bool SimApplyStatStageChangeInternal(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	struct PoketopiaSimMon* source,
	struct PoketopiaSimMon* mon,
	uint8_t stageIdx,
	int8_t delta,
	bool fromSelf,
	bool allowMirror,
	bool allowDropItem) {
	if (!mon || stageIdx >= 7u || delta == 0 || mon->fainted) {
		return false;
	}
	const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;
	if (!fromSelf && delta < 0 && sa && SimMonHasAbility(bdb, st, mon, sa->mirrorArmor, true)) {
		if (source && !source->fainted && source != mon) {
			SimApplyStatStageChangeInternal(bdb, st, NULL, source, stageIdx, delta, false, allowMirror, allowDropItem);
		}
		return false;
	}
	int8_t effDelta = delta;
	uint32_t itFlags = SimGetActiveItemFlags(bdb, st, mon);
	if (bdb && (SimMonHasAbilityFlag(bdb, st, mon, POKE_AI_AFLAG_CONTRARY, true)
			|| SimMonHasAbility(bdb, st, mon, sa->contrary, true))) {
		effDelta = (int8_t) (-effDelta);
	}
	if (bdb && (SimMonHasAbilityFlag(bdb, st, mon, POKE_AI_AFLAG_SIMPLE, true)
			|| SimMonHasAbility(bdb, st, mon, sa->simple, true))) {
		effDelta = (int8_t) (effDelta * 2);
	}
	if (!fromSelf && effDelta < 0) {
		/* Iron Will blocks Intimidate ONLY (handled in switch-in), not general stat drops. */
		bool clearBody = false;
		if (bdb) {
			uint16_t slots[2];
			uint8_t n = SimGetActiveAbilitySlots(bdb, st, mon, true, slots);
			for (uint8_t i = 0; i < n; ++i) {
				if (slots[i] == sa->customIronWill) {
					continue;
				}
				if ((SimGetAbilityFlags(bdb, slots[i]) & POKE_AI_AFLAG_CLEAR_BODY_LIKE) != 0ULL) {
					clearBody = true;
					break;
				}
			}
		}
		if (clearBody || (itFlags & POKE_AI_IFLAG_CLEAR_AMULET)) {
			return false;
		}
	}
	int8_t prev = mon->statStages[stageIdx];
	int32_t next = (int32_t) prev + effDelta;
	if (next > 6) next = 6;
	if (next < -6) next = -6;
	if (next == (int32_t) prev) {
		return false;
	}
	mon->statStages[stageIdx] = (int8_t) next;
	if (allowDropItem && effDelta < 0) {
		SimTryPostDropItems(bdb, st, mon);
	}
	if (!fromSelf && effDelta < 0 && sa) {
		if (SimMonHasAbility(bdb, st, mon, sa->defiant, true)) {
			SimApplyStatStageChangeInternal(bdb, st, NULL, mon, 0u, 2, true, allowMirror, allowDropItem);
		}
		if (SimMonHasAbility(bdb, st, mon, sa->competitive, true)) {
			SimApplyStatStageChangeInternal(bdb, st, NULL, mon, 2u, 2, true, allowMirror, allowDropItem);
		}
	}
	if (allowMirror && next > prev) {
		int8_t gains[7] = { 0, 0, 0, 0, 0, 0, 0 };
		gains[stageIdx] = (int8_t) (next - prev);
		SimTriggerMirrorHerb(bdb, st, mon, gains);
	}
	return true;
}

static bool SimApplyStatStageChangeFrom(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	struct PoketopiaSimMon* source,
	struct PoketopiaSimMon* mon,
	uint8_t stageIdx,
	int8_t delta,
	bool fromSelf) {
	return SimApplyStatStageChangeInternal(bdb, st, source, mon, stageIdx, delta, fromSelf, true, true);
}

static bool SimApplyStatStageChange(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon,
	uint8_t stageIdx,
	int8_t delta,
	bool fromSelf) {
	return SimApplyStatStageChangeInternal(bdb, st, NULL, mon, stageIdx, delta, fromSelf, true, true);
}

/*
 * Applies a multi-stat stage bundle (e.g., Shell Smash, Close Combat, Dragon Dance,
 * Geomancy, Extreme Evoboost) atomically for White Herb, Eject Pack, and opposing Mirror Herb.
 *
 * Params:
 *   bdb: Loaded AI battle database.
 *   st: Active simulator state.
 *   mon: Target battler receiving the stat changes.
 *   deltas: Signed deltas for Atk, Def, SpA, SpD, Spe.
 *   fromSelf: True when self-inflicted, false when foe-inflicted.
 */
static void SimApplyMultiStageBundle(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon,
	const int8_t deltas[5],
	bool fromSelf) {
	if (!mon || mon->fainted) {
		return;
	}
	int8_t before[5];
	for (uint8_t k = 0u; k < 5u; ++k) {
		before[k] = mon->statStages[k];
	}
	bool anyDrop = false;
	for (uint8_t k = 0u; k < 5u; ++k) {
		if (deltas[k] != 0) {
			int8_t pre = mon->statStages[k];
			if (SimApplyStatStageChangeInternal(bdb, st, NULL, mon, k, deltas[k], fromSelf, false, false)) {
				if (mon->statStages[k] < pre) anyDrop = true;
			}
		}
	}
	if (anyDrop) {
		SimTryPostDropItems(bdb, st, mon);
	}
	int8_t gains[7] = { 0, 0, 0, 0, 0, 0, 0 };
	for (uint8_t k = 0u; k < 5u; ++k) {
		if (mon->statStages[k] > before[k]) {
			gains[k] = (int8_t) (mon->statStages[k] - before[k]);
		}
	}
	SimTriggerMirrorHerb(bdb, st, mon, gains);
}

static void SimSyncFainted(struct PoketopiaSimMon* mon) {
	if (mon->curHp == 0u) {
		mon->fainted = 1u;
		mon->activeGimmick = POKE_AIB_ROM_GIMMICK_NONE;
		mon->dynamaxTurns = 0u;
		mon->protectedMove = 0u;
		mon->flinched = 0u;
		mon->substituteHp = 0u;
	}
}

static uint16_t SimRefMaxHp(const struct PoketopiaSimMon* mon) {
	return (mon && mon->baseMaxHp != 0u) ? mon->baseMaxHp : (mon ? mon->maxHp : 0u);
}

static bool SimDealDirectDamage(struct PoketopiaSimMon* mon, uint16_t dmg) {
	if (!mon || mon->fainted || dmg == 0u) {
		return false;
	}
	if (dmg >= mon->curHp) {
		mon->curHp = 0u;
		SimSyncFainted(mon);
	} else {
		mon->curHp = (uint16_t) (mon->curHp - dmg);
	}
	return true;
}

static void SimHealHp(struct PoketopiaSimMon* mon, uint16_t amount) {
	if (!mon || mon->fainted || mon->healBlockTurns > 0u || amount == 0u || mon->curHp >= mon->maxHp) {
		return;
	}
	uint32_t next = (uint32_t) mon->curHp + amount;
	mon->curHp = (uint16_t) (next > mon->maxHp ? mon->maxHp : next);
}

/* ---------- Public power conversion helpers ---------- */

uint16_t PoketopiaSimGetZMovePower(uint16_t basePower, bool isOhko) {
	if (isOhko) {
		return 180u;
	}
	if (basePower >= 140u) return 200u;
	if (basePower >= 130u) return 195u;
	if (basePower >= 120u) return 190u;
	if (basePower >= 110u) return 185u;
	if (basePower >= 100u) return 180u;
	if (basePower >= 90u)  return 175u;
	if (basePower >= 80u)  return 160u;
	if (basePower >= 70u)  return 140u;
	if (basePower >= 60u)  return 120u;
	return 100u;
}

uint16_t PoketopiaSimGetMaxMovePower(uint16_t basePower, uint8_t moveType) {
	if (moveType == SIM_T_FIGHTING || moveType == SIM_T_POISON) {
		if (basePower <= 40u)  return 70u;
		if (basePower <= 50u)  return 75u;
		if (basePower <= 60u)  return 80u;
		if (basePower <= 70u)  return 85u;
		if (basePower <= 100u) return 90u;
		if (basePower <= 140u) return 95u;
		return 100u;
	}
	if (basePower <= 40u)  return 90u;
	if (basePower <= 50u)  return 100u;
	if (basePower <= 60u)  return 110u;
	if (basePower <= 70u)  return 120u;
	if (basePower <= 100u) return 130u;
	if (basePower <= 140u) return 140u;
	return 150u;
}

/* ---------- Speed, move typing, priority, STAB, and protection ---------- */

uint16_t PoketopiaSimCalcEffectiveSpeed(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank) {
	const struct PoketopiaSimMon* mon = SimGetActiveMon(st, side, flank);
	if (!mon) {
		return 0u;
	}
	uint32_t spe = SimApplyStage(mon->stats[4] ? mon->stats[4] : 1u, mon->statStages[4]);
	uint32_t itFlags = SimGetActiveItemFlags(bdb, st, mon);
	bool hasUmbrella = SimMonHasItem(bdb, st, mon, SIM_ITEM_UTILITY_UMBRELLA);
	uint8_t effWeather = SimEffectiveWeather(bdb, st);
	bool isDmax = (mon->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX);

	/* Choice Scarf boost is disabled while Dynamaxed per ROM battle_util.c. */
	if (!isDmax && (itFlags & POKE_AI_IFLAG_CHOICE_SCARF)) {
		spe = (spe * 3u) / 2u;
	}
	if (itFlags & POKE_AI_IFLAG_SLOW_ITEM) {
		spe /= 2u;
	}
	if (st->sideTailwind[side] > 0u) {
		spe *= 2u;
	}
	if (mon->paradoxBoostStat == 5u) {
		spe = (spe * 3u) / 2u;
	}
	if (mon->unburdenActive && mon->item == 0u
			&& (!bdb || SimMonHasAbility(bdb, st, mon, bdb->simAbilities.unburden, true))) {
		spe *= 2u;
	}
	if (bdb) {
		const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
		if (effWeather == POKE_SIM_WEATHER_SUN && !hasUmbrella
				&& SimMonHasAbility(bdb, st, mon, sa->chlorophyll, true)) {
			spe *= 2u;
		}
		if (effWeather == POKE_SIM_WEATHER_RAIN && !hasUmbrella
				&& SimMonHasAbility(bdb, st, mon, sa->swiftSwim, true)) {
			spe *= 2u;
		}
		if (effWeather == POKE_SIM_WEATHER_SAND
				&& SimMonHasAbility(bdb, st, mon, sa->sandRush, true)) {
			spe *= 2u;
		}
		if (effWeather == POKE_SIM_WEATHER_SNOW
				&& SimMonHasAbility(bdb, st, mon, sa->slushRush, true)) {
			spe *= 2u;
		}
		if (st->terrain == POKE_SIM_TERRAIN_ELECTRIC
				&& SimMonHasAbility(bdb, st, mon, sa->surgeSurfer, true)) {
			spe *= 2u;
		}
		if (mon->slowStartTurns > 0u
				&& SimMonHasAbility(bdb, st, mon, sa->slowStart, true)) {
			spe /= 2u;
		}
		/* Chrono Step grants 1.5x Speed (half-down) when alive and curHp * 2 <= maxHp. */
		if (SimMonHasAbility(bdb, st, mon, sa->customChronoStep, true)
				&& mon->maxHp > 0u && (uint32_t) mon->curHp * 2u <= (uint32_t) mon->maxHp) {
			spe = SimMulQ12(spe, 6144u);
		}
		if ((mon->status1 & POKE_SIM_STATUS1_PARALYSIS) != 0u) {
			if (SimMonHasAbility(bdb, st, mon, sa->quickFeet, true)) {
				spe = (spe * 3u) / 2u;
			} else {
				spe /= 2u;
			}
		}
	} else if ((mon->status1 & POKE_SIM_STATUS1_PARALYSIS) != 0u) {
		spe /= 2u;
	}

	if (spe == 0u) {
		spe = 1u;
	}
	return (uint16_t) (spe > 0xFFFFu ? 0xFFFFu : spe);
}

static uint8_t SimCalcMoveType(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	uint16_t moveId,
	bool isTera) {
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, moveId);
	uint8_t mvType = mm ? mm->type : SIM_T_NORMAL;
	if (moveId == SIM_MOVE_TERA_BLAST && isTera && atk->teraType != SIM_T_NONE) {
		return atk->teraType;
	}
	if (moveId == SIM_MOVE_TERA_STARSTORM
			&& (atk->species == SIM_SPECIES_TERAPAGOS_STELLAR
				|| (isTera && atk->teraType == SIM_T_STELLAR))) {
		return SIM_T_STELLAR;
	}
	if (moveId == SIM_MOVE_IVY_CUDGEL) {
		uint8_t mt = SimGetOgerponMaskType(atk->item);
		if (mt != SIM_T_NONE) return mt;
		if (atk->species == SIM_SPECIES_OGERPON_WELLSPRING) return SIM_T_WATER;
		if (atk->species == SIM_SPECIES_OGERPON_HEARTHFLAME) return SIM_T_FIRE;
		if (atk->species == SIM_SPECIES_OGERPON_CORNERSTONE) return SIM_T_ROCK;
		return SIM_T_GRASS;
	}
	if (moveId == SIM_MOVE_JUDGMENT) {
		uint8_t pt = SimGetPlateType(atk->item);
		if (pt != SIM_T_NONE) return pt;
	}
	if (bdb && st && atk) {
		const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
		uint16_t atkSlots[2];
		uint8_t atkAbCount = SimGetActiveAbilitySlots(bdb, st, atk, true, atkSlots);
		bool isSound = mm && (mm->flags & POKE_AI_MFLAG_SOUND) != 0ULL;
		for (uint8_t i = 0; i < atkAbCount; ++i) {
			uint16_t abId = atkSlots[i];
			if (mvType == SIM_T_NORMAL && SimIsAteConvertibleNormalMove(moveId)) {
				if (SimIsAbility(abId, sa->pixilate)) return SIM_T_FAIRY;
				if (SimIsAbility(abId, sa->galvanize)) return SIM_T_ELECTRIC;
				if (SimIsAbility(abId, sa->aerilate)) return SIM_T_FLYING;
				if (SimIsAbility(abId, sa->refrigerate)) return SIM_T_ICE;
			}
			if (isSound && SimIsAbility(abId, sa->liquidVoice)) {
				return SIM_T_WATER;
			}
		}
	}
	return mvType;
}

static bool SimIsStellarTypeBoosted(
	const struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t moveType) {
	if (side >= 2u || moveType >= 32u) {
		return false;
	}
	return (st->stellarUsedTypeMask[side] & (1u << moveType)) == 0u;
}

static int8_t SimCalcMovePriority(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	uint16_t moveId,
	bool isDmax) {
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, moveId);
	if (!mm) {
		return 0;
	}
	if (isDmax && mm->category == POKE_AI_CAT_STATUS) {
		return 4; /* MOVE_MAX_GUARD priority +4 */
	}
	int8_t prio = mm->priority;
	/* Dynamax suppresses Prankster, Gale Wings, Triage, and Grassy Glide priority modifiers. */
	if (!isDmax) {
		bool isPrankster = bdb && (SimMonHasAbilityFlag(bdb, st, atk, POKE_AI_AFLAG_PRANKSTER, true)
			|| SimMonHasAbility(bdb, st, atk, bdb->simAbilities.prankster, true));
		if (isPrankster && mm->category == POKE_AI_CAT_STATUS) {
			prio = (int8_t) (prio + 1);
		}
		if (moveId == SIM_MOVE_GRASSY_GLIDE
				&& st->terrain == POKE_SIM_TERRAIN_GRASSY
				&& SimIsGrounded(bdb, st, NULL, atk)) {
			prio = (int8_t) (prio + 1);
		}
		if (bdb && atk->curHp == atk->maxHp && mm->type == SIM_T_FLYING
				&& (SimMonHasAbilityFlag(bdb, st, atk, POKE_AI_AFLAG_GALE_WINGS, true)
					|| SimMonHasAbility(bdb, st, atk, bdb->simAbilities.galeWings, true))) {
			prio = (int8_t) (prio + 1);
		}
		if (bdb && SimIsHealingMove(moveId)
				&& SimMonHasAbility(bdb, st, atk, bdb->simAbilities.triage, true)) {
			prio = (int8_t) (prio + 3);
		}
	}
	return prio;
}

static uint32_t SimCalcStabQ12(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	const struct PoketopiaSimMon* atk,
	uint8_t moveType,
	bool isTera) {
	bool isBase = SimMonHasBaseType(atk, moveType);
	bool isAdapt = bdb && SimMonHasAbility(bdb, st, atk, bdb->simAbilities.adaptability, true);
	if (isTera && atk->teraType != SIM_T_NONE) {
		if (atk->teraType == SIM_T_STELLAR) {
			bool boosted = SimIsStellarTypeBoosted(st, atkSide, moveType);
			if (isBase) {
				return boosted ? 8192u : 6144u; /* 2.0x / 1.5x */
			}
			return boosted ? 4915u : 4096u; /* 1.2x / 1.0x */
		}
		bool isTeraMatch = (moveType == atk->teraType);
		if (isBase && isTeraMatch) {
			return isAdapt ? 9216u : 8192u; /* 2.25x / 2.0x */
		}
		if (isTeraMatch) {
			return isAdapt ? 8192u : 6144u; /* 2.0x / 1.5x */
		}
		if (isBase) {
			return 6144u; /* Adaptability does not apply to non-Tera base type. */
		}
		return 4096u;
	}
	if (isBase) {
		return isAdapt ? 8192u : 6144u; /* 2.0x / 1.5x */
	}
	return 4096u;
}

static uint16_t SimCalcProtectScale256(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	const struct PoketopiaSimMon* def,
	uint16_t moveId,
	const struct PoketopiaAiMoveMeta* mm,
	int8_t effPriority,
	bool isZMove,
	bool isMaxMove) {
	uint16_t prot = def->protectedMove;
	if (prot == 0u) {
		return 256u;
	}
	if (isMaxMove) {
		uint8_t mvType = SimCalcMoveType(bdb, st, atk, moveId, false);
		enum SimGmaxKind gmax = SimResolveGmaxKind(atk, mvType);
		if (gmax == SIM_GMAX_ONE_BLOW || gmax == SIM_GMAX_RAPID_FLOW) {
			return 256u; /* G-Max One Blow / Rapid Flow bypass Protect AND Max Guard at full damage. */
		}
	}
	if (prot == SIM_MOVE_MAX_GUARD) {
		return 0u; /* Max Guard fully blocks Z-Moves, Max Moves, Unseen Fist, and Piercing Drill. */
	}
	if (prot == SIM_MOVE_WIDE_GUARD) {
		bool isSpread = mm && (mm->targetKind == POKE_AI_MTARGET_ALL_FOES
			|| mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY
			|| (mm->flags & POKE_AI_MFLAG_SPREAD_ATK) != 0ULL);
		return (isSpread && !isZMove && !isMaxMove) ? 0u : 256u;
	}
	if (prot == SIM_MOVE_QUICK_GUARD) {
		return (effPriority > 0) ? 0u : 256u;
	}
	if (SimIsSingleProtectMove(bdb, st, prot)) {
		if (isZMove || isMaxMove) {
			return 64u; /* Exact 0.25x bleed through single-target Protect. */
		}
		bool hasUnseenOrDrill = bdb && (
			SimMonHasAbilityFlag(bdb, st, atk, POKE_AI_AFLAG_UNSEEN_FIST, true)
			|| SimMonHasAbility(bdb, st, atk, bdb->simAbilities.unseenFist, true)
			|| SimMonHasAbility(bdb, st, atk, bdb->simAbilities.piercingDrill, true));
		/* Champions rule: both Unseen Fist and Piercing Drill require contact moves (ROM battle_util.c:6785). */
		if (hasUnseenOrDrill && mm && (mm->flags & POKE_AI_MFLAG_CONTACT) != 0ULL) {
			return 64u; /* Champions rule: 0.25x bleed through single Protect. */
		}
		(void) moveId;
		return 0u;
	}
	return 256u;
}

/* Internal accuracy computation matching ROM GetTotalAccuracyInternal(). */
static uint16_t SimCalcAccuracyInternal(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t defSide,
	uint8_t defFlank,
	uint16_t moveId,
	bool defAlreadyActed) {
	const struct PoketopiaSimMon* atk = SimGetActiveMon(st, atkSide, atkFlank);
	const struct PoketopiaSimMon* def = SimGetActiveMon(st, defSide, defFlank);
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, moveId);
	if (!atk || !def || !mm || mm->accuracy == 0u) {
		return 0u;
	}
	if (bdb && (SimMonHasAbility(bdb, st, atk, bdb->simAbilities.noGuard, true)
			|| SimMonHasAbility(bdb, st, def, bdb->simAbilities.noGuard, true))) {
		return 0u; /* No Guard guarantees hit regardless of accuracy/evasion. */
	}
	uint32_t acc = mm->accuracy;
	uint32_t vsMult = (st->balanceModeMask & POKE_AI_BALANCE_MASK_ABILITIES) ? 120u : 110u;
	bool isPhys = (mm->category == POKE_AI_CAT_PHYSICAL);
	uint8_t effWeather = SimEffectiveWeather(bdb, st);

	if (bdb) {
		const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
		uint16_t atkSlots[2];
		uint8_t an = SimGetActiveAbilitySlots(bdb, st, atk, true, atkSlots);
		for (uint8_t i = 0; i < an; ++i) {
			uint16_t abId = atkSlots[i];
			if (SimIsAbility(abId, sa->compoundEyes)) acc = (acc * 130u) / 100u;
			else if (SimIsAbility(abId, sa->victoryStar)) acc = (acc * vsMult) / 100u;
			else if (SimIsAbility(abId, sa->hustle) && isPhys) acc = (acc * 80u) / 100u;
			else if (SimIsAbility(abId, sa->customArcaneLens)) acc = (acc * 120u) / 100u;
		}
		if (effWeather == POKE_SIM_WEATHER_SAND && SimDefHasAbility(bdb, st, atk, def, sa->sandVeil)) {
			acc = (acc * 80u) / 100u;
		}
		if (effWeather == POKE_SIM_WEATHER_SNOW && SimDefHasAbility(bdb, st, atk, def, sa->snowCloak)) {
			acc = (acc * 80u) / 100u;
		}
		if (st->format == POKE_AI_FORMAT_DOUBLES) {
			const struct PoketopiaSimMon* ally = SimGetActiveMon(st, atkSide, (uint8_t) (atkFlank ^ 1u));
			if (ally) {
				uint16_t allySlots[2];
				uint8_t aln = SimGetActiveAbilitySlots(bdb, st, ally, true, allySlots);
				for (uint8_t i = 0; i < aln; ++i) {
					if (SimIsAbility(allySlots[i], sa->victoryStar)) {
						acc = (acc * vsMult) / 100u;
					}
				}
			}
		}
	}

	if (SimMonHasItem(bdb, st, atk, SIM_ITEM_WIDE_LENS)) {
		uint16_t p = SimGetBalanceItemParam(bdb, st, SIM_ITEM_WIDE_LENS);
		acc = (acc * (100u + (p ? p : 10u))) / 100u;
	} else if (defAlreadyActed && SimMonHasItem(bdb, st, atk, SIM_ITEM_ZOOM_LENS)) {
		uint16_t p = SimGetBalanceItemParam(bdb, st, SIM_ITEM_ZOOM_LENS);
		acc = (acc * (100u + (p ? p : 20u))) / 100u;
	}

	if (acc > 100u) acc = 100u;
	if (acc == 0u) acc = 1u;
	return (uint16_t) acc;
}

uint16_t PoketopiaSimCalcAccuracy(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t defSide,
	uint8_t defFlank,
	uint16_t moveId) {
	return SimCalcAccuracyInternal(bdb, st, atkSide, atkFlank, defSide, defFlank, moveId, false);
}

static uint8_t SimCountLivingTargets(
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t targetKind) {
	uint8_t count = 0u;
	if (st->format != POKE_AI_FORMAT_DOUBLES) {
		return 1u;
	}
	if (targetKind == POKE_AI_MTARGET_ALL_FOES) {
		uint8_t foeSide = (uint8_t) (atkSide ^ 1u);
		for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
			if (SimGetActiveMon(st, foeSide, f)) {
				count++;
			}
		}
	} else if (targetKind == POKE_AI_MTARGET_FOES_AND_ALLY) {
		for (uint8_t s = 0; s < 2u; ++s) {
			for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
				if (s == atkSide && f == atkFlank) {
					continue;
				}
				if (SimGetActiveMon(st, s, f)) {
					count++;
				}
			}
		}
	} else {
		return 1u;
	}
	return count;
}

static uint16_t SimComputeRollDamage(
	uint32_t baseDmg,
	uint32_t rollPct,
	uint32_t spreadQ12,
	uint32_t weatherQ12,
	bool isCrit,
	uint32_t stabQ12,
	uint8_t typeEffX4,
	bool applyBurn,
	uint32_t screenQ12,
	uint32_t terrainQ12,
	uint32_t miscQ12,
	uint16_t protectScale256) {
	uint32_t d = baseDmg;
	if (spreadQ12 != 4096u) {
		d = SimMulQ12(d, spreadQ12);
	}
	if (weatherQ12 != 4096u) {
		d = SimMulQ12(d, weatherQ12);
	}
	if (isCrit) {
		d = (d * 3u) / 2u;
	}
	d = (d * rollPct) / 100u;
	if (stabQ12 != 4096u) {
		d = SimMulQ12(d, stabQ12);
	}
	d = (d * (uint32_t) typeEffX4) / 4u;
	if (applyBurn) {
		d /= 2u;
	}
	if (!isCrit && screenQ12 != 4096u) {
		d = SimMulQ12(d, screenQ12);
	}
	if (terrainQ12 != 4096u) {
		d = SimMulQ12(d, terrainQ12);
	}
	if (miscQ12 != 4096u) {
		d = SimMulQ12(d, miscQ12);
	}
	if (protectScale256 != 256u) {
		d = (d * (uint32_t) protectScale256) / 256u;
	}
	if (typeEffX4 > 0u && protectScale256 > 0u && d == 0u) {
		d = 1u;
	}
	return (uint16_t) (d > 0xFFFFu ? 0xFFFFu : d);
}

/* Applies Scrappy/Mind's Eye bypass, dual-ability type immunities (Tempest Veil, Venom Cloak, Levitate, absorbs, Soundproof, Wind Rider, Telepathy), Wonder Guard, and airborne Ground immunity. */
static uint8_t SimApplyTypeImmunitiesX4(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t defSide,
	const struct PoketopiaSimMon* atk,
	const struct PoketopiaSimMon* def,
	uint16_t moveId,
	const struct PoketopiaAiMoveMeta* mm,
	uint8_t moveType,
	bool ringTarget,
	bool forceMoldBreak,
	uint8_t effX4) {
	const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;
	if (def && def->commanderBoosted == 2u) {
		return 0u; /* Tatsugiri inside Dondozo's mouth is completely untargetable. */
	}
	/* Scrappy / Mind's Eye bypass Ghost immunity for Normal/Fighting attacks. */
	if (effX4 == 0u && sa && (moveType == SIM_T_NORMAL || moveType == SIM_T_FIGHTING)
			&& (SimMonHasAbility(bdb, st, atk, sa->scrappy, true)
				|| SimMonHasAbility(bdb, st, atk, sa->mindsEye, true))
			&& SimMonHasType(def, SIM_T_GHOST)) {
		uint8_t otherType = (def->type1 == SIM_T_GHOST) ? def->type2 : def->type1;
		effX4 = (otherType == SIM_T_GHOST) ? 4u : PoketopiaAiTypeEffX4(moveType, otherType, otherType);
	}
	/* Dual-ability type immunities (Tempest Veil, Venom Cloak, Levitate, absorbs), honoring Mold Breaker & Ability Shield. */
	if (effX4 > 0u && bdb) {
		uint16_t defSlots[2];
		uint8_t dn = SimGetActiveAbilitySlots(bdb, st, def, true, defSlots);
		bool breaksMold = !SimMonHasAbilityShield(st, def)
			&& (forceMoldBreak || SimAttackerBreaksMold(bdb, st, atk));
		bool isSound = mm && (mm->flags & POKE_AI_MFLAG_SOUND) != 0ULL;
		bool isWind = SimIsWindMove(moveId);
		for (uint8_t i = 0; i < dn; ++i) {
			uint16_t dab = defSlots[i];
			if (breaksMold && SimIsMoldBreakable(bdb, dab)) {
				continue;
			}
			if (sa && isSound && SimIsAbility(dab, sa->soundproof)) {
				effX4 = 0u;
				break;
			}
			if (sa && isWind && SimIsAbility(dab, sa->windRider)) {
				effX4 = 0u;
				break;
			}
			if (sa && atkSide == defSide && SimIsAbility(dab, sa->telepathy)) {
				effX4 = 0u;
				break;
			}
			uint8_t immType = SimGetAbilityImmuneType(bdb, dab);
			/* Only airborne abilities (Levitate, Tempest Veil) lose Ground immunity under Gravity/Iron Ball;
			 * Earth Eater stays immune even when grounded. */
			bool isAirborneAb = sa && (dab == sa->levitate || dab == sa->customTempestVeil);
			if (immType != 0u && immType == moveType
					&& !(moveType == SIM_T_GROUND && isAirborneAb
						&& (st->gravityTurns > 0u || SimMonHasItem(bdb, st, def, SIM_ITEM_IRON_BALL)))) {
				effX4 = 0u;
				break;
			}
			if (sa && SimIsAbility(dab, sa->wonderGuard) && effX4 <= 4u) {
				effX4 = 0u;
				break;
			}
		}
		if (effX4 > 0u && moveType == SIM_T_GROUND && !SimIsGrounded(bdb, st, forceMoldBreak ? NULL : atk, def)) {
			/* Ring Target strips Flying's Ground immunity when not ungrounded by ability/Air Balloon. */
			if (!(ringTarget && !SimIsUngroundedByAbOrItem(bdb, st, forceMoldBreak ? NULL : atk, def))) {
				effX4 = 0u;
			}
		}
	}
	return effX4;
}

/* ---------- Z-Crystal matching, exclusive Z-Moves, and Status Z-Move effects ---------- */

enum SimExclusiveZKind {
	SIM_EXZ_NONE = 0,
	SIM_EXZ_CATASTROPIKA,
	SIM_EXZ_10M_VOLT,
	SIM_EXZ_STOKED_SPARKSURFER,
	SIM_EXZ_EXTREME_EVOBOOST,
	SIM_EXZ_PULVERIZING_PANCAKE,
	SIM_EXZ_GENESIS_SUPERNOVA,
	SIM_EXZ_SINISTER_ARROW_RAID,
	SIM_EXZ_MALICIOUS_MOONSAULT,
	SIM_EXZ_OCEANIC_OPERETTA,
	SIM_EXZ_SPLINTERED_STORMSHARDS,
	SIM_EXZ_LETS_SNUGGLE_FOREVER,
	SIM_EXZ_CLANGOROUS_SOULBLAZE,
	SIM_EXZ_GUARDIAN_OF_ALOLA,
	SIM_EXZ_SEARING_SUNRAZE_SMASH,
	SIM_EXZ_MENACING_MOONRAZE_MAELSTROM,
	SIM_EXZ_SOUL_STEALING_7_STAR_STRIKE,
	SIM_EXZ_LIGHT_THAT_BURNS_THE_SKY,
};

enum SimStatusZEffect {
	SIM_ZSTAT_NONE = 0,
	SIM_ZSTAT_ATK_UP_1,
	SIM_ZSTAT_DEF_UP_1,
	SIM_ZSTAT_SPA_UP_1,
	SIM_ZSTAT_SPD_UP_1,
	SIM_ZSTAT_SPE_UP_1,
	SIM_ZSTAT_ACC_UP_1,
	SIM_ZSTAT_SPE_UP_2,
	SIM_ZSTAT_ATK_UP_3,
	SIM_ZSTAT_ALL_STATS_UP_1,
	SIM_ZSTAT_BOOST_CRITS,
	SIM_ZSTAT_FOLLOW_ME,
	SIM_ZSTAT_RECOVER_HP,
	SIM_ZSTAT_RESTORE_REPLACEMENT_HP,
	SIM_ZSTAT_CURSE,
	SIM_ZSTAT_RESET_STATS,
};

/* Maps the 18 type Z-Crystals to their corresponding SIM_T_* type ID. */
static uint8_t SimGetTypeZCrystalType(uint16_t itemId) {
	switch (itemId) {
	case SIM_ITEM_NORMALIUM_Z:  return SIM_T_NORMAL;
	case SIM_ITEM_FIRIUM_Z:     return SIM_T_FIRE;
	case SIM_ITEM_WATERIUM_Z:   return SIM_T_WATER;
	case SIM_ITEM_ELECTRIUM_Z:  return SIM_T_ELECTRIC;
	case SIM_ITEM_GRASSIUM_Z:   return SIM_T_GRASS;
	case SIM_ITEM_ICIUM_Z:      return SIM_T_ICE;
	case SIM_ITEM_FIGHTINIUM_Z: return SIM_T_FIGHTING;
	case SIM_ITEM_POISONIUM_Z:  return SIM_T_POISON;
	case SIM_ITEM_GROUNDIUM_Z:  return SIM_T_GROUND;
	case SIM_ITEM_FLYINIUM_Z:   return SIM_T_FLYING;
	case SIM_ITEM_PSYCHIUM_Z:   return SIM_T_PSYCHIC;
	case SIM_ITEM_BUGINIUM_Z:   return SIM_T_BUG;
	case SIM_ITEM_ROCKIUM_Z:    return SIM_T_ROCK;
	case SIM_ITEM_GHOSTIUM_Z:   return SIM_T_GHOST;
	case SIM_ITEM_DRAGONIUM_Z:  return SIM_T_DRAGON;
	case SIM_ITEM_DARKINIUM_Z:  return SIM_T_DARK;
	case SIM_ITEM_STEELIUM_Z:   return SIM_T_STEEL;
	case SIM_ITEM_FAIRIUM_Z:    return SIM_T_FAIRY;
	default:                    return SIM_T_NONE;
	}
}

/*
 * Matches one of the 17 species-exclusive Z-Crystals against (species, item, move).
 * Exact power and species tables match ROM src/battle_z_move.c & moves_info.h.
 */
static enum SimExclusiveZKind SimMatchExclusiveZMove(
	uint16_t species,
	uint16_t itemId,
	uint16_t moveId,
	uint16_t* outPower,
	bool* outIsStatus) {
	if (outPower) *outPower = 0u;
	if (outIsStatus) *outIsStatus = false;

	switch (itemId) {
	case SIM_ITEM_PIKANIUM_Z:
		if (species == SIM_SPECIES_PIKACHU && moveId == SIM_MOVE_VOLT_TACKLE) {
			if (outPower) *outPower = 210u;
			return SIM_EXZ_CATASTROPIKA;
		}
		break;
	case SIM_ITEM_PIKASHUNIUM_Z:
		if (species >= SIM_SPECIES_PIKACHU_ORIGINAL && species <= SIM_SPECIES_PIKACHU_WORLD
				&& moveId == SIM_MOVE_THUNDERBOLT) {
			if (outPower) *outPower = 195u;
			return SIM_EXZ_10M_VOLT;
		}
		break;
	case SIM_ITEM_ALORAICHIUM_Z:
		if (species == SIM_SPECIES_RAICHU_ALOLA && moveId == SIM_MOVE_THUNDERBOLT) {
			if (outPower) *outPower = 175u;
			return SIM_EXZ_STOKED_SPARKSURFER;
		}
		break;
	case SIM_ITEM_EEVIUM_Z:
		if (species == SIM_SPECIES_EEVEE && moveId == SIM_MOVE_LAST_RESORT) {
			if (outIsStatus) *outIsStatus = true;
			return SIM_EXZ_EXTREME_EVOBOOST;
		}
		break;
	case SIM_ITEM_SNORLIUM_Z:
		if (species == SIM_SPECIES_SNORLAX && moveId == SIM_MOVE_GIGA_IMPACT) {
			if (outPower) *outPower = 210u;
			return SIM_EXZ_PULVERIZING_PANCAKE;
		}
		break;
	case SIM_ITEM_MEWNIUM_Z:
		if (species == SIM_SPECIES_MEW && moveId == SIM_MOVE_PSYCHIC) {
			if (outPower) *outPower = 185u;
			return SIM_EXZ_GENESIS_SUPERNOVA;
		}
		break;
	case SIM_ITEM_DECIDIUM_Z:
		if (species == SIM_SPECIES_DECIDUEYE && moveId == SIM_MOVE_SPIRIT_SHACKLE) {
			if (outPower) *outPower = 180u;
			return SIM_EXZ_SINISTER_ARROW_RAID;
		}
		break;
	case SIM_ITEM_INCINIUM_Z:
		if (species == SIM_SPECIES_INCINEROAR && moveId == SIM_MOVE_DARKEST_LARIAT) {
			if (outPower) *outPower = 180u;
			return SIM_EXZ_MALICIOUS_MOONSAULT;
		}
		break;
	case SIM_ITEM_PRIMARIUM_Z:
		if (species == SIM_SPECIES_PRIMARINA && moveId == SIM_MOVE_SPARKLING_ARIA) {
			if (outPower) *outPower = 195u;
			return SIM_EXZ_OCEANIC_OPERETTA;
		}
		break;
	case SIM_ITEM_LYCANIUM_Z:
		if ((species == SIM_SPECIES_LYCANROC_MIDDAY || species == SIM_SPECIES_LYCANROC_MIDNIGHT
				|| species == SIM_SPECIES_LYCANROC_DUSK) && moveId == SIM_MOVE_STONE_EDGE) {
			if (outPower) *outPower = 190u;
			return SIM_EXZ_SPLINTERED_STORMSHARDS;
		}
		break;
	case SIM_ITEM_MIMIKIUM_Z:
		if ((species == SIM_SPECIES_MIMIKYU_DISGUISED || species == SIM_SPECIES_MIMIKYU_BUSTED)
				&& moveId == SIM_MOVE_PLAY_ROUGH) {
			if (outPower) *outPower = 190u;
			return SIM_EXZ_LETS_SNUGGLE_FOREVER;
		}
		break;
	case SIM_ITEM_KOMMONIUM_Z:
		if (species == SIM_SPECIES_KOMMO_O && moveId == SIM_MOVE_CLANGING_SCALES) {
			if (outPower) *outPower = 185u;
			return SIM_EXZ_CLANGOROUS_SOULBLAZE;
		}
		break;
	case SIM_ITEM_TAPUNIUM_Z:
		if ((species == SIM_SPECIES_TAPU_KOKO || species == SIM_SPECIES_TAPU_LELE
				|| species == SIM_SPECIES_TAPU_BULU || species == SIM_SPECIES_TAPU_FINI)
				&& moveId == SIM_MOVE_NATURES_MADNESS) {
			if (outPower) *outPower = 1u;
			return SIM_EXZ_GUARDIAN_OF_ALOLA;
		}
		break;
	case SIM_ITEM_SOLGANIUM_Z:
		if ((species == SIM_SPECIES_SOLGALEO || species == SIM_SPECIES_NECROZMA_DUSK_MANE)
				&& moveId == SIM_MOVE_SUNSTEEL_STRIKE) {
			if (outPower) *outPower = 200u;
			return SIM_EXZ_SEARING_SUNRAZE_SMASH;
		}
		break;
	case SIM_ITEM_LUNALIUM_Z:
		if ((species == SIM_SPECIES_LUNALA || species == SIM_SPECIES_NECROZMA_DAWN_WINGS)
				&& moveId == SIM_MOVE_MOONGEIST_BEAM) {
			if (outPower) *outPower = 200u;
			return SIM_EXZ_MENACING_MOONRAZE_MAELSTROM;
		}
		break;
	case SIM_ITEM_MARSHADIUM_Z:
		if (species == SIM_SPECIES_MARSHADOW && moveId == SIM_MOVE_SPECTRAL_THIEF) {
			if (outPower) *outPower = 195u;
			return SIM_EXZ_SOUL_STEALING_7_STAR_STRIKE;
		}
		break;
	case SIM_ITEM_ULTRANECROZIUM_Z:
		if (species == SIM_SPECIES_NECROZMA_ULTRA && moveId == SIM_MOVE_PHOTON_GEYSER) {
			if (outPower) *outPower = 200u;
			return SIM_EXZ_LIGHT_THAT_BURNS_THE_SKY;
		}
		break;
	default:
		break;
	}
	return SIM_EXZ_NONE;
}

/* Maps competitive Status Z-Move base moves to their exact ROM moves_info.h Z-Effect. */
static enum SimStatusZEffect SimGetStatusZEffect(uint16_t moveId) {
	switch (moveId) {
	case SIM_MOVE_SPLASH:
		return SIM_ZSTAT_ATK_UP_3;
	case SIM_MOVE_CONVERSION:
	case SIM_MOVE_CELEBRATE:
	case SIM_MOVE_HAPPY_HOUR:
	case SIM_MOVE_PURIFY:
	case SIM_MOVE_FORESTS_CURSE:
	case SIM_MOVE_TRICK_OR_TREAT:
	case SIM_MOVE_HOLD_HANDS:
		return SIM_ZSTAT_ALL_STATS_UP_1;
	case SIM_MOVE_BELLY_DRUM:
	case SIM_MOVE_STOCKPILE:
		return SIM_ZSTAT_RECOVER_HP;
	case SIM_MOVE_MEMENTO:
	case SIM_MOVE_PARTING_SHOT:
		return SIM_ZSTAT_RESTORE_REPLACEMENT_HP;
	case SIM_MOVE_ME_FIRST:
		return SIM_ZSTAT_SPE_UP_2;
	case SIM_MOVE_RAIN_DANCE:
	case SIM_MOVE_SUNNY_DAY:
	case SIM_MOVE_SANDSTORM:
	case SIM_MOVE_HAIL:
	case SIM_MOVE_SNOWSCAPE:
	case SIM_MOVE_AURORA_VEIL:
	case SIM_MOVE_HYPNOSIS:
	case SIM_MOVE_AFTER_YOU:
	case SIM_MOVE_QUASH:
	case SIM_MOVE_ELECTRIC_TERRAIN:
	case SIM_MOVE_SING:
	case SIM_MOVE_YAWN:
	case SIM_MOVE_HAZE:
		return SIM_ZSTAT_SPE_UP_1;
	case SIM_MOVE_PSYCHIC_TERRAIN:
	case SIM_MOVE_GRAVITY:
		return SIM_ZSTAT_SPA_UP_1;
	case SIM_MOVE_GRASSY_TERRAIN:
	case SIM_MOVE_REFLECT:
	case SIM_MOVE_TORMENT:
	case SIM_MOVE_STEALTH_ROCK:
	case SIM_MOVE_SPIKES:
	case SIM_MOVE_TOXIC_SPIKES:
	case SIM_MOVE_TOXIC:
		return SIM_ZSTAT_DEF_UP_1;
	case SIM_MOVE_MISTY_TERRAIN:
	case SIM_MOVE_LIGHT_SCREEN:
	case SIM_MOVE_THUNDER_WAVE:
	case SIM_MOVE_WISH:
		return SIM_ZSTAT_SPD_UP_1;
	case SIM_MOVE_TAILWIND:
		return SIM_ZSTAT_BOOST_CRITS;
	case SIM_MOVE_DESTINY_BOND:
		return SIM_ZSTAT_FOLLOW_ME;
	case SIM_MOVE_TRICK_ROOM:
	case SIM_MOVE_COPYCAT:
		return SIM_ZSTAT_ACC_UP_1;
	case SIM_MOVE_CURSE:
		return SIM_ZSTAT_CURSE;
	case SIM_MOVE_PROTECT:
	case SIM_MOVE_SWORDS_DANCE:
	case SIM_MOVE_NASTY_PLOT:
	case SIM_MOVE_QUIVER_DANCE:
	case SIM_MOVE_TAIL_GLOW:
	case SIM_MOVE_FOLLOW_ME:
	case SIM_MOVE_RAGE_POWDER:
	case SIM_MOVE_SHELL_SMASH:
	case SIM_MOVE_DRAGON_DANCE:
	case SIM_MOVE_CALM_MIND:
	case SIM_MOVE_BULK_UP:
	case SIM_MOVE_BATON_PASS:
	case SIM_MOVE_RECOVER:
	case SIM_MOVE_ROOST:
	case SIM_MOVE_SUBSTITUTE:
		return SIM_ZSTAT_RESET_STATS;
	case SIM_MOVE_WORK_UP:
	case SIM_MOVE_TAUNT:
	case SIM_MOVE_WILL_O_WISP:
		return SIM_ZSTAT_ATK_UP_1;
	default:
		return SIM_ZSTAT_NONE;
	}
}

/*
 * Checks whether mon's held Z-Crystal legally upgrades moveId (exclusive or type-matched).
 *
 * Params:
 *   mon: Acting battler holding a Z-Crystal.
 *   moveId: Base move ID being upgraded.
 *   moveType: Effective type of moveId.
 *   outExZ: Optional output for matched exclusive Z-Move kind (SIM_EXZ_NONE for type Z).
 *   outExPower: Optional output for exclusive Z-Move base power.
 *   outIsExStatus: Optional output true only for Extreme Evoboost.
 * Returns:
 *   True when the crystal matches moveId (either exclusive or type-based).
 */
static bool SimItemMatchesZMove(
	const struct PoketopiaSimMon* mon,
	uint16_t moveId,
	uint8_t moveType,
	enum SimExclusiveZKind* outExZ,
	uint16_t* outExPower,
	bool* outIsExStatus) {
	if (outExZ) *outExZ = SIM_EXZ_NONE;
	if (outExPower) *outExPower = 0u;
	if (outIsExStatus) *outIsExStatus = false;
	if (!mon || mon->item == 0u || moveId == 0u) {
		return false;
	}
	uint16_t exPow = 0u;
	bool exStatus = false;
	enum SimExclusiveZKind ex = SimMatchExclusiveZMove(mon->species, mon->item, moveId, &exPow, &exStatus);
	if (ex != SIM_EXZ_NONE) {
		if (outExZ) *outExZ = ex;
		if (outExPower) *outExPower = exPow;
		if (outIsExStatus) *outIsExStatus = exStatus;
		return true;
	}
	uint8_t crystalType = SimGetTypeZCrystalType(mon->item);
	return crystalType != SIM_T_NONE && crystalType == moveType;
}

/* Applies the pre-move Z-Power bonus effect for a Status Z-Move. */
static void SimApplyStatusZEffect(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t atkSide,
	struct PoketopiaSimMon* atk,
	uint16_t moveId) {
	if (!st || !atk || atk->fainted) {
		return;
	}
	enum SimStatusZEffect ze = SimGetStatusZEffect(moveId);
	switch (ze) {
	case SIM_ZSTAT_ATK_UP_1:
		SimApplyStatStageChange(bdb, st, atk, 0u, 1, true);
		break;
	case SIM_ZSTAT_DEF_UP_1:
		SimApplyStatStageChange(bdb, st, atk, 1u, 1, true);
		break;
	case SIM_ZSTAT_SPA_UP_1:
		SimApplyStatStageChange(bdb, st, atk, 2u, 1, true);
		break;
	case SIM_ZSTAT_SPD_UP_1:
		SimApplyStatStageChange(bdb, st, atk, 3u, 1, true);
		break;
	case SIM_ZSTAT_SPE_UP_1:
		SimApplyStatStageChange(bdb, st, atk, 4u, 1, true);
		break;
	case SIM_ZSTAT_ACC_UP_1:
		SimApplyStatStageChange(bdb, st, atk, 5u, 1, true);
		break;
	case SIM_ZSTAT_SPE_UP_2:
		SimApplyStatStageChange(bdb, st, atk, 4u, 2, true);
		break;
	case SIM_ZSTAT_ATK_UP_3:
		SimApplyStatStageChange(bdb, st, atk, 0u, 3, true);
		break;
	case SIM_ZSTAT_ALL_STATS_UP_1: {
		static const int8_t kAll1[5] = { 1, 1, 1, 1, 1 };
		SimApplyMultiStageBundle(bdb, st, atk, kAll1, true);
		break;
	}
	case SIM_ZSTAT_BOOST_CRITS:
		if (atk->bonusCritStages < 3u) {
			uint8_t next = (uint8_t) (atk->bonusCritStages + 2u);
			atk->bonusCritStages = (next > 3u) ? 3u : next;
		}
		break;
	case SIM_ZSTAT_FOLLOW_ME:
		atk->redirectKind = 1u;
		break;
	case SIM_ZSTAT_RECOVER_HP:
		if (atk->healBlockTurns == 0u) {
			atk->curHp = atk->maxHp;
		}
		break;
	case SIM_ZSTAT_RESTORE_REPLACEMENT_HP:
		st->sideZReplacementHeal[atkSide] |= 1u;
		break;
	case SIM_ZSTAT_CURSE:
		if (SimMonHasType(atk, SIM_T_GHOST)) {
			if (atk->healBlockTurns == 0u) atk->curHp = atk->maxHp;
		} else {
			SimApplyStatStageChange(bdb, st, atk, 0u, 1, true);
		}
		break;
	case SIM_ZSTAT_RESET_STATS:
		for (uint8_t k = 0u; k < 7u; ++k) {
			if (atk->statStages[k] < 0) atk->statStages[k] = 0;
		}
		break;
	case SIM_ZSTAT_NONE:
	default:
		break;
	}
}

static void SimCalcDamageCore(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t defSide,
	uint8_t defFlank,
	uint16_t moveId,
	uint8_t gimmickReq,
	bool forceCrit,
	uint32_t sampleRollPct,
	uint8_t spreadTargetCountOverride,
	uint16_t* outRolledDmg,
	struct PoketopiaSimDamageResult* out) {
	memset(out, 0, sizeof(*out));
	if (outRolledDmg) {
		*outRolledDmg = 0u;
	}
	const struct PoketopiaSimMon* atk = SimGetActiveMon(st, atkSide, atkFlank);
	const struct PoketopiaSimMon* def = SimGetActiveMon(st, defSide, defFlank);
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, moveId);
	if (!atk || !def || !mm || mm->category == POKE_AI_CAT_STATUS || mm->category == POKE_AI_CAT_NONE) {
		return;
	}

	bool isDmax = (atk->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX)
		|| (gimmickReq == POKE_AIB_ROM_GIMMICK_DYNAMAX);
	bool isZMove = (gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE);
	bool isTera = (atk->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA)
		|| (gimmickReq == POKE_AIB_ROM_GIMMICK_TERA);
	bool defIsTera = (def->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA);
	if (isZMove) isDmax = false;

	const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;
	uint8_t effWeather = SimEffectiveWeather(bdb, st);
	bool atkHasUmbrella = SimMonHasItem(bdb, st, atk, SIM_ITEM_UTILITY_UMBRELLA);
	uint16_t atkSlots[2];
	uint8_t atkAbCount = SimGetActiveAbilitySlots(bdb, st, atk, true, atkSlots);

	uint8_t moveType = SimCalcMoveType(bdb, st, atk, moveId, isTera);
	enum SimGmaxKind gmaxKind = isDmax ? SimResolveGmaxKind(atk, moveType) : SIM_GMAX_NONE;
	enum SimExclusiveZKind exZ = SIM_EXZ_NONE;
	uint16_t exZPower = 0u;
	bool exZStatus = false;
	if (isZMove) {
		exZ = SimMatchExclusiveZMove(atk->species, atk->item, moveId, &exZPower, &exZStatus);
		if (exZStatus) {
			return; /* Extreme Evoboost is a status Z-Move (no direct damage). */
		}
	}
	bool forceMoldBreak = SimGmaxIgnoresAbilities(gmaxKind)
		|| moveId == SIM_MOVE_SUNSTEEL_STRIKE
		|| moveId == SIM_MOVE_MOONGEIST_BEAM
		|| moveId == SIM_MOVE_PHOTON_GEYSER
		|| exZ == SIM_EXZ_SEARING_SUNRAZE_SMASH
		|| exZ == SIM_EXZ_MENACING_MOONRAZE_MAELSTROM
		|| exZ == SIM_EXZ_LIGHT_THAT_BURNS_THE_SKY;
	uint16_t rawPower = mm->power;
	/* Balance Moves mode raises Unown Hidden Power base power from 60 to 85. */
	if ((st->balanceModeMask & POKE_AI_BALANCE_MASK_MOVES) != 0u
			&& moveId == SIM_MOVE_HIDDEN_POWER
			&& SimIsUnownSpecies(atk->species)) {
		rawPower = 85u;
	}
	uint16_t effPower = rawPower;

	if (isZMove) {
		effPower = (exZ != SIM_EXZ_NONE && exZPower > 0u)
			? exZPower : PoketopiaSimGetZMovePower(rawPower, SimIsOhkoMove(moveId));
	} else if (isDmax) {
		effPower = forceMoldBreak ? 160u : PoketopiaSimGetMaxMovePower(rawPower, moveType);
	} else {
		if (moveId == SIM_MOVE_TERA_BLAST && isTera && atk->teraType == SIM_T_STELLAR) {
			effPower = 100u;
		} else if (moveId == SIM_MOVE_FACADE && atk->status1 != 0u) {
			effPower = (uint16_t) (effPower * 2u);
		} else if (moveId == SIM_MOVE_ACROBATICS && atk->item == 0u) {
			effPower = (uint16_t) (effPower * 2u);
		} else if (moveId == SIM_MOVE_FLING && atk->item != 0u && effPower <= 1u) {
			effPower = (atk->item == SIM_ITEM_IRON_BALL) ? 130u : 80u;
		}
		if (effPower == 0u) {
			effPower = 1u;
		}
		/* Terastal <60 BP boost for matching Tera / unexpended Stellar attacks. */
		bool teraBoostEligible = false;
		if (isTera && atk->teraType != SIM_T_NONE) {
			if (moveType == atk->teraType) {
				teraBoostEligible = true;
			} else if (atk->teraType == SIM_T_STELLAR
					&& SimIsStellarTypeBoosted(st, atkSide, moveType)) {
				teraBoostEligible = true;
			}
		}
		if (teraBoostEligible && effPower < 60u && rawPower > 1u
				&& (mm->flags & POKE_AI_MFLAG_MULTI_HIT) == 0ULL
				&& mm->priority <= 0
				&& !SimIsHpDependentMove(moveId)) {
			effPower = 60u;
		}
		if (sa && SimMonHasAbility(bdb, st, atk, sa->technician, true) && effPower <= 60u) {
			effPower = (uint16_t) ((effPower * 3u) / 2u);
		}
	}

	/* Base-power modifiers from dual abilities, field auras, move conditions, and items. */
	uint32_t bpModQ12 = 4096u;
	if (!isZMove && !isDmax) {
		if (moveId == SIM_MOVE_KNOCK_OFF && def->item != 0u && !SimIsUnknockableItem(bdb, def)) {
			bpModQ12 = SimMulQ12(bpModQ12, 6144u); /* 1.5x vs knockable item */
		} else if (moveId == SIM_MOVE_EXPANDING_FORCE
				&& st->terrain == POKE_SIM_TERRAIN_PSYCHIC
				&& SimIsGrounded(bdb, st, NULL, atk)) {
			bpModQ12 = SimMulQ12(bpModQ12, 6144u); /* 1.5x in Psychic Terrain */
		}
	}
	if (atk->helpingHand) {
		bpModQ12 = SimMulQ12(bpModQ12, 6144u); /* 1.5x Helping Hand */
	}
	if (atk->chargeBoost && moveType == SIM_T_ELECTRIC) {
		bpModQ12 = SimMulQ12(bpModQ12, 8192u); /* 2.0x Electromorphosis / Charge */
	}
	if (sa) {
		bool isContact = !isZMove && !isDmax && (mm->flags & POKE_AI_MFLAG_CONTACT) != 0ULL
			&& !SimMonHasItem(bdb, st, atk, SIM_ITEM_PUNCHING_GLOVE);
		bool isSound = !isZMove && !isDmax && (mm->flags & POKE_AI_MFLAG_SOUND) != 0ULL;
		bool rawIsAteNormal = !isZMove && !isDmax && (mm->type == SIM_T_NORMAL) && SimIsAteConvertibleNormalMove(moveId);
		bool sfEligible = !isZMove && !isDmax && SimMoveHasSheerForceBoost(moveId, mm)
			&& !((st->balanceModeMask & POKE_AI_BALANCE_MASK_CHAMPIONS) != 0u && moveId == SIM_MOVE_FREEZE_DRY);
		for (uint8_t i = 0; i < atkAbCount; ++i) {
			uint16_t abId = atkSlots[i];
			if (effWeather == POKE_SIM_WEATHER_SUN && !atkHasUmbrella
					&& (moveType == SIM_T_GRASS || moveType == SIM_T_FIRE)
					&& SimIsAbility(abId, sa->customSolarBloom)) {
				bpModQ12 = SimMulQ12(bpModQ12, 5120u); /* 1.25x */
			} else if (isContact && SimIsAbility(abId, sa->toughClaws)) {
				bpModQ12 = SimMulQ12(bpModQ12, 5325u); /* 1.3x */
			} else if (sfEligible && SimIsAbility(abId, sa->sheerForce)) {
				bpModQ12 = SimMulQ12(bpModQ12, 5325u); /* 1.3x */
			} else if (!isZMove && !isDmax && SimIsPunchingMove(moveId) && SimIsAbility(abId, sa->ironFist)) {
				bpModQ12 = SimMulQ12(bpModQ12, 4915u); /* 1.2x */
			} else if (!isZMove && !isDmax && SimIsPulseMove(moveId) && SimIsAbility(abId, sa->megaLauncher)) {
				bpModQ12 = SimMulQ12(bpModQ12, 6144u); /* 1.5x */
			} else if (isSound && SimIsAbility(abId, sa->punkRock)) {
				bpModQ12 = SimMulQ12(bpModQ12, 5325u); /* 1.3x */
			} else if (!isZMove && !isDmax && SimIsRecklessBoostedMove(moveId) && SimIsAbility(abId, sa->reckless)) {
				bpModQ12 = SimMulQ12(bpModQ12, 4915u); /* 1.2x */
			} else if (rawIsAteNormal && (
					(moveType == SIM_T_FAIRY && SimIsAbility(abId, sa->pixilate))
					|| (moveType == SIM_T_ELECTRIC && SimIsAbility(abId, sa->galvanize))
					|| (moveType == SIM_T_FLYING && SimIsAbility(abId, sa->aerilate))
					|| (moveType == SIM_T_ICE && SimIsAbility(abId, sa->refrigerate)))) {
				bpModQ12 = SimMulQ12(bpModQ12, 4915u); /* 1.2x Gen 7+ -ate boost */
			} else if (effWeather == POKE_SIM_WEATHER_SAND
					&& (moveType == SIM_T_ROCK || moveType == SIM_T_GROUND || moveType == SIM_T_STEEL)
					&& SimIsAbility(abId, sa->sandForce)) {
				bpModQ12 = SimMulQ12(bpModQ12, 5325u); /* 1.3x */
			} else if (!isZMove && !isDmax && SimIsSlicingMove(moveId) && SimIsAbility(abId, sa->sharpness)) {
				bpModQ12 = SimMulQ12(bpModQ12, 6144u); /* 1.5x */
			} else if (!isZMove && !isDmax && SimIsBitingMove(moveId) && SimIsAbility(abId, sa->strongJaw)) {
				bpModQ12 = SimMulQ12(bpModQ12, 6144u); /* 1.5x */
			} else if (SimIsAbility(abId, sa->supremeOverlord)) {
				uint8_t fallen = SimCountSideFainted(st, atkSide);
				if (fallen > 5u) fallen = 5u;
				if (fallen > 0u) {
					bpModQ12 = SimMulQ12(bpModQ12, 4096u + (uint32_t) fallen * 410u);
				}
			} else if (SimIsAbility(abId, sa->analytic)) {
				uint16_t aSpe = PoketopiaSimCalcEffectiveSpeed(bdb, st, atkSide, atkFlank);
				uint16_t dSpe = PoketopiaSimCalcEffectiveSpeed(bdb, st, defSide, defFlank);
				bool movesSecond = (st->trickRoomTurns > 0u) ? (aSpe > dSpe) : (aSpe < dSpe);
				if (movesSecond) {
					bpModQ12 = SimMulQ12(bpModQ12, 5325u); /* 1.3x */
				}
			}
		}
		if (moveType == SIM_T_DARK && SimActiveFieldHasAbility(bdb, st, sa->darkAura)) {
			bpModQ12 = SimMulQ12(bpModQ12, 5448u); /* 1.33x */
		} else if (moveType == SIM_T_FAIRY && SimActiveFieldHasAbility(bdb, st, sa->fairyAura)) {
			bpModQ12 = SimMulQ12(bpModQ12, 5448u); /* 1.33x */
		}
	}
	if (SimIsItemActive(bdb, st, atk)) {
		uint16_t balParam = SimGetBalanceItemParam(bdb, st, atk->item);
		bool isPhysMove = (mm->category == POKE_AI_CAT_PHYSICAL);
		uint8_t boostItemType = SimGetTypeBoostItemType(atk->item);
		if (boostItemType != SIM_T_NONE && boostItemType == moveType) {
			bpModQ12 = SimMulQ12(bpModQ12, 4915u); /* 1.2x Type-Boost / Plate / Ogerpon Mask */
		} else if (atk->item == SIM_ITEM_MUSCLE_BAND && isPhysMove) {
			uint32_t pct = balParam ? balParam : 10u;
			bpModQ12 = SimMulQ12(bpModQ12, 4096u + ((pct * 4096u) / 100u));
		} else if (atk->item == SIM_ITEM_WISE_GLASSES && !isPhysMove) {
			uint32_t pct = balParam ? balParam : 10u;
			bpModQ12 = SimMulQ12(bpModQ12, 4096u + ((pct * 4096u) / 100u));
		} else if (atk->item == SIM_ITEM_PUNCHING_GLOVE && SimIsPunchingMove(moveId)) {
			uint32_t pct = balParam ? balParam : 10u;
			bpModQ12 = SimMulQ12(bpModQ12, 4096u + ((4096u * pct + 50u) / 100u));
		} else if (atk->item == SIM_ITEM_SOUL_DEW
				&& (atk->species == SIM_SPECIES_LATIAS || atk->species == SIM_SPECIES_LATIOS)
				&& (moveType == SIM_T_PSYCHIC || moveType == SIM_T_DRAGON)) {
			uint32_t pct = balParam ? balParam : 20u;
			bpModQ12 = SimMulQ12(bpModQ12, 4096u + ((4096u * pct + 50u) / 100u));
		} else if ((atk->item == SIM_ITEM_ADAMANT_ORB || atk->item == SIM_ITEM_ADAMANT_CRYSTAL)
				&& (atk->species == SIM_SPECIES_DIALGA || atk->species == SIM_SPECIES_DIALGA_ORIGIN)
				&& (moveType == SIM_T_STEEL || moveType == SIM_T_DRAGON)) {
			uint32_t pct = balParam ? balParam : 20u;
			bpModQ12 = SimMulQ12(bpModQ12, 4096u + ((4096u * pct + 50u) / 100u));
		} else if ((atk->item == SIM_ITEM_LUSTROUS_ORB || atk->item == SIM_ITEM_LUSTROUS_GLOBE)
				&& (atk->species == SIM_SPECIES_PALKIA || atk->species == SIM_SPECIES_PALKIA_ORIGIN)
				&& (moveType == SIM_T_WATER || moveType == SIM_T_DRAGON)) {
			uint32_t pct = balParam ? balParam : 20u;
			bpModQ12 = SimMulQ12(bpModQ12, 4096u + ((4096u * pct + 50u) / 100u));
		} else if ((atk->item == SIM_ITEM_GRISEOUS_ORB || atk->item == SIM_ITEM_GRISEOUS_CORE)
				&& (atk->species == SIM_SPECIES_GIRATINA || atk->species == SIM_SPECIES_GIRATINA_ORIGIN)
				&& (moveType == SIM_T_GHOST || moveType == SIM_T_DRAGON)) {
			uint32_t pct = balParam ? balParam : 20u;
			bpModQ12 = SimMulQ12(bpModQ12, 4096u + ((4096u * pct + 50u) / 100u));
		}
	}
	if (bpModQ12 != 4096u) {
		uint32_t scaledPow = SimMulQ12(effPower, bpModQ12);
		effPower = (uint16_t) (scaledPow == 0u ? 1u : (scaledPow > 0xFFFFu ? 0xFFFFu : scaledPow));
	}

	bool ringTarget = SimHasActiveRingTarget(bdb, st, atk, def);
	uint8_t effX4 = 4u;
	if (((moveId == SIM_MOVE_TERA_BLAST && isTera && atk->teraType == SIM_T_STELLAR)
			|| (moveId == SIM_MOVE_TERA_STARSTORM && moveType == SIM_T_STELLAR)) && defIsTera) {
		effX4 = 8u; /* Stellar Tera Blast / Tera Starstorm is always super effective (2.0x) vs Tera target. */
	} else if (moveId == SIM_MOVE_FREEZE_DRY && !isZMove && !isDmax) {
		uint8_t m1 = (def->type1 == SIM_T_WATER) ? 8u : PoketopiaAiTypeEffX4(moveType, def->type1, def->type1);
		uint8_t m2 = (def->type2 != def->type1)
			? ((def->type2 == SIM_T_WATER) ? 8u : PoketopiaAiTypeEffX4(moveType, def->type2, def->type2))
			: 4u;
		effX4 = (uint8_t) ((m1 * m2) / 4u);
	} else if (ringTarget) {
		uint8_t m1 = PoketopiaAiTypeEffX4(moveType, def->type1, def->type1);
		uint8_t m2 = (def->type2 != def->type1) ? PoketopiaAiTypeEffX4(moveType, def->type2, def->type2) : 4u;
		if (m1 == 0u) m1 = 4u;
		if (m2 == 0u) m2 = 4u;
		effX4 = (uint8_t) ((m1 * m2) / 4u);
	} else {
		effX4 = PoketopiaAiTypeEffX4(moveType, def->type1, def->type2);
	}
	effX4 = SimApplyTypeImmunitiesX4(bdb, st, atkSide, defSide, atk, def, moveId, mm, moveType, ringTarget, forceMoldBreak, effX4);

	/* Crit stage bonus (G-Max Chi Strike + Victory Star under Balance Abilities + Super Luck) & block. */
	bool defBlocksCrit = !forceMoldBreak && sa && (
		SimDefHasAbility(bdb, st, atk, def, sa->battleArmor)
		|| SimDefHasAbility(bdb, st, atk, def, sa->shellArmor)
		|| SimDefHasAbility(bdb, st, atk, def, sa->customLunarGuard));
	int critStage = (int) atk->bonusCritStages;
	if (exZ == SIM_EXZ_10M_VOLT) {
		critStage += 2;
	}
	if (SimMonHasItem(bdb, st, atk, SIM_ITEM_SCOPE_LENS)
			|| SimMonHasItem(bdb, st, atk, SIM_ITEM_RAZOR_CLAW)) {
		critStage += 1;
	}
	if (sa) {
		if (SimMonHasAbility(bdb, st, atk, sa->superLuck, true)) {
			critStage += 1;
		}
		if ((st->balanceModeMask & POKE_AI_BALANCE_MASK_ABILITIES) != 0u) {
			bool hasVs = SimMonHasAbility(bdb, st, atk, sa->victoryStar, true);
			if (!hasVs && st->format == POKE_AI_FORMAT_DOUBLES) {
				const struct PoketopiaSimMon* ally = SimGetActiveMon(st, atkSide, (uint8_t) (atkFlank ^ 1u));
				if (ally && SimMonHasAbility(bdb, st, ally, sa->victoryStar, true)) {
					hasVs = true;
				}
			}
			if (hasVs) {
				critStage += 1;
			}
		}
	}
	if (critStage > 4) critStage = 4;

	int8_t effPrio = SimCalcMovePriority(bdb, st, atk, moveId, isDmax);
	uint16_t protScale = SimCalcProtectScale256(bdb, st, atk, def, moveId, mm, effPrio, isZMove, isDmax);
	bool mercilessCrit = sa && SimMonHasAbility(bdb, st, atk, sa->merciless, true)
		&& ((def->status1 & (POKE_SIM_STATUS1_POISON | POKE_SIM_STATUS1_TOXIC_POISON)) != 0u);
	bool isCrit = !defBlocksCrit && (forceCrit || mercilessCrit || ((mm->flags & POKE_AI_MFLAG_ALWAYS_CRIT) != 0ULL) || critStage >= 3);

	out->typeEffX4 = effX4;
	out->protectScale256 = protScale;
	out->effectivePower = effPower;
	out->isCrit = isCrit ? 1u : 0u;
	out->hits = SimCalcMoveHitCount(bdb, st, atk, moveId, isZMove, isDmax, NULL);

	if (effX4 == 0u || protScale == 0u) {
		return;
	}

	uint8_t lv = atk->level ? atk->level : 50u;
	/* Guardian of Alola (Tapunium Z) deals fixed 75% of target's current HP (respects Protect bleed). */
	if (isZMove && exZ == SIM_EXZ_GUARDIAN_OF_ALOLA) {
		uint32_t fixedDmg = ((uint32_t) def->curHp * 3u) / 4u;
		if (fixedDmg == 0u) fixedDmg = 1u;
		fixedDmg = (fixedDmg * (uint32_t) protScale) / 256u;
		if (fixedDmg == 0u) fixedDmg = 1u;
		uint16_t fd = (uint16_t) (fixedDmg > 0xFFFFu ? 0xFFFFu : fixedDmg);
		out->minDamage = fd;
		out->expectedDamage = fd;
		out->maxDamage = fd;
		if (outRolledDmg) *outRolledDmg = fd;
		return;
	}
	/* Fixed-damage and half-HP moves (when not converted to Z-Move / Max Move). */
	if (!isZMove && !isDmax) {
		uint32_t fixedDmg = 0u;
		if (moveId == SIM_MOVE_SEISMIC_TOSS || moveId == SIM_MOVE_NIGHT_SHADE) {
			fixedDmg = lv;
		} else if (moveId == SIM_MOVE_RUINATION || moveId == SIM_MOVE_SUPER_FANG
				|| moveId == SIM_MOVE_NATURES_MADNESS) {
			fixedDmg = (def->curHp > 1u) ? (uint32_t) (def->curHp / 2u) : 1u;
		}
		if (fixedDmg > 0u) {
			fixedDmg = (fixedDmg * (uint32_t) protScale) / 256u;
			if (fixedDmg == 0u) fixedDmg = 1u;
			uint16_t fd = (uint16_t) (fixedDmg > 0xFFFFu ? 0xFFFFu : fixedDmg);
			out->minDamage = fd;
			out->expectedDamage = fd;
			out->maxDamage = fd;
			if (outRolledDmg) *outRolledDmg = fd;
			return;
		}
	}

	bool isPhys = (mm->category == POKE_AI_CAT_PHYSICAL);
	if (moveId == SIM_MOVE_PHOTON_GEYSER || exZ == SIM_EXZ_LIGHT_THAT_BURNS_THE_SKY) {
		uint32_t aStat = SimApplyStage(atk->stats[0] ? atk->stats[0] : 1u, atk->statStages[0]);
		uint32_t spStat = SimApplyStage(atk->stats[2] ? atk->stats[2] : 1u, atk->statStages[2]);
		isPhys = (aStat > spStat);
	}
	bool ignoreDefStages = isCrit || (sa && SimMonHasAbility(bdb, st, atk, sa->unaware, true));
	bool ignoreAtkStages = !forceMoldBreak && sa && SimDefHasAbility(bdb, st, atk, def, sa->unaware);

	uint32_t atkStat = isPhys ? atk->stats[0] : atk->stats[2];
	uint32_t defStat = isPhys ? def->stats[1] : def->stats[3];
	if (mm->flags & POKE_AI_MFLAG_BODY_PRESS) {
		atkStat = atk->stats[1];
	} else if (mm->flags & POKE_AI_MFLAG_FOUL_PLAY) {
		atkStat = def->stats[0];
	}
	if (atkStat == 0u) atkStat = 1u;
	if (defStat == 0u) defStat = 1u;

	int8_t atkStage = 0;
	if (!ignoreAtkStages) {
		atkStage = (mm->flags & POKE_AI_MFLAG_BODY_PRESS) ? atk->statStages[1]
			: ((mm->flags & POKE_AI_MFLAG_FOUL_PLAY) ? def->statStages[0]
				: (isPhys ? atk->statStages[0] : atk->statStages[2]));
		if (isCrit && atkStage < 0) atkStage = 0;
	}
	int8_t defStage = 0;
	if (!ignoreDefStages) {
		defStage = isPhys ? def->statStages[1] : def->statStages[3];
	} else if (isCrit && def->statStages[isPhys ? 1 : 3] < 0) {
		defStage = def->statStages[isPhys ? 1 : 3];
	}

	uint32_t effAtk = SimApplyStage(atkStat, atkStage);
	uint32_t effDef = SimApplyStage(defStat, defStage);

	uint32_t atkItemFlags = SimGetActiveItemFlags(bdb, st, atk);
	uint32_t defItemFlags = SimGetActiveItemFlags(bdb, st, def);

	/* Choice Band/Specs and Gorilla Tactics disabled during Dynamax. */
	if (isPhys && !isDmax && (atkItemFlags & POKE_AI_IFLAG_CHOICE_BAND)) {
		effAtk = (effAtk * 3u) / 2u;
	}
	if (!isPhys && !isDmax && (atkItemFlags & POKE_AI_IFLAG_CHOICE_SPECS)) {
		effAtk = (effAtk * 3u) / 2u;
	}
	/* Deep Sea Tooth: Clamperl 2.0x SpA; Huntail 1.3x Phys under Balance Items. */
	if (SimMonHasItem(bdb, st, atk, SIM_ITEM_DEEP_SEA_TOOTH)) {
		if (atk->species == SIM_SPECIES_CLAMPERL && !isPhys) {
			effAtk = SimMulQ12(effAtk, 8192u);
		} else if (atk->species == SIM_SPECIES_HUNTAIL && isPhys) {
			uint16_t pct = SimGetBalanceItemParam(bdb, st, SIM_ITEM_DEEP_SEA_TOOTH);
			if (pct > 0u) {
				if (pct > 100u) pct = 100u;
				effAtk = SimMulQ12(effAtk, 4096u + ((4096u * pct + 50u) / 100u));
			}
		}
	}
	if (sa) {
		uint32_t atkModQ12 = 4096u;
		uint32_t defModQ12 = 4096u;
		uint32_t mcAtkQ12 = SimGetMysticChorusQ12(st, atkSide);
		uint32_t mcDefQ12 = SimGetMysticChorusQ12(st, defSide);
		bool atkPinch = (atk->maxHp > 0u && atk->curHp <= (atk->maxHp / 3u));
		bool atkPoisoned = (atk->status1 & (POKE_SIM_STATUS1_POISON | POKE_SIM_STATUS1_TOXIC_POISON)) != 0u;
		for (uint8_t i = 0; i < atkAbCount; ++i) {
			uint16_t abId = atkSlots[i];
			if (isPhys && !isDmax && SimIsAbility(abId, sa->gorillaTactics)) {
				atkModQ12 = SimMulQ12(atkModQ12, 6144u);
			} else if (isPhys && (SimIsAbility(abId, sa->hugePower) || SimIsAbility(abId, sa->purePower))) {
				atkModQ12 = SimMulQ12(atkModQ12, 8192u);
			} else if (isPhys && atk->status1 != 0u && SimIsAbility(abId, sa->guts)) {
				atkModQ12 = SimMulQ12(atkModQ12, 6144u);
			} else if (isPhys && atkPoisoned && SimIsAbility(abId, sa->toxicBoost)) {
				/* Champions Mode buffs Toxic Boost to 2.0x (ROM src/battle_util.c:7496); vanilla 1.5x. */
				atkModQ12 = SimMulQ12(atkModQ12,
					(st->balanceModeMask & POKE_AI_BALANCE_MASK_CHAMPIONS) ? 8192u : 6144u);
			} else if (!isPhys && ((atk->status1 & POKE_SIM_STATUS1_BURN) != 0u) && SimIsAbility(abId, sa->flareBoost)) {
				atkModQ12 = SimMulQ12(atkModQ12, 6144u); /* 1.5x */
			} else if (moveType == SIM_T_WATER && SimIsAbility(abId, sa->waterBubble)) {
				atkModQ12 = SimMulQ12(atkModQ12, 8192u); /* 2.0x Water */
			} else if (moveType == SIM_T_STEEL && (SimIsAbility(abId, sa->steelworker) || SimIsAbility(abId, sa->steelySpirit))) {
				atkModQ12 = SimMulQ12(atkModQ12, 6144u); /* 1.5x Steel */
			} else if (moveType == SIM_T_ELECTRIC && SimIsAbility(abId, sa->transistor)) {
				atkModQ12 = SimMulQ12(atkModQ12, 5325u); /* 1.3x Electric (Gen 9) */
			} else if (moveType == SIM_T_DRAGON && SimIsAbility(abId, sa->dragonsMaw)) {
				atkModQ12 = SimMulQ12(atkModQ12, 6144u); /* 1.5x Dragon */
			} else if (moveType == SIM_T_ROCK && SimIsAbility(abId, sa->rockyPayload)) {
				atkModQ12 = SimMulQ12(atkModQ12, 6144u); /* 1.5x Rock */
			} else if (isPhys && atk->slowStartTurns > 0u && SimIsAbility(abId, sa->slowStart)) {
				atkModQ12 = SimMulQ12(atkModQ12, 2048u);
			} else if (!isPhys && effWeather == POKE_SIM_WEATHER_SUN && !atkHasUmbrella
					&& SimIsAbility(abId, sa->solarPower)) {
				atkModQ12 = SimMulQ12(atkModQ12, 6144u);
			} else if (!isPhys && st->terrain == POKE_SIM_TERRAIN_ELECTRIC
					&& SimIsAbility(abId, sa->hadronEngine)) {
				atkModQ12 = SimMulQ12(atkModQ12, 5461u); /* ~1.333x */
			} else if (isPhys && effWeather == POKE_SIM_WEATHER_SUN && !atkHasUmbrella
					&& SimIsAbility(abId, sa->orichalcumPulse)) {
				atkModQ12 = SimMulQ12(atkModQ12, 5461u); /* ~1.333x */
			} else if (atkPinch && ((moveType == SIM_T_GRASS && SimIsAbility(abId, sa->overgrow))
					|| (moveType == SIM_T_FIRE && SimIsAbility(abId, sa->blaze))
					|| (moveType == SIM_T_WATER && SimIsAbility(abId, sa->torrent))
					|| (moveType == SIM_T_BUG && SimIsAbility(abId, sa->swarm))
					|| (moveType == SIM_T_ELECTRIC && SimIsAbility(abId, sa->customLastSpark)))) {
				atkModQ12 = SimMulQ12(atkModQ12, 6144u); /* 1.5x pinch */
			} else if (SimIsAbility(abId, sa->customFrostAura) && moveType == SIM_T_ICE) {
				atkModQ12 = SimMulQ12(atkModQ12, 5325u); /* 1.3x */
			} else if (SimIsAbility(abId, sa->customIronWill) && moveType == SIM_T_STEEL) {
				atkModQ12 = SimMulQ12(atkModQ12, 5325u); /* 1.3x */
			} else if (SimIsAbility(abId, sa->customArcaneLens) && !isPhys) {
				atkModQ12 = SimMulQ12(atkModQ12, 4710u); /* 1.15x */
			} else if (SimIsAbility(abId, sa->customMysticChorus) && !isPhys) {
				atkModQ12 = SimMulQ12(atkModQ12, mcAtkQ12); /* 1.0x..1.5x SpA (ROM battle_util.c:8038) */
			}
		}

		/* Protosynthesis / Quark Drive offensive & defensive 1.3x boosts. */
		if ((isPhys && atk->paradoxBoostStat == 1u) || (!isPhys && atk->paradoxBoostStat == 3u)) {
			atkModQ12 = SimMulQ12(atkModQ12, 5325u);
		}
		if ((isPhys && def->paradoxBoostStat == 2u) || (!isPhys && def->paradoxBoostStat == 4u)) {
			defModQ12 = SimMulQ12(defModQ12, 5325u);
		}

		/* Four Treasures of Ruin field-wide 0.75x stat reductions. */
		if (isPhys && SimActiveFieldHasAbility(bdb, st, sa->tabletsOfRuin)
				&& !SimMonHasAbility(bdb, st, atk, sa->tabletsOfRuin, true)) {
			atkModQ12 = SimMulQ12(atkModQ12, 3072u);
		}
		if (!isPhys && SimActiveFieldHasAbility(bdb, st, sa->vesselOfRuin)
				&& !SimMonHasAbility(bdb, st, atk, sa->vesselOfRuin, true)) {
			atkModQ12 = SimMulQ12(atkModQ12, 3072u);
		}
		if (isPhys && SimActiveFieldHasAbility(bdb, st, sa->swordOfRuin)
				&& !SimMonHasAbility(bdb, st, def, sa->swordOfRuin, true)) {
			defModQ12 = SimMulQ12(defModQ12, 3072u);
		}
		if (!isPhys && SimActiveFieldHasAbility(bdb, st, sa->beadsOfRuin)
				&& !SimMonHasAbility(bdb, st, def, sa->beadsOfRuin, true)) {
			defModQ12 = SimMulQ12(defModQ12, 3072u);
		}

		uint16_t defSlots[2];
		uint8_t defAbCount = SimGetActiveAbilitySlots(bdb, st, def, true, defSlots);
		bool breaksMold = forceMoldBreak || SimAttackerBreaksMold(bdb, st, atk);
		for (uint8_t i = 0; i < defAbCount; ++i) {
			uint16_t abId = defSlots[i];
			if (breaksMold && SimIsMoldBreakable(bdb, abId)) {
				continue;
			}
			if (SimIsAbility(abId, sa->thickFat)
					&& (moveType == SIM_T_FIRE || moveType == SIM_T_ICE)) {
				atkModQ12 = SimMulQ12(atkModQ12, 2048u);
			} else if (SimIsAbility(abId, sa->purifyingSalt) && moveType == SIM_T_GHOST) {
				atkModQ12 = SimMulQ12(atkModQ12, 2048u); /* 0.5x vs Ghost */
			} else if (SimIsAbility(abId, sa->heatproof) && moveType == SIM_T_FIRE) {
				atkModQ12 = SimMulQ12(atkModQ12, 2048u); /* 0.5x vs Fire */
			} else if (SimIsAbility(abId, sa->waterBubble) && moveType == SIM_T_FIRE) {
				atkModQ12 = SimMulQ12(atkModQ12, 2048u); /* 0.5x vs Fire */
			} else if (SimIsAbility(abId, sa->customTempestVeil) && moveType == SIM_T_FLYING) {
				atkModQ12 = SimMulQ12(atkModQ12, 2048u); /* 0.5x vs Flying */
			} else if (isPhys && SimIsAbility(abId, sa->furCoat)) {
				defModQ12 = SimMulQ12(defModQ12, 8192u);
			} else if (!isPhys && SimIsAbility(abId, sa->iceScales)) {
				defModQ12 = SimMulQ12(defModQ12, 8192u);
			} else if (SimIsAbility(abId, sa->customMysticChorus)) {
				defModQ12 = SimMulQ12(defModQ12, mcDefQ12); /* 1.0x..1.5x Def & SpD */
			}
		}

		if (atkModQ12 != 4096u) {
			effAtk = SimMulQ12(effAtk, atkModQ12);
			if (effAtk == 0u) effAtk = 1u;
		}
		if (defModQ12 != 4096u) {
			effDef = SimMulQ12(effDef, defModQ12);
			if (effDef == 0u) effDef = 1u;
		}
	}
	/* Deep Sea Scale: Clamperl 2.0x SpD; Gorebyss 1.5x SpD under Balance Items. */
	if (!isPhys && SimMonHasItem(bdb, st, def, SIM_ITEM_DEEP_SEA_SCALE)) {
		if (def->species == SIM_SPECIES_CLAMPERL) {
			effDef = SimMulQ12(effDef, 8192u);
		} else if (def->species == SIM_SPECIES_GOREBYSS) {
			uint16_t pct = SimGetBalanceItemParam(bdb, st, SIM_ITEM_DEEP_SEA_SCALE);
			if (pct > 0u) {
				if (pct > 100u) pct = 100u;
				effDef = SimMulQ12(effDef, 4096u + ((4096u * pct + 50u) / 100u));
			}
		}
	}
	if (!isPhys && (defItemFlags & POKE_AI_IFLAG_ASSAULT_VEST)) {
		effDef = (effDef * 3u) / 2u;
	}
	if (defItemFlags & POKE_AI_IFLAG_EVIOLITE) {
		effDef = (effDef * 3u) / 2u;
	}
	if (isPhys && effWeather == POKE_SIM_WEATHER_SNOW && SimMonHasType(def, SIM_T_ICE)) {
		effDef = (effDef * 3u) / 2u; /* Gen 9 Snow boosts Ice-type Defense by 1.5x. */
	}
	if (!isPhys && effWeather == POKE_SIM_WEATHER_SAND && SimMonHasType(def, SIM_T_ROCK)) {
		effDef = (effDef * 3u) / 2u;
	}

	uint32_t baseDmg = (((2u * (uint32_t) lv) / 5u + 2u) * (uint32_t) effPower * effAtk) / effDef;
	baseDmg = (baseDmg / 50u) + 2u;

	uint32_t spreadQ12 = 4096u;
	bool isSpread = (mm->targetKind == POKE_AI_MTARGET_ALL_FOES
		|| mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY
		|| (mm->flags & POKE_AI_MFLAG_SPREAD_ATK) != 0ULL
		|| (moveId == SIM_MOVE_EXPANDING_FORCE && st->terrain == POKE_SIM_TERRAIN_PSYCHIC
			&& SimIsGrounded(bdb, st, NULL, atk))
		|| (moveId == SIM_MOVE_TERA_STARSTORM && moveType == SIM_T_STELLAR)
		|| (isZMove && exZ == SIM_EXZ_CLANGOROUS_SOULBLAZE));
	if (st->format == POKE_AI_FORMAT_DOUBLES && isSpread && !isDmax
			&& (!isZMove || exZ == SIM_EXZ_CLANGOROUS_SOULBLAZE)) {
		uint8_t tgtKind = (mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY)
			? POKE_AI_MTARGET_FOES_AND_ALLY : POKE_AI_MTARGET_ALL_FOES;
		uint8_t tgtCount = (spreadTargetCountOverride > 0u)
			? spreadTargetCountOverride
			: SimCountLivingTargets(st, atkSide, atkFlank, tgtKind);
		if (tgtCount >= 2u) {
			spreadQ12 = 3072u; /* Exact 0.75x spread modifier. */
		}
	}

	uint32_t weatherQ12 = 4096u;
	if (effWeather == POKE_SIM_WEATHER_SUN) {
		if (moveType == SIM_T_FIRE) weatherQ12 = 6144u;
		else if (moveType == SIM_T_WATER) weatherQ12 = 2048u;
	} else if (effWeather == POKE_SIM_WEATHER_RAIN) {
		if (moveType == SIM_T_WATER) weatherQ12 = 6144u;
		else if (moveType == SIM_T_FIRE) weatherQ12 = 2048u;
	}

	uint32_t stabQ12 = SimCalcStabQ12(bdb, st, atkSide, atk, moveType, isTera);
	bool applyBurn = isPhys && ((atk->status1 & POKE_SIM_STATUS1_BURN) != 0u)
		&& moveId != SIM_MOVE_FACADE
		&& !(sa && SimMonHasAbility(bdb, st, atk, sa->guts, true));

	uint32_t screenQ12 = 4096u;
	bool bypassScreens = sa && SimMonHasAbility(bdb, st, atk, sa->infiltrator, true);
	if (!bypassScreens) {
		bool hasScreen = (st->sideAuroraVeil[defSide] > 0u)
			|| (isPhys && st->sideReflect[defSide] > 0u)
			|| (!isPhys && st->sideLightScreen[defSide] > 0u);
		if (hasScreen) {
			screenQ12 = (st->format == POKE_AI_FORMAT_DOUBLES) ? 2732u : 2048u; /* ~0.667x / 0.5x */
		}
	}

	uint32_t terrainQ12 = 4096u;
	if (st->terrain == POKE_SIM_TERRAIN_ELECTRIC && moveType == SIM_T_ELECTRIC && SimIsGrounded(bdb, st, NULL, atk)) {
		terrainQ12 = 5325u; /* 1.3x */
	} else if (st->terrain == POKE_SIM_TERRAIN_GRASSY && SimIsGrounded(bdb, st, NULL, atk) && moveType == SIM_T_GRASS) {
		terrainQ12 = 5325u;
	} else if (st->terrain == POKE_SIM_TERRAIN_PSYCHIC && SimIsGrounded(bdb, st, NULL, atk) && moveType == SIM_T_PSYCHIC) {
		terrainQ12 = 5325u;
	} else if (st->terrain == POKE_SIM_TERRAIN_MISTY && moveType == SIM_T_DRAGON && SimIsGrounded(bdb, st, atk, def)) {
		terrainQ12 = 2048u;
	} else if (st->terrain == POKE_SIM_TERRAIN_GRASSY && moveId == SIM_MOVE_EARTHQUAKE && SimIsGrounded(bdb, st, atk, def)) {
		terrainQ12 = 2048u;
	}

	uint32_t miscQ12 = 4096u;
	if (atkItemFlags & POKE_AI_IFLAG_LIFE_ORB) {
		miscQ12 = SimMulQ12(miscQ12, 5324u); /* ~1.3x */
	}
	if (effX4 >= 8u && SimMonHasItem(bdb, st, atk, SIM_ITEM_EXPERT_BELT)) {
		miscQ12 = SimMulQ12(miscQ12, 4915u); /* 1.2x SE */
	}
	if (SimIsItemActive(bdb, st, def) && !SimIsUnnerveBlocked(bdb, st, defSide)) {
		uint8_t rbType = SimGetResistBerryType(def->item);
		if (rbType != SIM_T_NONE && rbType == moveType && (rbType == SIM_T_NORMAL || effX4 >= 8u)) {
			miscQ12 = SimMulQ12(miscQ12, 2048u); /* 0.5x Resist Berry */
		}
	}
	if (sa) {
		bool breaksMold = forceMoldBreak || SimAttackerBreaksMold(bdb, st, atk);
		if (def->curHp == def->maxHp) {
			/* Shadow Shield is not mold-breakable; Multiscale and Tera Shell are. */
			bool hasFullHpHalf = SimMonHasAbility(bdb, st, def, sa->shadowShield, true)
				|| (!breaksMold && (SimMonHasAbility(bdb, st, def, sa->multiscale, true)
					|| SimMonHasAbility(bdb, st, def, sa->teraShell, true)));
			if (hasFullHpHalf) {
				miscQ12 = SimMulQ12(miscQ12, 2048u);
			}
		}
		if (effX4 >= 8u) {
			/* Prism Armor is not mold-breakable; Filter and Solid Rock are. */
			bool hasSeReduce = SimMonHasAbility(bdb, st, def, sa->prismArmor, true)
				|| (!breaksMold && (SimMonHasAbility(bdb, st, def, sa->filter, true)
					|| SimMonHasAbility(bdb, st, def, sa->solidRock, true)));
			if (hasSeReduce) {
				miscQ12 = SimMulQ12(miscQ12, 3072u); /* 0.75x SE */
			}
		}
		if (effX4 > 0u && effX4 < 4u && SimMonHasAbility(bdb, st, atk, sa->tintedLens, true)) {
			miscQ12 = SimMulQ12(miscQ12, 8192u); /* 2.0x not-very-effective */
		}
		if (!isZMove && !isDmax && (mm->flags & POKE_AI_MFLAG_SOUND) != 0ULL
				&& !breaksMold && SimMonHasAbility(bdb, st, def, sa->punkRock, true)) {
			miscQ12 = SimMulQ12(miscQ12, 2048u); /* 0.5x incoming Sound */
		}
		if ((moveType == SIM_T_DARK || moveType == SIM_T_GHOST)
				&& !forceMoldBreak && SimDefHasAbility(bdb, st, atk, def, sa->customLunarGuard)) {
			miscQ12 = SimMulQ12(miscQ12, 2662u); /* 0.65x */
		}
		if (st->format == POKE_AI_FORMAT_DOUBLES && !breaksMold) {
			const struct PoketopiaSimMon* defAlly = SimGetActiveMon(st, defSide, (uint8_t) (defFlank ^ 1u));
			if (defAlly && SimMonHasAbility(bdb, st, defAlly, sa->friendGuard, true)) {
				miscQ12 = SimMulQ12(miscQ12, 3072u); /* 0.75x Friend Guard */
			}
		}
	}

	bool hasSniper = sa && SimMonHasAbility(bdb, st, atk, sa->sniper, true);
	uint32_t critMiscQ12 = hasSniper ? SimMulQ12(miscQ12, 6144u) : miscQ12;
	uint32_t effMiscQ12 = isCrit ? critMiscQ12 : miscQ12;

	if (sampleRollPct >= 85u && sampleRollPct <= 100u && outRolledDmg) {
		uint16_t d = SimComputeRollDamage(
			baseDmg, sampleRollPct, spreadQ12, weatherQ12, isCrit, stabQ12, effX4,
			applyBurn, screenQ12, terrainQ12, effMiscQ12, protScale);
		*outRolledDmg = d;
		out->minDamage = d;
		out->expectedDamage = d;
		out->maxDamage = d;
		return;
	}

	uint32_t sum = 0u;
	uint32_t critSum = 0u;
	uint16_t minD = 0xFFFFu;
	uint16_t maxD = 0u;
	bool blendCrit = !defBlocksCrit && !isCrit && critStage > 0;
	for (uint32_t r = 85u; r <= 100u; ++r) {
		uint16_t d = SimComputeRollDamage(
			baseDmg, r, spreadQ12, weatherQ12, isCrit, stabQ12, effX4,
			applyBurn, screenQ12, terrainQ12, effMiscQ12, protScale);
		if (d < minD) minD = d;
		if (d > maxD) maxD = d;
		sum += d;
		if (blendCrit) {
			critSum += SimComputeRollDamage(
				baseDmg, r, spreadQ12, weatherQ12, true, stabQ12, effX4,
				applyBurn, screenQ12, terrainQ12, critMiscQ12, protScale);
		}
	}
	uint32_t expD = blendCrit ? 0u : (sum / 16u);
	if (blendCrit) {
		/* Gen 7+ critical odds table: {1/24, 1/8, 1/2, 1/1, 1/1}. */
		static const uint32_t kCritDenom[5] = { 24u, 8u, 2u, 1u, 1u };
		uint32_t denom = kCritDenom[critStage];
		uint32_t nonCritAvg = sum / 16u;
		uint32_t critAvg = critSum / 16u;
		expD = (nonCritAvg * (denom - 1u) + critAvg) / denom;
	}
	if (out->hits > 1u) {
		uint32_t mult = (moveId == SIM_MOVE_TRIPLE_AXEL && out->hits == 3u) ? 6u : (uint32_t) out->hits;
		uint32_t mMin = (uint32_t) minD * mult;
		uint32_t mExp = expD * mult;
		uint32_t mMax = (uint32_t) maxD * mult;
		minD = (uint16_t) (mMin > 0xFFFFu ? 0xFFFFu : mMin);
		expD = (mExp > 0xFFFFu) ? 0xFFFFu : mExp;
		maxD = (uint16_t) (mMax > 0xFFFFu ? 0xFFFFu : mMax);
	}
	out->minDamage = minD;
	out->expectedDamage = (uint16_t) expD;
	out->maxDamage = maxD;
}

void PoketopiaSimCalcDamage(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t defSide,
	uint8_t defFlank,
	uint16_t moveId,
	uint8_t gimmickReq,
	struct PoketopiaSimDamageResult* out) {
	if (!out) {
		return;
	}
	SimCalcDamageCore(bdb, st, atkSide, atkFlank, defSide, defFlank, moveId, gimmickReq, false, 0u, 0u, NULL, out);
}

/* ---------- Form changes, Dynamax, Terastal, and switch-in lifecycle ---------- */

static uint16_t SimScaleStatForFormChange(
	uint16_t oldStat,
	uint8_t oldBase,
	uint8_t newBase,
	uint8_t level) {
	uint8_t lv = level ? level : 50u;
	int32_t delta = ((2 * ((int32_t) newBase - (int32_t) oldBase)) * (int32_t) lv) / 100;
	int32_t neutralMax = ((2 * (int32_t) oldBase + 31 + 63) * (int32_t) lv) / 100 + 5;
	int32_t next;
	if ((int32_t) oldStat > neutralMax) {
		/* +10% nature inferred: unscale, apply raw base delta, rescale. */
		int32_t unscaled = ((int32_t) oldStat * 100 + 55) / 110;
		next = ((unscaled + delta) * 110) / 100;
	} else {
		next = (int32_t) oldStat + delta;
	}
	if (next < 1) next = 1;
	if (next > 65535) next = 65535;
	return (uint16_t) next;
}

static bool SimApplyFormEntry(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon,
	const struct PoketopiaAiFormMeta* fm) {
	const struct PoketopiaAiSpeciesMeta* oldSp = SimGetSpeciesMeta(bdb, st, mon->species);
	const struct PoketopiaAiSpeciesMeta* newSp = SimGetSpeciesMeta(bdb, st, fm->targetSpecies);
	if (!newSp) {
		return false;
	}
	mon->species = fm->targetSpecies;
	if (newSp->type1 != 0u) {
		mon->type1 = newSp->type1;
		mon->type2 = newSp->type2 ? newSp->type2 : newSp->type1;
		mon->baseType1 = mon->type1;
		mon->baseType2 = mon->type2;
	}
	if (newSp->abilities[0] != 0u) {
		mon->ability = newSp->abilities[0];
	}
	if (oldSp) {
		for (uint8_t s = 0; s < 5u; ++s) {
			/* B_MEGA_EVO_SPEED_SWAP (GEN_CHAMPIONS): keep Speed Stat if swapped. */
			if (s == 4u && mon->speedSwapped) {
				continue;
			}
			mon->stats[s] = SimScaleStatForFormChange(
				mon->stats[s], oldSp->baseStats[s + 1u], newSp->baseStats[s + 1u], mon->level);
		}
	}
	return true;
}

static bool SimTryPrimalReversion(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon) {
	if (!bdb || !bdb->baseDb || !mon || mon->fainted) {
		return false;
	}
	for (uint16_t i = 0; i < bdb->baseDb->formCount; ++i) {
		const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
		if (fm->kind == POKE_AI_FORM_PRIMAL
				&& fm->baseSpecies == mon->species
				&& fm->triggerId == mon->item) {
			return SimApplyFormEntry(bdb, st, mon, fm);
		}
	}
	return false;
}

static bool SimTryMegaOrUltraBurst(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	struct PoketopiaSimMon* mon,
	uint8_t reqGimmick) {
	if (!bdb || !bdb->baseDb || !mon || mon->fainted) {
		return false;
	}
	uint32_t itFlags = SimGetItemFlags(bdb, mon->item);

	if (reqGimmick == POKE_AIB_ROM_GIMMICK_MEGA) {
		if ((st->gimmickUsedMask[side] & POKE_AIB_GIMMICK_MEGA) != 0u) return false;
		if (mon->hasUsedGimmick != 0u) return false;
		if ((mon->canGimmickMask & POKE_AIB_GIMMICK_MEGA) == 0u) return false;
		if ((itFlags & POKE_AI_IFLAG_Z_CRYSTAL) != 0u) return false; /* Z-Crystal blocks Mega. */
		for (uint16_t i = 0; i < bdb->baseDb->formCount; ++i) {
			const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
			if (fm->baseSpecies != mon->species) continue;
			bool match = (fm->kind == POKE_AI_FORM_MEGA_ITEM && fm->triggerId == mon->item)
				|| (fm->kind == POKE_AI_FORM_MEGA_MOVE && MovesContain(mon->moves, fm->triggerId));
			if (match && SimApplyFormEntry(bdb, st, mon, fm)) {
				mon->activeGimmick = POKE_AIB_ROM_GIMMICK_MEGA;
				mon->hasUsedGimmick |= POKE_AIB_GIMMICK_MEGA;
				st->gimmickUsedMask[side] |= POKE_AIB_GIMMICK_MEGA;
				return true;
			}
		}
		return false;
	}

	if (reqGimmick == POKE_AIB_ROM_GIMMICK_ULTRA_BURST) {
		if ((st->gimmickUsedMask[side] & POKE_AIB_GIMMICK_ULTRA_BURST) != 0u) return false;
		if ((mon->hasUsedGimmick & POKE_AIB_GIMMICK_ULTRA_BURST) != 0u) return false;
		if (mon->hasUsedGimmick != 0u && mon->hasUsedGimmick != POKE_AIB_GIMMICK_ZMOVE) return false;
		if ((mon->canGimmickMask & POKE_AIB_GIMMICK_ULTRA_BURST) == 0u) return false;
		for (uint16_t i = 0; i < bdb->baseDb->formCount; ++i) {
			const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
			if (fm->kind == POKE_AI_FORM_ULTRA_BURST
					&& fm->baseSpecies == mon->species
					&& fm->triggerId == mon->item) {
				if (SimApplyFormEntry(bdb, st, mon, fm)) {
					mon->activeGimmick = POKE_AIB_ROM_GIMMICK_ULTRA_BURST;
					mon->hasUsedGimmick |= POKE_AIB_GIMMICK_ULTRA_BURST;
					st->gimmickUsedMask[side] |= POKE_AIB_GIMMICK_ULTRA_BURST;
					return true;
				}
			}
		}
		return false;
	}
	return false;
}

static uint16_t SimCalcDynamaxMaxHp(
	uint16_t species,
	uint16_t baseSpecies,
	uint16_t baseMaxHp,
	uint8_t dynamaxLevel) {
	if (baseSpecies == SIM_SPECIES_SHEDINJA || species == SIM_SPECIES_SHEDINJA || baseMaxHp <= 1u) {
		return 1u;
	}
	uint32_t lvl = (dynamaxLevel <= 10u) ? dynamaxLevel : 10u;
	uint32_t factorNum = 30u + lvl; /* (1.5 + 0.05 * lvl) = (30 + lvl) / 20 */
	uint32_t scaled = ((uint32_t) baseMaxHp * factorNum) / 20u;
	if (scaled > 65535u) {
		scaled = 65535u;
	}
	return (uint16_t) scaled;
}

static bool SimTryActivateDynamax(
	struct PoketopiaSimState* st,
	uint8_t side,
	struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted || mon->commanderBoosted != 0u) return false;
	if ((st->gimmickUsedMask[side] & POKE_AIB_GIMMICK_DYNAMAX) != 0u) return false;
	if (mon->hasUsedGimmick != 0u) return false;
	if ((mon->canGimmickMask & POKE_AIB_GIMMICK_DYNAMAX) == 0u) return false;

	mon->activeGimmick = POKE_AIB_ROM_GIMMICK_DYNAMAX;
	mon->hasUsedGimmick |= POKE_AIB_GIMMICK_DYNAMAX;
	st->gimmickUsedMask[side] |= POKE_AIB_GIMMICK_DYNAMAX;
	mon->dynamaxTurns = POKE_SIM_DYNAMAX_TURNS;
	mon->substituteHp = 0u;
	mon->choicedMove = 0u;
	if (mon->baseMaxHp == 0u) {
		mon->baseMaxHp = mon->maxHp;
	}
	if (mon->baseSpecies == SIM_SPECIES_SHEDINJA || mon->species == SIM_SPECIES_SHEDINJA || mon->baseMaxHp <= 1u) {
		mon->maxHp = 1u;
		mon->curHp = (mon->curHp > 0u) ? 1u : 0u;
	} else {
		uint32_t lvl = (mon->dynamaxLevel <= 10u) ? mon->dynamaxLevel : 10u;
		uint32_t factorNum = 30u + lvl;
		uint32_t newMax = SimCalcDynamaxMaxHp(mon->species, mon->baseSpecies, mon->baseMaxHp, mon->dynamaxLevel);
		uint32_t newCur = ((uint32_t) mon->curHp * factorNum) / 20u;
		if (mon->curHp > 0u && newCur == 0u) newCur = 1u;
		if (newCur > newMax) newCur = newMax;
		mon->maxHp = (uint16_t) newMax;
		mon->curHp = (uint16_t) newCur;
	}
	return true;
}

static void SimUndoDynamax(struct PoketopiaSimMon* mon) {
	if (!mon || mon->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX) {
		return;
	}
	if (mon->baseSpecies != 0u) {
		mon->species = mon->baseSpecies;
	}
	if (mon->baseSpecies == SIM_SPECIES_SHEDINJA || mon->species == SIM_SPECIES_SHEDINJA || mon->baseMaxHp <= 1u) {
		mon->maxHp = 1u;
		mon->curHp = (mon->curHp > 0u) ? 1u : 0u;
	} else if (mon->baseMaxHp > 0u && mon->maxHp > 0u) {
		uint32_t oldMax = mon->maxHp;
		uint32_t newMax = mon->baseMaxHp;
		uint32_t newCur = 0u;
		if (mon->curHp > 0u) {
			newCur = ((uint32_t) mon->curHp * newMax + oldMax - 1u) / oldMax;
			if (newCur > newMax) newCur = newMax;
		}
		mon->maxHp = (uint16_t) newMax;
		mon->curHp = (uint16_t) newCur;
	}
	mon->activeGimmick = POKE_AIB_ROM_GIMMICK_NONE;
	mon->dynamaxTurns = 0u;
}

static bool SimTryActivateTera(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted || mon->teraType == SIM_T_NONE) return false;
	if ((st->gimmickUsedMask[side] & POKE_AIB_GIMMICK_TERA) != 0u) return false;
	if (mon->hasUsedGimmick != 0u) return false;
	if ((mon->canGimmickMask & POKE_AIB_GIMMICK_TERA) == 0u) return false;
	uint32_t itFlags = SimGetItemFlags(bdb, mon->item);
	if ((itFlags & (POKE_AI_IFLAG_MEGA_STONE | POKE_AI_IFLAG_Z_CRYSTAL)) != 0u) {
		return false; /* Mega Stone or Z-Crystal blocks Terastallization. */
	}
	if (mon->baseType1 == 0u) {
		mon->baseType1 = mon->type1;
		mon->baseType2 = mon->type2;
	}
	if (mon->teraType != SIM_T_STELLAR) {
		mon->type1 = mon->teraType;
		mon->type2 = mon->teraType;
	}
	mon->activeGimmick = POKE_AIB_ROM_GIMMICK_TERA;
	mon->hasUsedGimmick |= POKE_AIB_GIMMICK_TERA;
	st->gimmickUsedMask[side] |= POKE_AIB_GIMMICK_TERA;
	return true;
}

static bool SimCanUseZMove(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t side,
	const struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted) return false;
	if ((st->gimmickUsedMask[side] & POKE_AIB_GIMMICK_ZMOVE) != 0u) return false;
	if ((mon->canGimmickMask & POKE_AIB_GIMMICK_ZMOVE) == 0u) return false;
	/* Only Ultra Burst exception may combine Z-Move with another gimmick. */
	if (mon->hasUsedGimmick != 0u && mon->hasUsedGimmick != POKE_AIB_GIMMICK_ULTRA_BURST) {
		return false;
	}
	return (SimGetItemFlags(bdb, mon->item) & POKE_AI_IFLAG_Z_CRYSTAL) != 0u;
}

/* Immediately consumes an eligible Berry on switch-in for ABILITY_CUSTOM_FAST_EATER. */
static void SimTryFastEaterSwitchIn(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	struct PoketopiaSimMon* mon,
	uint32_t* rng) {
	if (!bdb || !st || !mon || mon->fainted || mon->item == 0u) {
		return;
	}
	if (!SimIsItemActive(bdb, st, mon) || SimIsUnnerveBlocked(bdb, st, side)) {
		return;
	}
	const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
	bool hasRipen = SimMonHasAbility(bdb, st, mon, sa->ripen, true);
	uint16_t refHp = SimRefMaxHp(mon);
	int8_t boost = hasRipen ? 2 : 1;
	uint16_t item = mon->item;

	switch (item) {
	case SIM_ITEM_SITRUS_BERRY: {
		uint16_t heal = (uint16_t) (refHp / (hasRipen ? 2u : 4u));
		if (heal == 0u) heal = 1u;
		if (mon->curHp < mon->maxHp) SimHealHp(mon, heal);
		SimConsumeMonItem(bdb, st, mon);
		break;
	}
	case SIM_ITEM_ORAN_BERRY:
		if (mon->curHp < mon->maxHp) SimHealHp(mon, hasRipen ? 20u : 10u);
		SimConsumeMonItem(bdb, st, mon);
		break;
	case SIM_ITEM_LIECHI_BERRY:
		SimApplyStatStageChange(bdb, st, mon, 0u, boost, true);
		SimConsumeMonItem(bdb, st, mon);
		break;
	case SIM_ITEM_GANLON_BERRY:
		SimApplyStatStageChange(bdb, st, mon, 1u, boost, true);
		SimConsumeMonItem(bdb, st, mon);
		break;
	case SIM_ITEM_PETAYA_BERRY:
		SimApplyStatStageChange(bdb, st, mon, 2u, boost, true);
		SimConsumeMonItem(bdb, st, mon);
		break;
	case SIM_ITEM_APICOT_BERRY:
		SimApplyStatStageChange(bdb, st, mon, 3u, boost, true);
		SimConsumeMonItem(bdb, st, mon);
		break;
	case SIM_ITEM_SALAC_BERRY:
		SimApplyStatStageChange(bdb, st, mon, 4u, boost, true);
		SimConsumeMonItem(bdb, st, mon);
		break;
	case SIM_ITEM_STARF_BERRY: {
		uint8_t statIdx = rng ? (uint8_t) (NextXorshift32(rng) % 5u) : 0u;
		SimApplyStatStageChange(bdb, st, mon, statIdx, (int8_t) (boost * 2), true);
		SimConsumeMonItem(bdb, st, mon);
		break;
	}
	case SIM_ITEM_CUSTAP_BERRY:
		mon->fastEaterCustap = 1u;
		SimConsumeMonItem(bdb, st, mon);
		break;
	case SIM_ITEM_JABOCA_BERRY:
	case SIM_ITEM_ROWAP_BERRY: {
		uint8_t oppSide = (uint8_t) (side ^ 1u);
		uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
		struct PoketopiaSimMon* aliveFoes[POKE_SIM_MAX_FLANKS];
		uint8_t nFoes = 0u;
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			struct PoketopiaSimMon* foe = SimGetActiveMonMut(st, oppSide, f);
			if (foe) aliveFoes[nFoes++] = foe;
		}
		if (nFoes > 0u) {
			uint8_t pick = (nFoes > 1u && rng) ? (uint8_t) (NextXorshift32(rng) % nFoes) : 0u;
			struct PoketopiaSimMon* target = aliveFoes[pick];
			if (!SimMonHasAbility(bdb, st, target, sa->magicGuard, true)) {
				uint16_t tRef = SimRefMaxHp(target);
				uint16_t chip = (uint16_t) (tRef / (hasRipen ? 4u : 8u));
				if (chip == 0u) chip = 1u;
				SimDealDirectDamage(target, chip);
			}
		}
		SimConsumeMonItem(bdb, st, mon);
		break;
	}
	default:
		break;
	}
}

static bool SimFlushPendingEjectSwitches(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	bool includeButton,
	uint32_t* rng);

static bool SimApplySwitchInEffectsCore(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	bool applyHazards,
	uint32_t* rng) {
	struct PoketopiaSimMon* mon = SimGetActiveMonMut(st, side, flank);
	if (!mon) {
		return false;
	}
	/* Primal Reversion runs automatically on switch-in without consuming gimmick bits. */
	SimTryPrimalReversion(bdb, st, mon);

	/* Entry hazards (skipped for Turn-0 leads or when holding active Heavy-Duty Boots). */
	if (applyHazards && !SimMonHasItem(bdb, st, mon, SIM_ITEM_HEAVY_DUTY_BOOTS)) {
		uint16_t refHp = SimRefMaxHp(mon);
		if (st->sideStealthRock[side] > 0u) {
			uint8_t effX4 = PoketopiaAiTypeEffX4(SIM_T_ROCK, mon->type1, mon->type2);
			uint16_t srDmg = (uint16_t) (((uint32_t) refHp * (uint32_t) effX4) / 32u);
			if (srDmg == 0u && effX4 > 0u) srDmg = 1u;
			SimDealDirectDamage(mon, srDmg);
		}
		if (!mon->fainted && st->sideSteelsurge[side] > 0u) {
			uint8_t effX4 = PoketopiaAiTypeEffX4(SIM_T_STEEL, mon->type1, mon->type2);
			uint16_t ssDmg = (uint16_t) (((uint32_t) refHp * (uint32_t) effX4) / 32u);
			if (ssDmg == 0u && effX4 > 0u) ssDmg = 1u;
			SimDealDirectDamage(mon, ssDmg);
		}
		if (!mon->fainted && SimIsGrounded(bdb, st, NULL, mon)) {
			if (st->sideSpikes[side] > 0u) {
				uint32_t div = (st->sideSpikes[side] == 1u) ? 8u : ((st->sideSpikes[side] == 2u) ? 6u : 4u);
				uint16_t spDmg = (uint16_t) (refHp / div);
				if (spDmg == 0u) spDmg = 1u;
				SimDealDirectDamage(mon, spDmg);
			}
			if (!mon->fainted && st->sideToxicSpikes[side] > 0u) {
				if (SimMonHasType(mon, SIM_T_POISON)) {
					st->sideToxicSpikes[side] = 0u;
				} else if (!SimIsImmuneToStatus1(bdb, st, NULL, mon, POKE_SIM_STATUS1_POISON, false)) {
					if (st->sideToxicSpikes[side] >= 2u) {
						mon->status1 = POKE_SIM_STATUS1_TOXIC_POISON;
						mon->toxicCounter = 1u;
					} else {
						mon->status1 = POKE_SIM_STATUS1_POISON;
					}
					SimTryLumBerry(bdb, st, side, mon);
				}
			}
			if (!mon->fainted && st->sideStickyWeb[side] > 0u) {
				SimApplyStatStageChange(bdb, st, mon, 4u, -1, false);
			}
		}
	}
	if (mon->fainted) {
		return false;
	}

	/* Berserk Gene triggers on switch-in (+2 Atk and consumed; confusion omitted in sim state). */
	if (SimMonHasItem(bdb, st, mon, SIM_ITEM_BERSERK_GENE)) {
		if (SimApplyStatStageChange(bdb, st, mon, 0u, 2, true)) {
			SimConsumeMonItem(bdb, st, mon);
		}
	}

	/* Two-pass switch-in abilities: Pass 0 (normal) then Pass 1 (distinct passive when PASSIVE ON).
	 * Suppressed cleanly while Neutralizing Gas is active on the field or mon has Gastro Acid. */
	bool fieldChanged = false;
	if (bdb && !mon->gastroAcid && !SimNeutralizingGasActive(bdb, st)) {
		const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
		uint16_t slots[2] = { mon->ability, SimGetEffectivePassive(st, mon) };
		uint8_t oppSide = (uint8_t) (side ^ 1u);
		uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;

		for (uint8_t pass = 0u; pass < 2u; ++pass) {
			uint16_t ab = slots[pass];
			if (ab == 0u) {
				continue;
			}
			uint64_t abFlags = SimGetAbilityFlags(bdb, ab);
			if ((abFlags & POKE_AI_AFLAG_INTIMIDATE) || SimIsAbility(ab, sa->intimidate)) {
				for (uint8_t f = 0; f < maxFlanks; ++f) {
					struct PoketopiaSimMon* foe = SimGetActiveMonMut(st, oppSide, f);
					if (!foe) continue;
					if (SimMonHasAbility(bdb, st, foe, sa->guardDog, true)) {
						SimApplyStatStageChange(bdb, st, foe, 0u, 1, true);
						continue;
					}
					if (SimMonHasAbility(bdb, st, foe, sa->innerFocus, true)
							|| SimMonHasAbility(bdb, st, foe, sa->oblivious, true)
							|| SimMonHasAbility(bdb, st, foe, sa->ownTempo, true)
							|| SimMonHasAbility(bdb, st, foe, sa->customIronWill, true)) {
						continue;
					}
					bool atkDropped = SimApplyStatStageChangeFrom(bdb, st, mon, foe, 0u, -1, false);
					if (atkDropped && SimMonHasItem(bdb, st, foe, SIM_ITEM_ADRENALINE_ORB)) {
						if (SimApplyStatStageChange(bdb, st, foe, 4u, 1, true)) {
							SimConsumeMonItem(bdb, st, foe);
						}
					}
				}
			}
			if (SimIsAbility(ab, sa->slowStart)) {
				mon->slowStartTurns = (st->balanceModeMask & POKE_AI_BALANCE_MASK_ABILITIES) ? 4u : 5u;
			}
			if (SimIsAbility(ab, sa->intrepidSword) && (mon->onceEntryUsed & 1u) == 0u) {
				mon->onceEntryUsed |= 1u;
				SimApplyStatStageChange(bdb, st, mon, 0u, 1, true);
			}
			if (SimIsAbility(ab, sa->dauntlessShield) && (mon->onceEntryUsed & 2u) == 0u) {
				mon->onceEntryUsed |= 2u;
				SimApplyStatStageChange(bdb, st, mon, 1u, 1, true);
			}
			if (SimIsAbility(ab, sa->download)) {
				uint32_t sumDef = 0u, sumSpd = 0u;
				for (uint8_t f = 0; f < maxFlanks; ++f) {
					const struct PoketopiaSimMon* foe = SimGetActiveMon(st, oppSide, f);
					if (!foe) continue;
					sumDef += SimApplyStage(foe->stats[1], foe->statStages[1]);
					sumSpd += SimApplyStage(foe->stats[3], foe->statStages[3]);
				}
				if (sumDef > 0u || sumSpd > 0u) {
					SimApplyStatStageChange(bdb, st, mon, (sumDef < sumSpd) ? 0u : 2u, 1, true);
				}
			}
			if (abFlags & POKE_AI_AFLAG_SUN_SETTER) {
				st->weather = POKE_SIM_WEATHER_SUN;
				st->weatherTurns = SimMonHasItem(bdb, st, mon, SIM_ITEM_HEAT_ROCK) ? 8u : 5u;
				fieldChanged = true;
			} else if (abFlags & POKE_AI_AFLAG_RAIN_SETTER) {
				st->weather = POKE_SIM_WEATHER_RAIN;
				st->weatherTurns = SimMonHasItem(bdb, st, mon, SIM_ITEM_DAMP_ROCK) ? 8u : 5u;
				fieldChanged = true;
			} else if (abFlags & POKE_AI_AFLAG_SAND_SETTER) {
				st->weather = POKE_SIM_WEATHER_SAND;
				st->weatherTurns = SimMonHasItem(bdb, st, mon, SIM_ITEM_SMOOTH_ROCK) ? 8u : 5u;
				fieldChanged = true;
			} else if (abFlags & POKE_AI_AFLAG_SNOW_SETTER) {
				st->weather = POKE_SIM_WEATHER_SNOW;
				st->weatherTurns = SimMonHasItem(bdb, st, mon, SIM_ITEM_ICY_ROCK) ? 8u : 5u;
				fieldChanged = true;
			}

			if (abFlags & POKE_AI_AFLAG_ETERR_SETTER) {
				st->terrain = POKE_SIM_TERRAIN_ELECTRIC;
				st->terrainTurns = 5u;
				fieldChanged = true;
			} else if (abFlags & POKE_AI_AFLAG_GTERR_SETTER) {
				st->terrain = POKE_SIM_TERRAIN_GRASSY;
				st->terrainTurns = 5u;
				fieldChanged = true;
			} else if (abFlags & POKE_AI_AFLAG_PTERR_SETTER) {
				st->terrain = POKE_SIM_TERRAIN_PSYCHIC;
				st->terrainTurns = 5u;
				fieldChanged = true;
			} else if (abFlags & POKE_AI_AFLAG_MTERR_SETTER) {
				st->terrain = POKE_SIM_TERRAIN_MISTY;
				st->terrainTurns = 5u;
				fieldChanged = true;
			}

			if (SimIsAbility(ab, sa->customFastEater)) {
				SimTryFastEaterSwitchIn(bdb, st, side, mon, rng);
			}
		}

		/* Commander (Dondozo + Tatsugiri Doubles +2 all-stat combo). */
		if (st->format == POKE_AI_FORMAT_DOUBLES) {
			struct PoketopiaSimMon* ally = SimGetActiveMonMut(st, side, (uint8_t) (flank ^ 1u));
			if (ally) {
				struct PoketopiaSimMon* dondozo = NULL;
				struct PoketopiaSimMon* tatsu = NULL;
				if (mon->species == SIM_SPECIES_DONDOZO && SimMonHasAbility(bdb, st, ally, sa->commander, true)) {
					dondozo = mon; tatsu = ally;
				} else if (ally->species == SIM_SPECIES_DONDOZO && SimMonHasAbility(bdb, st, mon, sa->commander, true)) {
					dondozo = ally; tatsu = mon;
				}
				if (dondozo && tatsu && !dondozo->commanderBoosted && !tatsu->commanderBoosted
						&& dondozo->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX) {
					dondozo->commanderBoosted = 1u;
					tatsu->commanderBoosted = 2u; /* Inside Dondozo: untargetable & cannot act until Dondozo faints. */
					for (uint8_t k = 0u; k < 5u; ++k) {
						SimApplyStatStageChange(bdb, st, dondozo, k, 2, true);
					}
				}
			}
		}
	}

	/* Trigger Paradox abilities, Terrain Seeds, and Room Service on incoming mon. */
	SimTryTerrainSeed(bdb, st, mon);
	SimTryRoomService(bdb, st, mon);
	SimTryParadoxBoost(bdb, st, mon);
	if (fieldChanged) {
		uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
		for (uint8_t s = 0u; s < 2u; ++s) {
			for (uint8_t f = 0u; f < maxFlanks; ++f) {
				struct PoketopiaSimMon* am = SimGetActiveMonMut(st, s, f);
				if (am) {
					SimTryTerrainSeed(bdb, st, am);
					SimTryParadoxBoost(bdb, st, am);
				}
			}
		}
	}
	SimFlushPendingEjectSwitches(bdb, st, false, rng);
	return !mon->fainted;
}

static void SimApplySwitchInEffects(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	uint32_t* rng) {
	(void) SimApplySwitchInEffectsCore(bdb, st, side, flank, true, rng);
}

bool PoketopiaSimApplySwitchIn(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	bool applyHazards) {
	if (!st || (st->format != POKE_AI_FORMAT_SINGLES && st->format != POKE_AI_FORMAT_DOUBLES)) {
		return false;
	}
	return SimApplySwitchInEffectsCore(bdb, st, side, flank, applyHazards, NULL);
}

static bool SimPerformSwitch(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	uint8_t dstPartySlot,
	bool countVoluntary,
	uint32_t* rng) {
	if (!SimIsFlankValid(st, side, flank) || dstPartySlot >= POKE_AIB_MAX_PARTY) {
		return false;
	}
	struct PoketopiaSimMon* incoming = &st->party[side][dstPartySlot];
	if (incoming->species == 0u || incoming->fainted || incoming->curHp == 0u) {
		return false;
	}
	for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
		if (st->activeIdx[side][f] == dstPartySlot) {
			return false;
		}
	}
	uint8_t oldSlot = st->activeIdx[side][flank];
	if (oldSlot < POKE_AIB_MAX_PARTY) {
		struct PoketopiaSimMon* outgoing = &st->party[side][oldSlot];
		if (outgoing->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX) {
			SimUndoDynamax(outgoing);
		}
		outgoing->healBlockTurns = 0u;
		if (!outgoing->fainted && bdb) {
			const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
			if (SimMonHasAbility(bdb, st, outgoing, sa->regenerator, true)) {
				uint16_t heal = (uint16_t) (SimRefMaxHp(outgoing) / 3u);
				SimHealHp(outgoing, heal ? heal : 1u);
			}
			if (SimMonHasAbility(bdb, st, outgoing, sa->naturalCure, true)) {
				outgoing->status1 = 0u;
				outgoing->toxicCounter = 0u;
			}
			if (outgoing->species == SIM_SPECIES_PALAFIN
					&& (outgoing->onceEntryUsed & 4u) == 0u
					&& SimMonHasAbility(bdb, st, outgoing, sa->zeroToHero, true)) {
				outgoing->onceEntryUsed |= 4u;
				const struct PoketopiaAiSpeciesMeta* oldSp = SimGetSpeciesMeta(bdb, st, outgoing->species);
				const struct PoketopiaAiSpeciesMeta* heroSp = SimGetSpeciesMeta(bdb, st, SIM_SPECIES_PALAFIN_HERO);
				outgoing->species = SIM_SPECIES_PALAFIN_HERO;
				if (oldSp && heroSp) {
					for (uint8_t k = 0u; k < 5u; ++k) {
						outgoing->stats[k] = SimScaleStatForFormChange(
							outgoing->stats[k], oldSp->baseStats[k + 1u], heroSp->baseStats[k + 1u], outgoing->level);
					}
				}
			}
		}
		memset(outgoing->statStages, 0, sizeof(outgoing->statStages));
		outgoing->choicedMove = 0u;
		outgoing->encoreTurns = 0u;
		outgoing->encoredMove = 0u;
		outgoing->disableTurns = 0u;
		outgoing->disabledMove = 0u;
		outgoing->tauntTurns = 0u;
		outgoing->throatChopTurns = 0u;
		outgoing->protectStreak = 0u;
		outgoing->protectedMove = 0u;
		outgoing->flinched = 0u;
		outgoing->substituteHp = 0u;
		outgoing->turnsOnField = 0u;
		outgoing->fastEaterCustap = 0u;
		outgoing->slowStartTurns = 0u;
		outgoing->gastroAcid = 0u;
		outgoing->yawnTurns = 0u;
		outgoing->leechSeeded = 0u;
		outgoing->saltCured = 0u;
		outgoing->destinyBond = 0u;
		outgoing->bloodMoonUsed = 0u;
		outgoing->helpingHand = 0u;
		outgoing->redirectKind = 0u;
		outgoing->paradoxBoostStat = 0u;
		outgoing->trapped = 0u;
		outgoing->commanderBoosted = 0u;
		outgoing->chargeBoost = 0u;
		outgoing->perishTurns = 0u;
		outgoing->unburdenActive = 0u;
		outgoing->ejectPackPending = 0u;
		outgoing->ejectButtonPending = 0u;
		outgoing->stockpileCount = 0u;
	}
	st->activeIdx[side][flank] = dstPartySlot;
	incoming->turnsOnField = 0u;
	incoming->protectedMove = 0u;
	incoming->flinched = 0u;
	incoming->fastEaterCustap = 0u;
	incoming->slowStartTurns = 0u;
	if (countVoluntary) {
		st->consecutiveSwitches[side]++;
		st->totalSwitches[side]++;
	}
	SimApplySwitchInEffects(bdb, st, side, flank, rng);
	/* Apply deferred Z-Memento / Z-Parting Shot / Healing Wish replacement heal. */
	if (st->sideZReplacementHeal[side] != 0u && !incoming->fainted) {
		bool needHp = (incoming->curHp < incoming->maxHp);
		bool needStatus = ((st->sideZReplacementHeal[side] & 2u) != 0u) && (incoming->status1 != 0u);
		if (needHp || needStatus) {
			if (needHp && incoming->healBlockTurns == 0u) {
				incoming->curHp = incoming->maxHp;
			}
			if (needStatus) {
				incoming->status1 = 0u;
				incoming->toxicCounter = 0u;
			}
			st->sideZReplacementHeal[side] = 0u;
		}
	}
	return true;
}

/* Executes Baton Pass switch, transferring stat stages, Substitute, Perish timer, and crit focus. */
static bool SimPerformBatonPass(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	uint8_t dstPartySlot,
	uint32_t* rng) {
	struct PoketopiaSimMon* outgoing = SimGetActiveMonMut(st, side, flank);
	if (!outgoing || dstPartySlot >= POKE_AIB_MAX_PARTY) {
		return false;
	}
	int8_t savedStages[7];
	memcpy(savedStages, outgoing->statStages, sizeof(savedStages));
	uint16_t savedSub = outgoing->substituteHp;
	uint8_t savedPerish = outgoing->perishTurns;
	uint8_t savedCrit = outgoing->bonusCritStages;
	if (!SimPerformSwitch(bdb, st, side, flank, dstPartySlot, false, rng)) {
		return false;
	}
	struct PoketopiaSimMon* incoming = SimGetActiveMonMut(st, side, flank);
	if (incoming) {
		memcpy(incoming->statStages, savedStages, sizeof(savedStages));
		incoming->substituteHp = savedSub;
		if (savedPerish > 0u) incoming->perishTurns = savedPerish;
		if (savedCrit > incoming->bonusCritStages) incoming->bonusCritStages = savedCrit;
	}
	return true;
}

static uint8_t SimFindBenchReplacement(const struct PoketopiaSimState* st, uint8_t side) {
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaSimMon* m = &st->party[side][i];
		if (m->species == 0u || m->fainted || m->curHp == 0u) {
			continue;
		}
		bool active = false;
		for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
			if (st->activeIdx[side][f] == i) {
				active = true;
				break;
			}
		}
		if (!active) {
			return i;
		}
	}
	return POKE_SIM_SLOT_NONE;
}

/* Consumes pending Eject Button / Eject Pack triggers and switches the holder out. */
static bool SimFlushPendingEjectSwitches(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	bool includeButton,
	uint32_t* rng) {
	if (!st) {
		return false;
	}
	bool anySwitched = false;
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	for (uint8_t s = 0u; s < 2u; ++s) {
		for (uint8_t f = 0u; f < maxFlanks; ++f) {
			struct PoketopiaSimMon* m = SimGetActiveMonMut(st, s, f);
			if (!m) {
				continue;
			}
			bool doBtn = includeButton && (m->ejectButtonPending != 0u);
			bool doPack = (m->ejectPackPending != 0u);
			if (!doBtn && !doPack) {
				continue;
			}
			m->ejectButtonPending = 0u;
			m->ejectPackPending = 0u;
			if ((doBtn && !SimMonHasItem(bdb, st, m, SIM_ITEM_EJECT_BUTTON))
					|| (!doBtn && doPack && !SimMonHasItem(bdb, st, m, SIM_ITEM_EJECT_PACK))) {
				continue;
			}
			uint8_t repl = SimFindBenchReplacement(st, s);
			if (repl != POKE_SIM_SLOT_NONE) {
				SimConsumeMonItem(bdb, st, m);
				SimPerformSwitch(bdb, st, s, f, repl, false, rng);
				anySwitched = true;
			}
		}
	}
	return anySwitched;
}

/* ---------- Move execution helpers ---------- */

static void SimRecordDamageLog(
	struct PoketopiaSimStepTrace* trace,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t defSide,
	uint8_t defFlank,
	uint16_t moveId,
	uint16_t dmg,
	uint8_t effX4,
	uint16_t protScale,
	uint16_t effPow,
	bool blocked) {
	if (!trace || trace->damageLogCount >= POKE_SIM_MAX_TRACE_LOG) {
		return;
	}
	struct PoketopiaSimDamageLogEntry* e = &trace->damageLog[trace->damageLogCount++];
	e->atkSide = atkSide;
	e->atkFlank = atkFlank;
	e->defSide = defSide;
	e->defFlank = defFlank;
	e->moveId = moveId;
	e->damage = dmg;
	e->typeEffX4 = effX4;
	e->protectScale256 = protScale;
	e->effectivePower = effPow;
	e->blocked = blocked ? 1u : 0u;
}

static void SimApplyMaxMoveSecondary(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t defSide,
	uint8_t defFlank,
	uint8_t moveType,
	uint32_t* rng) {
	uint8_t foeSide = (uint8_t) (atkSide ^ 1u);
	struct PoketopiaSimMon* atk = SimGetActiveMonMut(st, atkSide, atkFlank);
	enum SimGmaxKind gmax = SimResolveGmaxKind(atk, moveType);
	bool fieldChanged = false;

	if (gmax != SIM_GMAX_NONE) {
		switch (gmax) {
		case SIM_GMAX_WILDFIRE:
			SimPushGmaxNonTypeResidual(st, foeSide, SIM_T_FIRE);
			break;
		case SIM_GMAX_VINE_LASH:
			SimPushGmaxNonTypeResidual(st, foeSide, SIM_T_GRASS);
			break;
		case SIM_GMAX_CANNONADE:
			SimPushGmaxNonTypeResidual(st, foeSide, SIM_T_WATER);
			break;
		case SIM_GMAX_VOLCALITH:
			SimPushGmaxNonTypeResidual(st, foeSide, SIM_T_ROCK);
			break;
		case SIM_GMAX_RESONANCE:
			st->sideAuroraVeil[atkSide] = (atk && (SimGetActiveItemFlags(bdb, st, atk) & POKE_AI_IFLAG_LIGHT_CLAY)) ? 8u : 5u;
			break;
		case SIM_GMAX_STEELSURGE:
			st->sideSteelsurge[foeSide] = 1u;
			break;
		case SIM_GMAX_STONESURGE:
			st->sideStealthRock[foeSide] = 1u;
			break;
		case SIM_GMAX_WIND_RAGE:
			st->sideReflect[foeSide] = 0u;
			st->sideLightScreen[foeSide] = 0u;
			st->sideAuroraVeil[foeSide] = 0u;
			st->sideStealthRock[foeSide] = 0u;
			st->sideSteelsurge[foeSide] = 0u;
			st->sideSpikes[foeSide] = 0u;
			st->sideToxicSpikes[foeSide] = 0u;
			st->sideStickyWeb[foeSide] = 0u;
			st->terrain = POKE_SIM_TERRAIN_NONE;
			st->terrainTurns = 0u;
			break;
		case SIM_GMAX_VOLT_CRASH:
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				struct PoketopiaSimMon* foe = SimGetActiveMonMut(st, foeSide, f);
				if (foe && !SimIsImmuneToStatus1(bdb, st, atk, foe, POKE_SIM_STATUS1_PARALYSIS, false)) {
					foe->status1 = POKE_SIM_STATUS1_PARALYSIS;
					SimTryLumBerry(bdb, st, foeSide, foe);
				}
			}
			break;
		case SIM_GMAX_CHI_STRIKE:
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				struct PoketopiaSimMon* ally = SimGetActiveMonMut(st, atkSide, f);
				if (ally && ally->bonusCritStages < 3u) {
					ally->bonusCritStages++;
				}
			}
			break;
		case SIM_GMAX_TERROR:
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				struct PoketopiaSimMon* foe = SimGetActiveMonMut(st, foeSide, f);
				if (foe) foe->trapped = 1u;
			}
			break;
		case SIM_GMAX_FINALE:
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				struct PoketopiaSimMon* ally = SimGetActiveMonMut(st, atkSide, f);
				if (ally) {
					uint16_t h = (uint16_t) (SimRefMaxHp(ally) / 6u);
					SimHealHp(ally, h ? h : 1u);
				}
			}
			break;
		case SIM_GMAX_GRAVITAS:
			st->gravityTurns = 5u;
			break;
		case SIM_GMAX_SNOOZE: {
			struct PoketopiaSimMon* tgt = SimGetActiveMonMut(st, defSide, defFlank);
			if (tgt && tgt->status1 == 0u && tgt->yawnTurns == 0u
					&& !SimIsImmuneToStatus1(bdb, st, atk, tgt, 2u, false)
					&& (!rng || (NextXorshift32(rng) & 1u) == 0u)) {
				tgt->yawnTurns = 2u;
			}
			break;
		}
		case SIM_GMAX_FOAM_BURST:
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				SimApplyStatStageChangeFrom(bdb, st, atk, SimGetActiveMonMut(st, foeSide, f), 4u, -2, false);
			}
			break;
		case SIM_GMAX_BEFUDDLE:
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				struct PoketopiaSimMon* foe = SimGetActiveMonMut(st, foeSide, f);
				if (!foe) continue;
				uint32_t roll = rng ? (NextXorshift32(rng) % 3u) : 0u;
				uint32_t stVal = (roll == 0u) ? POKE_SIM_STATUS1_POISON
					: ((roll == 1u) ? POKE_SIM_STATUS1_PARALYSIS : 2u);
				if (!SimIsImmuneToStatus1(bdb, st, atk, foe, stVal, false)) {
					foe->status1 = stVal;
					SimTryLumBerry(bdb, st, foeSide, foe);
				}
			}
			break;
		case SIM_GMAX_STUN_SHOCK:
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				struct PoketopiaSimMon* foe = SimGetActiveMonMut(st, foeSide, f);
				if (!foe) continue;
				uint32_t stVal = (rng && (NextXorshift32(rng) & 1u) != 0u)
					? POKE_SIM_STATUS1_POISON : POKE_SIM_STATUS1_PARALYSIS;
				if (!SimIsImmuneToStatus1(bdb, st, atk, foe, stVal, false)) {
					foe->status1 = stVal;
					SimTryLumBerry(bdb, st, foeSide, foe);
				}
			}
			break;
		case SIM_GMAX_MALODOR:
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				struct PoketopiaSimMon* foe = SimGetActiveMonMut(st, foeSide, f);
				if (foe && !SimIsImmuneToStatus1(bdb, st, atk, foe, POKE_SIM_STATUS1_POISON, false)) {
					foe->status1 = POKE_SIM_STATUS1_POISON;
					SimTryLumBerry(bdb, st, foeSide, foe);
				}
			}
			break;
		case SIM_GMAX_SWEETNESS:
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				struct PoketopiaSimMon* ally = SimGetActiveMonMut(st, atkSide, f);
				if (ally) {
					ally->status1 = 0u;
					ally->toxicCounter = 0u;
				}
			}
			break;
		case SIM_GMAX_SANDBLAST:
		case SIM_GMAX_CENTIFERNO:
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				struct PoketopiaSimMon* foe = SimGetActiveMonMut(st, foeSide, f);
				if (foe) {
					foe->trapped = 1u;
				}
			}
			break;
		case SIM_GMAX_DEPLETION: {
			struct PoketopiaSimMon* tgt = SimGetActiveMonMut(st, defSide, defFlank);
			if (tgt && tgt->lastMove != 0u) {
				for (uint8_t m = 0u; m < POKE_AIB_MAX_MOVES; ++m) {
					if (tgt->moves[m] == tgt->lastMove) {
						tgt->pp[m] = (tgt->pp[m] > 2u) ? (uint8_t) (tgt->pp[m] - 2u) : 0u;
						break;
					}
				}
			}
			break;
		}
		case SIM_GMAX_GOLD_RUSH:
		case SIM_GMAX_CUDDLE:
		case SIM_GMAX_REPLENISH:
		case SIM_GMAX_MELTDOWN:
		case SIM_GMAX_TARTNESS:
		case SIM_GMAX_SMITE:
		case SIM_GMAX_ONE_BLOW:
		case SIM_GMAX_RAPID_FLOW:
		case SIM_GMAX_DRUM_SOLO:
		case SIM_GMAX_FIREBALL:
		case SIM_GMAX_HYDROSNIPE:
		default:
			break;
		}
		return;
	}

	switch (moveType) {
	case SIM_T_FIRE:     st->weather = POKE_SIM_WEATHER_SUN; st->weatherTurns = 5u; fieldChanged = true; break;
	case SIM_T_WATER:    st->weather = POKE_SIM_WEATHER_RAIN; st->weatherTurns = 5u; break;
	case SIM_T_ROCK:     st->weather = POKE_SIM_WEATHER_SAND; st->weatherTurns = 5u; break;
	case SIM_T_ICE:      st->weather = POKE_SIM_WEATHER_SNOW; st->weatherTurns = 5u; break;
	case SIM_T_ELECTRIC: st->terrain = POKE_SIM_TERRAIN_ELECTRIC; st->terrainTurns = 5u; fieldChanged = true; break;
	case SIM_T_GRASS:    st->terrain = POKE_SIM_TERRAIN_GRASSY; st->terrainTurns = 5u; fieldChanged = true; break;
	case SIM_T_PSYCHIC:  st->terrain = POKE_SIM_TERRAIN_PSYCHIC; st->terrainTurns = 5u; fieldChanged = true; break;
	case SIM_T_FAIRY:    st->terrain = POKE_SIM_TERRAIN_MISTY; st->terrainTurns = 5u; fieldChanged = true; break;
	case SIM_T_FIGHTING:
	case SIM_T_POISON:
	case SIM_T_GROUND:
	case SIM_T_FLYING:
	case SIM_T_STEEL: {
		uint8_t idx = (moveType == SIM_T_FIGHTING) ? 0u
			: ((moveType == SIM_T_STEEL) ? 1u
				: ((moveType == SIM_T_POISON) ? 2u
					: ((moveType == SIM_T_GROUND) ? 3u : 4u)));
		for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
			SimApplyStatStageChange(bdb, st, SimGetActiveMonMut(st, atkSide, f), idx, 1, true);
		}
		break;
	}
	case SIM_T_DRAGON:
	case SIM_T_GHOST:
	case SIM_T_BUG:
	case SIM_T_DARK:
	case SIM_T_NORMAL: {
		uint8_t idx = (moveType == SIM_T_DRAGON) ? 0u
			: ((moveType == SIM_T_GHOST) ? 1u
				: ((moveType == SIM_T_BUG) ? 2u
					: ((moveType == SIM_T_DARK) ? 3u : 4u)));
		for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
			SimApplyStatStageChangeFrom(bdb, st, atk, SimGetActiveMonMut(st, foeSide, f), idx, -1, false);
		}
		break;
	}
	default:
		break;
	}
	if (fieldChanged) {
		uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
		for (uint8_t s = 0u; s < 2u; ++s) {
			for (uint8_t f = 0u; f < maxFlanks; ++f) {
				struct PoketopiaSimMon* am = SimGetActiveMonMut(st, s, f);
				if (am) {
					SimTryTerrainSeed(bdb, st, am);
					SimTryParadoxBoost(bdb, st, am);
				}
			}
		}
	}
}

static bool SimCheckProtectRoll(struct PoketopiaSimMon* mon, uint32_t* rng, int8_t forcedOutcome2x) {
	if (mon->protectStreak == 0u) {
		mon->protectStreak = 1u;
		return true;
	}
	if (mon->protectStreak == 1u && forcedOutcome2x != 0) {
		if (forcedOutcome2x > 0) {
			mon->protectStreak = 2u;
			return true;
		}
		mon->protectStreak = 0u;
		return false;
	}
	uint32_t denom = 1u;
	for (uint8_t i = 0; i < mon->protectStreak && denom < 256u; ++i) {
		denom *= 3u;
	}
	bool ok = (NextXorshift32(rng) % denom) == 0u;
	if (ok) {
		if (mon->protectStreak < 6u) mon->protectStreak++;
	} else {
		mon->protectStreak = 0u;
	}
	return ok;
}

/*
 * Applies defensive immunity absorption/stat-boost side effects when an active
 * ability intercepts a matching type move (Lightning Rod / Storm Drain +1 SpA,
 * Motor Drive +1 Spe, Sap Sipper +1 Atk, Volt/Water Absorb / Dry Skin / Earth
 * Eater 1/4 baseMaxHp heal), honoring Mold Breaker and Ability Shield.
 * Returns true when an immunity ability intercepted the move.
 */
static bool SimApplyImmunityAbilityEffect(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	struct PoketopiaSimMon* def,
	uint8_t moveType) {
	if (!bdb || !st || !def || def->fainted || moveType == SIM_T_NONE) {
		return false;
	}
	const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
	uint16_t defSlots[2];
	uint8_t dn = SimGetActiveAbilitySlots(bdb, st, def, true, defSlots);
	bool breaksMold = atk && !SimMonHasAbilityShield(st, def) && SimAttackerBreaksMold(bdb, st, atk);
	for (uint8_t i = 0u; i < dn; ++i) {
		uint16_t dab = defSlots[i];
		if (breaksMold && SimIsMoldBreakable(bdb, dab)) {
			continue;
		}
		if ((moveType == SIM_T_ELECTRIC && SimIsAbility(dab, sa->lightningRod))
				|| (moveType == SIM_T_WATER && SimIsAbility(dab, sa->stormDrain))) {
			SimApplyStatStageChange(bdb, st, def, 2u, 1, true);
			return true;
		}
		if (moveType == SIM_T_ELECTRIC && SimIsAbility(dab, sa->motorDrive)) {
			SimApplyStatStageChange(bdb, st, def, 4u, 1, true);
			return true;
		}
		if (moveType == SIM_T_GRASS && SimIsAbility(dab, sa->sapSipper)) {
			SimApplyStatStageChange(bdb, st, def, 0u, 1, true);
			return true;
		}
		if ((moveType == SIM_T_ELECTRIC && SimIsAbility(dab, sa->voltAbsorb))
				|| (moveType == SIM_T_WATER && (SimIsAbility(dab, sa->waterAbsorb) || SimIsAbility(dab, sa->drySkin)))
				|| (moveType == SIM_T_GROUND && SimIsAbility(dab, sa->earthEater))) {
			uint16_t heal = (uint16_t) (SimRefMaxHp(def) / 4u);
			SimHealHp(def, heal ? heal : 1u);
			return true;
		}
	}
	return false;
}

/*
 * Returns true when `def` possesses an active, non-Mold-broken redirect ability
 * (POKE_AI_AFLAG_REDIRECT_ABILITY: Lightning Rod for Electric, Storm Drain for Water).
 */
static bool SimMonHasRedirectAbilityForType(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	const struct PoketopiaSimMon* def,
	uint8_t moveType) {
	if (!bdb || !st || !def || def->fainted || def->commanderBoosted == 2u) {
		return false;
	}
	if (moveType != SIM_T_ELECTRIC && moveType != SIM_T_WATER) {
		return false;
	}
	uint16_t defSlots[2];
	uint8_t dn = SimGetActiveAbilitySlots(bdb, st, def, true, defSlots);
	bool breaksMold = atk && !SimMonHasAbilityShield(st, def) && SimAttackerBreaksMold(bdb, st, atk);
	for (uint8_t i = 0u; i < dn; ++i) {
		uint16_t dab = defSlots[i];
		if (breaksMold && SimIsMoldBreakable(bdb, dab)) {
			continue;
		}
		if ((SimGetAbilityFlags(bdb, dab) & POKE_AI_AFLAG_REDIRECT_ABILITY) != 0ULL
				&& SimGetAbilityImmuneType(bdb, dab) == moveType) {
			return true;
		}
	}
	return false;
}

/*
 * Resolves Doubles single-target redirection for both damaging attacks and
 * single-target status moves:
 *   1. Honors Snipe Shot, Stalwart, and Propeller Tail bypasses.
 *   2. Applies Follow Me / Rage Powder / Spotlight (redirectKind 1/2) on foes.
 *   3. Applies Lightning Rod / Storm Drain (POKE_AI_AFLAG_REDIRECT_ABILITY) across
 *      all other active field battlers (opponents and ally in Doubles).
 * Returns true if the target (ts, tf) was redirected away from the original slot.
 */
static bool SimResolveDoublesSingleTarget(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint16_t moveId,
	uint8_t moveType,
	uint8_t* ioTargetSide,
	uint8_t* ioTargetFlank) {
	if (!bdb || !st || !ioTargetSide || !ioTargetFlank || st->format != POKE_AI_FORMAT_DOUBLES) {
		return false;
	}
	const struct PoketopiaSimMon* atk = SimGetActiveMon(st, atkSide, atkFlank);
	if (!atk) {
		return false;
	}
	const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
	if (moveId == SIM_MOVE_SNIPE_SHOT
			|| SimMonHasAbility(bdb, st, atk, sa->stalwart, true)
			|| SimMonHasAbility(bdb, st, atk, sa->propellerTail, true)) {
		return false;
	}
	uint8_t origSide = *ioTargetSide;
	uint8_t origFlank = *ioTargetFlank;
	uint32_t atkItFlags = SimGetActiveItemFlags(bdb, st, atk);

	/* 1. Follow Me / Rage Powder / Spotlight redirection on opposing side. */
	if (origSide != atkSide && origSide < 2u) {
		uint8_t altFlank = (uint8_t) (origFlank ^ 1u);
		const struct PoketopiaSimMon* redir = SimGetActiveMon(st, origSide, altFlank);
		if (redir && redir->commanderBoosted != 2u && redir->redirectKind != 0u) {
			bool powderImmune = (redir->redirectKind == 2u) && (
				SimMonHasType(atk, SIM_T_GRASS)
				|| (atkItFlags & POKE_AI_IFLAG_SAFETY_GOGGLES) != 0u
				|| SimMonHasAbilityFlag(bdb, st, atk, POKE_AI_AFLAG_POWDER_IMMUNE, true));
			if (!powderImmune) {
				*ioTargetFlank = altFlank;
				return true;
			}
		}
	}

	/* 2. Lightning Rod (Electric) & Storm Drain (Water) across all other active battlers. */
	if (moveType == SIM_T_ELECTRIC || moveType == SIM_T_WATER) {
		const struct PoketopiaSimMon* curDef = SimGetActiveMon(st, origSide, origFlank);
		if (curDef && SimMonHasRedirectAbilityForType(bdb, st, atk, curDef, moveType)) {
			return false; /* Already targeting a redirect-ability holder. */
		}
		uint8_t sideOrder[2] = { (uint8_t) (atkSide ^ 1u), atkSide };
		for (uint8_t si = 0u; si < 2u; ++si) {
			uint8_t cs = sideOrder[si];
			for (uint8_t cf = 0u; cf < POKE_SIM_MAX_FLANKS; ++cf) {
				if (cs == atkSide && cf == atkFlank) {
					continue;
				}
				const struct PoketopiaSimMon* cand = SimGetActiveMon(st, cs, cf);
				if (cand && SimMonHasRedirectAbilityForType(bdb, st, atk, cand, moveType)) {
					*ioTargetSide = cs;
					*ioTargetFlank = cf;
					return (cs != origSide || cf != origFlank);
				}
			}
		}
	}
	return false;
}

/* Handles Sitrus Berry (<=50%, 1/4) and 1/3 pinch berries (Figy..Iapapa, <=25% or <=50% with Gluttony). */
static void SimTryPinchBerry(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted || mon->item == 0u) {
		return;
	}
	const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;
	bool hasRipen = sa && SimMonHasAbility(bdb, st, mon, sa->ripen, true);
	if (mon->item == SIM_ITEM_SITRUS_BERRY) {
		/* Gen 8 / ROM parity: <=50% threshold checks current maxHp, heal uses non-Dynamax baseMaxHp. */
		if ((uint32_t) mon->curHp * 2u <= (uint32_t) mon->maxHp) {
			uint16_t refHp = SimRefMaxHp(mon);
			uint16_t heal = (uint16_t) (refHp / (hasRipen ? 2u : 4u));
			if (heal == 0u) heal = 1u;
			SimHealHp(mon, heal);
			SimConsumeMonItem(bdb, st, mon);
		}
		return;
	}
	if (mon->item >= SIM_ITEM_FIGY_BERRY && mon->item <= SIM_ITEM_IAPAPA_BERRY) {
		bool hasGluttony = sa && SimMonHasAbility(bdb, st, mon, sa->gluttony, true);
		uint32_t mult = hasGluttony ? 2u : 4u;
		if ((uint32_t) mon->curHp * mult <= (uint32_t) mon->maxHp) {
			uint16_t refHp = SimRefMaxHp(mon);
			uint32_t heal = hasRipen ? (((uint32_t) refHp * 2u) / 3u) : ((uint32_t) refHp / 3u);
			if (heal == 0u) heal = 1u;
			SimHealHp(mon, (uint16_t) (heal > 0xFFFFu ? 0xFFFFu : heal));
			SimConsumeMonItem(bdb, st, mon);
		}
	}
}

/*
 * Explicit per-slot outcome overrides for exact expected-value chance branching
 * in search. Value contract: 0 = normal RNG, +1 = force success/hit, -1 = force fail/miss.
 */
struct PoketopiaSimChanceOverride {
	int8_t protect2x[2][POKE_SIM_MAX_FLANKS]; /* [simSide][flank] when protectStreak == 1 */
	int8_t moveHit[2][POKE_SIM_MAX_FLANKS];   /* [simSide][flank] when 0 < effAcc < 100 */
};

static void SimExecuteStatusMove(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t tgtSide,
	uint8_t tgtFlank,
	uint16_t moveId,
	bool isMaxGuard,
	uint32_t* rng,
	const struct PoketopiaSimChanceOverride* chanceOv) {
	struct PoketopiaSimMon* atk = SimGetActiveMonMut(st, atkSide, atkFlank);
	if (!atk) {
		return;
	}
	if (isMaxGuard || SimIsSingleProtectMove(bdb, st, moveId)
			|| moveId == SIM_MOVE_WIDE_GUARD || moveId == SIM_MOVE_QUICK_GUARD) {
		int8_t forced2x = (!isMaxGuard && SimIsSingleProtectMove(bdb, st, moveId) && chanceOv)
			? chanceOv->protect2x[atkSide][atkFlank] : 0;
		if (SimCheckProtectRoll(atk, rng, forced2x)) {
			atk->protectedMove = isMaxGuard ? SIM_MOVE_MAX_GUARD : moveId;
		}
		return;
	}
	atk->protectStreak = 0u;
	uint8_t foeSide = (uint8_t) (atkSide ^ 1u);
	const struct PoketopiaAiMoveMeta* smm = SimGetMoveMeta(bdb, st, moveId);
	if (st->format == POKE_AI_FORMAT_DOUBLES && smm
			&& smm->targetKind == POKE_AI_MTARGET_SINGLE_FOE
			&& tgtSide != atkSide) {
		uint8_t statusType = SimCalcMoveType(bdb, st, atk, moveId, false);
		SimResolveDoublesSingleTarget(bdb, st, atkSide, atkFlank, moveId, statusType, &tgtSide, &tgtFlank);
	}
	struct PoketopiaSimMon* def = SimGetActiveMonMut(st, tgtSide, tgtFlank);
	const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;

	/* Good as Gold / Magic Bounce / Commander-hiding block opponent-targeted status moves. */
	bool foeBlockedByAbility = (def && tgtSide != atkSide && (def->commanderBoosted == 2u
		|| (sa && (SimDefHasAbility(bdb, st, atk, def, sa->goodAsGold)
			|| SimDefHasAbility(bdb, st, atk, def, sa->magicBounce)))));
	bool foeSideMagicBounce = false;
	if (sa) {
		uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
		for (uint8_t f = 0u; f < maxFlanks; ++f) {
			const struct PoketopiaSimMon* fm = SimGetActiveMon(st, foeSide, f);
			if (fm && SimDefHasAbility(bdb, st, atk, fm, sa->magicBounce)) {
				foeSideMagicBounce = true;
				break;
			}
		}
	}

	if (SimIsPhazeMove(moveId)) {
		if (!def || def->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX || foeBlockedByAbility) {
			return; /* Phazing fails against Dynamaxed / Good as Gold / Magic Bounce targets. */
		}
		uint8_t repl = SimFindBenchReplacement(st, tgtSide);
		if (repl != POKE_SIM_SLOT_NONE) {
			SimPerformSwitch(bdb, st, tgtSide, tgtFlank, repl, false, rng);
		}
		return;
	}

	switch (moveId) {
	case SIM_MOVE_STEALTH_ROCK: {
		uint8_t hs = foeSideMagicBounce ? atkSide : foeSide;
		st->sideStealthRock[hs] = 1u;
		break;
	}
	case SIM_MOVE_SPIKES: {
		uint8_t hs = foeSideMagicBounce ? atkSide : foeSide;
		if (st->sideSpikes[hs] < 3u) st->sideSpikes[hs]++;
		break;
	}
	case SIM_MOVE_TOXIC_SPIKES: {
		uint8_t hs = foeSideMagicBounce ? atkSide : foeSide;
		if (st->sideToxicSpikes[hs] < 2u) st->sideToxicSpikes[hs]++;
		break;
	}
	case SIM_MOVE_STICKY_WEB: {
		uint8_t hs = foeSideMagicBounce ? atkSide : foeSide;
		st->sideStickyWeb[hs] = 1u;
		break;
	}
	case SIM_MOVE_REFLECT: st->sideReflect[atkSide] = (SimGetActiveItemFlags(bdb, st, atk) & POKE_AI_IFLAG_LIGHT_CLAY) ? 8u : 5u; break;
	case SIM_MOVE_LIGHT_SCREEN: st->sideLightScreen[atkSide] = (SimGetActiveItemFlags(bdb, st, atk) & POKE_AI_IFLAG_LIGHT_CLAY) ? 8u : 5u; break;
	case SIM_MOVE_AURORA_VEIL:
		if (SimEffectiveWeather(bdb, st) == POKE_SIM_WEATHER_SNOW) {
			st->sideAuroraVeil[atkSide] = (SimGetActiveItemFlags(bdb, st, atk) & POKE_AI_IFLAG_LIGHT_CLAY) ? 8u : 5u;
		}
		break;
	case SIM_MOVE_TAILWIND: st->sideTailwind[atkSide] = 4u; break;
	case SIM_MOVE_TRICK_ROOM:
		st->trickRoomTurns = st->trickRoomTurns > 0u ? 0u : 5u;
		if (st->trickRoomTurns > 0u) {
			uint8_t mf = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
			for (uint8_t ts = 0u; ts < 2u; ++ts) {
				for (uint8_t tf = 0u; tf < mf; ++tf) {
					SimTryRoomService(bdb, st, SimGetActiveMonMut(st, ts, tf));
				}
			}
		}
		break;
	case SIM_MOVE_GRAVITY: st->gravityTurns = 5u; break;
	case SIM_MOVE_SUNNY_DAY:
		st->weather = POKE_SIM_WEATHER_SUN;
		st->weatherTurns = SimMonHasItem(bdb, st, atk, SIM_ITEM_HEAT_ROCK) ? 8u : 5u;
		for (uint8_t s = 0u; s < 2u; ++s) {
			for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
				SimTryParadoxBoost(bdb, st, SimGetActiveMonMut(st, s, f));
			}
		}
		break;
	case SIM_MOVE_RAIN_DANCE:
		st->weather = POKE_SIM_WEATHER_RAIN;
		st->weatherTurns = SimMonHasItem(bdb, st, atk, SIM_ITEM_DAMP_ROCK) ? 8u : 5u;
		break;
	case SIM_MOVE_SANDSTORM:
		st->weather = POKE_SIM_WEATHER_SAND;
		st->weatherTurns = SimMonHasItem(bdb, st, atk, SIM_ITEM_SMOOTH_ROCK) ? 8u : 5u;
		break;
	case SIM_MOVE_HAIL:
	case SIM_MOVE_SNOWSCAPE:
		st->weather = POKE_SIM_WEATHER_SNOW;
		st->weatherTurns = SimMonHasItem(bdb, st, atk, SIM_ITEM_ICY_ROCK) ? 8u : 5u;
		break;
	case SIM_MOVE_ELECTRIC_TERRAIN:
	case SIM_MOVE_GRASSY_TERRAIN:
	case SIM_MOVE_PSYCHIC_TERRAIN:
	case SIM_MOVE_MISTY_TERRAIN: {
		st->terrain = (moveId == SIM_MOVE_ELECTRIC_TERRAIN) ? POKE_SIM_TERRAIN_ELECTRIC
			: ((moveId == SIM_MOVE_GRASSY_TERRAIN) ? POKE_SIM_TERRAIN_GRASSY
				: ((moveId == SIM_MOVE_PSYCHIC_TERRAIN) ? POKE_SIM_TERRAIN_PSYCHIC : POKE_SIM_TERRAIN_MISTY));
		st->terrainTurns = 5u;
		uint8_t mf = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
		for (uint8_t ts = 0u; ts < 2u; ++ts) {
			for (uint8_t tf = 0u; tf < mf; ++tf) {
				struct PoketopiaSimMon* am = SimGetActiveMonMut(st, ts, tf);
				if (am) {
					SimTryTerrainSeed(bdb, st, am);
					SimTryParadoxBoost(bdb, st, am);
				}
			}
		}
		break;
	}
	case SIM_MOVE_HELPING_HAND:
		if (st->format == POKE_AI_FORMAT_DOUBLES) {
			struct PoketopiaSimMon* ally = SimGetActiveMonMut(st, atkSide, (uint8_t) (atkFlank ^ 1u));
			if (ally) ally->helpingHand = 1u;
		}
		break;
	case SIM_MOVE_COACHING:
		if (st->format == POKE_AI_FORMAT_DOUBLES) {
			struct PoketopiaSimMon* ally = SimGetActiveMonMut(st, atkSide, (uint8_t) (atkFlank ^ 1u));
			if (ally) {
				static const int8_t kCoach[5] = { 1, 1, 0, 0, 0 };
				SimApplyMultiStageBundle(bdb, st, ally, kCoach, true);
			}
		}
		break;
	case SIM_MOVE_DECORATE:
		if (st->format == POKE_AI_FORMAT_DOUBLES) {
			struct PoketopiaSimMon* ally = SimGetActiveMonMut(st, atkSide, (uint8_t) (atkFlank ^ 1u));
			if (ally) {
				static const int8_t kDeco[5] = { 2, 0, 2, 0, 0 };
				SimApplyMultiStageBundle(bdb, st, ally, kDeco, true);
			}
		}
		break;
	case SIM_MOVE_FOLLOW_ME: atk->redirectKind = 1u; break;
	case SIM_MOVE_RAGE_POWDER: atk->redirectKind = 2u; break;
	case SIM_MOVE_SPOTLIGHT:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility) {
			def->redirectKind = 1u;
		}
		break;
	case SIM_MOVE_SWORDS_DANCE: SimApplyStatStageChange(bdb, st, atk, 0u, 2, true); break;
	case SIM_MOVE_NASTY_PLOT: SimApplyStatStageChange(bdb, st, atk, 2u, 2, true); break;
	case SIM_MOVE_TAIL_GLOW: SimApplyStatStageChange(bdb, st, atk, 2u, 3, true); break;
	case SIM_MOVE_IRON_DEFENSE: SimApplyStatStageChange(bdb, st, atk, 1u, 2, true); break;
	case SIM_MOVE_AMNESIA: SimApplyStatStageChange(bdb, st, atk, 3u, 2, true); break;
	case SIM_MOVE_AGILITY: SimApplyStatStageChange(bdb, st, atk, 4u, 2, true); break;
	case SIM_MOVE_WORK_UP: {
		static const int8_t kWu[5] = { 1, 0, 1, 0, 0 };
		SimApplyMultiStageBundle(bdb, st, atk, kWu, true);
		break;
	}
	case SIM_MOVE_CALM_MIND: {
		static const int8_t kCm[5] = { 0, 0, 1, 1, 0 };
		SimApplyMultiStageBundle(bdb, st, atk, kCm, true);
		break;
	}
	case SIM_MOVE_BULK_UP: {
		static const int8_t kBu[5] = { 1, 1, 0, 0, 0 };
		SimApplyMultiStageBundle(bdb, st, atk, kBu, true);
		break;
	}
	case SIM_MOVE_DRAGON_DANCE: {
		static const int8_t kDd[5] = { 1, 0, 0, 0, 1 };
		SimApplyMultiStageBundle(bdb, st, atk, kDd, true);
		break;
	}
	case SIM_MOVE_QUIVER_DANCE: {
		static const int8_t kQd[5] = { 0, 0, 1, 1, 1 };
		SimApplyMultiStageBundle(bdb, st, atk, kQd, true);
		break;
	}
	case SIM_MOVE_VICTORY_DANCE: {
		static const int8_t kVd[5] = { 1, 1, 0, 0, 1 };
		SimApplyMultiStageBundle(bdb, st, atk, kVd, true);
		break;
	}
	case SIM_MOVE_SHELL_SMASH: {
		static const int8_t kSs[5] = { 2, -1, 2, -1, 2 };
		SimApplyMultiStageBundle(bdb, st, atk, kSs, true);
		break;
	}
	case SIM_MOVE_BELLY_DRUM: {
		uint16_t cost = (uint16_t) (atk->maxHp / 2u);
		if (cost > 0u && atk->curHp > cost && atk->statStages[0] < 6) {
			atk->curHp = (uint16_t) (atk->curHp - cost);
			int8_t need = (int8_t) (6 - atk->statStages[0]);
			SimApplyStatStageChange(bdb, st, atk, 0u, need, true);
			if (SimIsItemActive(bdb, st, atk) && !SimIsUnnerveBlocked(bdb, st, atkSide)) {
				SimTryPinchBerry(bdb, st, atk);
			}
		}
		break;
	}
	case SIM_MOVE_CLANGOROUS_SOUL: {
		uint16_t cost = (uint16_t) (atk->maxHp / 3u);
		if (cost > 0u && atk->curHp > cost) {
			atk->curHp = (uint16_t) (atk->curHp - cost);
			static const int8_t kCs[5] = { 1, 1, 1, 1, 1 };
			SimApplyMultiStageBundle(bdb, st, atk, kCs, true);
			if (!atk->fainted && SimMonHasItem(bdb, st, atk, SIM_ITEM_THROAT_SPRAY)) {
				if (SimApplyStatStageChange(bdb, st, atk, 2u, 1, true)) {
					SimConsumeMonItem(bdb, st, atk);
				}
			}
		}
		break;
	}
	case SIM_MOVE_CONVERSION: {
		const struct PoketopiaAiMoveMeta* m0 = SimGetMoveMeta(bdb, st, atk->moves[0]);
		if (m0 && m0->type != SIM_T_NONE && m0->type != SIM_T_MYSTERY) {
			atk->type1 = m0->type;
			atk->type2 = m0->type;
		}
		break;
	}
	case SIM_MOVE_STOCKPILE:
		if (atk->stockpileCount < 3u) {
			atk->stockpileCount++;
			static const int8_t kStp[5] = { 0, 1, 0, 1, 0 };
			SimApplyMultiStageBundle(bdb, st, atk, kStp, true);
		}
		break;
	case SIM_MOVE_FOCUS_ENERGY:
		if (atk->bonusCritStages < 2u) {
			atk->bonusCritStages = 2u;
		}
		break;
	case SIM_MOVE_SPLASH:
		/* Base Splash has no effect; Z-Splash Attack +3 runs in SimApplyStatusZEffect. */
		break;
	case SIM_MOVE_PERISH_SONG: {
		uint8_t mf = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
		for (uint8_t ts = 0u; ts < 2u; ++ts) {
			for (uint8_t tf = 0u; tf < mf; ++tf) {
				struct PoketopiaSimMon* tm = SimGetActiveMonMut(st, ts, tf);
				if (tm && tm->perishTurns == 0u
						&& !(sa && SimMonHasAbility(bdb, st, tm, sa->soundproof, true))) {
					tm->perishTurns = 4u;
				}
			}
		}
		break;
	}
	case SIM_MOVE_MEMENTO:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility) {
			SimApplyStatStageChangeFrom(bdb, st, atk, def, 0u, -2, false);
			SimApplyStatStageChangeFrom(bdb, st, atk, def, 2u, -2, false);
			SimDealDirectDamage(atk, atk->curHp);
		}
		break;
	case SIM_MOVE_HEALING_WISH:
		st->sideZReplacementHeal[atkSide] |= 3u;
		SimDealDirectDamage(atk, atk->curHp);
		break;
	case SIM_MOVE_BATON_PASS: {
		uint8_t repl = SimFindBenchReplacement(st, atkSide);
		if (repl != POKE_SIM_SLOT_NONE) {
			SimPerformBatonPass(bdb, st, atkSide, atkFlank, repl, rng);
		}
		break;
	}
	case SIM_MOVE_GEOMANCY: {
		int8_t boost = 1;
		if ((SimGetActiveItemFlags(bdb, st, atk) & POKE_AI_IFLAG_POWER_HERB) != 0u) {
			SimConsumeMonItem(bdb, st, atk);
			boost = 2;
		}
		int8_t kGeo[5] = { 0, 0, boost, boost, boost };
		SimApplyMultiStageBundle(bdb, st, atk, kGeo, true);
		break;
	}
	case SIM_MOVE_CURSE:
		if (!SimMonHasType(atk, SIM_T_GHOST)) {
			static const int8_t kCurse[5] = { 1, 1, 0, 0, -1 };
			SimApplyMultiStageBundle(bdb, st, atk, kCurse, true);
		}
		break;
	case SIM_MOVE_DESTINY_BOND:
		atk->destinyBond = 1u;
		break;
	case SIM_MOVE_WISH:
		if (st->sideWishTurns[atkSide][atkFlank] == 0u) {
			st->sideWishTurns[atkSide][atkFlank] = 2u;
			st->sideWishHeal[atkSide][atkFlank] = (uint16_t) (SimRefMaxHp(atk) / 2u);
		}
		break;
	case SIM_MOVE_REST:
		if (atk->curHp < atk->maxHp && atk->healBlockTurns == 0u
				&& !SimIsImmuneToStatus1(bdb, st, atk, atk, 2u, false)) {
			atk->curHp = atk->maxHp;
			atk->status1 = 2u;
			atk->toxicCounter = 0u;
			SimTryLumBerry(bdb, st, atkSide, atk);
		}
		break;
	case SIM_MOVE_LUNAR_BLESSING:
		for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
			struct PoketopiaSimMon* ally = SimGetActiveMonMut(st, atkSide, f);
			if (ally) {
				uint16_t h = (uint16_t) (SimRefMaxHp(ally) / 4u);
				SimHealHp(ally, h ? h : 1u);
				ally->status1 = 0u;
				ally->toxicCounter = 0u;
			}
		}
		break;
	case SIM_MOVE_RECOVER:
	case SIM_MOVE_ROOST:
	case SIM_MOVE_SLACK_OFF:
	case SIM_MOVE_SOFT_BOILED:
	case SIM_MOVE_SYNTHESIS:
	case SIM_MOVE_MOONLIGHT:
	case SIM_MOVE_MORNING_SUN:
		SimHealHp(atk, (uint16_t) (atk->maxHp / 2u));
		break;
	case SIM_MOVE_SUBSTITUTE: {
		uint16_t cost = (uint16_t) (atk->maxHp / 4u);
		if (atk->substituteHp == 0u && cost > 0u && atk->curHp > cost) {
			atk->curHp = (uint16_t) (atk->curHp - cost);
			atk->substituteHp = cost;
		}
		break;
	}
	case SIM_MOVE_HAZE:
		for (uint8_t s = 0; s < 2u; ++s) {
			for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
				struct PoketopiaSimMon* m = SimGetActiveMonMut(st, s, f);
				if (m) memset(m->statStages, 0, sizeof(m->statStages));
			}
		}
		break;
	case SIM_MOVE_DEFOG:
		if (foeBlockedByAbility) break;
		for (uint8_t s = 0; s < 2u; ++s) {
			st->sideStealthRock[s] = 0u;
			st->sideSteelsurge[s] = 0u;
			st->sideSpikes[s] = 0u;
			st->sideToxicSpikes[s] = 0u;
			st->sideStickyWeb[s] = 0u;
		}
		st->sideReflect[foeSide] = 0u;
		st->sideLightScreen[foeSide] = 0u;
		st->sideAuroraVeil[foeSide] = 0u;
		break;
	case SIM_MOVE_TAUNT:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility) {
			def->tauntTurns = 3u;
			SimTryMentalHerb(bdb, st, def);
		}
		break;
	case SIM_MOVE_ENCORE:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility && def->lastMove != 0u
				&& def->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX) {
			def->encoreTurns = 3u;
			def->encoredMove = def->lastMove;
			SimTryMentalHerb(bdb, st, def);
		}
		break;
	case SIM_MOVE_DISABLE:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility && def->lastMove != 0u) {
			def->disableTurns = 4u;
			def->disabledMove = def->lastMove;
			SimTryMentalHerb(bdb, st, def);
		}
		break;
	case SIM_MOVE_WILL_O_WISP:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility
				&& !SimIsImmuneToStatus1(bdb, st, atk, def, POKE_SIM_STATUS1_BURN, false)) {
			def->status1 = POKE_SIM_STATUS1_BURN;
			SimTryLumBerry(bdb, st, tgtSide, def);
		}
		break;
	case SIM_MOVE_TOXIC:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility
				&& !SimIsImmuneToStatus1(bdb, st, atk, def, POKE_SIM_STATUS1_TOXIC_POISON, false)) {
			def->status1 = POKE_SIM_STATUS1_TOXIC_POISON;
			def->toxicCounter = 1u;
			SimTryLumBerry(bdb, st, tgtSide, def);
		}
		break;
	case SIM_MOVE_THUNDER_WAVE:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility) {
			if (SimApplyImmunityAbilityEffect(bdb, st, atk, def, SIM_T_ELECTRIC)) {
				break;
			}
			if (!SimMonHasType(def, SIM_T_GROUND)
					&& !SimIsImmuneToStatus1(bdb, st, atk, def, POKE_SIM_STATUS1_PARALYSIS, false)) {
				def->status1 = POKE_SIM_STATUS1_PARALYSIS;
				SimTryLumBerry(bdb, st, tgtSide, def);
			}
		}
		break;
	case SIM_MOVE_GLARE:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility
				&& !SimIsImmuneToStatus1(bdb, st, atk, def, POKE_SIM_STATUS1_PARALYSIS, false)) {
			def->status1 = POKE_SIM_STATUS1_PARALYSIS;
			SimTryLumBerry(bdb, st, tgtSide, def);
		}
		break;
	case SIM_MOVE_SPORE:
	case SIM_MOVE_SLEEP_POWDER:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility
				&& !SimIsImmuneToStatus1(bdb, st, atk, def, 2u, true)) {
			def->status1 = 2u;
			SimTryLumBerry(bdb, st, tgtSide, def);
		}
		break;
	case SIM_MOVE_HYPNOSIS:
	case SIM_MOVE_SING: {
		bool blockedBySound = (moveId == SIM_MOVE_SING && sa
			&& SimDefHasAbility(bdb, st, atk, def, sa->soundproof));
		if (def && def->protectedMove == 0u && !foeBlockedByAbility && !blockedBySound
				&& !SimIsImmuneToStatus1(bdb, st, atk, def, 2u, false)) {
			uint16_t effAcc = SimCalcAccuracyInternal(bdb, st, atkSide, atkFlank, tgtSide, tgtFlank, moveId, false);
			int8_t ovHit = chanceOv ? chanceOv->moveHit[atkSide][atkFlank] : 0;
			bool hitOk = (effAcc == 0u || effAcc >= 100u)
				? true
				: ((ovHit > 0) ? true : ((ovHit < 0) ? false : ((NextXorshift32(rng) % 100u) < effAcc)));
			if (hitOk) {
				def->status1 = 2u;
				SimTryLumBerry(bdb, st, tgtSide, def);
			} else if (SimMonHasItem(bdb, st, atk, SIM_ITEM_BLUNDER_POLICY)) {
				if (SimApplyStatStageChange(bdb, st, atk, 4u, 2, true)) {
					SimConsumeMonItem(bdb, st, atk);
				}
			}
		}
		break;
	}
	case SIM_MOVE_YAWN:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility
				&& def->status1 == 0u && def->yawnTurns == 0u
				&& !SimIsImmuneToStatus1(bdb, st, atk, def, 2u, false)) {
			def->yawnTurns = 2u;
		}
		break;
	case SIM_MOVE_LEECH_SEED:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility
				&& !SimMonHasType(def, SIM_T_GRASS)) {
			def->leechSeeded = 1u;
		}
		break;
	case SIM_MOVE_PAIN_SPLIT:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility) {
			uint32_t avg = ((uint32_t) atk->curHp + (uint32_t) def->curHp) / 2u;
			if (avg == 0u) avg = 1u;
			if (atk->healBlockTurns == 0u || avg < atk->curHp) {
				atk->curHp = (uint16_t) (avg > atk->maxHp ? atk->maxHp : avg);
			}
			if (def->healBlockTurns == 0u || avg < def->curHp) {
				def->curHp = (uint16_t) (avg > def->maxHp ? def->maxHp : avg);
			}
		}
		break;
	case SIM_MOVE_STRENGTH_SAP:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility) {
			uint32_t heal = SimApplyStage(def->stats[0] ? def->stats[0] : 1u, def->statStages[0]);
			if (SimApplyStatStageChangeFrom(bdb, st, atk, def, 0u, -1, false)) {
				if (SimMonHasItem(bdb, st, atk, SIM_ITEM_BIG_ROOT)) {
					uint16_t bp = SimGetBalanceItemParam(bdb, st, SIM_ITEM_BIG_ROOT);
					heal = (heal * (100u + (bp ? bp : 30u))) / 100u;
				}
				SimHealHp(atk, (uint16_t) (heal > 0xFFFFu ? 0xFFFFu : heal));
			}
		}
		break;
	case SIM_MOVE_TRICK:
	case SIM_MOVE_SWITCHEROO:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility
				&& (atk->item == 0u || !SimIsUnknockableItem(bdb, atk))
				&& (def->item == 0u || !SimIsUnknockableItem(bdb, def))) {
			uint16_t tmp = atk->item;
			atk->item = def->item;
			def->item = tmp;
		}
		break;
	case SIM_MOVE_CHILLY_RECEPTION: {
		st->weather = POKE_SIM_WEATHER_SNOW;
		st->weatherTurns = SimMonHasItem(bdb, st, atk, SIM_ITEM_ICY_ROCK) ? 8u : 5u;
		uint8_t repl = SimFindBenchReplacement(st, atkSide);
		if (repl != POKE_SIM_SLOT_NONE) {
			SimPerformSwitch(bdb, st, atkSide, atkFlank, repl, false, rng);
		}
		break;
	}
	case SIM_MOVE_PARTING_SHOT:
		if (def && def->protectedMove == 0u && !foeBlockedByAbility) {
			SimApplyStatStageChangeFrom(bdb, st, atk, def, 0u, -1, false);
			SimApplyStatStageChangeFrom(bdb, st, atk, def, 2u, -1, false);
			uint8_t repl = SimFindBenchReplacement(st, atkSide);
			if (repl != POKE_SIM_SLOT_NONE) {
				SimPerformSwitch(bdb, st, atkSide, atkFlank, repl, false, rng);
			}
		}
		break;
	default:
		break;
	}
}

/* Returns true when the attack connected (hit defender or Substitute), false if missed/immune/0x-blocked. */
static bool SimExecuteHitOnTarget(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t defSide,
	uint8_t defFlank,
	uint16_t moveId,
	uint8_t moveType,
	const struct PoketopiaAiMoveMeta* mm,
	bool isZMove,
	bool isMaxMove,
	bool defAlreadyActed,
	uint8_t spreadTargetCount,
	uint32_t* rng,
	struct PoketopiaSimStepTrace* trace,
	int8_t forcedHit) {
	struct PoketopiaSimMon* atk = SimGetActiveMonMut(st, atkSide, atkFlank);
	struct PoketopiaSimMon* def = SimGetActiveMonMut(st, defSide, defFlank);
	if (!atk || !def || !mm) {
		return false;
	}
	const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;
	uint8_t effWeather = SimEffectiveWeather(bdb, st);

	/* Power Herb / charge-turn pre-boosts (Meteor Beam / Electro Shot +1 SpA). */
	if (!isZMove && !isMaxMove) {
		bool hasPowerHerb = (SimGetActiveItemFlags(bdb, st, atk) & POKE_AI_IFLAG_POWER_HERB) != 0u;
		if (moveId == SIM_MOVE_METEOR_BEAM) {
			SimApplyStatStageChange(bdb, st, atk, 2u, 1, true);
			if (hasPowerHerb) SimConsumeMonItem(bdb, st, atk);
		} else if (moveId == SIM_MOVE_ELECTRO_SHOT) {
			SimApplyStatStageChange(bdb, st, atk, 2u, 1, true);
			if (hasPowerHerb && effWeather != POKE_SIM_WEATHER_RAIN) SimConsumeMonItem(bdb, st, atk);
		} else if ((moveId == SIM_MOVE_SOLAR_BEAM || moveId == SIM_MOVE_SOLAR_BLADE)
				&& hasPowerHerb && effWeather != POKE_SIM_WEATHER_SUN) {
			SimConsumeMonItem(bdb, st, atk);
		} else if (moveId == SIM_MOVE_SKY_ATTACK && hasPowerHerb) {
			SimConsumeMonItem(bdb, st, atk);
		}
	}

	uint8_t gimmickArg = isZMove ? POKE_AIB_ROM_GIMMICK_Z_MOVE
		: (isMaxMove ? POKE_AIB_ROM_GIMMICK_DYNAMAX : POKE_AIB_ROM_GIMMICK_NONE);
	uint32_t rollPct = 85u + (NextXorshift32(rng) % 16u);
	uint16_t dmg = 0u;
	struct PoketopiaSimDamageResult calc;
	SimCalcDamageCore(bdb, st, atkSide, atkFlank, defSide, defFlank, moveId, gimmickArg, false,
		rollPct, spreadTargetCount, &dmg, &calc);

	/* Protect / Wide Guard / Max Guard must block before absorption abilities (Venom Cloak) can heal. */
	if (calc.protectScale256 == 0u) {
		SimRecordDamageLog(trace, atkSide, atkFlank, defSide, defFlank, moveId,
			0u, calc.typeEffX4, calc.protectScale256, calc.effectivePower, true);
		return false;
	}

	/* Venom Cloak absorbs incoming Poison-type moves (healing 1/4 baseMaxHp, ignorable by Mold Breaker). */
	if (sa && moveType == SIM_T_POISON
			&& SimDefHasAbility(bdb, st, atk, def, sa->customVenomCloak)) {
		uint16_t heal = (uint16_t) (SimRefMaxHp(def) / 4u);
		if (heal == 0u) heal = 1u;
		SimHealHp(def, heal);
		SimRecordDamageLog(trace, atkSide, atkFlank, defSide, defFlank, moveId,
			0u, 0u, calc.protectScale256, calc.effectivePower, true);
		return false;
	}

	if (calc.typeEffX4 == 0u) {
		/* Trigger Lightning Rod / Storm Drain (+1 SpA), Motor Drive (+1 Spe), Sap Sipper (+1 Atk), or absorb heal. */
		SimApplyImmunityAbilityEffect(bdb, st, atk, def, moveType);
		SimRecordDamageLog(trace, atkSide, atkFlank, defSide, defFlank, moveId,
			0u, calc.typeEffX4, calc.protectScale256, calc.effectivePower, true);
		return false;
	}

	/* Accuracy check skipped for Z-Moves and Max Moves (both always hit). */
	if (!isZMove && !isMaxMove) {
		uint16_t effAcc = SimCalcAccuracyInternal(bdb, st, atkSide, atkFlank, defSide, defFlank, moveId, defAlreadyActed);
		if (effAcc > 0u && effAcc < 100u) {
			bool missed = (forcedHit > 0)
				? false
				: ((forcedHit < 0) ? true : ((NextXorshift32(rng) % 100u) >= effAcc));
			if (missed) {
				if (SimMonHasItem(bdb, st, atk, SIM_ITEM_BLUNDER_POLICY)) {
					if (SimApplyStatStageChange(bdb, st, atk, 4u, 2, true)) {
						SimConsumeMonItem(bdb, st, atk);
					}
				}
				SimRecordDamageLog(trace, atkSide, atkFlank, defSide, defFlank, moveId,
					0u, calc.typeEffX4, calc.protectScale256, calc.effectivePower, true);
				return false;
			}
		}
	}

	/* OHKO moves fail against Sturdy / Last Spark (unless bypassed by Mold Breaker). */
	if (!isZMove && !isMaxMove && SimIsOhkoMove(moveId) && sa
			&& (SimDefHasAbility(bdb, st, atk, def, sa->sturdy)
				|| SimDefHasAbility(bdb, st, atk, def, sa->customLastSpark))) {
		SimRecordDamageLog(trace, atkSide, atkFlank, defSide, defFlank, moveId,
			0u, calc.typeEffX4, calc.protectScale256, calc.effectivePower, true);
		return false;
	}

	uint8_t totalHits = SimCalcMoveHitCount(bdb, st, atk, moveId, isZMove, isMaxMove, rng);
	bool isPhys = (mm->category == POKE_AI_CAT_PHYSICAL);
	bool isContact = !isZMove && !isMaxMove && (mm->flags & POKE_AI_MFLAG_CONTACT) != 0ULL
		&& !SimMonHasItem(bdb, st, atk, SIM_ITEM_PUNCHING_GLOVE);
	bool atkMagicGuard = sa && SimMonHasAbility(bdb, st, atk, sa->magicGuard, true);
	bool sheerForceActive = !isZMove && !isMaxMove && sa
		&& SimMonHasAbility(bdb, st, atk, sa->sheerForce, true)
		&& SimMoveHasSheerForceBoost(moveId, mm)
		&& !((st->balanceModeMask & POKE_AI_BALANCE_MASK_CHAMPIONS) != 0u && moveId == SIM_MOVE_FREEZE_DRY);

	uint32_t totalDmgDealt = 0u;
	bool lastHitSub = false;
	for (uint8_t hit = 0u; hit < totalHits; ++hit) {
		if (hit > 0u) {
			uint32_t hRoll = 85u + (NextXorshift32(rng) % 16u);
			SimCalcDamageCore(bdb, st, atkSide, atkFlank, defSide, defFlank, moveId, gimmickArg, false,
				hRoll, spreadTargetCount, &dmg, &calc);
			if (moveId == SIM_MOVE_TRIPLE_AXEL) {
				uint32_t scaled = (uint32_t) dmg * (uint32_t) (hit + 1u);
				dmg = (uint16_t) (scaled > 0xFFFFu ? 0xFFFFu : scaled);
			}
		}
		if (dmg == 0u) {
			dmg = 1u;
		}

		/* Consume Resist Berry on first hit so multi-hit moves only halve hit 1. */
		if (hit == 0u && SimIsItemActive(bdb, st, def) && !SimIsUnnerveBlocked(bdb, st, defSide)) {
			uint8_t rbType = SimGetResistBerryType(def->item);
			if (rbType != SIM_T_NONE && rbType == moveType && (rbType == SIM_T_NORMAL || calc.typeEffX4 >= 8u)) {
				SimConsumeMonItem(bdb, st, def);
			}
		}

		uint16_t prevDefHp = def->curHp;
		bool hitSub = false;
		if (def->substituteHp > 0u) {
			hitSub = true;
			if (dmg >= def->substituteHp) {
				def->substituteHp = 0u;
			} else {
				def->substituteHp = (uint16_t) (def->substituteHp - dmg);
			}
		} else {
			uint32_t defItemFlags = SimGetActiveItemFlags(bdb, st, def);
			bool hasSturdy = sa && (SimDefHasAbility(bdb, st, atk, def, sa->sturdy)
				|| SimDefHasAbility(bdb, st, atk, def, sa->customLastSpark));
			bool hasSash = ((defItemFlags & POKE_AI_IFLAG_FOCUS_SASH) != 0u) || hasSturdy;
			if (hasSash && def->curHp == def->maxHp && def->maxHp > 1u && dmg >= def->curHp) {
				dmg = (uint16_t) (def->curHp - 1u);
				if (!hasSturdy && (defItemFlags & POKE_AI_IFLAG_FOCUS_SASH)) {
					SimConsumeMonItem(bdb, st, def);
				}
			}
			SimDealDirectDamage(def, dmg);
			totalDmgDealt += dmg;
		}
		lastHitSub = hitSub;

		/* Contact hazards on defender (Rocky Helmet 1/6, Rough Skin / Iron Barbs 1/8, Static, Flame Body). */
		if (!hitSub && isContact && !atk->fainted) {
			if (!atkMagicGuard && SimMonHasItem(bdb, st, def, SIM_ITEM_ROCKY_HELMET)) {
				uint16_t rh = (uint16_t) (SimRefMaxHp(atk) / 6u);
				SimDealDirectDamage(atk, rh ? rh : 1u);
			}
			if (!atk->fainted && !atkMagicGuard && sa
					&& (SimMonHasAbility(bdb, st, def, sa->roughSkin, true)
						|| SimMonHasAbility(bdb, st, def, sa->ironBarbs, true))) {
				uint16_t rs = (uint16_t) (SimRefMaxHp(atk) / 8u);
				SimDealDirectDamage(atk, rs ? rs : 1u);
			}
			if (!atk->fainted && sa && SimMonHasAbility(bdb, st, def, sa->staticAb, true)
					&& !SimIsImmuneToStatus1(bdb, st, def, atk, POKE_SIM_STATUS1_PARALYSIS, false)
					&& (NextXorshift32(rng) % 10u) < 3u) {
				atk->status1 = POKE_SIM_STATUS1_PARALYSIS;
				SimTryLumBerry(bdb, st, atkSide, atk);
			}
			if (!atk->fainted && sa && SimMonHasAbility(bdb, st, def, sa->flameBody, true)
					&& !SimIsImmuneToStatus1(bdb, st, def, atk, POKE_SIM_STATUS1_BURN, false)
					&& (NextXorshift32(rng) % 10u) < 3u) {
				atk->status1 = POKE_SIM_STATUS1_BURN;
				SimTryLumBerry(bdb, st, atkSide, atk);
			}
		}

		/* Per-hit defender reactive abilities & items (Toxic Debris, Stamina, Weak Armor, Thermal Exchange, Electromorphosis, Seed Sower, Berserk). */
		if (!hitSub) {
			if (isPhys && sa && SimMonHasAbility(bdb, st, def, sa->toxicDebris, true)
					&& st->sideToxicSpikes[atkSide] < 2u) {
				st->sideToxicSpikes[atkSide]++;
			}
			if (!def->fainted) {
				if (sa && SimMonHasAbility(bdb, st, def, sa->stamina, true)) {
					SimApplyStatStageChange(bdb, st, def, 1u, 1, true);
				}
				if (isPhys && sa && SimMonHasAbility(bdb, st, def, sa->weakArmor, true)) {
					SimApplyStatStageChange(bdb, st, def, 1u, -1, true);
					SimApplyStatStageChange(bdb, st, def, 4u, 2, true);
				}
				if (moveType == SIM_T_FIRE && sa && SimMonHasAbility(bdb, st, def, sa->thermalExchange, true)) {
					SimApplyStatStageChange(bdb, st, def, 0u, 1, true);
				}
				if (sa && SimMonHasAbility(bdb, st, def, sa->electromorphosis, true)) {
					def->chargeBoost = 1u;
				}
				if (sa && SimMonHasAbility(bdb, st, def, sa->seedSower, true)) {
					st->terrain = POKE_SIM_TERRAIN_GRASSY;
					st->terrainTurns = 5u;
					for (uint8_t s = 0u; s < 2u; ++s) {
						for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
							SimTryTerrainSeed(bdb, st, SimGetActiveMonMut(st, s, f));
						}
					}
				}
				if (sa && SimMonHasAbility(bdb, st, def, sa->berserk, true)
						&& (uint32_t) prevDefHp * 2u > (uint32_t) def->maxHp
						&& (uint32_t) def->curHp * 2u <= (uint32_t) def->maxHp) {
					SimApplyStatStageChange(bdb, st, def, 2u, 1, true);
				}
				/* Weakness Policy: +2 Atk / +2 SpA and consumed on SE hit (works on ally!). */
				if (calc.typeEffX4 >= 8u && (SimGetActiveItemFlags(bdb, st, def) & POKE_AI_IFLAG_WEAKNESS_POLICY)) {
					SimConsumeMonItem(bdb, st, def);
					static const int8_t kWp[5] = { 2, 0, 2, 0, 0 };
					SimApplyMultiStageBundle(bdb, st, def, kWp, true);
				}
				/* Type-absorb stat items: +2 under Balance Items vs vanilla +1. */
				if (SimIsItemActive(bdb, st, def)) {
					int8_t boost = (int8_t) (SimGetBalanceItemParam(bdb, st, def->item) ? SimGetBalanceItemParam(bdb, st, def->item) : 1u);
					if (def->item == SIM_ITEM_ABSORB_BULB && moveType == SIM_T_WATER) {
						SimApplyStatStageChange(bdb, st, def, 2u, boost, true);
						SimConsumeMonItem(bdb, st, def);
					} else if (def->item == SIM_ITEM_CELL_BATTERY && moveType == SIM_T_ELECTRIC) {
						SimApplyStatStageChange(bdb, st, def, 0u, boost, true);
						SimConsumeMonItem(bdb, st, def);
					} else if (def->item == SIM_ITEM_LUMINOUS_MOSS && moveType == SIM_T_WATER) {
						SimApplyStatStageChange(bdb, st, def, 3u, boost, true);
						SimConsumeMonItem(bdb, st, def);
					} else if (def->item == SIM_ITEM_SNOWBALL && moveType == SIM_T_ICE) {
						SimApplyStatStageChange(bdb, st, def, 0u, boost, true);
						SimConsumeMonItem(bdb, st, def);
					}
				}
				if (SimIsItemActive(bdb, st, def) && !SimIsUnnerveBlocked(bdb, st, defSide)) {
					SimTryPinchBerry(bdb, st, def);
				}
			}
		}

		if (def->fainted || atk->fainted) {
			break;
		}
	}

	uint16_t loggedDmg = (uint16_t) (totalDmgDealt > 0xFFFFu ? 0xFFFFu : (totalDmgDealt ? totalDmgDealt : dmg));
	SimRecordDamageLog(trace, atkSide, atkFlank, defSide, defFlank, moveId,
		loggedDmg, calc.typeEffX4, calc.protectScale256, calc.effectivePower, false);

	/* Consume Charge / Electromorphosis once an Electric attack executes. */
	if (atk->chargeBoost && moveType == SIM_T_ELECTRIC) {
		atk->chargeBoost = 0u;
	}

	/* Drain recovery (with Big Root 1.3x vanilla / 1.5x Balance Items) & Shell Bell. */
	if (!lastHitSub && totalDmgDealt > 0u && !atk->fainted) {
		uint8_t drainPct = (!isZMove && !isMaxMove) ? SimGetMoveDrainPct(moveId) : 0u;
		if (drainPct > 0u) {
			uint32_t heal = (totalDmgDealt * drainPct + 50u) / 100u;
			if (SimMonHasItem(bdb, st, atk, SIM_ITEM_BIG_ROOT)) {
				uint16_t bp = SimGetBalanceItemParam(bdb, st, SIM_ITEM_BIG_ROOT);
				heal = (heal * (100u + (bp ? bp : 30u))) / 100u;
			}
			SimHealHp(atk, (uint16_t) (heal ? (heal > 0xFFFFu ? 0xFFFFu : heal) : 1u));
		}
		if (SimMonHasItem(bdb, st, atk, SIM_ITEM_SHELL_BELL)) {
			uint16_t div = SimGetBalanceItemParam(bdb, st, SIM_ITEM_SHELL_BELL);
			if (div == 0u) div = 8u;
			uint16_t heal = (uint16_t) (totalDmgDealt / div);
			if (heal > 0u) {
				SimHealHp(atk, heal);
			}
		}
	}

	/* Move recoil (Double-Edge, Flare Blitz, Brave Bird, Wave Crash, Wood Hammer, Head Smash, Wild Charge, Steel Beam). */
	if (!lastHitSub && totalDmgDealt > 0u && !atk->fainted && !isZMove && !isMaxMove) {
		uint8_t recDiv = SimGetMoveRecoilDiv(moveId);
		if (recDiv > 0u && !atkMagicGuard
				&& !(sa && SimMonHasAbility(bdb, st, atk, sa->rockHead, true))) {
			uint32_t rec = totalDmgDealt / recDiv;
			SimDealDirectDamage(atk, (uint16_t) (rec ? (rec > 0xFFFFu ? 0xFFFFu : rec) : 1u));
		} else if (moveId == SIM_MOVE_STEEL_BEAM && !atkMagicGuard) {
			uint16_t sbRec = (uint16_t) ((SimRefMaxHp(atk) + 1u) / 2u);
			SimDealDirectDamage(atk, sbRec ? sbRec : 1u);
		}
	}
	if (!isZMove && !isMaxMove && moveId == SIM_MOVE_FLING && !atk->fainted
			&& atk->item != 0u && !SimIsUnknockableItem(bdb, atk)) {
		SimConsumeMonItem(bdb, st, atk);
	}

	/* Throat Spray triggers (+1 SpA, consumed) on sound moves. */
	if (!atk->fainted && !isZMove && !isMaxMove && (mm->flags & POKE_AI_MFLAG_SOUND) != 0ULL
			&& SimMonHasItem(bdb, st, atk, SIM_ITEM_THROAT_SPRAY)) {
		if (SimApplyStatStageChange(bdb, st, atk, 2u, 1, true)) {
			SimConsumeMonItem(bdb, st, atk);
		}
	}

	/* Self stat changes from attacking moves (always apply on hit). */
	if (!atk->fainted && !isZMove && !isMaxMove) {
		switch (moveId) {
		case SIM_MOVE_CLOSE_COMBAT:
		case SIM_MOVE_ARMOR_CANNON: {
			static const int8_t kCc[5] = { 0, -1, 0, -1, 0 };
			SimApplyMultiStageBundle(bdb, st, atk, kCc, true);
			break;
		}
		case SIM_MOVE_SUPERPOWER: {
			static const int8_t kSp[5] = { -1, -1, 0, 0, 0 };
			SimApplyMultiStageBundle(bdb, st, atk, kSp, true);
			break;
		}
		case SIM_MOVE_DRACO_METEOR:
		case SIM_MOVE_LEAF_STORM:
		case SIM_MOVE_OVERHEAT:
		case SIM_MOVE_PSYCHO_BOOST:
		case SIM_MOVE_FLEUR_CANNON:
			SimApplyStatStageChange(bdb, st, atk, 2u, -2, true);
			break;
		case SIM_MOVE_MAKE_IT_RAIN:
			SimApplyStatStageChange(bdb, st, atk, 2u,
				(st->balanceModeMask & POKE_AI_BALANCE_MASK_CHAMPIONS) ? -2 : -1, true);
			break;
		case SIM_MOVE_V_CREATE: {
			static const int8_t kVc[5] = { 0, -1, 0, -1, -1 };
			SimApplyMultiStageBundle(bdb, st, atk, kVc, true);
			break;
		}
		case SIM_MOVE_SCALE_SHOT: {
			static const int8_t kSc[5] = { 0, -1, 0, 0, 1 };
			SimApplyMultiStageBundle(bdb, st, atk, kSc, true);
			break;
		}
		case SIM_MOVE_RAPID_SPIN:
			st->sideStealthRock[atkSide] = 0u;
			st->sideSteelsurge[atkSide] = 0u;
			st->sideSpikes[atkSide] = 0u;
			st->sideToxicSpikes[atkSide] = 0u;
			st->sideStickyWeb[atkSide] = 0u;
			SimApplyStatStageChange(bdb, st, atk, 4u, 1, true);
			break;
		case SIM_MOVE_MORTAL_SPIN:
			st->sideStealthRock[atkSide] = 0u;
			st->sideSteelsurge[atkSide] = 0u;
			st->sideSpikes[atkSide] = 0u;
			st->sideToxicSpikes[atkSide] = 0u;
			st->sideStickyWeb[atkSide] = 0u;
			break;
		default:
			break;
		}
	}

	/* Secondary effects on non-substitute hit against living defender. */
	if (!lastHitSub && !def->fainted) {
		bool covertCloak = (SimGetActiveItemFlags(bdb, st, def) & POKE_AI_IFLAG_COVERT_CLOAK) != 0u;

		/* Fake Out flinches on turn 0 unless Dynamaxed, Covert Cloak, or anti-flinch. */
		if (!isZMove && !isMaxMove && !covertCloak && !sheerForceActive
				&& def->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX
				&& ((mm->flags & POKE_AI_MFLAG_FAKE_OUT) != 0ULL || moveId == SIM_MOVE_FAKE_OUT)) {
			bool antiFlinch = sa && (
				SimDefHasAbility(bdb, st, atk, def, sa->innerFocus)
				|| SimDefHasAbility(bdb, st, atk, def, sa->customIronWill));
			if (!antiFlinch && bdb && !SimAttackerBreaksMold(bdb, st, atk)) {
				antiFlinch = SimMonHasAbilityFlag(bdb, st, def, POKE_AI_AFLAG_ANTI_FLINCH, true);
			}
			if (!antiFlinch) {
				def->flinched = 1u;
			}
		}

		/* Guaranteed secondary debuffs & conditions (blocked by Covert Cloak / Sheer Force). */
		if (!isZMove && !isMaxMove && !covertCloak && !sheerForceActive) {
			switch (moveId) {
			case SIM_MOVE_ICY_WIND:
			case SIM_MOVE_ELECTROWEB:
				SimApplyStatStageChangeFrom(bdb, st, atk, def, 4u, -1, false);
				break;
			case SIM_MOVE_SNARL:
			case SIM_MOVE_MYSTICAL_FIRE:
			case SIM_MOVE_SPIRIT_BREAK:
			case SIM_MOVE_STRUGGLE_BUG:
				SimApplyStatStageChangeFrom(bdb, st, atk, def, 2u, -1, false);
				break;
			case SIM_MOVE_BREAKING_SWIPE:
			case SIM_MOVE_CHILLING_WATER:
				SimApplyStatStageChangeFrom(bdb, st, atk, def, 0u, -1, false);
				break;
			case SIM_MOVE_PSYCHIC_NOISE:
				def->healBlockTurns = 2u;
				break;
			case SIM_MOVE_SALT_CURE:
				def->saltCured = 1u;
				break;
			case SIM_MOVE_MORTAL_SPIN:
				if (!SimIsImmuneToStatus1(bdb, st, atk, def, POKE_SIM_STATUS1_POISON, false)) {
					def->status1 = POKE_SIM_STATUS1_POISON;
					SimTryLumBerry(bdb, st, defSide, def);
				}
				break;
			default:
				break;
			}
		}

		if (!isZMove && !isMaxMove && moveId == SIM_MOVE_CLEAR_SMOG) {
			memset(def->statStages, 0, sizeof(def->statStages));
		}
		if (!isZMove && !isMaxMove && moveId == SIM_MOVE_KNOCK_OFF && def->item != 0u
				&& !SimIsUnknockableItem(bdb, def)) {
			SimConsumeMonItem(bdb, st, def);
		}
		if (!isZMove && !isMaxMove && SimIsPhazeMove(moveId)
				&& def->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX) {
			uint8_t repl = SimFindBenchReplacement(st, defSide);
			if (repl != POKE_SIM_SLOT_NONE) {
				SimPerformSwitch(bdb, st, defSide, defFlank, repl, false, rng);
			}
		}
		/* Eject Button triggers after non-Sheer-Force direct damage to a living defender. */
		if (totalDmgDealt > 0u && !sheerForceActive && !def->fainted
				&& SimMonHasItem(bdb, st, def, SIM_ITEM_EJECT_BUTTON)) {
			def->ejectButtonPending = 1u;
		}
		/* Champions Mode lets Sheer Force still trigger Red Card; vanilla suppresses it. */
		bool redCardAllowed = !sheerForceActive || ((st->balanceModeMask & POKE_AI_BALANCE_MASK_CHAMPIONS) != 0u);
		if (!isZMove && !isMaxMove && redCardAllowed && SimMonHasItem(bdb, st, def, SIM_ITEM_RED_CARD)
				&& atk->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX && !atk->fainted) {
			SimConsumeMonItem(bdb, st, def);
			uint8_t repl = SimFindBenchReplacement(st, atkSide);
			if (repl != POKE_SIM_SLOT_NONE) {
				SimPerformSwitch(bdb, st, atkSide, atkFlank, repl, false, rng);
			}
		}
		/* Exclusive Z-Move secondary effects on hit. */
		if (isZMove && !def->fainted) {
			enum SimExclusiveZKind exZ = SimMatchExclusiveZMove(atk->species, atk->item, moveId, NULL, NULL);
			if (exZ == SIM_EXZ_STOKED_SPARKSURFER
					&& !SimIsImmuneToStatus1(bdb, st, atk, def, POKE_SIM_STATUS1_PARALYSIS, false)) {
				def->status1 = POKE_SIM_STATUS1_PARALYSIS;
				SimTryLumBerry(bdb, st, defSide, def);
			}
		}
	}
	/* Exclusive Z-Move field effects (apply even if defender fainted). */
	if (isZMove) {
		enum SimExclusiveZKind exZ = SimMatchExclusiveZMove(atk->species, atk->item, moveId, NULL, NULL);
		if (exZ == SIM_EXZ_GENESIS_SUPERNOVA) {
			st->terrain = POKE_SIM_TERRAIN_PSYCHIC;
			st->terrainTurns = 5u;
			uint8_t mf = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
			for (uint8_t ts = 0u; ts < 2u; ++ts) {
				for (uint8_t tf = 0u; tf < mf; ++tf) {
					struct PoketopiaSimMon* am = SimGetActiveMonMut(st, ts, tf);
					if (am) {
						SimTryTerrainSeed(bdb, st, am);
						SimTryParadoxBoost(bdb, st, am);
					}
				}
			}
		} else if (exZ == SIM_EXZ_SPLINTERED_STORMSHARDS) {
			st->terrain = POKE_SIM_TERRAIN_NONE;
			st->terrainTurns = 0u;
		}
	}

	/* On defender KO: free any Commander Tatsugiri, Destiny Bond retaliation, and KO boost abilities. */
	if (def->fainted) {
		if (def->commanderBoosted == 1u && st->format == POKE_AI_FORMAT_DOUBLES) {
			struct PoketopiaSimMon* defAlly = SimGetActiveMonMut(st, defSide, (uint8_t) (defFlank ^ 1u));
			if (defAlly && defAlly->commanderBoosted == 2u) {
				defAlly->commanderBoosted = 0u;
			}
		}
		if (def->destinyBond && !atk->fainted && atkSide != defSide) {
			SimDealDirectDamage(atk, atk->curHp);
		}
		if (!atk->fainted && atkSide != defSide && sa) {
			if (SimMonHasAbility(bdb, st, atk, sa->moxie, true)
					|| SimMonHasAbility(bdb, st, atk, sa->chillingNeigh, true)) {
				SimApplyStatStageChange(bdb, st, atk, 0u, 1, true);
			}
			if (SimMonHasAbility(bdb, st, atk, sa->grimNeigh, true)) {
				SimApplyStatStageChange(bdb, st, atk, 2u, 1, true);
			}
			if (SimMonHasAbility(bdb, st, atk, sa->beastBoost, true)) {
				uint8_t bestIdx = 0u;
				uint16_t bestStat = 0u;
				for (uint8_t k = 0u; k < 5u; ++k) {
					if (atk->stats[k] > bestStat) {
						bestStat = atk->stats[k];
						bestIdx = k;
					}
				}
				SimApplyStatStageChange(bdb, st, atk, bestIdx, 1, true);
			}
		}
		if (sa) {
			uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
			for (uint8_t s = 0u; s < 2u; ++s) {
				for (uint8_t f = 0u; f < maxFlanks; ++f) {
					struct PoketopiaSimMon* m = SimGetActiveMonMut(st, s, f);
					if (m && SimMonHasAbility(bdb, st, m, sa->soulHeart, true)) {
						SimApplyStatStageChange(bdb, st, m, 2u, 1, true);
					}
				}
			}
		}
	}

	if (isMaxMove) {
		SimApplyMaxMoveSecondary(bdb, st, atkSide, atkFlank, defSide, defFlank, moveType, rng);
	}
	return true;
}

struct SimOrderSlot {
	uint8_t side;
	uint8_t flank;
	uint8_t partySlot;
	int8_t priority;
	uint8_t custapFirst;
	uint8_t laggingLast;
	uint16_t speed;
	uint32_t tieRoll;
	bool valid;
	bool useZMove;
	uint16_t moveId;
};

static void SimSortTurnOrder(struct SimOrderSlot order[4], uint8_t count, bool trickRoom) {
	for (uint8_t i = 0; i < count; ++i) {
		for (uint8_t j = (uint8_t) (i + 1u); j < count; ++j) {
			bool swap = false;
			if (order[j].priority != order[i].priority) {
				swap = order[j].priority > order[i].priority;
			} else if (order[j].custapFirst != order[i].custapFirst) {
				swap = order[j].custapFirst > order[i].custapFirst;
			} else if (order[j].laggingLast != order[i].laggingLast) {
				swap = order[j].laggingLast < order[i].laggingLast;
			} else if (order[j].speed != order[i].speed) {
				swap = trickRoom
					? (order[j].speed < order[i].speed)
					: (order[j].speed > order[i].speed);
			} else if (order[j].tieRoll > order[i].tieRoll) {
				swap = true;
			}
			if (swap) {
				struct SimOrderSlot tmp = order[i];
				order[i] = order[j];
				order[j] = tmp;
			}
		}
	}
}

static void SimApplyEndOfTurn(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st) {
	uint8_t effWeather = SimEffectiveWeather(bdb, st);
	const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;

	/* 1. Decrement & compact 4-slot G-Max non-type residual queue BEFORE damage (matches ROM ENDTURN_VARIOUS). */
	for (uint8_t s = 0u; s < 2u; ++s) {
		uint8_t count = st->sideGmaxNonTypeCount[s];
		if (count > POKE_SIM_GMAX_RESIDUAL_MAX) count = POKE_SIM_GMAX_RESIDUAL_MAX;
		uint8_t writeIdx = 0u;
		for (uint8_t j = 0u; j < count; ++j) {
			if (st->sideGmaxNonTypeTimer[s][j] > 1u) {
				st->sideGmaxNonTypeType[s][writeIdx] = st->sideGmaxNonTypeType[s][j];
				st->sideGmaxNonTypeTimer[s][writeIdx] = (uint8_t) (st->sideGmaxNonTypeTimer[s][j] - 1u);
				writeIdx++;
			}
		}
		for (uint8_t j = writeIdx; j < POKE_SIM_GMAX_RESIDUAL_MAX; ++j) {
			st->sideGmaxNonTypeType[s][j] = SIM_T_NONE;
			st->sideGmaxNonTypeTimer[s][j] = 0u;
		}
		st->sideGmaxNonTypeCount[s] = writeIdx;
	}

	/* 2. Wish healing (matches ROM ENDTURN_WISH). */
	for (uint8_t s = 0u; s < 2u; ++s) {
		for (uint8_t f = 0u; f < maxFlanks; ++f) {
			if (st->sideWishTurns[s][f] > 0u && --st->sideWishTurns[s][f] == 0u) {
				struct PoketopiaSimMon* m = SimGetActiveMonMut(st, s, f);
				if (m && st->sideWishHeal[s][f] > 0u) {
					SimHealHp(m, st->sideWishHeal[s][f]);
				}
				st->sideWishHeal[s][f] = 0u;
			}
		}
	}

	/* 3. Per-mon EoT healing, G-Max residual FIFO ticks, status/weather/Salt Cure/Leech Seed/Yawn/Orbs. */
	for (uint8_t s = 0u; s < 2u; ++s) {
		uint8_t oppSide = (uint8_t) (s ^ 1u);
		for (uint8_t f = 0u; f < maxFlanks; ++f) {
			struct PoketopiaSimMon* mon = SimGetActiveMonMut(st, s, f);
			if (!mon) continue;

			uint16_t refHp = SimRefMaxHp(mon);
			bool magicGuard = sa && SimMonHasAbility(bdb, st, mon, sa->magicGuard, true);

			/* G-Max Wildfire / Vine Lash / Cannonade / Volcalith FIFO ticks (1/6 baseMaxHp each). */
			if (!magicGuard && st->sideGmaxNonTypeCount[s] > 0u) {
				for (uint8_t g = 0u; g < st->sideGmaxNonTypeCount[s] && !mon->fainted; ++g) {
					uint8_t gType = st->sideGmaxNonTypeType[s][g];
					if (gType != SIM_T_NONE && !SimMonHasType(mon, gType)) {
						uint16_t chip = (uint16_t) (refHp / 6u);
						SimDealDirectDamage(mon, chip ? chip : 1u);
					}
				}
			}
			if (mon->fainted) continue;

			if (SimMonHasItem(bdb, st, mon, SIM_ITEM_LEFTOVERS)) {
				uint16_t h = (uint16_t) (refHp / 16u);
				SimHealHp(mon, h ? h : 1u);
			} else if (SimMonHasItem(bdb, st, mon, SIM_ITEM_BLACK_SLUDGE)) {
				uint16_t amt = (uint16_t) (refHp / (SimMonHasType(mon, SIM_T_POISON) ? 16u : 8u));
				if (amt == 0u) amt = 1u;
				if (SimMonHasType(mon, SIM_T_POISON)) SimHealHp(mon, amt);
				else if (!magicGuard) SimDealDirectDamage(mon, amt);
			}

			/* Solar Bloom heals 1/16 baseMaxHp at end of turn under Sun (without Utility Umbrella). */
			if (!mon->fainted && sa && effWeather == POKE_SIM_WEATHER_SUN
					&& !SimMonHasItem(bdb, st, mon, SIM_ITEM_UTILITY_UMBRELLA)
					&& SimMonHasAbility(bdb, st, mon, sa->customSolarBloom, true)
					&& mon->curHp < mon->maxHp) {
				uint16_t h = (uint16_t) (refHp / 16u);
				SimHealHp(mon, h ? h : 1u);
			}

			/* Leech Seed 1/8 drain (skipped by Magic Guard). */
			if (!mon->fainted && mon->leechSeeded && !magicGuard) {
				uint16_t ls = (uint16_t) (refHp / 8u);
				if (ls == 0u) ls = 1u;
				SimDealDirectDamage(mon, ls);
				struct PoketopiaSimMon* drainer = SimGetActiveMonMut(st, oppSide, (f < maxFlanks) ? f : 0u);
				if (!drainer) drainer = SimGetActiveMonMut(st, oppSide, 0u);
				if (drainer) {
					uint32_t heal = ls;
					if (SimMonHasItem(bdb, st, drainer, SIM_ITEM_BIG_ROOT)) {
						uint16_t bp = SimGetBalanceItemParam(bdb, st, SIM_ITEM_BIG_ROOT);
						heal = (heal * (100u + (bp ? bp : 30u))) / 100u;
					}
					SimHealHp(drainer, (uint16_t) (heal > 0xFFFFu ? 0xFFFFu : heal));
				}
			}

			/* Poison Heal restores 1/8 baseMaxHp instead of taking poison chip! */
			bool isPoisoned = (mon->status1 & (POKE_SIM_STATUS1_POISON | POKE_SIM_STATUS1_TOXIC_POISON)) != 0u;
			bool hasPoisonHeal = sa && isPoisoned && SimMonHasAbility(bdb, st, mon, sa->poisonHeal, true);
			if (!mon->fainted && hasPoisonHeal) {
				uint16_t h = (uint16_t) (refHp / 8u);
				SimHealHp(mon, h ? h : 1u);
			} else if (!mon->fainted && !magicGuard) {
				if (mon->status1 & POKE_SIM_STATUS1_BURN) {
					uint16_t chip = (uint16_t) (refHp / 16u);
					SimDealDirectDamage(mon, chip ? chip : 1u);
				} else if (mon->status1 & POKE_SIM_STATUS1_POISON) {
					uint16_t chip = (uint16_t) (refHp / 8u);
					SimDealDirectDamage(mon, chip ? chip : 1u);
				} else if (mon->status1 & POKE_SIM_STATUS1_TOXIC_POISON) {
					uint8_t c = mon->toxicCounter ? mon->toxicCounter : 1u;
					uint16_t chip = (uint16_t) (((uint32_t) refHp * c) / 16u);
					SimDealDirectDamage(mon, chip ? chip : 1u);
					if (mon->toxicCounter < 15u) mon->toxicCounter++;
				}
			}

			/* Sandstorm chip (blocked by Rock/Ground/Steel, Magic Guard, Safety Goggles, Overcoat). */
			if (!mon->fainted && !magicGuard && effWeather == POKE_SIM_WEATHER_SAND
					&& !SimMonHasType(mon, SIM_T_ROCK)
					&& !SimMonHasType(mon, SIM_T_GROUND)
					&& !SimMonHasType(mon, SIM_T_STEEL)
					&& (SimGetActiveItemFlags(bdb, st, mon) & POKE_AI_IFLAG_SAFETY_GOGGLES) == 0u
					&& !(bdb && SimMonHasAbilityFlag(bdb, st, mon, POKE_AI_AFLAG_POWDER_IMMUNE, true))) {
				uint16_t chip = (uint16_t) (refHp / 16u);
				SimDealDirectDamage(mon, chip ? chip : 1u);
			}

			/* Salt Cure chip (Champions: 1/16 or 1/8 vs Water/Steel; vanilla: 1/8 or 1/4). */
			if (!mon->fainted && !magicGuard && mon->saltCured) {
				bool waterOrSteel = SimMonHasType(mon, SIM_T_WATER) || SimMonHasType(mon, SIM_T_STEEL);
				bool champs = (st->balanceModeMask & POKE_AI_BALANCE_MASK_CHAMPIONS) != 0u;
				uint32_t div = champs ? (waterOrSteel ? 8u : 16u) : (waterOrSteel ? 4u : 8u);
				uint16_t chip = (uint16_t) (refHp / div);
				SimDealDirectDamage(mon, chip ? chip : 1u);
			}

			/* Bad Dreams 1/8 chip on sleeping mon when foe has Bad Dreams. */
			if (!mon->fainted && !magicGuard && (mon->status1 & POKE_SIM_STATUS1_SLEEP_MASK) != 0u && sa) {
				bool foeBadDreams = false;
				for (uint8_t of = 0u; of < maxFlanks; ++of) {
					const struct PoketopiaSimMon* foe = SimGetActiveMon(st, oppSide, of);
					if (foe && SimMonHasAbility(bdb, st, foe, sa->badDreams, true)) {
						foeBadDreams = true;
						break;
					}
				}
				if (foeBadDreams) {
					uint16_t chip = (uint16_t) (refHp / 8u);
					SimDealDirectDamage(mon, chip ? chip : 1u);
				}
			}

			/* Yawn countdown -> Sleep. */
			if (!mon->fainted && mon->yawnTurns > 0u && --mon->yawnTurns == 0u) {
				if (!SimIsImmuneToStatus1(bdb, st, NULL, mon, 2u, false)) {
					mon->status1 = 2u;
					SimTryLumBerry(bdb, st, s, mon);
				}
			}

			/* Perish Song 3-turn countdown -> faint on 0. */
			if (!mon->fainted && mon->perishTurns > 0u && --mon->perishTurns == 0u) {
				SimDealDirectDamage(mon, mon->curHp);
			}

			/* Toxic Orb / Flame Orb end-of-turn activation (vital for Poison Heal, Toxic Boost, Guts). */
			if (!mon->fainted && mon->status1 == 0u) {
				if (SimMonHasItem(bdb, st, mon, SIM_ITEM_TOXIC_ORB)
						&& !SimIsImmuneToStatus1(bdb, st, NULL, mon, POKE_SIM_STATUS1_TOXIC_POISON, false)) {
					mon->status1 = POKE_SIM_STATUS1_TOXIC_POISON;
					mon->toxicCounter = 1u;
				} else if (SimMonHasItem(bdb, st, mon, SIM_ITEM_FLAME_ORB)
						&& !SimIsImmuneToStatus1(bdb, st, NULL, mon, POKE_SIM_STATUS1_BURN, false)) {
					mon->status1 = POKE_SIM_STATUS1_BURN;
				}
			}

			if (!mon->fainted) {
				SimTryLumBerry(bdb, st, s, mon);
				if (mon->tauntTurns > 0u) mon->tauntTurns--;
				if (mon->throatChopTurns > 0u) mon->throatChopTurns--;
				if (mon->slowStartTurns > 0u) mon->slowStartTurns--;
				if (mon->healBlockTurns > 0u) mon->healBlockTurns--;
				if (mon->encoreTurns > 0u && --mon->encoreTurns == 0u) mon->encoredMove = 0u;
				if (mon->disableTurns > 0u && --mon->disableTurns == 0u) mon->disabledMove = 0u;
				if (mon->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX && mon->dynamaxTurns > 0u) {
					mon->dynamaxTurns--;
					if (mon->dynamaxTurns == 0u) {
						SimUndoDynamax(mon);
					}
				}
				mon->protectedMove = 0u;
				mon->flinched = 0u;
				mon->helpingHand = 0u;
				mon->redirectKind = 0u;
				if (mon->turnsOnField < 255u) mon->turnsOnField++;
			}
		}
	}

	if (st->weatherTurns > 0u && --st->weatherTurns == 0u) st->weather = POKE_SIM_WEATHER_NONE;
	if (st->terrainTurns > 0u && --st->terrainTurns == 0u) st->terrain = POKE_SIM_TERRAIN_NONE;
	if (st->trickRoomTurns > 0u) st->trickRoomTurns--;
	if (st->gravityTurns > 0u) st->gravityTurns--;
	if (st->magicRoomTurns > 0u) st->magicRoomTurns--;
	for (uint8_t s = 0u; s < 2u; ++s) {
		if (st->sideReflect[s] > 0u) st->sideReflect[s]--;
		if (st->sideLightScreen[s] > 0u) st->sideLightScreen[s]--;
		if (st->sideAuroraVeil[s] > 0u) st->sideAuroraVeil[s]--;
		if (st->sideTailwind[s] > 0u) st->sideTailwind[s]--;
	}
}

static bool PoketopiaSimStepTurnTraceInternal(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	const struct PoketopiaSimJointAction* act,
	uint32_t* rngState,
	struct PoketopiaSimStepTrace* trace,
	const struct PoketopiaSimChanceOverride* chanceOv) {
	if (!bdb || !st || !act) {
		return false;
	}
	if (st->format != POKE_AI_FORMAT_SINGLES && st->format != POKE_AI_FORMAT_DOUBLES) {
		return false;
	}
	if (trace) {
		memset(trace, 0, sizeof(*trace));
	}

	uint32_t localRng = (uint32_t) st->turnNumber * 2654435761u + 0x9E3779B9u;
	uint32_t* rng = rngState ? rngState : &localRng;
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;

	/* Clear turn-local protection/flinch/helpingHand/redirect flags before processing turn actions. */
	for (uint8_t s = 0; s < 2u; ++s) {
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			struct PoketopiaSimMon* m = SimGetActiveMonMut(st, s, f);
			if (m) {
				m->protectedMove = 0u;
				m->flinched = 0u;
				m->helpingHand = 0u;
				m->redirectKind = 0u;
			}
		}
	}

	/* Phase 0a: Execute switches before gimmick activation and moves. */
	for (uint8_t s = 0; s < 2u; ++s) {
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			const struct PoketopiaSimSlotAction* sa = &act->actions[s][f];
			if (sa->actionType == POKE_SIM_ACT_SWITCH) {
				SimPerformSwitch(bdb, st, s, f, sa->switchPartySlot, true, rng);
			}
		}
	}

	/* Phase 0b: Activate Mega/Ultra Burst/Dynamax/Tera BEFORE sorting Speed! */
	struct SimOrderSlot order[4];
	uint8_t orderCount = 0u;
	bool hasActed[2][POKE_SIM_MAX_FLANKS];
	memset(hasActed, 0, sizeof(hasActed));
	for (uint8_t s = 0; s < 2u; ++s) {
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			const struct PoketopiaSimSlotAction* sa = &act->actions[s][f];
			if (sa->actionType != POKE_SIM_ACT_MOVE) {
				continue;
			}
			struct PoketopiaSimMon* mon = SimGetActiveMonMut(st, s, f);
			if (!mon) {
				continue;
			}
			bool useZ = false;
			if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_MEGA
					|| sa->gimmickReq == POKE_AIB_ROM_GIMMICK_ULTRA_BURST) {
				SimTryMegaOrUltraBurst(bdb, st, s, mon, sa->gimmickReq);
			} else if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_DYNAMAX) {
				SimTryActivateDynamax(st, s, mon);
			} else if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_TERA) {
				SimTryActivateTera(bdb, st, s, mon);
			} else if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE) {
				/* Defer Z-Move consumption to Phase 2 after flinch/sleep/KO/AV checks. */
				useZ = SimCanUseZMove(bdb, st, s, mon);
			}

			uint16_t mvId = (sa->moveSlot < POKE_AIB_MAX_MOVES) ? mon->moves[sa->moveSlot] : 0u;
			if (mvId == 0u) {
				continue;
			}
			/* Enforce Encore redirect when not bypassed by Z-Move or Dynamax. */
			bool isDmax = (mon->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX);
			if (!useZ && !isDmax && mon->encoreTurns > 0u && mon->encoredMove != 0u) {
				mvId = mon->encoredMove;
			}

			struct SimOrderSlot* slot = &order[orderCount++];
			slot->side = s;
			slot->flank = f;
			slot->partySlot = st->activeIdx[s][f];
			slot->priority = SimCalcMovePriority(bdb, st, mon, mvId, isDmax);
			slot->custapFirst = mon->fastEaterCustap ? 1u : 0u;
			slot->laggingLast = SimMonHasItem(bdb, st, mon, SIM_ITEM_LAGGING_TAIL) ? 1u : 0u;
			slot->speed = PoketopiaSimCalcEffectiveSpeed(bdb, st, s, f);
			slot->tieRoll = NextXorshift32(rng);
			slot->valid = true;
			slot->useZMove = useZ;
			slot->moveId = mvId;
		}
	}

	/* Phase 1: Sort move execution order using post-Mega/post-Dynamax effective Speed. */
	SimSortTurnOrder(order, orderCount, st->trickRoomTurns > 0u);

	if (trace) {
		trace->turnOrderCount = orderCount;
		for (uint8_t i = 0; i < orderCount; ++i) {
			const struct PoketopiaSimMon* m = SimGetActiveMon(st, order[i].side, order[i].flank);
			trace->turnOrder[i].side = order[i].side;
			trace->turnOrder[i].flank = order[i].flank;
			trace->turnOrder[i].species = m ? m->species : 0u;
			trace->turnOrder[i].speed = order[i].speed;
			trace->turnOrder[i].priority = order[i].priority;
			trace->turnOrder[i].actionType = POKE_SIM_ACT_MOVE;
			trace->turnOrder[i].moveId = order[i].moveId;
			trace->turnOrder[i].executed = 0u;
		}
	}

	/* Phase 2: Execute sorted move actions. */
	for (uint8_t i = 0; i < orderCount; ++i) {
		uint8_t s = order[i].side;
		uint8_t f = order[i].flank;
		/* Skip if this slot was phazed/switched out earlier in the turn so the replacement does not inherit the queued action. */
		if (st->activeIdx[s][f] != order[i].partySlot) {
			continue;
		}
		struct PoketopiaSimMon* atk = SimGetActiveMonMut(st, s, f);
		if (!atk || atk->commanderBoosted == 2u) {
			continue;
		}
		/* Consume Fast Eater's armed Custap flag once this turn slot runs. */
		if (order[i].custapFirst) {
			atk->fastEaterCustap = 0u;
		}
		if (atk->flinched) {
			continue;
		}
		if ((atk->status1 & POKE_SIM_STATUS1_SLEEP_MASK) != 0u) {
			uint8_t rem = (uint8_t) (atk->status1 & POKE_SIM_STATUS1_SLEEP_MASK);
			if (rem > 1u) {
				atk->status1 = (atk->status1 & ~POKE_SIM_STATUS1_SLEEP_MASK) | (uint32_t) (rem - 1u);
				continue;
			}
			atk->status1 &= ~POKE_SIM_STATUS1_SLEEP_MASK;
		}
		if (atk->status1 & POKE_SIM_STATUS1_FREEZE) {
			if ((NextXorshift32(rng) % 5u) != 0u) continue;
			atk->status1 &= ~POKE_SIM_STATUS1_FREEZE;
		}
		if ((atk->status1 & POKE_SIM_STATUS1_PARALYSIS) && (NextXorshift32(rng) % 4u) == 0u) {
			continue;
		}

		uint16_t mvId = order[i].moveId;
		bool useZ = order[i].useZMove;
		bool isDmax = (atk->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX);
		const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, mvId);
		if (!mm) {
			continue;
		}
		/* Executing a move resets the voluntary switch streak. */
		st->consecutiveSwitches[s] = 0u;

		/* Assault Vest blocks status moves unconditionally (including Z-Status) per ROM battle_util.c:1492. */
		uint32_t atkItFlags = SimGetActiveItemFlags(bdb, st, atk);
		bool isStatus = (mm->category == POKE_AI_CAT_STATUS);
		if (isStatus && (atkItFlags & POKE_AI_IFLAG_ASSAULT_VEST) != 0u) {
			continue;
		}
		/* Re-verify Z-Crystal compatibility and consume Z-Move only when the move actually executes. */
		enum SimExclusiveZKind exZKind = SIM_EXZ_NONE;
		bool exZIsStatus = false;
		if (useZ) {
			uint8_t zMvType = SimCalcMoveType(bdb, st, atk, mvId, atk->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA);
			if (SimCanUseZMove(bdb, st, s, atk)
					&& SimItemMatchesZMove(atk, mvId, zMvType, &exZKind, NULL, &exZIsStatus)) {
				st->gimmickUsedMask[s] |= POKE_AIB_GIMMICK_ZMOVE;
				atk->hasUsedGimmick |= POKE_AIB_GIMMICK_ZMOVE;
			} else {
				useZ = false;
				exZKind = SIM_EXZ_NONE;
				exZIsStatus = false;
				if (!isDmax && atk->encoreTurns > 0u && atk->encoredMove != 0u) {
					mvId = atk->encoredMove;
					mm = SimGetMoveMeta(bdb, st, mvId);
					if (!mm) {
						continue;
					}
					isStatus = (mm->category == POKE_AI_CAT_STATUS);
					if (isStatus && (atkItFlags & POKE_AI_IFLAG_ASSAULT_VEST) != 0u) {
						continue;
					}
				}
			}
		}

		bool hasGorilla = bdb && SimMonHasAbility(bdb, st, atk, bdb->simAbilities.gorillaTactics, true);
		/* Enforce Taunt, Disable, Throat Chop, and Choice Lock (Z-Move bypasses all; Dynamax bypasses Disable/Choice/Throat Chop). */
		if (!useZ) {
			if (!isDmax && atk->disableTurns > 0u && atk->disabledMove == mvId) {
				continue;
			}
			if (!isDmax && atk->throatChopTurns > 0u && (mm->flags & POKE_AI_MFLAG_SOUND) != 0ULL) {
				continue;
			}
			if (!isDmax && atk->choicedMove != 0u && mvId != atk->choicedMove
					&& ((atkItFlags & (POKE_AI_IFLAG_CHOICE_BAND | POKE_AI_IFLAG_CHOICE_SPECS | POKE_AI_IFLAG_CHOICE_SCARF))
						|| hasGorilla)) {
				continue;
			}
			/* Taunt blocks status moves including MOVE_MAX_GUARD. */
			if (isStatus && atk->tauntTurns > 0u) {
				continue;
			}
		}

		const struct PoketopiaSimSlotAction* sa = &act->actions[s][f];
		/* Clear Destiny Bond right as the mon begins its next action. */
		atk->destinyBond = 0u;
		/* Blood Moon cannot be used on consecutive turns. */
		if (!useZ && !isDmax && mvId == SIM_MOVE_BLOOD_MOON) {
			if (atk->bloodMoonUsed) {
				atk->bloodMoonUsed = 0u;
				continue;
			}
			atk->bloodMoonUsed = 1u;
		} else {
			atk->bloodMoonUsed = 0u;
		}
		if (sa->moveSlot < POKE_AIB_MAX_MOVES && atk->pp[sa->moveSlot] > 0u) {
			atk->pp[sa->moveSlot]--;
		}
		atk->lastMove = mvId;
		hasActed[s][f] = true;
		if (trace) {
			/* Record the effective executed move (after any Encore redirect) once all gating checks pass. */
			trace->turnOrder[i].moveId = mvId;
			trace->turnOrder[i].executed = 1u;
		}
		if (!isDmax && !useZ && ((atkItFlags & (POKE_AI_IFLAG_CHOICE_BAND | POKE_AI_IFLAG_CHOICE_SPECS | POKE_AI_IFLAG_CHOICE_SCARF))
				|| hasGorilla)) {
			atk->choicedMove = mvId;
		}

		/* Extreme Evoboost (Eevium Z + Last Resort): +2 to all 5 stats instead of dealing damage. */
		if (useZ && exZIsStatus && exZKind == SIM_EXZ_EXTREME_EVOBOOST) {
			atk->protectStreak = 0u;
			static const int8_t kEevee2[5] = { 2, 2, 2, 2, 2 };
			SimApplyMultiStageBundle(bdb, st, atk, kEevee2, true);
			SimFlushPendingEjectSwitches(bdb, st, false, rng);
			continue;
		}

		if (isStatus) {
			if (useZ) {
				/* Apply Z-Power status bonus BEFORE executing the base status move. */
				SimApplyStatusZEffect(bdb, st, s, atk, mvId);
			}
			if (!isDmax && st->format == POKE_AI_FORMAT_DOUBLES && mvId == SIM_MOVE_QUASH) {
				uint8_t ts = (sa->targetSide < 2u) ? sa->targetSide : (uint8_t) (s ^ 1u);
				uint8_t tf = (sa->targetFlank < maxFlanks) ? sa->targetFlank : 0u;
				for (uint8_t j = (uint8_t) (i + 1u); j < orderCount; ++j) {
					if (order[j].side == ts && order[j].flank == tf) {
						struct SimOrderSlot demoted = order[j];
						for (uint8_t k = j; k + 1u < orderCount; ++k) {
							order[k] = order[k + 1u];
						}
						order[orderCount - 1u] = demoted;
						if (trace && j < trace->turnOrderCount) {
							struct PoketopiaSimTurnOrderEntry tDem = trace->turnOrder[j];
							for (uint8_t k = j; k + 1u < trace->turnOrderCount; ++k) {
								trace->turnOrder[k] = trace->turnOrder[k + 1u];
							}
							trace->turnOrder[trace->turnOrderCount - 1u] = tDem;
						}
						break;
					}
				}
				SimFlushPendingEjectSwitches(bdb, st, false, rng);
				continue;
			}
			if (!isDmax && !useZ && st->format == POKE_AI_FORMAT_DOUBLES && mvId == SIM_MOVE_AFTER_YOU) {
				uint8_t allyFlank = (uint8_t) (f ^ 1u);
				for (uint8_t j = (uint8_t) (i + 1u); j < orderCount; ++j) {
					if (order[j].side == s && order[j].flank == allyFlank) {
						struct SimOrderSlot promoted = order[j];
						for (uint8_t k = j; k > (uint8_t) (i + 1u); --k) {
							order[k] = order[k - 1u];
						}
						order[i + 1u] = promoted;
						if (trace && j < trace->turnOrderCount) {
							struct PoketopiaSimTurnOrderEntry tProm = trace->turnOrder[j];
							for (uint8_t k = j; k > (uint8_t) (i + 1u); --k) {
								trace->turnOrder[k] = trace->turnOrder[k - 1u];
							}
							trace->turnOrder[i + 1u] = tProm;
						}
						break;
					}
				}
				continue;
			}
			if (!isDmax && !useZ && st->format == POKE_AI_FORMAT_DOUBLES && mvId == SIM_MOVE_INSTRUCT) {
				uint8_t allyFlank = (uint8_t) (f ^ 1u);
				struct PoketopiaSimMon* ally = SimGetActiveMonMut(st, s, allyFlank);
				if (ally && ally->commanderBoosted != 2u
						&& ally->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX
						&& ally->lastMove != 0u
						&& ally->lastMove != SIM_MOVE_INSTRUCT
						&& ally->lastMove != SIM_MOVE_AFTER_YOU
						&& ally->lastMove != SIM_MOVE_BLOOD_MOON) {
					const struct PoketopiaAiMoveMeta* amm = SimGetMoveMeta(bdb, st, ally->lastMove);
					if (amm && amm->category != POKE_AI_CAT_STATUS) {
						uint8_t aType = SimCalcMoveType(bdb, st, ally, ally->lastMove,
							ally->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA);
						bool aSpread = (amm->targetKind == POKE_AI_MTARGET_ALL_FOES
							|| amm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY
							|| (amm->flags & POKE_AI_MFLAG_SPREAD_ATK) != 0ULL
							|| (ally->lastMove == SIM_MOVE_EXPANDING_FORCE
								&& st->terrain == POKE_SIM_TERRAIN_PSYCHIC
								&& SimIsGrounded(bdb, st, NULL, ally)));
						uint8_t foeSide = (uint8_t) (s ^ 1u);
						if (aSpread) {
							uint8_t sc = SimCountLivingTargets(st, s, allyFlank, POKE_AI_MTARGET_ALL_FOES);
							for (uint8_t tf = 0u; tf < maxFlanks; ++tf) {
								if (SimGetActiveMon(st, foeSide, tf)) {
									SimExecuteHitOnTarget(bdb, st, s, allyFlank, foeSide, tf,
										ally->lastMove, aType, amm, false, false,
										hasActed[foeSide][tf], sc, rng, trace, 0);
								}
							}
						} else {
							for (uint8_t tf = 0u; tf < maxFlanks; ++tf) {
								if (SimGetActiveMon(st, foeSide, tf)) {
									SimExecuteHitOnTarget(bdb, st, s, allyFlank, foeSide, tf,
										ally->lastMove, aType, amm, false, false,
										hasActed[foeSide][tf], 1u, rng, trace, 0);
									break;
								}
							}
						}
					}
				}
				continue;
			}
			SimExecuteStatusMove(bdb, st, s, f, sa->targetSide, sa->targetFlank, mvId, isDmax, rng, chanceOv);
			SimFlushPendingEjectSwitches(bdb, st, false, rng);
			continue;
		}

		/* Fake Out only succeeds on turnsOnField == 0. */
		if (!useZ && !isDmax && ((mm->flags & POKE_AI_MFLAG_FAKE_OUT) != 0ULL || mvId == SIM_MOVE_FAKE_OUT)
				&& atk->turnsOnField > 0u) {
			continue;
		}

		atk->protectStreak = 0u;
		bool isTera = (atk->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA);
		uint8_t moveType = SimCalcMoveType(bdb, st, atk, mvId, isTera);

		/* Armor Tail / Dazzling / Queenly Majesty block opposing priority attacks (and Psychic Terrain blocks grounded foes). */
		if (order[i].priority > 0 && (sa->targetSide != s || mm->targetKind == POKE_AI_MTARGET_ALL_FOES)) {
			if (SimFieldHasOppPriorityBlocker(bdb, st, s, atk)) {
				continue;
			}
		}

		bool isSpread = (st->format == POKE_AI_FORMAT_DOUBLES) && !isDmax
			&& ((!useZ && (mm->targetKind == POKE_AI_MTARGET_ALL_FOES
					|| mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY
					|| (mm->flags & POKE_AI_MFLAG_SPREAD_ATK) != 0ULL
					|| (mvId == SIM_MOVE_EXPANDING_FORCE && st->terrain == POKE_SIM_TERRAIN_PSYCHIC
						&& SimIsGrounded(bdb, st, NULL, atk))
					|| (mvId == SIM_MOVE_TERA_STARSTORM && moveType == SIM_T_STELLAR)))
				|| (useZ && exZKind == SIM_EXZ_CLANGOROUS_SOULBLAZE));

		bool anyHitLanded = false;
		int8_t slotForcedHit = chanceOv ? chanceOv->moveHit[s][f] : 0;
		if (isSpread) {
			/* Snapshot living target count once so KOing target 1 preserves 0.75x on target 2. */
			uint8_t tgtKind = (!useZ && mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY)
				? POKE_AI_MTARGET_FOES_AND_ALLY : POKE_AI_MTARGET_ALL_FOES;
			uint8_t spreadTargetCount = SimCountLivingTargets(st, s, f, tgtKind);
			if (tgtKind == POKE_AI_MTARGET_FOES_AND_ALLY) {
				for (uint8_t ts = 0; ts < 2u; ++ts) {
					for (uint8_t tf = 0; tf < maxFlanks; ++tf) {
						if (ts == s && tf == f) continue;
						if (SimGetActiveMon(st, ts, tf)) {
							if (SimExecuteHitOnTarget(bdb, st, s, f, ts, tf, mvId, moveType, mm,
									false, false, hasActed[ts][tf], spreadTargetCount, rng, trace, slotForcedHit)) {
								anyHitLanded = true;
							}
						}
					}
				}
			} else {
				uint8_t foeSide = (uint8_t) (s ^ 1u);
				for (uint8_t tf = 0; tf < maxFlanks; ++tf) {
					const struct PoketopiaSimMon* fm = SimGetActiveMon(st, foeSide, tf);
					if (fm) {
						if (order[i].priority > 0 && st->terrain == POKE_SIM_TERRAIN_PSYCHIC
								&& SimIsGrounded(bdb, st, atk, fm)) {
							continue;
						}
						if (SimExecuteHitOnTarget(bdb, st, s, f, foeSide, tf, mvId, moveType, mm,
								useZ, false, hasActed[foeSide][tf], spreadTargetCount, rng, trace, slotForcedHit)) {
							anyHitLanded = true;
						}
					}
				}
			}
		} else {
			uint8_t ts = (sa->targetSide < 2u) ? sa->targetSide : (uint8_t) (s ^ 1u);
			uint8_t tf = (sa->targetFlank < maxFlanks) ? sa->targetFlank : 0u;
			/* Doubles redirection: Follow Me / Rage Powder / Spotlight + Lightning Rod / Storm Drain. */
			if (st->format == POKE_AI_FORMAT_DOUBLES) {
				SimResolveDoublesSingleTarget(bdb, st, s, f, mvId, moveType, &ts, &tf);
			}
			if (!SimGetActiveMon(st, ts, tf)) {
				if (ts == s) {
					/* Explicit ally target fainted/absent: fail cleanly instead of retargeting foe. */
					continue;
				}
				/* Retarget to surviving foe flank if original foe already fainted. */
				uint8_t foeSide = (uint8_t) (s ^ 1u);
				for (uint8_t alt = 0; alt < maxFlanks; ++alt) {
					if (SimGetActiveMon(st, foeSide, alt)) {
						ts = foeSide;
						tf = alt;
						break;
					}
				}
			}
			const struct PoketopiaSimMon* singleDef = SimGetActiveMon(st, ts, tf);
			if (singleDef && ts != s && order[i].priority > 0
					&& st->terrain == POKE_SIM_TERRAIN_PSYCHIC
					&& SimIsGrounded(bdb, st, atk, singleDef)) {
				continue;
			}
			/* Sucker Punch / Thunderclap fail if target already acted or did not select a damaging move. */
			if (!useZ && !isDmax && (mvId == SIM_MOVE_SUCKER_PUNCH || mvId == SIM_MOVE_THUNDERCLAP) && ts != s) {
				const struct PoketopiaSimSlotAction* tAct = &act->actions[ts][tf];
				bool tgtAttacking = false;
				if (!hasActed[ts][tf] && tAct->actionType == POKE_SIM_ACT_MOVE && singleDef) {
					uint16_t tMv = (tAct->moveSlot < POKE_AIB_MAX_MOVES) ? singleDef->moves[tAct->moveSlot] : 0u;
					const struct PoketopiaAiMoveMeta* tMm = SimGetMoveMeta(bdb, st, tMv);
					if (tMm && tMm->category != POKE_AI_CAT_STATUS && tMm->category != POKE_AI_CAT_NONE) {
						tgtAttacking = true;
					}
				}
				if (!tgtAttacking) {
					continue;
				}
			}
			anyHitLanded = SimExecuteHitOnTarget(bdb, st, s, f, ts, tf, mvId, moveType, mm,
				useZ, isDmax, hasActed[ts][tf], 1u, rng, trace, slotForcedHit);
		}

		/* Explosion / Self-Destruct faints the user when not upgraded to Z-Move or Max Move. */
		if (!useZ && !isDmax && !atk->fainted
				&& (mvId == SIM_MOVE_EXPLOSION || mvId == SIM_MOVE_SELF_DESTRUCT)) {
			SimDealDirectDamage(atk, atk->curHp);
		}

		/* Clangorous Soulblaze (Kommonium Z): +1 all 5 stats on landing any hit. */
		if (useZ && anyHitLanded && !atk->fainted && exZKind == SIM_EXZ_CLANGOROUS_SOULBLAZE) {
			static const int8_t kKommo1[5] = { 1, 1, 1, 1, 1 };
			SimApplyMultiStageBundle(bdb, st, atk, kKommo1, true);
		}

		/* Life Orb 10% recoil (suppressed by Magic Guard or Sheer Force boosted moves). */
		bool sfSuppressLo = !useZ && !isDmax && bdb
			&& SimMonHasAbility(bdb, st, atk, bdb->simAbilities.sheerForce, true)
			&& SimMoveHasSheerForceBoost(mvId, mm)
			&& !((st->balanceModeMask & POKE_AI_BALANCE_MASK_CHAMPIONS) != 0u && mvId == SIM_MOVE_FREEZE_DRY);
		if (anyHitLanded && !atk->fainted && !sfSuppressLo
				&& (SimGetActiveItemFlags(bdb, st, atk) & POKE_AI_IFLAG_LIFE_ORB) != 0u
				&& !(bdb && SimMonHasAbility(bdb, st, atk, bdb->simAbilities.magicGuard, true))) {
			uint16_t recoil = (uint16_t) (SimRefMaxHp(atk) / 10u);
			if (recoil == 0u) recoil = 1u;
			SimDealDirectDamage(atk, recoil);
		}

		/* Consume Stellar Tera type boost ONLY when at least one hit landed (Terapagos Stellar excluded). */
		if (anyHitLanded && isTera && atk->teraType == SIM_T_STELLAR
				&& atk->species != SIM_SPECIES_TERAPAGOS_STELLAR
				&& moveType < 32u) {
			st->stellarUsedTypeMask[s] |= (1u << moveType);
		}

		/* Flush Eject Button / Eject Pack switches; defender Eject Button cancels attacker pivot. */
		bool ejectedByItem = SimFlushPendingEjectSwitches(bdb, st, true, rng);

		/* Damaging pivot moves switch attacker out after hitting (unless defender triggered Eject Button). */
		if (!useZ && !isDmax && !ejectedByItem && !atk->fainted
				&& (mvId == SIM_MOVE_U_TURN || mvId == SIM_MOVE_VOLT_SWITCH || mvId == SIM_MOVE_FLIP_TURN)) {
			uint8_t repl = SimFindBenchReplacement(st, s);
			if (repl != POKE_SIM_SLOT_NONE) {
				SimPerformSwitch(bdb, st, s, f, repl, false, rng);
			}
		}
	}

	/* Phase 3: End-of-turn timers, weather/status chip, Dynamax expiry. */
	SimApplyEndOfTurn(bdb, st);
	st->turnNumber++;
	st->turnsSimulated++;
	return true;
}

bool PoketopiaSimStepTurnTrace(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	const struct PoketopiaSimJointAction* act,
	uint32_t* rngState,
	struct PoketopiaSimStepTrace* trace) {
	return PoketopiaSimStepTurnTraceInternal(bdb, st, act, rngState, trace, NULL);
}

bool PoketopiaSimStepTurn(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	const struct PoketopiaSimJointAction* act,
	uint32_t* rngState) {
	return PoketopiaSimStepTurnTrace(bdb, st, act, rngState, NULL);
}

/* =========================================================================
 * Interpretable 38-Weight Evaluator & Singles/Doubles Expectiminimax+PIMC
 * ========================================================================= */

#define SEARCH_MAX_SLOT_ACTIONS    32u
#define SEARCH_MAX_JOINT_ACTIONS   48u
#define SEARCH_MAX_OPP_JOINT       8u
#define SEARCH_MAX_PIMC_WORLDS     6u
#define SEARCH_EV_WEIGHT_PCT       65
#define SEARCH_MIN_WEIGHT_PCT      35

struct SearchClock {
	uint64_t startMs;
	uint64_t softDeadlineMs;
	uint64_t hardDeadlineMs;
	const volatile bool* cancelRequested;
	uint32_t softBudgetMs;
	uint32_t nodesEvaluated;
	bool timedOut;
	bool cancelled;
};

struct SearchScoredSlotAction {
	struct PoketopiaSimSlotAction act;
	int32_t preScore;
};

struct SearchPairAction {
	struct PoketopiaSimSlotAction slot[2];
	int32_t score;
	uint8_t reasonCode;
};

struct SearchPimcWorld {
	struct PoketopiaSimState st;
	uint32_t weightPermille;
};

static uint64_t SearchNowMs(void) {
#ifdef _WIN32
	return (uint64_t) GetTickCount64();
#else
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
		return 0u;
	}
	return (uint64_t) ts.tv_sec * 1000ULL + (uint64_t) (ts.tv_nsec / 1000000L);
#endif
}

static bool SearchShouldAbort(struct SearchClock* clk) {
	if (!clk) {
		return false;
	}
	if (clk->cancelRequested && *clk->cancelRequested) {
		clk->cancelled = true;
		return true;
	}
	if (clk->hardDeadlineMs > 0u && SearchNowMs() >= clk->hardDeadlineMs) {
		clk->timedOut = true;
		return true;
	}
	return false;
}

static bool SearchPastSoftBudget(struct SearchClock* clk) {
	if (!clk) {
		return false;
	}
	if (clk->cancelRequested && *clk->cancelRequested) {
		clk->cancelled = true;
		return true;
	}
	if (clk->softDeadlineMs > 0u && SearchNowMs() >= clk->softDeadlineMs) {
		clk->timedOut = true;
		return true;
	}
	return false;
}

static uint16_t SearchElapsedMs(const struct SearchClock* clk) {
	if (!clk) {
		return 0u;
	}
	uint64_t now = SearchNowMs();
	uint64_t diff = (now >= clk->startMs) ? (now - clk->startMs) : 0u;
	return (diff > 65535u) ? 65535u : (uint16_t) diff;
}

static uint8_t SearchRomGimmickMask(uint8_t romGimmick) {
	if (romGimmick == POKE_AIB_ROM_GIMMICK_NONE || romGimmick >= 8u) {
		return 0u;
	}
	return (uint8_t) (1u << romGimmick);
}

static uint8_t SearchMapSimTargetToRom(uint8_t actingSide, uint8_t simTargetSide, uint8_t simTargetFlank) {
	/*
	 * ROM BattlerPosition layout:
	 *   0 = PLAYER_LEFT, 1 = OPPONENT_LEFT, 2 = PLAYER_RIGHT, 3 = OPPONENT_RIGHT.
	 * Sim side 0 is always the AI (actingSide); sim side 1 is the opposing side.
	 */
	uint8_t romSide = (simTargetSide == 0u) ? (actingSide & 1u) : ((actingSide ^ 1u) & 1u);
	return (uint8_t) (romSide + ((simTargetFlank & 1u) * 2u));
}

static bool SearchIsMonAlive(const struct PoketopiaSimMon* m) {
	return m && m->species != 0u && !m->fainted && m->curHp > 0u;
}

static uint8_t SearchCountAliveParty(const struct PoketopiaSimState* st, uint8_t side) {
	uint8_t alive = 0u;
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		if (SearchIsMonAlive(&st->party[side][i])) {
			alive++;
		}
	}
	return alive;
}

static uint8_t SearchCountAliveBench(const struct PoketopiaSimState* st, uint8_t side) {
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	uint8_t bench = 0u;
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		if (!SearchIsMonAlive(&st->party[side][i])) {
			continue;
		}
		bool isActive = false;
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			if (st->activeIdx[side][f] == i) {
				isActive = true;
				break;
			}
		}
		if (!isActive) {
			bench++;
		}
	}
	return bench;
}

static const struct PoketopiaAiBattleWeights* SearchResolveWeights(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* overrideW,
	uint8_t format,
	uint8_t balanceModeMask,
	struct PoketopiaAiBattleWeights* fallbackBuf) {
	if (overrideW) {
		return overrideW;
	}
	if (bdb) {
		return PoketopiaAiBattleGetWeightsForMode(bdb, format, balanceModeMask);
	}
	PoketopiaAiBattleSetDefaultWeights(fallbackBuf, format);
	return fallbackBuf;
}

/* Matches simulator Fake Out flinch immunity across Ghost, Dynamax, Inner Focus, Iron Will, and anti-flinch flags. */
static bool SearchTargetImmuneToFakeOut(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	const struct PoketopiaSimMon* def) {
	if (!def || def->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX || SimMonHasType(def, SIM_T_GHOST)) {
		return true;
	}
	if (!bdb) {
		return false;
	}
	if (SimDefHasAbility(bdb, st, atk, def, bdb->simAbilities.innerFocus)
			|| SimDefHasAbility(bdb, st, atk, def, bdb->simAbilities.customIronWill)) {
		return true;
	}
	if (!SimAttackerBreaksMold(bdb, st, atk)
			&& SimMonHasAbilityFlag(bdb, st, def, POKE_AI_AFLAG_ANTI_FLINCH, true)) {
		return true;
	}
	return false;
}

static uint8_t SearchBestTypeEffVs(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* atk,
	const struct PoketopiaSimMon* def) {
	if (!atk || !def) {
		return 4u;
	}
	uint8_t best = 0u;
	for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
		uint16_t mvId = atk->moves[m];
		if (mvId == 0u) {
			continue;
		}
		const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, mvId);
		if (!mm || mm->category == POKE_AI_CAT_STATUS || mm->power == 0u) {
			continue;
		}
		uint8_t mt = SimCalcMoveType(bdb, st, atk, mvId, false);
		uint8_t eff = PoketopiaAiTypeEffX4(mt, def->type1, def->type2);
		eff = SimApplyTypeImmunitiesX4(bdb, st, 0u, 1u, atk, def, mvId, mm, mt, false, false, eff);
		if (mt == atk->type1 || mt == atk->type2) {
			if (eff < 16u && eff > 0u) {
				/* Give mild preference to STAB offensive pressure. */
				eff = (uint8_t) (eff + (eff >= 4u ? 2u : 1u));
			}
		}
		if (eff > best) {
			best = eff;
		}
	}
	if (best == 0u) {
		uint8_t e1 = atk->type1
			? SimApplyTypeImmunitiesX4(bdb, st, 0u, 1u, atk, def, 0u, NULL, atk->type1, false, false,
				PoketopiaAiTypeEffX4(atk->type1, def->type1, def->type2))
			: 0u;
		uint8_t e2 = atk->type2
			? SimApplyTypeImmunitiesX4(bdb, st, 0u, 1u, atk, def, 0u, NULL, atk->type2, false, false,
				PoketopiaAiTypeEffX4(atk->type2, def->type1, def->type2))
			: 0u;
		best = (e1 >= e2) ? e1 : e2;
	}
	return best;
}

static bool SearchMonHasFakeOut(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* m) {
	if (!m) {
		return false;
	}
	for (uint8_t k = 0; k < POKE_AIB_MAX_MOVES; ++k) {
		uint16_t mvId = m->moves[k];
		if (mvId == 0u || m->pp[k] == 0u) {
			continue;
		}
		if (mvId == SIM_MOVE_FAKE_OUT) {
			return true;
		}
		const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, mvId);
		if (mm && (mm->flags & POKE_AI_MFLAG_FAKE_OUT) != 0ULL) {
			return true;
		}
	}
	return false;
}

static bool SearchMonIsPhysical(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* m) {
	if (!m) {
		return false;
	}
	uint8_t physCount = 0u;
	uint8_t specCount = 0u;
	for (uint8_t k = 0; k < POKE_AIB_MAX_MOVES; ++k) {
		const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, m->moves[k]);
		if (!mm || mm->power == 0u) {
			continue;
		}
		if (mm->category == POKE_AI_CAT_PHYSICAL) physCount++;
		else if (mm->category == POKE_AI_CAT_SPECIAL) specCount++;
	}
	if (physCount != specCount) {
		return physCount > specCount;
	}
	return m->stats[0] >= m->stats[2];
}

static bool SearchCanMonActivateGimmick(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t side,
	const struct PoketopiaSimMon* mon,
	uint8_t romGimmick) {
	if (!mon || !SearchIsMonAlive(mon)) {
		return false;
	}
	uint32_t itFlags = SimGetItemFlags(bdb, mon->item);
	switch (romGimmick) {
	case POKE_AIB_ROM_GIMMICK_NONE:
		return true;
	case POKE_AIB_ROM_GIMMICK_MEGA:
		if ((st->gimmickUsedMask[side] & POKE_AIB_GIMMICK_MEGA) != 0u) return false;
		if (mon->hasUsedGimmick != 0u) return false;
		if ((mon->canGimmickMask & POKE_AIB_GIMMICK_MEGA) == 0u) return false;
		if ((itFlags & POKE_AI_IFLAG_Z_CRYSTAL) != 0u) return false;
		if (!bdb || !bdb->baseDb) return false;
		for (uint16_t i = 0; i < bdb->baseDb->formCount; ++i) {
			const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
			if (fm->baseSpecies != mon->species) continue;
			if ((fm->kind == POKE_AI_FORM_MEGA_ITEM && fm->triggerId == mon->item)
					|| (fm->kind == POKE_AI_FORM_MEGA_MOVE && MovesContain(mon->moves, fm->triggerId))) {
				return true;
			}
		}
		return false;
	case POKE_AIB_ROM_GIMMICK_ULTRA_BURST:
		if ((st->gimmickUsedMask[side] & POKE_AIB_GIMMICK_ULTRA_BURST) != 0u) return false;
		if (mon->hasUsedGimmick != 0u && mon->hasUsedGimmick != POKE_AIB_GIMMICK_ZMOVE) return false;
		if ((mon->canGimmickMask & POKE_AIB_GIMMICK_ULTRA_BURST) == 0u) return false;
		if (!bdb || !bdb->baseDb) return false;
		for (uint16_t i = 0; i < bdb->baseDb->formCount; ++i) {
			const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
			if (fm->kind == POKE_AI_FORM_ULTRA_BURST
					&& fm->baseSpecies == mon->species
					&& fm->triggerId == mon->item) {
				return true;
			}
		}
		return false;
	case POKE_AIB_ROM_GIMMICK_Z_MOVE:
		return SimCanUseZMove(bdb, st, side, mon);
	case POKE_AIB_ROM_GIMMICK_DYNAMAX:
		if ((st->gimmickUsedMask[side] & POKE_AIB_GIMMICK_DYNAMAX) != 0u) return false;
		if (mon->hasUsedGimmick != 0u) return false;
		if (mon->commanderBoosted != 0u) return false;
		if ((mon->canGimmickMask & POKE_AIB_GIMMICK_DYNAMAX) == 0u) return false;
		return true;
	case POKE_AIB_ROM_GIMMICK_TERA:
		if (mon->teraType == SIM_T_NONE) return false;
		if ((st->gimmickUsedMask[side] & POKE_AIB_GIMMICK_TERA) != 0u) return false;
		if (mon->hasUsedGimmick != 0u) return false;
		if ((mon->canGimmickMask & POKE_AIB_GIMMICK_TERA) == 0u) return false;
		if ((itFlags & (POKE_AI_IFLAG_MEGA_STONE | POKE_AI_IFLAG_Z_CRYSTAL)) != 0u) return false;
		return true;
	default:
		return false;
	}
}

static int32_t SearchEvalMonStatusAndBoosts(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimMon* m) {
	int32_t val = 0;
	/* Stat stage boosts with mild diminishing returns past +3/-3. */
	int32_t offStage = (int32_t) m->statStages[0] + (int32_t) m->statStages[2];
	int32_t defStage = (int32_t) m->statStages[1] + (int32_t) m->statStages[3];
	int32_t speStage = (int32_t) m->statStages[4];
	val += (offStage * w->boostOffenseWeight * 65) / 100;
	val += (defStage * w->boostDefenseWeight * 45) / 100;
	val += (speStage * w->boostSpeedWeight * 60) / 100;

	/* Status conditions (negative when suffered by this mon, positive when synergized with Poison Heal / Guts / Toxic Boost). */
	const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;
	bool isPoisoned = (m->status1 & (POKE_SIM_STATUS1_POISON | POKE_SIM_STATUS1_TOXIC_POISON)) != 0u;
	bool hasPoisonHeal = sa && isPoisoned && SimMonHasAbility(bdb, st, m, sa->poisonHeal, true);
	bool hasToxicBoost = sa && isPoisoned && SimMonHasAbility(bdb, st, m, sa->toxicBoost, true);
	bool hasGuts = sa && (m->status1 != 0u) && SimMonHasAbility(bdb, st, m, sa->guts, true);

	if ((m->status1 & POKE_SIM_STATUS1_SLEEP_MASK) != 0u || (m->status1 & POKE_SIM_STATUS1_FREEZE) != 0u) {
		val -= (w->sleepFreezeBonus * 140) / 100;
	} else if (hasPoisonHeal) {
		val += (w->toxicStallBonus * 85) / 100;
	} else if (hasGuts || hasToxicBoost) {
		val += (w->boostOffenseWeight * 60) / 100;
	} else if ((m->status1 & POKE_SIM_STATUS1_BURN) != 0u) {
		val -= SearchMonIsPhysical(bdb, st, m) ? ((w->burnPhysicalBonus * 120) / 100) : ((w->burnPhysicalBonus * 45) / 100);
	} else if ((m->status1 & POKE_SIM_STATUS1_PARALYSIS) != 0u) {
		val -= (w->paraSpeedBonus * 95) / 100;
	} else if ((m->status1 & POKE_SIM_STATUS1_TOXIC_POISON) != 0u) {
		val -= (w->toxicStallBonus * 110) / 100;
	} else if ((m->status1 & POKE_SIM_STATUS1_POISON) != 0u) {
		val -= (w->toxicStallBonus * 70) / 100;
	}
	return val;
}

static int32_t SearchEvalWeatherAndTerrainSynergy(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimState* st,
	uint8_t side) {
	int32_t val = 0;
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaSimMon* m = &st->party[side][i];
		if (!SearchIsMonAlive(m)) {
			continue;
		}
		bool sunAbuser = SimMonHasAbilityFlag(bdb, st, m, POKE_AI_AFLAG_SUN_ABUSER, true);
		bool rainAbuser = SimMonHasAbilityFlag(bdb, st, m, POKE_AI_AFLAG_RAIN_ABUSER, true);
		bool sandAbuser = SimMonHasAbilityFlag(bdb, st, m, POKE_AI_AFLAG_SAND_ABUSER, true);
		bool snowAbuser = SimMonHasAbilityFlag(bdb, st, m, POKE_AI_AFLAG_SNOW_ABUSER, true);
		bool eterrAbuser = SimMonHasAbilityFlag(bdb, st, m, POKE_AI_AFLAG_ETERR_ABUSER, true);
		bool gterrAbuser = SimMonHasAbilityFlag(bdb, st, m, POKE_AI_AFLAG_GTERR_ABUSER, true);
		uint8_t effWeather = SimEffectiveWeather(bdb, st);
		if (effWeather == POKE_SIM_WEATHER_SUN) {
			if (sunAbuser || SimMonHasType(m, SIM_T_FIRE)) {
				val += (w->weatherSynergyBonus * 40) / 100;
			} else if (SimMonHasType(m, SIM_T_WATER)) {
				val -= (w->weatherSynergyBonus * 20) / 100;
			}
		} else if (effWeather == POKE_SIM_WEATHER_RAIN) {
			if (rainAbuser || SimMonHasType(m, SIM_T_WATER)) {
				val += (w->weatherSynergyBonus * 40) / 100;
			} else if (SimMonHasType(m, SIM_T_FIRE)) {
				val -= (w->weatherSynergyBonus * 20) / 100;
			}
		} else if (effWeather == POKE_SIM_WEATHER_SAND) {
			if (sandAbuser || SimMonHasType(m, SIM_T_ROCK)) {
				val += (w->weatherSynergyBonus * 35) / 100;
			}
		} else if (effWeather == POKE_SIM_WEATHER_SNOW) {
			if (snowAbuser || SimMonHasType(m, SIM_T_ICE)) {
				val += (w->weatherSynergyBonus * 35) / 100;
			}
		}
		if (st->terrain == POKE_SIM_TERRAIN_ELECTRIC && eterrAbuser) {
			val += (w->terrainSynergyBonus * 45) / 100;
		} else if (st->terrain == POKE_SIM_TERRAIN_GRASSY && SimIsGrounded(bdb, st, NULL, m)) {
			if (gterrAbuser || SimMonHasType(m, SIM_T_GRASS)) {
				val += (w->terrainSynergyBonus * 40) / 100;
			}
		} else if (st->terrain == POKE_SIM_TERRAIN_PSYCHIC && SimIsGrounded(bdb, st, NULL, m)) {
			if (SimMonHasType(m, SIM_T_PSYCHIC)) {
				val += (w->terrainSynergyBonus * 40) / 100;
			}
		} else if (st->terrain == POKE_SIM_TERRAIN_MISTY && SimIsGrounded(bdb, st, NULL, m)) {
			val += (w->terrainSynergyBonus * 20) / 100;
		}
	}
	return val;
}

static int32_t SearchSwitchStreakPenalty(
	const struct PoketopiaAiBattleWeights* w,
	uint8_t consecutiveSwitches) {
	if (consecutiveSwitches == 0u) {
		return 0;
	}
	if (consecutiveSwitches == 1u) {
		return -(w->switchStreakPenalty / 2);
	}
	/*
	 * Exponential anti-loop penalty for consecutiveSwitches >= 2:
	 *   2 -> 24x, 3 -> 48x, 4 -> 96x, 5 -> 192x, >=6 -> 384x switchStreakPenalty.
	 * Intentionally exceeds koValue + follow-up KO swings so repeating defensive
	 * switches loses to staying in to attack, chip, or set up even at Depth 3.
	 */
	uint8_t expShift = (consecutiveSwitches > 6u) ? 4u : (uint8_t) (consecutiveSwitches - 2u);
	int32_t factor = 24 << expShift;
	return -w->switchStreakPenalty * factor;
}

int32_t PoketopiaAiBattleEvalState(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimState* st,
	uint8_t selfSide) {
	if (!st || selfSide > 1u) {
		return 0;
	}
	struct PoketopiaAiBattleWeights fallbackW;
	const struct PoketopiaAiBattleWeights* wt = SearchResolveWeights(
		bdb, w, st->format, st->balanceModeMask, &fallbackW);
	uint8_t oppSide = (uint8_t) (selfSide ^ 1u);
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;

	uint8_t selfAlive = SearchCountAliveParty(st, selfSide);
	uint8_t oppAlive = SearchCountAliveParty(st, oppSide);
	int32_t turnDecay = (int32_t) st->turnsSimulated * wt->turnDecayPenalty;

	/* Terminal state scoring: strong win/loss separation, faster win & conserved resources preferred, draw avoided. */
	if (selfAlive == 0u && oppAlive == 0u) {
		return -wt->drawAvoidPenalty * 10;
	}
	if (oppAlive == 0u) {
		int32_t saveBonus = (st->gimmickUsedMask[selfSide] == 0u) ? wt->gimmickSaveBonus : 0;
		int32_t hpKeep = 0;
		for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
			const struct PoketopiaSimMon* sm = &st->party[selfSide][i];
			if (SearchIsMonAlive(sm)) {
				uint16_t maxRef = (sm->maxHp > 0u) ? sm->maxHp : 1u;
				hpKeep += (int32_t) (((uint32_t) sm->curHp * 100u) / maxRef);
			}
		}
		/* Use 6x turnDecayPenalty on terminal wins so immediate KOs beat Protect stalling or delayed gimmick wins. */
		return wt->koValue * 6 + 5000 + saveBonus + (hpKeep * wt->hpPctDiff) / 200 - turnDecay * 6;
	}
	if (selfAlive == 0u) {
		return -(wt->koValue * 6 + 5000 - turnDecay);
	}

	int32_t score = 0;

	/* 1. Material / KO count. */
	score += ((int32_t) selfAlive - (int32_t) oppAlive) * wt->koValue;

	/* 2. Living HP% differential across both rosters (100% diff ~= 4.0x hpPctDiff). */
	int32_t selfHpPct = 0;
	int32_t oppHpPct = 0;
	int32_t selfSpeSum = 0;
	int32_t oppSpeSum = 0;
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaSimMon* sm = &st->party[selfSide][i];
		if (SearchIsMonAlive(sm)) {
			uint16_t maxRef = (sm->maxHp > 0u) ? sm->maxHp : 1u;
			int32_t pct = (int32_t) (((uint32_t) sm->curHp * 100u) / maxRef);
			if (pct > 100) pct = 100;
			selfHpPct += pct;
			selfSpeSum += (int32_t) sm->stats[4];
			score += SearchEvalMonStatusAndBoosts(bdb, st, wt, sm);
		}
		const struct PoketopiaSimMon* om = &st->party[oppSide][i];
		if (SearchIsMonAlive(om)) {
			uint16_t maxRef = (om->maxHp > 0u) ? om->maxHp : 1u;
			int32_t pct = (int32_t) (((uint32_t) om->curHp * 100u) / maxRef);
			if (pct > 100) pct = 100;
			oppHpPct += pct;
			oppSpeSum += (int32_t) om->stats[4];
			score -= SearchEvalMonStatusAndBoosts(bdb, st, wt, om);
		}
	}
	score += ((selfHpPct - oppHpPct) * wt->hpPctDiff * 4) / 100;

	/* 3. Turn decay & stalemate draw avoidance. */
	score -= turnDecay;
	if (selfAlive == oppAlive && selfHpPct == oppHpPct && st->turnsSimulated >= 2u) {
		score -= wt->drawAvoidPenalty / 4;
	}

	/* 4. Switching cost & exponential anti-loop penalty. */
	score -= (int32_t) st->totalSwitches[selfSide] * wt->switchBaseCost;
	score += (int32_t) st->totalSwitches[oppSide] * (wt->switchBaseCost / 2);
	score += SearchSwitchStreakPenalty(wt, st->consecutiveSwitches[selfSide]);
	score -= SearchSwitchStreakPenalty(wt, st->consecutiveSwitches[oppSide]) / 2;

	/* 5. Field, screens, speed control, and hazards. */
	if (st->weather != POKE_SIM_WEATHER_NONE || st->terrain != POKE_SIM_TERRAIN_NONE) {
		score += SearchEvalWeatherAndTerrainSynergy(bdb, wt, st, selfSide);
		score -= SearchEvalWeatherAndTerrainSynergy(bdb, wt, st, oppSide);
	}
	if (st->trickRoomTurns > 0u) {
		int32_t selfAvgSpe = selfSpeSum / (int32_t) selfAlive;
		int32_t oppAvgSpe = oppSpeSum / (int32_t) oppAlive;
		int32_t trSign = (selfAvgSpe < oppAvgSpe) ? 1 : ((selfAvgSpe > oppAvgSpe) ? -1 : 0);
		score += trSign * ((wt->trickRoomSynergyBonus * (int32_t) (st->trickRoomTurns + 2u)) / 5);
	}
	if (st->sideTailwind[selfSide] > 0u) {
		score += (wt->tailwindSynergyBonus * (int32_t) (st->sideTailwind[selfSide] + 2u)) / 5;
	}
	if (st->sideTailwind[oppSide] > 0u) {
		score -= (wt->tailwindSynergyBonus * (int32_t) (st->sideTailwind[oppSide] + 2u)) / 5;
	}
	score += ((int32_t) (st->sideReflect[selfSide] > 0u) + (int32_t) (st->sideLightScreen[selfSide] > 0u)
			+ (int32_t) (st->sideAuroraVeil[selfSide] > 0u) * 2) * wt->screenActiveBonus;
	score -= ((int32_t) (st->sideReflect[oppSide] > 0u) + (int32_t) (st->sideLightScreen[oppSide] > 0u)
			+ (int32_t) (st->sideAuroraVeil[oppSide] > 0u) * 2) * wt->screenActiveBonus;

	uint8_t oppBench = SearchCountAliveBench(st, oppSide);
	uint8_t selfBench = SearchCountAliveBench(st, selfSide);
	int32_t oppHaz = (int32_t) (st->sideStealthRock[oppSide] > 0u) * 2
		+ (int32_t) (st->sideSteelsurge[oppSide] > 0u) * 2
		+ (int32_t) st->sideSpikes[oppSide]
		+ (int32_t) st->sideToxicSpikes[oppSide]
		+ (int32_t) (st->sideStickyWeb[oppSide] > 0u) * 2;
	int32_t selfHaz = (int32_t) (st->sideStealthRock[selfSide] > 0u) * 2
		+ (int32_t) (st->sideSteelsurge[selfSide] > 0u) * 2
		+ (int32_t) st->sideSpikes[selfSide]
		+ (int32_t) st->sideToxicSpikes[selfSide]
		+ (int32_t) (st->sideStickyWeb[selfSide] > 0u) * 2;
	score += (oppHaz * (int32_t) oppBench * wt->hazardSetBonus) / 2;
	score -= (selfHaz * (int32_t) selfBench * wt->hazardSetBonus) / 2;
	score -= (selfHaz * (int32_t) st->totalSwitches[selfSide] * wt->hazardSwitchPenalty) / 4;
	/* G-Max Wildfire / Vine Lash / Cannonade / Volcalith multi-slot residual pressure. */
	score += ((int32_t) st->sideGmaxNonTypeCount[oppSide] - (int32_t) st->sideGmaxNonTypeCount[selfSide])
		* ((wt->hazardSetBonus * 3) / 2);

	/* 6. Active matchup: expected damage, kill threat, faint risk, speed, type, safe resist, gimmicks. */
	bool trickRoom = (st->trickRoomTurns > 0u);
	uint8_t livingOppActive = 0u;
	for (uint8_t of = 0; of < maxFlanks; ++of) {
		if (SimGetActiveMon(st, oppSide, of)) livingOppActive++;
	}

	for (uint8_t sf = 0; sf < maxFlanks; ++sf) {
		const struct PoketopiaSimMon* sm = SimGetActiveMon(st, selfSide, sf);
		if (!sm) {
			continue;
		}
		uint16_t selfSpe = PoketopiaSimCalcEffectiveSpeed(bdb, st, selfSide, sf);

		/* Gimmick active tempo evaluations on self. */
		if (sm->activeGimmick == POKE_AIB_ROM_GIMMICK_MEGA
				|| sm->activeGimmick == POKE_AIB_ROM_GIMMICK_ULTRA_BURST) {
			score += wt->megaTempoBonus;
		} else if (sm->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX && sm->dynamaxTurns > 0u) {
			/* Scale Dynamax tempo by remaining HP% so low-HP panic Dynamax is not overvalued. */
			int32_t dmaxHpPct = (sm->maxHp > 0u)
				? (int32_t) (((uint32_t) sm->curHp * 100u) / sm->maxHp) : 0;
			if (dmaxHpPct > 100) dmaxHpPct = 100;
			score += (wt->dynamaxHpTempoBonus * (int32_t) sm->dynamaxTurns * dmaxHpPct) / 300;
		} else if (sm->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA) {
			bool hasTeraStab = false;
			for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
				const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, sm->moves[m]);
				if (mm && mm->category != POKE_AI_CAT_STATUS && mm->power > 0u
						&& (mm->type == sm->teraType || sm->teraType == SIM_T_STELLAR)) {
					hasTeraStab = true;
					break;
				}
			}
			if (hasTeraStab) {
				score += (wt->teraStabBurstBonus * 75) / 100;
			}
		}

		if (st->format == POKE_AI_FORMAT_DOUBLES) {
			/* Spread move pressure & redirect support & partner WP combo presence. */
			for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
				const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, sm->moves[m]);
				if (!mm) continue;
				if ((mm->flags & POKE_AI_MFLAG_SPREAD_ATK) != 0ULL && livingOppActive >= 2u) {
					score += (wt->spreadPressureWeight * 35) / 100;
				}
				if ((mm->flags & POKE_AI_MFLAG_REDIRECT) != 0ULL) {
					const struct PoketopiaSimMon* ally = SimGetActiveMon(st, selfSide, (uint8_t) (sf ^ 1u));
					if (ally) {
						score += (wt->redirectSupportBonus * 45) / 100;
					}
				}
			}
		}

		/* Compare against every living opposing active mon. */
		for (uint8_t of = 0; of < maxFlanks; ++of) {
			const struct PoketopiaSimMon* om = SimGetActiveMon(st, oppSide, of);
			if (!om) {
				continue;
			}
			uint16_t oppSpe = PoketopiaSimCalcEffectiveSpeed(bdb, st, oppSide, of);
			bool selfFaster = trickRoom ? (selfSpe < oppSpe) : (selfSpe > oppSpe);
			bool oppFaster = trickRoom ? (oppSpe < selfSpe) : (oppSpe > selfSpe);
			if (selfFaster) score += (wt->speedAdvantageBonus * 60) / 100;
			else if (oppFaster) score -= (wt->speedAdvantageBonus * 60) / 100;

			/* Best STAB / coverage type matchup. */
			uint8_t offEff = SearchBestTypeEffVs(bdb, st, sm, om);
			uint8_t defEff = SearchBestTypeEffVs(bdb, st, om, sm);
			score += ((int32_t) offEff - (int32_t) defEff) * ((wt->typeMatchupWeight * 22) / 100);

			/* Safe resist bonus when active mon resists opposing STAB (especially post-switch). */
			if (defEff <= 2u) {
				score += (wt->switchSafeResistBonus * (sm->turnsOnField == 0u ? 100 : 50)) / 100;
			}
			/* Tera defensive flip bonus when Tera reduced incoming max effectiveness. */
			if (sm->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA && sm->baseType1 != 0u) {
				struct PoketopiaSimMon baseCopy = *sm;
				baseCopy.type1 = sm->baseType1;
				baseCopy.type2 = sm->baseType2;
				uint8_t baseDefEff = SearchBestTypeEffVs(bdb, st, om, &baseCopy);
				if (defEff < baseDefEff) {
					score += (wt->teraDefensiveFlipBonus * (int32_t) (baseDefEff - defEff)) / 4;
				}
			}

			/* Expected best move damage, kill threat, and incoming faint risk. */
			uint16_t selfBestExp = 0u;
			uint16_t selfBestMax = 0u;
			uint16_t selfBestMin = 0u;
			for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
				uint16_t mvId = sm->moves[m];
				if (mvId == 0u || sm->pp[m] == 0u) continue;
				struct PoketopiaSimDamageResult dr;
				PoketopiaSimCalcDamage(bdb, st, selfSide, sf, oppSide, of, mvId, POKE_AIB_ROM_GIMMICK_NONE, &dr);
				if (dr.expectedDamage > selfBestExp) {
					selfBestExp = dr.expectedDamage;
					selfBestMax = dr.maxDamage;
					selfBestMin = dr.minDamage;
				}
			}
			int32_t selfDmgPct = (int32_t) (((uint32_t) selfBestExp * 100u) / (om->maxHp > 0u ? om->maxHp : 1u));
			if (selfDmgPct > 100) selfDmgPct = 100;
			score += (selfDmgPct * wt->expectedDamageWeight) / 100;
			if (selfBestMax >= om->curHp) {
				int32_t mult = (selfBestMin >= om->curHp && selfFaster) ? 180 : 110;
				score += (wt->killThreatBonus * mult) / 100;
			}

			uint16_t oppBestExp = 0u;
			uint16_t oppBestMax = 0u;
			uint16_t oppBestMin = 0u;
			for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
				uint16_t mvId = om->moves[m];
				if (mvId == 0u || om->pp[m] == 0u) continue;
				struct PoketopiaSimDamageResult dr;
				PoketopiaSimCalcDamage(bdb, st, oppSide, of, selfSide, sf, mvId, POKE_AIB_ROM_GIMMICK_NONE, &dr);
				if (dr.expectedDamage > oppBestExp) {
					oppBestExp = dr.expectedDamage;
					oppBestMax = dr.maxDamage;
					oppBestMin = dr.minDamage;
				}
			}
			int32_t oppDmgPct = (int32_t) (((uint32_t) oppBestExp * 100u) / (sm->maxHp > 0u ? sm->maxHp : 1u));
			if (oppDmgPct > 100) oppDmgPct = 100;
			score -= (oppDmgPct * wt->expectedDamageWeight) / 100;
			if (oppBestMax >= sm->curHp) {
				int32_t mult = (oppBestMin >= sm->curHp && oppFaster) ? 185 : 115;
				score -= (wt->faintRiskPenalty * mult) / 100;
			}

			/* Doubles Fake Out exposure check for un-switched frail targets. */
			if (st->format == POKE_AI_FORMAT_DOUBLES && om->turnsOnField == 0u
					&& SearchMonHasFakeOut(bdb, st, om)
					&& !SearchTargetImmuneToFakeOut(bdb, st, om, sm)) {
				score -= (wt->fakeoutRespectWeight * 35) / 100;
			}
		}
	}

	/* Opp active Mega/Dynamax symmetry. */
	for (uint8_t of = 0; of < maxFlanks; ++of) {
		const struct PoketopiaSimMon* om = SimGetActiveMon(st, oppSide, of);
		if (!om) continue;
		if (om->activeGimmick == POKE_AIB_ROM_GIMMICK_MEGA
				|| om->activeGimmick == POKE_AIB_ROM_GIMMICK_ULTRA_BURST) {
			score -= wt->megaTempoBonus;
		} else if (om->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX && om->dynamaxTurns > 0u) {
			int32_t oDmaxHpPct = (om->maxHp > 0u)
				? (int32_t) (((uint32_t) om->curHp * 100u) / om->maxHp) : 0;
			if (oDmaxHpPct > 100) oDmaxHpPct = 100;
			score -= (wt->dynamaxHpTempoBonus * (int32_t) om->dynamaxTurns * oDmaxHpPct) / 300;
		}
		if (om->protectStreak > 0u) {
			score += wt->protectWastePenalty / 6;
		}
	}
	for (uint8_t sf = 0; sf < maxFlanks; ++sf) {
		const struct PoketopiaSimMon* sm = SimGetActiveMon(st, selfSide, sf);
		if (sm && sm->protectStreak > 0u) {
			score -= wt->protectWastePenalty / 6;
		}
	}

	/* 7. Gimmick conservation bonus (strictly favors saving gimmicks when unnecessary). */
	if (st->gimmickUsedMask[selfSide] == 0u) {
		score += wt->gimmickSaveBonus * 4;
	} else {
		/* Reward reserving remaining gimmick types mildly as well. */
		uint8_t usedCnt = 0u;
		for (uint8_t b = 0; b < 7u; ++b) {
			if (st->gimmickUsedMask[selfSide] & (1u << b)) usedCnt++;
		}
		if (usedCnt < 4u) {
			score += (wt->gimmickSaveBonus * (int32_t) (4u - usedCnt)) / 2;
		}
	}
	if (st->gimmickUsedMask[oppSide] == 0u) {
		score -= wt->gimmickSaveBonus * 2;
	}

	return score;
}

struct SearchLethalThreatInfo {
	bool lethal;       /* Single attack reaches curHp (or breaks Sash via multi-hit) */
	bool fasterLethal; /* Lethal single attack outspeeds (TR-aware) or has priority > 0 */
	bool doubleThreat; /* Doubles: combined max damage from active foes reaches curHp */
};

/*
 * Evaluates incoming lethal threat against (side, flank) from living opposing
 * active mons, accounting for Speed/Trick Room, move priority, and full-HP
 * Focus Sash / Sturdy (bypassed by multi-hit moves or Mold Breaker).
 *
 * Preconditions:
 *   st != NULL and out != NULL.
 * Postconditions:
 *   *out holds zero-initialized flags populated from opposing active moves.
 */
static void SearchEvalSlotLethalThreat(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	struct SearchLethalThreatInfo* out) {
	if (!out) {
		return;
	}
	memset(out, 0, sizeof(*out));
	const struct PoketopiaSimMon* mon = SimGetActiveMon(st, side, flank);
	if (!mon || mon->fainted) {
		return;
	}
	uint8_t oppSide = (uint8_t) (side ^ 1u);
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	uint16_t mySpe = PoketopiaSimCalcEffectiveSpeed(bdb, st, side, flank);
	const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;
	bool fullHp = (mon->curHp == mon->maxHp && mon->maxHp > 1u);
	bool hasFocusSash = fullHp && ((SimGetActiveItemFlags(bdb, st, mon) & POKE_AI_IFLAG_FOCUS_SASH) != 0u);
	uint32_t combinedMax = 0u;
	uint8_t damagingFoes = 0u;

	for (uint8_t of = 0u; of < maxFlanks; ++of) {
		const struct PoketopiaSimMon* om = SimGetActiveMon(st, oppSide, of);
		if (!om) continue;
		uint16_t oppSpe = PoketopiaSimCalcEffectiveSpeed(bdb, st, oppSide, of);
		bool oppFaster = st->trickRoomTurns > 0u ? (oppSpe < mySpe) : (oppSpe > mySpe);
		bool hasSturdyVsOm = fullHp && sa
			&& (SimDefHasAbility(bdb, st, om, mon, sa->sturdy)
				|| SimDefHasAbility(bdb, st, om, mon, sa->customLastSpark));
		bool sashProtected = hasFocusSash || hasSturdyVsOm;
		uint16_t flankBestEff = 0u;
		for (uint8_t m = 0u; m < POKE_AIB_MAX_MOVES; ++m) {
			uint16_t mv = om->moves[m];
			if (mv == 0u || om->pp[m] == 0u) continue;
			const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, mv);
			if (!mm || mm->category == POKE_AI_CAT_STATUS || mm->category == POKE_AI_CAT_NONE) continue;
			struct PoketopiaSimDamageResult dr;
			PoketopiaSimCalcDamage(bdb, st, oppSide, of, side, flank, mv, POKE_AIB_ROM_GIMMICK_NONE, &dr);
			if (dr.maxDamage == 0u) continue;
			uint16_t effMax = dr.maxDamage;
			if (sashProtected && dr.hits <= 1u && effMax >= mon->curHp) {
				effMax = (uint16_t) (mon->curHp - 1u);
			}
			if (effMax > flankBestEff) {
				flankBestEff = effMax;
			}
			if (effMax >= mon->curHp) {
				out->lethal = true;
				if (oppFaster || mm->priority > 0) {
					out->fasterLethal = true;
				}
			}
		}
		if (flankBestEff > 0u) {
			combinedMax += flankBestEff;
			damagingFoes++;
		}
	}
	if (st->format == POKE_AI_FORMAT_DOUBLES && damagingFoes >= 2u && combinedMax >= mon->curHp) {
		out->doubleThreat = true;
	}
}

/*
 * Evaluates concrete tactical justifications for attempting a consecutive 2x
 * Protect (protectStreak == 1, 1/3 success probability):
 *   Bit 0 (0x01): Desperation / wipe avoidance (lethal opposing threat on last mon or outsped KO).
 *   Bit 1 (0x02): Field / residual turn stalling (opposing Tailwind, Trick Room, weather,
 *                 terrain, screens, Dynamax, Perish Song, residual chip, or EoT self recovery).
 *   Bit 2 (0x04): Doubles tactical staying-in while ally is critically low / threatened with KO
 *                 and a bench replacement exists, avoiding simultaneous double-KO.
 * Returns 0 when 2x Protect has no concrete strategic rationale.
 */
static uint8_t SearchGetDoubleProtectJustification(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank) {
	const struct PoketopiaSimMon* mon = SimGetActiveMon(st, side, flank);
	if (!mon || mon->fainted) {
		return 0u;
	}
	uint8_t oppSide = (uint8_t) (side ^ 1u);
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	uint8_t mask = 0u;

	/* 1. Field / residual timer stalling check. */
	bool stallValuable = (st->sideTailwind[oppSide] > 0u)
		|| (st->sideReflect[oppSide] > 0u)
		|| (st->sideLightScreen[oppSide] > 0u)
		|| (st->sideAuroraVeil[oppSide] > 0u)
		|| (st->trickRoomTurns > 0u)
		|| (st->weatherTurns > 0u)
		|| (st->terrainTurns > 0u)
		|| (st->sideGmaxNonTypeCount[oppSide] > 0u);
	if (!stallValuable && mon->curHp < mon->maxHp) {
		const struct PoketopiaAiSimAbilityIds* sa = bdb ? &bdb->simAbilities : NULL;
		bool isPoisoned = (mon->status1 & (POKE_SIM_STATUS1_POISON | POKE_SIM_STATUS1_TOXIC_POISON)) != 0u;
		if (SimMonHasItem(bdb, st, mon, SIM_ITEM_LEFTOVERS)
				|| (SimMonHasItem(bdb, st, mon, SIM_ITEM_BLACK_SLUDGE) && SimMonHasType(mon, SIM_T_POISON))
				|| (sa && isPoisoned && SimMonHasAbility(bdb, st, mon, sa->poisonHeal, true))
				|| st->sideWishTurns[side][flank] > 0u
				|| (st->terrain == POKE_SIM_TERRAIN_GRASSY && SimIsGrounded(bdb, st, NULL, mon))) {
			stallValuable = true;
		}
	}
	for (uint8_t of = 0u; of < maxFlanks && !stallValuable; ++of) {
		const struct PoketopiaSimMon* om = SimGetActiveMon(st, oppSide, of);
		if (!om) continue;
		if ((om->status1 & (POKE_SIM_STATUS1_BURN | POKE_SIM_STATUS1_POISON | POKE_SIM_STATUS1_TOXIC_POISON)) != 0u
				|| om->leechSeeded || om->saltCured || om->perishTurns > 0u
				|| (om->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX && om->dynamaxTurns > 0u)) {
			stallValuable = true;
		}
	}
	if (stallValuable) {
		mask |= 0x02u;
	}

	/* 2. Desperation / lethal threat check. */
	uint8_t aliveSelf = SearchCountAliveParty(st, side);
	uint8_t aliveOpp = SearchCountAliveParty(st, oppSide);
	struct SearchLethalThreatInfo threat;
	SearchEvalSlotLethalThreat(bdb, st, side, flank, &threat);
	bool anyLethal = threat.lethal || threat.doubleThreat;
	if (anyLethal && (aliveSelf <= 1u || ((threat.fasterLethal || threat.doubleThreat) && aliveSelf <= aliveOpp))) {
		mask |= 0x01u;
	}

	/* 3. Doubles tactical staying-in while ally is critically low / threatened with KO. */
	if (st->format == POKE_AI_FORMAT_DOUBLES && aliveSelf > 2u) {
		uint8_t allyFlank = (uint8_t) (flank ^ 1u);
		const struct PoketopiaSimMon* ally = SimGetActiveMon(st, side, allyFlank);
		if (ally) {
			bool allyEndangered = ((uint32_t) ally->curHp * 3u <= (uint32_t) (ally->maxHp ? ally->maxHp : 1u));
			for (uint8_t of = 0u; of < maxFlanks && !allyEndangered; ++of) {
				const struct PoketopiaSimMon* om = SimGetActiveMon(st, oppSide, of);
				if (!om) continue;
				for (uint8_t m = 0u; m < POKE_AIB_MAX_MOVES && !allyEndangered; ++m) {
					uint16_t mv = om->moves[m];
					if (mv == 0u || om->pp[m] == 0u) continue;
					const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, mv);
					if (!mm || mm->category == POKE_AI_CAT_STATUS || mm->category == POKE_AI_CAT_NONE) continue;
					struct PoketopiaSimDamageResult dr;
					PoketopiaSimCalcDamage(bdb, st, oppSide, of, side, allyFlank, mv, POKE_AIB_ROM_GIMMICK_NONE, &dr);
					if (dr.maxDamage >= ally->curHp) {
						allyEndangered = true;
					}
				}
			}
			if (allyEndangered) {
				mask |= 0x04u;
			}
		}
	}

	return mask;
}

static int32_t SearchPreScoreSlotAction(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	const struct PoketopiaSimSlotAction* sa) {
	uint8_t oppSide = (uint8_t) (side ^ 1u);
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	const struct PoketopiaSimMon* mon = SimGetActiveMon(st, side, flank);
	if (!mon) {
		return -10000;
	}

	if (sa->actionType == POKE_SIM_ACT_SWITCH) {
		if (sa->switchPartySlot >= POKE_AIB_MAX_PARTY) return -10000;
		const struct PoketopiaSimMon* inc = &st->party[side][sa->switchPartySlot];
		if (!SearchIsMonAlive(inc)) return -10000;
		int32_t swScore = -w->switchBaseCost + SearchSwitchStreakPenalty(w, (uint8_t) (st->consecutiveSwitches[side] + 1u)) / 4;
		for (uint8_t of = 0; of < maxFlanks; ++of) {
			const struct PoketopiaSimMon* om = SimGetActiveMon(st, oppSide, of);
			if (!om) continue;
			uint8_t defEff = SearchBestTypeEffVs(bdb, st, om, inc);
			uint8_t offEff = SearchBestTypeEffVs(bdb, st, inc, om);
			if (defEff <= 2u) swScore += w->switchSafeResistBonus;
			swScore += ((int32_t) offEff - (int32_t) defEff) * 20;
		}
		return swScore;
	}

	if (sa->actionType != POKE_SIM_ACT_MOVE || sa->moveSlot >= POKE_AIB_MAX_MOVES) {
		return -5000;
	}
	uint16_t mvId = mon->moves[sa->moveSlot];
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, mvId);
	if (!mm) {
		return -5000;
	}

	int32_t sc = 0;
	if (SimIsSingleProtectMove(bdb, st, mvId)) {
		bool isDoubles = (st->format == POKE_AI_FORMAT_DOUBLES);
		if (mon->protectStreak == 0u) {
			struct SearchLethalThreatInfo threat;
			SearchEvalSlotLethalThreat(bdb, st, side, flank, &threat);
			sc += w->protectReadBonus + 20;
			/* Elevate Protect into top pruning slots when facing an outspeeding KO (format-separated). */
			if (threat.fasterLethal) {
				sc += isDoubles ? 160 : 100;
				if (isDoubles && SimGetActiveMon(st, side, (uint8_t) (flank ^ 1u)) != NULL) {
					sc += 60;
				}
			} else if (threat.lethal || threat.doubleThreat) {
				sc += isDoubles ? 80 : 50;
			}
		} else if (mon->protectStreak == 1u) {
			uint8_t justMask = SearchGetDoubleProtectJustification(bdb, st, side, flank);
			sc += (justMask != 0u) ? 45 : -w->protectWastePenalty;
		} else {
			sc -= w->protectWastePenalty * 2;
		}
		if (mon->protectStreak == 0u && isDoubles) {
			for (uint8_t of = 0; of < maxFlanks; ++of) {
				const struct PoketopiaSimMon* om = SimGetActiveMon(st, oppSide, of);
				if (om && om->turnsOnField == 0u && SearchMonHasFakeOut(bdb, st, om)
						&& !SearchTargetImmuneToFakeOut(bdb, st, om, mon)) {
					sc += w->fakeoutRespectWeight * 2;
				}
			}
		}
		return sc;
	}
	if ((mm->flags & POKE_AI_MFLAG_FAKE_OUT) != 0ULL || mvId == SIM_MOVE_FAKE_OUT) {
		if (mon->turnsOnField > 0u) {
			return -500;
		}
		const struct PoketopiaSimMon* fDef = SimGetActiveMon(st, sa->targetSide, sa->targetFlank);
		if (!SearchTargetImmuneToFakeOut(bdb, st, mon, fDef)) {
			return 350 + w->fakeoutRespectWeight * 2;
		}
		/* Target blocks Fake Out flinch (Ghost, Dynamax, Inner Focus, Iron Will): fall through to normal damage scoring. */
	}
	if (sa->targetSide == side && sa->targetFlank != flank) {
		/* Ally target action (e.g., Vacuum Wave -> Weakness Policy self-proc!). */
		const struct PoketopiaSimMon* ally = SimGetActiveMon(st, side, sa->targetFlank);
		if (ally && mm->category != POKE_AI_CAT_STATUS
				&& (SimGetItemFlags(bdb, ally->item) & POKE_AI_IFLAG_WEAKNESS_POLICY) != 0u) {
			struct PoketopiaSimDamageResult dr;
			PoketopiaSimCalcDamage(bdb, st, side, flank, side, sa->targetFlank, mvId, sa->gimmickReq, &dr);
			if (dr.typeEffX4 >= 8u && dr.maxDamage < ally->curHp) {
				return 400 + w->partnerComboBonus * 3;
			}
		}
		if (mm->targetKind == POKE_AI_MTARGET_ALLY_OR_SELF) {
			return 120 + w->redirectSupportBonus;
		}
		return -200;
	}
	if (mm->category == POKE_AI_CAT_STATUS) {
		if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE) {
			enum SimStatusZEffect ze = SimGetStatusZEffect(mvId);
			if (ze == SIM_ZSTAT_ATK_UP_3 || ze == SIM_ZSTAT_ALL_STATS_UP_1
					|| ze == SIM_ZSTAT_RECOVER_HP || ze == SIM_ZSTAT_RESTORE_REPLACEMENT_HP) {
				return 280 + w->boostOffenseWeight;
			}
			if (ze != SIM_ZSTAT_NONE) {
				return 210 + w->boostSpeedWeight / 2;
			}
		}
		if (mm->flags & (POKE_AI_MFLAG_TRICK_ROOM | POKE_AI_MFLAG_TAILWIND | POKE_AI_MFLAG_SCREENS
				| POKE_AI_MFLAG_REDIRECT | POKE_AI_MFLAG_SETUP_ATK | POKE_AI_MFLAG_SETUP_SPA
				| POKE_AI_MFLAG_SLEEP | POKE_AI_MFLAG_BURN | POKE_AI_MFLAG_RECOVERY | POKE_AI_MFLAG_HAZARD)) {
			return 160;
		}
		if (mvId == SIM_MOVE_BELLY_DRUM || mvId == SIM_MOVE_SHELL_SMASH
				|| mvId == SIM_MOVE_BATON_PASS || mvId == SIM_MOVE_PERISH_SONG
				|| mvId == SIM_MOVE_CLANGOROUS_SOUL || mvId == SIM_MOVE_TAIL_GLOW
				|| mvId == SIM_MOVE_COACHING || mvId == SIM_MOVE_DECORATE
				|| mvId == SIM_MOVE_QUASH) {
			return 165;
		}
		return 20;
	}
	if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE) {
		bool exSt = false;
		enum SimExclusiveZKind ex = SimMatchExclusiveZMove(mon->species, mon->item, mvId, NULL, &exSt);
		if (ex == SIM_EXZ_EXTREME_EVOBOOST && exSt) {
			return 320 + w->boostOffenseWeight;
		}
	}

	/* Damaging move against foe (honoring Doubles Lightning Rod / Storm Drain / Follow Me redirection). */
	uint8_t evalSide = sa->targetSide;
	uint8_t evalFlank = sa->targetFlank;
	bool isSpreadPre = (st->format == POKE_AI_FORMAT_DOUBLES)
		&& (sa->gimmickReq != POKE_AIB_ROM_GIMMICK_DYNAMAX)
		&& (mm->targetKind == POKE_AI_MTARGET_ALL_FOES
			|| mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY
			|| (mm->flags & POKE_AI_MFLAG_SPREAD_ATK) != 0ULL);
	bool redirectedToAbsorb = false;
	if (st->format == POKE_AI_FORMAT_DOUBLES && !isSpreadPre) {
		uint8_t mvType = SimCalcMoveType(bdb, st, mon, mvId,
			mon->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA || sa->gimmickReq == POKE_AIB_ROM_GIMMICK_TERA);
		if (SimResolveDoublesSingleTarget(bdb, st, side, flank, mvId, mvType, &evalSide, &evalFlank)) {
			const struct PoketopiaSimMon* rDef = SimGetActiveMon(st, evalSide, evalFlank);
			if (rDef && evalSide != side && SimMonHasRedirectAbilityForType(bdb, st, mon, rDef, mvType)) {
				redirectedToAbsorb = true;
			}
		}
	}
	const struct PoketopiaSimMon* def = SimGetActiveMon(st, evalSide, evalFlank);
	if (!def) {
		return -50;
	}
	struct PoketopiaSimDamageResult dr;
	PoketopiaSimCalcDamage(bdb, st, side, flank, evalSide, evalFlank, mvId, sa->gimmickReq, &dr);
	if (redirectedToAbsorb || (dr.typeEffX4 == 0u && evalSide != side
			&& SimMonHasRedirectAbilityForType(bdb, st, mon, def,
				SimCalcMoveType(bdb, st, mon, mvId,
					mon->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA || sa->gimmickReq == POKE_AIB_ROM_GIMMICK_TERA)))) {
		return -180;
	}
	bool isZPre = (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE);
	bool isDmaxPre = (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_DYNAMAX)
		|| (mon->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX && mon->dynamaxTurns > 0u);
	uint16_t effAcc = 100u;
	if (!isZPre && !isDmaxPre) {
		uint16_t rawAcc = SimCalcAccuracyInternal(bdb, st, side, flank, evalSide, evalFlank, mvId, false);
		effAcc = (rawAcc == 0u || rawAcc >= 100u) ? 100u : rawAcc;
	}

	const struct PoketopiaAiSimAbilityIds* saIds = bdb ? &bdb->simAbilities : NULL;
	bool defFullHp = (def->curHp == def->maxHp && def->maxHp > 1u);
	bool defHasFullSash = defFullHp && (
		((SimGetActiveItemFlags(bdb, st, def) & POKE_AI_IFLAG_FOCUS_SASH) != 0u)
		|| (saIds && (SimDefHasAbility(bdb, st, mon, def, saIds->sturdy)
			|| SimDefHasAbility(bdb, st, mon, def, saIds->customLastSpark))));

	uint32_t pct = ((uint32_t) dr.expectedDamage * 100u) / (def->maxHp > 0u ? def->maxHp : 1u);
	if (pct > 150u) pct = 150u;
	uint32_t effPct = (pct * (uint32_t) effAcc) / 100u;
	sc += (int32_t) effPct * 3;
	if (dr.maxDamage >= def->curHp) {
		/* Full-HP Focus Sash/Sturdy prevents single-hit OHKO; keep full KO credit for multi-hit moves. */
		uint32_t koBase = (defHasFullSash && dr.hits <= 1u) ? 180u : 420u;
		sc += (int32_t) ((koBase * (uint32_t) effAcc) / 100u);
	}
	/* Protect low-base-power priority chip (e.g., Accelerock) against full-HP Focus Sash/Sturdy from flank pruning. */
	if (defHasFullSash && evalSide != side && mm->priority > 0 && dr.typeEffX4 > 0u && dr.maxDamage > 0u) {
		if (st->format == POKE_AI_FORMAT_DOUBLES) {
			const struct PoketopiaSimMon* ally = SimGetActiveMon(st, side, (uint8_t) (flank ^ 1u));
			bool allyCanFollowUp = false;
			if (ally) {
				for (uint8_t am = 0u; am < POKE_AIB_MAX_MOVES; ++am) {
					uint16_t amv = ally->moves[am];
					if (amv == 0u || ally->pp[am] == 0u) continue;
					const struct PoketopiaAiMoveMeta* amm = SimGetMoveMeta(bdb, st, amv);
					if (!amm || amm->category == POKE_AI_CAT_STATUS || amm->category == POKE_AI_CAT_NONE) continue;
					struct PoketopiaSimDamageResult adr;
					PoketopiaSimCalcDamage(bdb, st, side, (uint8_t) (flank ^ 1u), evalSide, evalFlank,
						amv, POKE_AIB_ROM_GIMMICK_NONE, &adr);
					if (adr.maxDamage > 0u) {
						allyCanFollowUp = true;
						break;
					}
				}
			}
			sc += allyCanFollowUp ? 180 : 90;
		} else {
			/* Singles: priority chip breaks Sash cleanly and improves follow-up finish lines. */
			sc += 110;
		}
	}
	if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_TERA
			&& mon->teraType == SIM_T_GHOST && st->format == POKE_AI_FORMAT_DOUBLES) {
		for (uint8_t of = 0; of < maxFlanks; ++of) {
			const struct PoketopiaSimMon* om = SimGetActiveMon(st, oppSide, of);
			if (om && om->turnsOnField == 0u && SearchMonHasFakeOut(bdb, st, om)
					&& !SearchTargetImmuneToFakeOut(bdb, st, om, mon)) {
				sc += w->fakeoutRespectWeight * 2;
			}
		}
	}
	if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_NONE) {
		sc += 45;
	} else if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE
			|| sa->gimmickReq == POKE_AIB_ROM_GIMMICK_DYNAMAX) {
		/* Keep Protect bleed-through finishers competitive during flank pruning. */
		if (def->curHp > 0u && (dr.expectedDamage / 4u) >= def->curHp) {
			sc += 260;
		} else {
			sc += 35;
		}
	} else if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_MEGA) {
		sc += 95;
	} else {
		sc += 65;
	}
	if ((mm->flags & POKE_AI_MFLAG_SPREAD_ATK) != 0ULL && maxFlanks == 2u) {
		sc += (w->spreadPressureWeight * 60) / 100;
	}
	return sc;
}

static int CompareScoredSlotDesc(const void* a, const void* b) {
	const struct SearchScoredSlotAction* sa = (const struct SearchScoredSlotAction*) a;
	const struct SearchScoredSlotAction* sb = (const struct SearchScoredSlotAction*) b;
	if (sb->preScore != sa->preScore) {
		return (sb->preScore > sa->preScore) ? 1 : -1;
	}
	if (sa->act.actionType != sb->act.actionType) return (int) sa->act.actionType - (int) sb->act.actionType;
	if (sa->act.moveSlot != sb->act.moveSlot) return (int) sa->act.moveSlot - (int) sb->act.moveSlot;
	if (sa->act.gimmickReq != sb->act.gimmickReq) return (int) sa->act.gimmickReq - (int) sb->act.gimmickReq;
	if (sa->act.switchPartySlot != sb->act.switchPartySlot) return (int) sa->act.switchPartySlot - (int) sb->act.switchPartySlot;
	if (sa->act.targetSide != sb->act.targetSide) return (int) sa->act.targetSide - (int) sb->act.targetSide;
	return (int) sa->act.targetFlank - (int) sb->act.targetFlank;
}

static void PushSlotAction(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	struct SearchScoredSlotAction* buf,
	uint8_t* count,
	uint8_t maxCount,
	const struct PoketopiaSimSlotAction* sa) {
	if (*count >= maxCount) {
		return;
	}
	struct SearchScoredSlotAction entry;
	entry.act = *sa;
	entry.preScore = SearchPreScoreSlotAction(bdb, w, st, side, flank, sa);
	buf[(*count)++] = entry;
}

static uint8_t GenerateLegalSlotActions(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	bool forbidSwitch,
	struct SearchScoredSlotAction outBuf[SEARCH_MAX_SLOT_ACTIONS],
	uint8_t maxKeep) {
	uint8_t count = 0u;
	uint8_t oppSide = (uint8_t) (side ^ 1u);
	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	const struct PoketopiaSimMon* mon = SimGetActiveMon(st, side, flank);
	if (!mon || mon->commanderBoosted == 2u) {
		outBuf[0].act.actionType = POKE_SIM_ACT_NONE;
		outBuf[0].act.moveSlot = 0u;
		outBuf[0].act.targetSide = oppSide;
		outBuf[0].act.targetFlank = 0u;
		outBuf[0].act.switchPartySlot = POKE_SIM_SLOT_NONE;
		outBuf[0].act.gimmickReq = POKE_AIB_ROM_GIMMICK_NONE;
		outBuf[0].preScore = 0;
		return 1u;
	}

	uint32_t itFlags = SimGetItemFlags(bdb, mon->item);
	uint8_t defaultOppFlank = 0u;
	for (uint8_t of = 0; of < maxFlanks; ++of) {
		if (SimGetActiveMon(st, oppSide, of)) {
			defaultOppFlank = of;
			break;
		}
	}

	/* Available gimmick options for this mon on this turn (including Ultra Burst for Necrozma). */
	static const uint8_t kGimmicks[6] = {
		POKE_AIB_ROM_GIMMICK_NONE,
		POKE_AIB_ROM_GIMMICK_MEGA,
		POKE_AIB_ROM_GIMMICK_ULTRA_BURST,
		POKE_AIB_ROM_GIMMICK_Z_MOVE,
		POKE_AIB_ROM_GIMMICK_DYNAMAX,
		POKE_AIB_ROM_GIMMICK_TERA
	};

	for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
		uint16_t mvId = mon->moves[m];
		if (mvId == 0u || mon->pp[m] == 0u) {
			continue;
		}
		const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, mvId);
		if (!mm) {
			continue;
		}
		if (mon->disableTurns > 0u && mon->disabledMove == mvId) {
			continue;
		}
		bool isStatus = (mm->category == POKE_AI_CAT_STATUS);
		bool isFakeOut = ((mm->flags & POKE_AI_MFLAG_FAKE_OUT) != 0ULL || mvId == SIM_MOVE_FAKE_OUT);

		for (uint8_t gi = 0; gi < 6u; ++gi) {
			uint8_t gReq = kGimmicks[gi];
			if (!SearchCanMonActivateGimmick(bdb, st, side, mon, gReq)) {
				continue;
			}
			bool bypassLock = (gReq == POKE_AIB_ROM_GIMMICK_Z_MOVE || gReq == POKE_AIB_ROM_GIMMICK_DYNAMAX);
			/* Choice lock (lifted during Dynamax). */
			if (mon->choicedMove != 0u && gReq != POKE_AIB_ROM_GIMMICK_DYNAMAX
					&& mon->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX
					&& mon->choicedMove != mvId) {
				continue;
			}
			/* Encore lock (bypassed by Z-Move / Dynamax). */
			if (!bypassLock && mon->encoreTurns > 0u && mon->encoredMove != 0u && mon->encoredMove != mvId) {
				continue;
			}
			/* Assault Vest blocks status moves (including Z-Status) unconditionally. */
			if (isStatus && (itFlags & POKE_AI_IFLAG_ASSAULT_VEST) != 0u) {
				continue;
			}
			/* Taunt blocks status moves unless bypassed by Z/Max. */
			if (isStatus && !bypassLock && mon->tauntTurns > 0u) {
				continue;
			}
			/* Fake Out only works on turn 0 (unless Z/Max). */
			if (isFakeOut && !bypassLock && mon->turnsOnField > 0u) {
				continue;
			}
			/* Blood Moon cannot be selected on consecutive turns (unless Z/Max). */
			if (mvId == SIM_MOVE_BLOOD_MOON && !bypassLock && mon->bloodMoonUsed != 0u) {
				continue;
			}
			/* Validate Z-Crystal matching & avoid burning gimmicks on unproductive status moves. */
			if (gReq == POKE_AIB_ROM_GIMMICK_Z_MOVE) {
				uint8_t zType = SimCalcMoveType(bdb, st, mon, mvId, mon->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA);
				enum SimExclusiveZKind exZ = SIM_EXZ_NONE;
				bool exZStatus = false;
				if (!SimItemMatchesZMove(mon, mvId, zType, &exZ, NULL, &exZStatus)) {
					continue;
				}
				if (isStatus) {
					if (SimGetStatusZEffect(mvId) == SIM_ZSTAT_NONE) {
						continue;
					}
				} else if (mm->power == 0u && exZ == SIM_EXZ_NONE) {
					continue;
				}
			} else if (gReq != POKE_AIB_ROM_GIMMICK_NONE) {
				if (isStatus && gReq != POKE_AIB_ROM_GIMMICK_TERA) {
					if (!(gReq == POKE_AIB_ROM_GIMMICK_DYNAMAX && SimIsSingleProtectMove(bdb, st, mvId))) {
						continue;
					}
				}
			}

			/* Generate legal target(s). */
			struct PoketopiaSimSlotAction sa;
			memset(&sa, 0, sizeof(sa));
			sa.actionType = POKE_SIM_ACT_MOVE;
			sa.moveSlot = m;
			sa.switchPartySlot = POKE_SIM_SLOT_NONE;
			sa.gimmickReq = gReq;

			if (st->format == POKE_AI_FORMAT_SINGLES
					|| mm->targetKind == POKE_AI_MTARGET_ALL_FOES
					|| mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY
					|| mm->targetKind == POKE_AI_MTARGET_SELF
					|| mm->targetKind == POKE_AI_MTARGET_FIELD_OR_SIDE) {
				sa.targetSide = oppSide;
				sa.targetFlank = defaultOppFlank;
				PushSlotAction(bdb, w, st, side, flank, outBuf, &count, SEARCH_MAX_SLOT_ACTIONS, &sa);
			} else if (mm->targetKind == POKE_AI_MTARGET_ALLY_OR_SELF) {
				uint8_t allyFlank = (uint8_t) (flank ^ 1u);
				sa.targetSide = side;
				sa.targetFlank = SimGetActiveMon(st, side, allyFlank) ? allyFlank : flank;
				PushSlotAction(bdb, w, st, side, flank, outBuf, &count, SEARCH_MAX_SLOT_ACTIONS, &sa);
			} else {
				/* Single-target move in Doubles: all living foes. */
				for (uint8_t of = 0; of < maxFlanks; ++of) {
					if (!SimGetActiveMon(st, oppSide, of)) continue;
					sa.targetSide = oppSide;
					sa.targetFlank = of;
					PushSlotAction(bdb, w, st, side, flank, outBuf, &count, SEARCH_MAX_SLOT_ACTIONS, &sa);
				}
				/* Self-proc ally targeting (e.g. Vacuum Wave -> Weakness Policy, Beat Up -> Justified). */
				uint8_t allyFlank = (uint8_t) (flank ^ 1u);
				const struct PoketopiaSimMon* ally = SimGetActiveMon(st, side, allyFlank);
				if (ally && !isStatus && gReq == POKE_AIB_ROM_GIMMICK_NONE) {
					uint32_t allyIt = SimGetActiveItemFlags(bdb, st, ally);
					bool worthAllyProc = false;
					if ((allyIt & POKE_AI_IFLAG_WEAKNESS_POLICY) != 0u) {
						struct PoketopiaSimDamageResult dr;
						PoketopiaSimCalcDamage(bdb, st, side, flank, side, allyFlank, mvId, gReq, &dr);
						if (dr.typeEffX4 >= 8u && dr.maxDamage < ally->curHp) {
							worthAllyProc = true;
						}
					} else if ((SimMonHasAbilityFlag(bdb, st, ally, POKE_AI_AFLAG_JUSTIFIED_LIKE, true) && mm->type == SIM_T_DARK)
							|| (SimMonHasAbilityFlag(bdb, st, ally, POKE_AI_AFLAG_STEAM_ENGINE, true) && (mm->type == SIM_T_FIRE || mm->type == SIM_T_WATER))
							|| (SimMonHasAbilityFlag(bdb, st, ally, POKE_AI_AFLAG_ANGER_POINT, true) && (mm->flags & POKE_AI_MFLAG_ALWAYS_CRIT) != 0ULL)) {
						worthAllyProc = true;
					}
					if (worthAllyProc) {
						sa.targetSide = side;
						sa.targetFlank = allyFlank;
						PushSlotAction(bdb, w, st, side, flank, outBuf, &count, SEARCH_MAX_SLOT_ACTIONS, &sa);
					}
				}
			}
		}
	}

	/* Voluntary switches (if not trapped by G-Max Terror / Commander / Shadow Tag). */
	bool isTrapped = forbidSwitch || (mon->trapped != 0u) || (mon->commanderBoosted != 0u);
	if (!isTrapped && bdb && !SimMonHasType(mon, SIM_T_GHOST)
			&& !SimMonHasAbility(bdb, st, mon, bdb->simAbilities.shadowTag, true)) {
		for (uint8_t of = 0u; of < maxFlanks; ++of) {
			const struct PoketopiaSimMon* foe = SimGetActiveMon(st, oppSide, of);
			if (foe && SimMonHasAbility(bdb, st, foe, bdb->simAbilities.shadowTag, true)) {
				isTrapped = true;
				break;
			}
		}
	}
	if (!isTrapped) {
		for (uint8_t slot = 0; slot < POKE_AIB_MAX_PARTY; ++slot) {
			if (!SearchIsMonAlive(&st->party[side][slot])) continue;
			bool active = false;
			for (uint8_t f = 0; f < maxFlanks; ++f) {
				if (st->activeIdx[side][f] == slot) {
					active = true;
					break;
				}
			}
			if (active) continue;
			struct PoketopiaSimSlotAction sw;
			memset(&sw, 0, sizeof(sw));
			sw.actionType = POKE_SIM_ACT_SWITCH;
			sw.targetSide = oppSide;
			sw.targetFlank = defaultOppFlank;
			sw.switchPartySlot = slot;
			sw.gimmickReq = POKE_AIB_ROM_GIMMICK_NONE;
			PushSlotAction(bdb, w, st, side, flank, outBuf, &count, SEARCH_MAX_SLOT_ACTIONS, &sw);
		}
	}

	/* Guaranteed fallback action when all moves are locked/disabled/out of PP. */
	if (count == 0u) {
		struct PoketopiaSimSlotAction fb;
		memset(&fb, 0, sizeof(fb));
		fb.actionType = POKE_SIM_ACT_MOVE;
		fb.moveSlot = 0u;
		fb.targetSide = oppSide;
		fb.targetFlank = defaultOppFlank;
		fb.switchPartySlot = POKE_SIM_SLOT_NONE;
		fb.gimmickReq = POKE_AIB_ROM_GIMMICK_NONE;
		PushSlotAction(bdb, w, st, side, flank, outBuf, &count, SEARCH_MAX_SLOT_ACTIONS, &fb);
	}

	qsort(outBuf, count, sizeof(outBuf[0]), CompareScoredSlotDesc);
	if (maxKeep > 0u && count > maxKeep) {
		/* Guarantee Protect and non-gimmick move survive tight pruning if present. */
		count = maxKeep;
	}
	return count;
}

static bool SearchPairLegal(const struct PoketopiaSimSlotAction* a0, const struct PoketopiaSimSlotAction* a1) {
	if (a0->actionType == POKE_SIM_ACT_SWITCH && a1->actionType == POKE_SIM_ACT_SWITCH
			&& a0->switchPartySlot == a1->switchPartySlot) {
		return false;
	}
	if (a0->gimmickReq != POKE_AIB_ROM_GIMMICK_NONE
			&& a0->gimmickReq == a1->gimmickReq) {
		return false;
	}
	return true;
}

static int32_t SearchComputeTransitionShaping(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimState* before,
	const struct PoketopiaSimState* after,
	const struct PoketopiaSimJointAction* joint,
	const struct PoketopiaSimStepTrace* trace,
	uint8_t selfSide) {
	int32_t delta = 0;
	uint8_t oppSide = (uint8_t) (selfSide ^ 1u);
	uint8_t maxFlanks = (before->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;

	for (uint8_t f = 0; f < maxFlanks; ++f) {
		const struct PoketopiaSimSlotAction* sa = &joint->actions[selfSide][f];
		const struct PoketopiaSimMon* bMon = SimGetActiveMon(before, selfSide, f);

		/*
		 * Accumulate exponential anti-loop penalty on the actual switch transition
		 * so multi-turn rollouts cannot "erase" a 3rd consecutive switch by attacking
		 * on the following turn (which resets st->consecutiveSwitches inside StepTurn).
		 */
		if (sa->actionType == POKE_SIM_ACT_SWITCH && before->consecutiveSwitches[selfSide] >= 1u) {
			delta += SearchSwitchStreakPenalty(w, (uint8_t) (before->consecutiveSwitches[selfSide] + 1u));
		}

		if (!bMon || sa->actionType != POKE_SIM_ACT_MOVE || sa->moveSlot >= POKE_AIB_MAX_MOVES) {
			continue;
		}
		uint16_t mvId = bMon->moves[sa->moveSlot];

		/* Protect read bonus vs Protect waste penalty (suppress pointless Protect while allowing justified 2x). */
		if (SimIsSingleProtectMove(bdb, before, mvId)) {
			uint8_t blockedCount = 0u;
			bool blockedFakeOut = false;
			if (trace) {
				for (uint8_t d = 0; d < trace->damageLogCount; ++d) {
					const struct PoketopiaSimDamageLogEntry* dl = &trace->damageLog[d];
					if (dl->atkSide == oppSide && dl->defSide == selfSide && dl->defFlank == f
							&& (dl->blocked || dl->protectScale256 == 0u)) {
						blockedCount++;
						if (dl->moveId == SIM_MOVE_FAKE_OUT) blockedFakeOut = true;
					}
				}
			}
			uint8_t justMask = SearchGetDoubleProtectJustification(bdb, before, selfSide, f);
			if (blockedCount > 0u) {
				bool meaningfulRead = blockedFakeOut || (justMask != 0u) || (before->format == POKE_AI_FORMAT_DOUBLES);
				delta += meaningfulRead
					? (w->protectReadBonus * (int32_t) blockedCount)
					: ((w->protectReadBonus * (int32_t) blockedCount) / 3);
				if (blockedFakeOut) {
					delta += (w->fakeoutRespectWeight * 80) / 100;
				}
			} else {
				/* Unblocked Protect wastes tempo unless stalling an active timer/residual. */
				bool stalledSomething = ((justMask & 0x02u) != 0u) && (bMon->protectStreak == 0u);
				delta -= stalledSomething ? (w->protectWastePenalty / 2) : w->protectWastePenalty;
				if (before->format == POKE_AI_FORMAT_SINGLES && !stalledSomething) {
					delta -= w->protectWastePenalty / 4;
				}
				if (bMon->protectStreak >= 2u) {
					delta -= w->protectWastePenalty;
				} else if (bMon->protectStreak == 1u && justMask == 0u) {
					delta -= w->protectWastePenalty / 2;
				}
			}
		}

		/* Penalize reckless Dynamax into an immediate turn-1 KO so AI saves Dynamax for better matchups. */
		if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_DYNAMAX) {
			uint8_t selfSlot = before->activeIdx[selfSide][f];
			if (selfSlot < POKE_AIB_MAX_PARTY && !SearchIsMonAlive(&after->party[selfSide][selfSlot])) {
				uint8_t oppAliveBefore = SearchCountAliveParty(before, oppSide);
				uint8_t oppAliveAfter = SearchCountAliveParty(after, oppSide);
				delta -= (oppAliveAfter < oppAliveBefore)
					? (w->gimmickSaveBonus * 2) : (w->gimmickSaveBonus * 4);
			}
		}

		/* Reward Z-Move/Max-Move Protect 0.25x bleed-through KOs and necessary Z-Move finishers. */
		if ((sa->gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE || sa->gimmickReq == POKE_AIB_ROM_GIMMICK_DYNAMAX) && trace) {
			for (uint8_t d = 0; d < trace->damageLogCount; ++d) {
				const struct PoketopiaSimDamageLogEntry* dl = &trace->damageLog[d];
				if (dl->atkSide == selfSide && dl->atkFlank == f && dl->defSide == oppSide && dl->damage > 0u) {
					uint8_t defIdx = before->activeIdx[oppSide][dl->defFlank];
					if (defIdx >= POKE_AIB_MAX_PARTY) continue;
					const struct PoketopiaSimMon* defBefore = &before->party[oppSide][defIdx];
					const struct PoketopiaSimMon* defAfter = &after->party[oppSide][defIdx];
					if (!SearchIsMonAlive(defAfter)) {
						if (dl->protectScale256 == 64u) {
							delta += w->protectReadBonus;
						}
						if (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE) {
							struct PoketopiaSimDamageResult normDr;
							PoketopiaSimCalcDamage(bdb, before, selfSide, f, oppSide, dl->defFlank,
								mvId, POKE_AIB_ROM_GIMMICK_NONE, &normDr);
							if (dl->protectScale256 == 64u || normDr.maxDamage < defBefore->curHp) {
								delta += w->zmoveKoBonus;
							}
						}
					}
				}
			}
		}

		/* Doubles Fake Out hit penalty vs immunity reward & ally WP self-proc combo bonus. */
		if (before->format == POKE_AI_FORMAT_DOUBLES) {
			if (sa->targetSide == selfSide && sa->targetFlank != f) {
				uint8_t allyIdx = before->activeIdx[selfSide][sa->targetFlank];
				if (allyIdx < POKE_AIB_MAX_PARTY) {
					const struct PoketopiaSimMon* allyBefore = &before->party[selfSide][allyIdx];
					const struct PoketopiaSimMon* allyAfter = &after->party[selfSide][allyIdx];
					if ((SimGetItemFlags(bdb, allyBefore->item) & POKE_AI_IFLAG_WEAKNESS_POLICY) != 0u
							&& allyAfter->item == 0u
							&& (allyAfter->statStages[0] > allyBefore->statStages[0]
								|| allyAfter->statStages[2] > allyBefore->statStages[2])) {
						delta += w->partnerComboBonus * 2;
					}
				}
			}
			const struct PoketopiaSimMon* aMon = SimGetActiveMon(after, selfSide, f);
			if (aMon && aMon->flinched) {
				delta -= w->fakeoutRespectWeight;
			}
		}
	}
	return delta;
}

static uint8_t SearchClassifyReason(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimSlotAction* sa) {
	if (sa->actionType == POKE_SIM_ACT_SWITCH) {
		return POKE_AIB_REASON_SAFE_SWITCH;
	}
	const struct PoketopiaSimMon* mon = SimGetActiveMon(st, 0u, 0u);
	if (sa->targetSide == 0u && st->format == POKE_AI_FORMAT_DOUBLES) {
		return POKE_AIB_REASON_PARTNER_COMBO;
	}
	if (sa->gimmickReq != POKE_AIB_ROM_GIMMICK_NONE) {
		return (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE)
			? POKE_AIB_REASON_GIMMICK_FINISH : POKE_AIB_REASON_GIMMICK_TEMPO;
	}
	if (st->consecutiveSwitches[0] >= 2u) {
		return POKE_AIB_REASON_ANTI_LOOP;
	}
	if (mon && sa->moveSlot < POKE_AIB_MAX_MOVES) {
		uint16_t mvId = mon->moves[sa->moveSlot];
		if (SimIsSingleProtectMove(bdb, st, mvId)) return POKE_AIB_REASON_PROTECT_TACTIC;
		const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, st, mvId);
		if (mm && mm->category == POKE_AI_CAT_STATUS) return POKE_AIB_REASON_STATUS_SETUP;
		const struct PoketopiaSimMon* def = SimGetActiveMon(st, sa->targetSide, sa->targetFlank);
		if (def) {
			struct PoketopiaSimDamageResult dr;
			PoketopiaSimCalcDamage(bdb, st, 0u, 0u, sa->targetSide, sa->targetFlank, mvId, sa->gimmickReq, &dr);
			if (dr.maxDamage >= def->curHp) return POKE_AIB_REASON_KO_KILL;
		}
	}
	return POKE_AIB_REASON_DMG_TRADE;
}

static uint8_t SearchConfidenceFromMargin(int32_t bestScore, int32_t secondScore) {
	int32_t margin = bestScore - secondScore;
	if (margin <= 0) return 50u;
	if (margin >= 1000) return 99u;
	return (uint8_t) (50 + (margin * 49) / 1000);
}

static void SearchFillThinkDecision(
	struct PoketopiaAiBattleThinkDecision* dst,
	uint8_t actingSide,
	const struct PoketopiaSimSlotAction* sa,
	uint8_t reasonCode,
	uint8_t confidence) {
	memset(dst, 0, sizeof(*dst));
	if (sa->actionType == POKE_SIM_ACT_SWITCH) {
		dst->actionType = POKE_SIM_ACT_SWITCH;
		dst->moveSlot = 0u;
		dst->targetBattler = 0u;
		dst->switchPartySlot = sa->switchPartySlot;
		dst->gimmickFlags = 0u;
	} else if (sa->actionType == POKE_SIM_ACT_NONE) {
		dst->actionType = POKE_SIM_ACT_NONE;
		dst->moveSlot = 0u;
		dst->targetBattler = 0u;
		dst->switchPartySlot = POKE_SIM_SLOT_NONE;
		dst->gimmickFlags = 0u;
		dst->reasonCode = POKE_AIB_REASON_NONE;
		dst->confidence = 0u;
		return;
	} else {
		dst->actionType = POKE_SIM_ACT_MOVE;
		dst->moveSlot = sa->moveSlot;
		dst->targetBattler = SearchMapSimTargetToRom(actingSide, sa->targetSide, sa->targetFlank);
		dst->switchPartySlot = POKE_SIM_SLOT_NONE;
		dst->gimmickFlags = SearchRomGimmickMask(sa->gimmickReq);
	}
	dst->reasonCode = reasonCode;
	dst->confidence = confidence;
}

/*
 * Builds 1..K PIMC determinized worlds from sess posterior beliefs while
 * preserving exact live HP%, status, stat stages, gimmick state, and fixed
 * attributes from req->baseState. World 0 is always the MAP hypothesis.
 */
static uint8_t WireConvertRomGimmickMask(uint8_t romMask);

static uint8_t SearchBuildPimcWorlds(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleThinkReq* req,
	uint32_t effectiveBudgetMs,
	struct SearchPimcWorld outWorlds[SEARCH_MAX_PIMC_WORLDS]) {
	memset(&outWorlds[0], 0, sizeof(outWorlds[0]));
	outWorlds[0].st = req->baseState;
	outWorlds[0].weightPermille = 1000u;

	uint8_t effPolicy = (req->policyTier == POKE_AIB_POLICY_AUTO_MAX)
		? POKE_AIB_POLICY_OPTIMAL : req->policyTier;
	if (!sess || effectiveBudgetMs < 100u || effPolicy == POKE_AIB_POLICY_OPENING) {
		return 1u;
	}
	bool hasUncertainty = false;
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		if (sess->opp[i].species == 0u || sess->opp[i].fainted) {
			continue;
		}
		bool hasPassiveUnc = (sess->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) != 0u
			&& sess->opp[i].revealedPassiveAbility == 0u
			&& sess->opp[i].passivePriorPermille > 0u
			&& sess->opp[i].passivePriorPermille < 1000u;
		if (sess->opp[i].hypCount > 1u || hasPassiveUnc) {
			hasUncertainty = true;
			break;
		}
	}
	if (!hasUncertainty) {
		return 1u;
	}

	uint8_t targetK = (req->format == POKE_AI_FORMAT_DOUBLES) ? 3u : 4u;
	if (effPolicy == POKE_AIB_POLICY_STANDARD && targetK > 3u) {
		targetK = 3u;
	}
	if (effectiveBudgetMs < 350u && targetK > 2u) {
		targetK = 2u;
	}
	uint32_t rng = req->searchSeed ? req->searchSeed : 0x5EED1234u;
	uint32_t perWeight = 1000u / targetK;
	outWorlds[0].weightPermille = (uint32_t) (1000u - perWeight * (targetK - 1u));
	uint8_t allowedInternal = WireConvertRomGimmickMask(sess->allowedGimmickMask);

	for (uint8_t k = 1u; k < targetK; ++k) {
		outWorlds[k].st = req->baseState;
		outWorlds[k].weightPermille = perWeight;
		struct PoketopiaSimOppMon sample[POKE_AIB_MAX_PARTY];
		PoketopiaAiBattleBuildDeterminizedSample(sess, bdb, &rng, sample);
		for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
			struct PoketopiaSimMon* dst = &outWorlds[k].st.party[1][i];
			const struct PoketopiaSimOppMon* sm = &sample[i];
			if (dst->species == 0u || dst->fainted || sm->species == 0u) {
				continue;
			}
			/* Preserve revealed ability/passive/item, transformed species, Dynamax HP/turns, and HP fraction. */
			uint32_t oldMax = (dst->maxHp > 0u) ? dst->maxHp : 1u;
			uint32_t oldCur = dst->curHp;
			bool isTransformed = (dst->species != sess->opp[i].species);
			if (!isTransformed) {
				if (sess->opp[i].revealedAbility == 0u) dst->ability = sm->ability;
				if ((sess->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) == 0u) {
					dst->passiveAbility = 0u;
				} else if (sess->opp[i].revealedPassiveAbility == 0u) {
					dst->passiveAbility = sm->passiveAbility;
				} else {
					dst->passiveAbility = (sess->opp[i].revealedPassiveAbility != dst->ability)
						? sess->opp[i].revealedPassiveAbility : 0u;
				}
			}
			if (sess->opp[i].revealedItem == 0u && !sess->opp[i].itemKnockedOrLost) dst->item = sm->item;
			memcpy(dst->moves, sm->moves, sizeof(dst->moves));
			for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
				dst->pp[m] = dst->moves[m] ? 10u : 0u;
			}
			if (sm->stats[0] > 0u) {
				dst->baseMaxHp = sm->stats[0];
				uint32_t newMax = (dst->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX)
					? SimCalcDynamaxMaxHp(dst->species, dst->baseSpecies, dst->baseMaxHp, dst->dynamaxLevel)
					: dst->baseMaxHp;
				uint32_t newCur = (oldCur * newMax + oldMax - 1u) / oldMax;
				if (oldCur > 0u && newCur == 0u) newCur = 1u;
				if (newCur > newMax) newCur = newMax;
				dst->maxHp = (uint16_t) newMax;
				dst->curHp = (uint16_t) newCur;
			}
			for (uint8_t stIdx = 0; stIdx < 5u; ++stIdx) {
				dst->stats[stIdx] = sm->stats[stIdx + 1u];
			}
			if (dst->activeGimmick != POKE_AIB_ROM_GIMMICK_TERA) {
				dst->teraType = sm->teraType;
			}
			dst->canGimmickMask = (uint8_t) ((sm->gimmickFlags & allowedInternal) | sess->opp[i].revealedGimmickMask);
		}
	}
	return targetK;
}

static int32_t SearchRolloutSingles(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimState* st,
	uint8_t depthRem,
	uint32_t baseSeed,
	struct SearchClock* clk) {
	if (SearchShouldAbort(clk)) {
		return PoketopiaAiBattleEvalState(bdb, w, st, 0u);
	}
	clk->nodesEvaluated++;
	if (depthRem == 0u || SearchCountAliveParty(st, 0u) == 0u || SearchCountAliveParty(st, 1u) == 0u) {
		return PoketopiaAiBattleEvalState(bdb, w, st, 0u);
	}

	struct SearchScoredSlotAction aiActs[SEARCH_MAX_SLOT_ACTIONS];
	struct SearchScoredSlotAction oppActs[SEARCH_MAX_SLOT_ACTIONS];
	uint8_t aiCount = GenerateLegalSlotActions(bdb, w, st, 0u, 0u, false, aiActs, 3u);
	uint8_t oppCount = GenerateLegalSlotActions(bdb, w, st, 1u, 0u, false, oppActs, 3u);

	int32_t bestVal = INT32_MIN;
	for (uint8_t i = 0; i < aiCount; ++i) {
		if (SearchShouldAbort(clk)) {
			break;
		}
		int64_t sum = 0;
		int32_t minVal = INT32_MAX;
		uint8_t doneOpp = 0u;
		for (uint8_t j = 0; j < oppCount; ++j) {
			if (SearchShouldAbort(clk)) {
				break;
			}
			struct PoketopiaSimState nextSt = *st;
			struct PoketopiaSimJointAction ja;
			memset(&ja, 0, sizeof(ja));
			ja.actions[0][0] = aiActs[i].act;
			ja.actions[1][0] = oppActs[j].act;
			uint32_t rng = baseSeed ^ (uint32_t) (depthRem * 131u);
			struct PoketopiaSimStepTrace trace;
			PoketopiaSimStepTurnTrace(bdb, &nextSt, &ja, &rng, &trace);
			int32_t shape = SearchComputeTransitionShaping(bdb, w, st, &nextSt, &ja, &trace, 0u);
			int32_t v = shape + SearchRolloutSingles(bdb, w, &nextSt, (uint8_t) (depthRem - 1u), baseSeed + 17u, clk);
			sum += v;
			if (v < minVal) minVal = v;
			doneOpp++;
		}
		if (doneOpp > 0u) {
			int32_t avg = (int32_t) (sum / doneOpp);
			int32_t blend = (SEARCH_EV_WEIGHT_PCT * avg + SEARCH_MIN_WEIGHT_PCT * minVal) / 100;
			if (blend > bestVal) bestVal = blend;
		}
	}
	return (bestVal == INT32_MIN) ? PoketopiaAiBattleEvalState(bdb, w, st, 0u) : bestVal;
}

static int32_t SearchRolloutDoubles(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimState* st,
	uint8_t depthRem,
	uint32_t baseSeed,
	struct SearchClock* clk) {
	if (SearchShouldAbort(clk)) {
		return PoketopiaAiBattleEvalState(bdb, w, st, 0u);
	}
	clk->nodesEvaluated++;
	if (depthRem == 0u || SearchCountAliveParty(st, 0u) == 0u || SearchCountAliveParty(st, 1u) == 0u) {
		return PoketopiaAiBattleEvalState(bdb, w, st, 0u);
	}

	struct SearchScoredSlotAction ai0[SEARCH_MAX_SLOT_ACTIONS], ai1[SEARCH_MAX_SLOT_ACTIONS];
	struct SearchScoredSlotAction op0[SEARCH_MAX_SLOT_ACTIONS], op1[SEARCH_MAX_SLOT_ACTIONS];
	uint8_t nAi0 = GenerateLegalSlotActions(bdb, w, st, 0u, 0u, false, ai0, 2u);
	uint8_t nAi1 = GenerateLegalSlotActions(bdb, w, st, 0u, 1u, false, ai1, 2u);
	uint8_t nOp0 = GenerateLegalSlotActions(bdb, w, st, 1u, 0u, false, op0, 2u);
	uint8_t nOp1 = GenerateLegalSlotActions(bdb, w, st, 1u, 1u, false, op1, 2u);

	int32_t bestVal = INT32_MIN;
	uint8_t evaluatedAi = 0u;
	for (uint8_t i0 = 0; i0 < nAi0 && evaluatedAi < 3u; ++i0) {
		for (uint8_t i1 = 0; i1 < nAi1 && evaluatedAi < 3u; ++i1) {
			if (!SearchPairLegal(&ai0[i0].act, &ai1[i1].act)) continue;
			evaluatedAi++;
			int64_t sum = 0;
			int32_t minVal = INT32_MAX;
			uint8_t doneOp = 0u;
			for (uint8_t j0 = 0; j0 < nOp0 && doneOp < 2u; ++j0) {
				for (uint8_t j1 = 0; j1 < nOp1 && doneOp < 2u; ++j1) {
					if (SearchShouldAbort(clk)) break;
					if (!SearchPairLegal(&op0[j0].act, &op1[j1].act)) continue;
					struct PoketopiaSimState nextSt = *st;
					struct PoketopiaSimJointAction ja;
					memset(&ja, 0, sizeof(ja));
					ja.actions[0][0] = ai0[i0].act;
					ja.actions[0][1] = ai1[i1].act;
					ja.actions[1][0] = op0[j0].act;
					ja.actions[1][1] = op1[j1].act;
					uint32_t rng = baseSeed ^ (uint32_t) (depthRem * 131u);
					struct PoketopiaSimStepTrace trace;
					PoketopiaSimStepTurnTrace(bdb, &nextSt, &ja, &rng, &trace);
					int32_t shape = SearchComputeTransitionShaping(bdb, w, st, &nextSt, &ja, &trace, 0u);
					int32_t v = shape + SearchRolloutDoubles(bdb, w, &nextSt, (uint8_t) (depthRem - 1u), baseSeed + 19u, clk);
					sum += v;
					if (v < minVal) minVal = v;
					doneOp++;
				}
			}
			if (doneOp > 0u) {
				int32_t avg = (int32_t) (sum / doneOp);
				int32_t blend = (SEARCH_EV_WEIGHT_PCT * avg + SEARCH_MIN_WEIGHT_PCT * minVal) / 100;
				if (blend > bestVal) bestVal = blend;
			}
		}
	}
	return (bestVal == INT32_MIN) ? PoketopiaAiBattleEvalState(bdb, w, st, 0u) : bestVal;
}

static int ComparePairActionDesc(const void* a, const void* b) {
	const struct SearchPairAction* pa = (const struct SearchPairAction*) a;
	const struct SearchPairAction* pb = (const struct SearchPairAction*) b;
	if (pb->score != pa->score) {
		return (pb->score > pa->score) ? 1 : -1;
	}
	return 0;
}

static bool SolveForcedSwitch(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaAiBattleThinkReq* req,
	uint8_t actingSide,
	struct SearchClock* clk,
	struct PoketopiaAiBattleThinkResult* out) {
	const struct PoketopiaSimState* base = &req->baseState;
	uint8_t maxFlanks = (req->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	uint8_t needMask = (uint8_t) (req->forcedSwitchSlotMask & ((maxFlanks == 2u) ? 0x3u : 0x1u));
	if (needMask == 0u) {
		needMask = (uint8_t) (req->slotOrderNeeded & ((maxFlanks == 2u) ? 0x3u : 0x1u));
	}
	if (needMask == 0u) {
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			if (!SimGetActiveMon(base, 0u, f)) {
				needMask |= (uint8_t) (1u << f);
			}
		}
	}
	if (needMask == 0u) {
		needMask = 1u;
	}

	uint8_t legalBench[POKE_AIB_MAX_PARTY];
	uint8_t benchCount = 0u;
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		if (!SearchIsMonAlive(&base->party[0][i])) {
			continue;
		}
		bool currentlyActive = false;
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			if ((needMask & (1u << f)) != 0u) continue;
			if (base->activeIdx[0][f] == i && SearchIsMonAlive(&base->party[0][i])) {
				currentlyActive = true;
				break;
			}
		}
		if (currentlyActive) continue;
		legalBench[benchCount++] = i;
	}

	if (benchCount == 0u) {
		out->ok = false;
		out->fallbackUsed = true;
		return false;
	}

	uint8_t bestSlots[2] = { POKE_SIM_SLOT_NONE, POKE_SIM_SLOT_NONE };
	int32_t bestScore = INT32_MIN;
	int32_t secondScore = INT32_MIN;

	bool need0 = (needMask & 0x1u) != 0u;
	bool need1 = (maxFlanks == 2u) && ((needMask & 0x2u) != 0u);

	if (need0 && need1 && benchCount >= 2u) {
		for (uint8_t i = 0; i < benchCount; ++i) {
			for (uint8_t j = 0; j < benchCount; ++j) {
				if (i == j || SearchShouldAbort(clk)) continue;
				struct PoketopiaSimState nextSt = *base;
				nextSt.activeIdx[0][0] = POKE_SIM_SLOT_NONE;
				nextSt.activeIdx[0][1] = POKE_SIM_SLOT_NONE;
				SimPerformSwitch(bdb, &nextSt, 0u, 0u, legalBench[i], false, NULL);
				SimPerformSwitch(bdb, &nextSt, 0u, 1u, legalBench[j], false, NULL);
				clk->nodesEvaluated++;
				int32_t sc = PoketopiaAiBattleEvalState(bdb, w, &nextSt, 0u);
				if (sc > bestScore) {
					secondScore = bestScore;
					bestScore = sc;
					bestSlots[0] = legalBench[i];
					bestSlots[1] = legalBench[j];
				} else if (sc > secondScore) {
					secondScore = sc;
				}
			}
		}
	} else {
		uint8_t targetFlank = need0 ? 0u : 1u;
		for (uint8_t i = 0; i < benchCount; ++i) {
			if (SearchShouldAbort(clk)) break;
			struct PoketopiaSimState nextSt = *base;
			nextSt.activeIdx[0][targetFlank] = POKE_SIM_SLOT_NONE;
			SimPerformSwitch(bdb, &nextSt, 0u, targetFlank, legalBench[i], false, NULL);
			clk->nodesEvaluated++;
			int32_t sc = PoketopiaAiBattleEvalState(bdb, w, &nextSt, 0u);
			if (sc > bestScore) {
				secondScore = bestScore;
				bestScore = sc;
				bestSlots[targetFlank] = legalBench[i];
			} else if (sc > secondScore) {
				secondScore = sc;
			}
		}
	}

	uint8_t conf = SearchConfidenceFromMargin(bestScore, (secondScore == INT32_MIN) ? (bestScore - 100) : secondScore);
	for (uint8_t f = 0; f < 2u; ++f) {
		if (bestSlots[f] != POKE_SIM_SLOT_NONE) {
			struct PoketopiaSimSlotAction sa;
			memset(&sa, 0, sizeof(sa));
			sa.actionType = POKE_SIM_ACT_SWITCH;
			sa.switchPartySlot = bestSlots[f];
			SearchFillThinkDecision(&out->decisions[f], actingSide, &sa, POKE_AIB_REASON_FORCED_SWITCH, conf);
		}
	}
	out->ok = (bestSlots[0] != POKE_SIM_SLOT_NONE || bestSlots[1] != POKE_SIM_SLOT_NONE);
	out->timedOut = clk->timedOut;
	out->fallbackUsed = clk->cancelled || !out->ok;
	out->bestScore = (bestScore == INT32_MIN) ? 0 : bestScore;
	out->nodesEvaluated = clk->nodesEvaluated;
	out->elapsedMs = SearchElapsedMs(clk);
	out->searchDepth = 1u;
	return out->ok;
}

/* =========================================================================
 * Opponent Action Priors, Bidirectional Chance EV, and Tied Mixed Selection
 * ========================================================================= */

#define SEARCH_MIXED_GAP_MAX_DOUBLES 60
#define SEARCH_MIXED_PAD_DOUBLES     20
#define SEARCH_MIXED_GAP_MAX_SINGLES 40
#define SEARCH_MIXED_PAD_SINGLES     15
#define SEARCH_MIXED_TOP_K           3u

/*
 * Computes beta-smoothed opponent Protect multiplier (1000 = 1.0x) separated
 * by format (Doubles protects much more frequently than Singles) and threat
 * context. Clamped to prevent overfitting on 1-2 turns of noisy observations.
 */
static uint32_t SearchCalcOppProtectMult(
	uint8_t format,
	const struct PoketopiaAiOppBehaviorHistory* h,
	bool isThreat,
	bool isStreak1) {
	bool isDoubles = (format == POKE_AI_FORMAT_DOUBLES);
	if (isStreak1) {
		uint32_t num = 1u + (h ? (uint32_t) h->doubleProtectUses : 0u);
		uint32_t den = 6u + (h ? (uint32_t) h->doubleProtectOps  : 0u);
		uint32_t base = isDoubles ? 350u : 250u;
		uint32_t mult = base + (1200u * num) / den; /* Doubles prior 0.55x, Singles prior 0.45x */
		uint32_t lo = isDoubles ? 350u : 250u;
		uint32_t hi = isDoubles ? 1400u : 1250u;
		if (mult < lo) mult = lo;
		if (mult > hi) mult = hi;
		return mult;
	}
	if (isThreat) {
		if (isDoubles) {
			uint32_t num = 2u + (h ? (uint32_t) h->threatProtectUses : 0u);
			uint32_t den = 4u + (h ? (uint32_t) h->threatProtectOps  : 0u);
			uint32_t mult = 650u + (1500u * num) / den; /* Doubles prior 0.50 -> 1.40x */
			if (mult < 850u)  mult = 850u;
			if (mult > 2100u) mult = 2100u;
			return mult;
		}
		uint32_t num = 2u + (h ? (uint32_t) h->threatProtectUses : 0u);
		uint32_t den = 5u + (h ? (uint32_t) h->threatProtectOps  : 0u);
		uint32_t mult = 750u + (1000u * num) / den; /* Singles prior 0.40 -> 1.15x */
		if (mult < 800u)  mult = 800u;
		if (mult > 1750u) mult = 1750u;
		return mult;
	}
	uint32_t num = 1u + (h ? (uint32_t) h->normalProtectUses : 0u);
	uint32_t den = 5u + (h ? (uint32_t) h->normalProtectOps  : 0u);
	uint32_t base = isDoubles ? 850u : 750u;
	uint32_t mult = base + (750u * num) / den; /* Doubles prior 1.00x, Singles prior 0.90x */
	uint32_t lo = isDoubles ? 850u : 750u;
	uint32_t hi = isDoubles ? 1500u : 1400u;
	if (mult < lo) mult = lo;
	if (mult > hi) mult = hi;
	return mult;
}

/*
 * Computes an integer prior weight [80..1000] for a single opponent slot action
 * from its preScore margin, threat state, format, and observed Protect history.
 */
static uint32_t SearchComputeOppSlotWeight(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t oppFlank,
	int32_t bestPreScore,
	const struct PoketopiaSimSlotAction* sa,
	int32_t preScore,
	const struct PoketopiaAiOppBehaviorHistory* oppHist) {
	if (!st || !sa || sa->actionType == POKE_SIM_ACT_NONE) {
		return 100u;
	}
	int32_t delta = bestPreScore - preScore;
	if (delta < 0) delta = 0;
	/* Keep non-Protect preScore weighting mild [180..260] so coarse static preScore never drowns out switches/setup. */
	int32_t base = 260 - (delta / 8);
	if (base < 180) base = 180;
	if (base > 260) base = 260;
	uint32_t weight = (uint32_t) base;

	const struct PoketopiaSimMon* om = SimGetActiveMon(st, 1u, oppFlank);
	if (om && sa->actionType == POKE_SIM_ACT_MOVE && sa->moveSlot < POKE_AIB_MAX_MOVES) {
		uint16_t mvId = om->moves[sa->moveSlot];
		if (SimIsSingleProtectMove(bdb, st, mvId)) {
			struct SearchLethalThreatInfo threat;
			SearchEvalSlotLethalThreat(bdb, st, 1u, oppFlank, &threat);
			bool isDoubles = (st->format == POKE_AI_FORMAT_DOUBLES);
			if (om->protectStreak == 0u) {
				bool highThreat = threat.fasterLethal || threat.doubleThreat;
				uint32_t mult = SearchCalcOppProtectMult(st->format, oppHist, highThreat, false);
				weight = (weight * mult) / 1000u;
				if (isDoubles && highThreat && SimGetActiveMon(st, 1u, (uint8_t) (oppFlank ^ 1u)) != NULL) {
					/* Doubles partner present: protecting the pinned flank while partner acts is a standard line. */
					weight = (weight * 115u) / 100u;
				} else if (!isDoubles) {
					/* Singles stall bonus (Leftovers / Poison Heal / Toxic / Burn / Wish / timer). */
					uint8_t justMask = SearchGetDoubleProtectJustification(bdb, st, 1u, oppFlank);
					if ((justMask & 0x02u) != 0u) {
						weight = (weight * 120u) / 100u;
					}
				}
			} else if (om->protectStreak == 1u) {
				uint32_t mult = SearchCalcOppProtectMult(st->format, oppHist, threat.fasterLethal, true);
				weight = (weight * mult) / 1000u;
			} else {
				weight = 80u;
			}
		}
	}

	if (weight < 80u) weight = 80u;
	if (weight > 1000u) weight = 1000u;
	return weight;
}

enum SearchChanceKind {
	SEARCH_CHANCE_PROTECT_2X = 1, /* protectStreak == 1: 1/3 succ, 2/3 fail */
	SEARCH_CHANCE_ACCURACY   = 2, /* 0 < effAcc < 100: effAcc hit, 100-effAcc miss */
};

struct SearchChanceEvent {
	uint8_t kind;
	uint8_t simSide;
	uint8_t flank;
	uint8_t targetSide;
	uint8_t targetFlank;
	uint8_t isSpread;
	uint8_t canBypassProtect;
	uint16_t succWeight;
	uint16_t failWeight;
	int32_t priorityScore;
};

/*
 * Evaluates a single-turn transition with exact expected-value branching across
 * bidirectional 2x Protect (both AI and opponent protectStreak == 1, 1/3 vs 2/3)
 * and sub-100% accuracy moves (both AI and opponent, effAcc vs 100-effAcc).
 *
 * Unjustified AI 2x Protect is forced to fail so lucky RNG never induces spam.
 * Called only at the root turn transition (rollouts stay single-sample), so
 * expanding up to 2 highest-impact events (max 4 branches, pruned to 3 when a
 * protected target absorbs a single-target attack) keeps worst-case search
 * within milliseconds while eliminating root RNG variance on 2x Protect + miss.
 */
static int32_t SearchEvalTurnWithChanceEv(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaSimState* ws,
	const struct PoketopiaSimJointAction* ja,
	uint32_t rngSeed,
	uint8_t rolloutDepthRem,
	bool isDoubles,
	uint32_t rolloutSeed,
	struct SearchClock* clk) {
	uint8_t maxFlanks = (ws->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	struct PoketopiaSimChanceOverride baseOv;
	memset(&baseOv, 0, sizeof(baseOv));

	struct SearchChanceEvent events[4];
	uint8_t evCount = 0u;
	const struct PoketopiaAiSimAbilityIds* saIds = bdb ? &bdb->simAbilities : NULL;

	for (uint8_t s = 0u; s < 2u; ++s) {
		for (uint8_t f = 0u; f < maxFlanks; ++f) {
			const struct PoketopiaSimSlotAction* sa = &ja->actions[s][f];
			const struct PoketopiaSimMon* m = SimGetActiveMon(ws, s, f);
			if (!m || sa->actionType != POKE_SIM_ACT_MOVE || sa->moveSlot >= POKE_AIB_MAX_MOVES) {
				continue;
			}
			uint16_t mvId = m->moves[sa->moveSlot];
			if (mvId == 0u) {
				continue;
			}
			const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, ws, mvId);
			if (!mm) {
				continue;
			}
			bool isZ = (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE);
			bool isDmax = (sa->gimmickReq == POKE_AIB_ROM_GIMMICK_DYNAMAX)
				|| (m->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX && m->dynamaxTurns > 0u);

			if (!isDmax && SimIsSingleProtectMove(bdb, ws, mvId)) {
				if (m->protectStreak == 1u) {
					if (s == 0u && SearchGetDoubleProtectJustification(bdb, ws, 0u, f) == 0u) {
						/* Force failure on unjustified AI 2x Protect to suppress Protect spam. */
						baseOv.protect2x[0][f] = -1;
					} else if (evCount < 4u) {
						struct SearchChanceEvent* e = &events[evCount++];
						memset(e, 0, sizeof(*e));
						e->kind = SEARCH_CHANCE_PROTECT_2X;
						e->simSide = s;
						e->flank = f;
						e->succWeight = 1u;
						e->failWeight = 2u;
						e->priorityScore = 1000;
					}
				}
				continue;
			}

			/* Accuracy branching applies to non-Z/non-Dmax attacks and accuracy-checked Sleep moves. */
			if (isZ || isDmax) {
				continue;
			}
			bool isAttack = (mm->category != POKE_AI_CAT_STATUS && mm->category != POKE_AI_CAT_NONE);
			bool isAccStatus = (mvId == SIM_MOVE_HYPNOSIS || mvId == SIM_MOVE_SING);
			if (!isAttack && !isAccStatus) {
				continue;
			}

			bool isSpread = isDoubles && isAttack && (
				mm->targetKind == POKE_AI_MTARGET_ALL_FOES
				|| mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY
				|| (mm->flags & POKE_AI_MFLAG_SPREAD_ATK) != 0ULL
				|| (mvId == SIM_MOVE_EXPANDING_FORCE && ws->terrain == POKE_SIM_TERRAIN_PSYCHIC
					&& SimIsGrounded(bdb, ws, NULL, m)));
			uint8_t ts = (sa->targetSide < 2u) ? sa->targetSide : (uint8_t) (s ^ 1u);
			uint8_t tf = (sa->targetFlank < maxFlanks) ? sa->targetFlank : 0u;
			if (!SimGetActiveMon(ws, ts, tf) && ts != s) {
				for (uint8_t alt = 0u; alt < maxFlanks; ++alt) {
					if (SimGetActiveMon(ws, (uint8_t) (s ^ 1u), alt)) {
						ts = (uint8_t) (s ^ 1u);
						tf = alt;
						break;
					}
				}
			}
			const struct PoketopiaSimMon* def = SimGetActiveMon(ws, ts, tf);
			if (!def) {
				continue;
			}
			uint16_t effAcc = SimCalcAccuracyInternal(bdb, ws, s, f, ts, tf, mvId, false);
			if (effAcc == 0u || effAcc >= 100u) {
				continue;
			}
			if (evCount >= 4u) {
				continue;
			}

			int32_t prio = (int32_t) (100u - effAcc);
			bool bypassProt = false;
			if (isAttack) {
				struct PoketopiaSimDamageResult dr;
				PoketopiaSimCalcDamage(bdb, ws, s, f, ts, tf, mvId, sa->gimmickReq, &dr);
				if (dr.typeEffX4 == 0u) {
					/* Skip accuracy branching for immune single targets. */
					if (!isSpread) {
						continue;
					}
				}
				if (!isSpread && dr.maxDamage >= def->curHp) {
					prio += 400;
				} else if (!isSpread) {
					prio += 150;
				} else {
					prio += 60;
				}
				bool hasUnseenOrDrill = bdb && (
					SimMonHasAbilityFlag(bdb, ws, m, POKE_AI_AFLAG_UNSEEN_FIST, true)
					|| (saIds && (SimMonHasAbility(bdb, ws, m, saIds->unseenFist, true)
						|| SimMonHasAbility(bdb, ws, m, saIds->piercingDrill, true))));
				if (hasUnseenOrDrill && ((mm->flags & POKE_AI_MFLAG_CONTACT) != 0ULL)) {
					bypassProt = true;
				}
			} else {
				prio += 90;
			}

			struct SearchChanceEvent* e = &events[evCount++];
			memset(e, 0, sizeof(*e));
			e->kind = SEARCH_CHANCE_ACCURACY;
			e->simSide = s;
			e->flank = f;
			e->targetSide = ts;
			e->targetFlank = tf;
			e->isSpread = isSpread ? 1u : 0u;
			e->canBypassProtect = bypassProt ? 1u : 0u;
			e->succWeight = effAcc;
			e->failWeight = (uint16_t) (100u - effAcc);
			e->priorityScore = prio;
		}
	}

	/* Sort chance events descending by impact and cap branch count to protect the time budget. */
	for (uint8_t a = 0u; a < evCount; ++a) {
		for (uint8_t b = (uint8_t) (a + 1u); b < evCount; ++b) {
			if (events[b].priorityScore > events[a].priorityScore) {
				struct SearchChanceEvent tmp = events[a];
				events[a] = events[b];
				events[b] = tmp;
			}
		}
	}
	/* Cap branch count by budget: full 2-event exact branching at the root turn in normal play,
	 * leaner branching under tight (< 50 ms) GA self-play budgets so deeper depths still finish cleanly. */
	uint8_t maxEvents;
	if (clk && clk->softBudgetMs > 0u && clk->softBudgetMs < 50u) {
		maxEvents = (rolloutDepthRem == 0u) ? 1u : 0u;
	} else {
		maxEvents = 2u;
	}
	uint8_t useCount = (evCount < maxEvents) ? evCount : maxEvents;

	if (useCount == 0u) {
		struct PoketopiaSimState nextSt = *ws;
		struct PoketopiaSimStepTrace trace;
		memset(&trace, 0, sizeof(trace));
		uint32_t rng = rngSeed;
		PoketopiaSimStepTurnTraceInternal(bdb, &nextSt, ja, &rng, &trace, &baseOv);
		int32_t leaf = (rolloutDepthRem == 0u)
			? (clk->nodesEvaluated++, PoketopiaAiBattleEvalState(bdb, w, &nextSt, 0u))
			: (isDoubles
				? SearchRolloutDoubles(bdb, w, &nextSt, rolloutDepthRem, rolloutSeed, clk)
				: SearchRolloutSingles(bdb, w, &nextSt, rolloutDepthRem, rolloutSeed, clk));
		return SearchComputeTransitionShaping(bdb, w, ws, &nextSt, ja, &trace, 0u) + leaf;
	}

	/* Check if event 0 (2x Protect success) completely blocks event 1 (non-bypassing single attack into it). */
	bool collapseBlockedHit = (useCount == 2u
		&& events[0].kind == SEARCH_CHANCE_PROTECT_2X
		&& events[1].kind == SEARCH_CHANCE_ACCURACY
		&& events[1].isSpread == 0u
		&& events[1].canBypassProtect == 0u
		&& events[1].targetSide == events[0].simSide
		&& events[1].targetFlank == events[0].flank);

	uint8_t totalBranches = (uint8_t) (1u << useCount);
	int64_t weightedValSum = 0;
	int64_t totalWeight = 0;

	for (uint8_t mask = 0u; mask < totalBranches; ++mask) {
		if (SearchShouldAbort(clk)) {
			break;
		}
		bool ev0Succ = (mask & 1u) != 0u;
		bool ev1Succ = (mask & 2u) != 0u;
		/* When event 0 Protect succeeds, ev1 hit/miss yields an identical blocked board: evaluate once. */
		if (collapseBlockedHit && ev0Succ && !ev1Succ) {
			continue;
		}

		struct PoketopiaSimChanceOverride ov = baseOv;
		int64_t bWeight = 1;
		for (uint8_t k = 0u; k < useCount; ++k) {
			bool succ = ((mask >> k) & 1u) != 0u;
			const struct SearchChanceEvent* e = &events[k];
			if (collapseBlockedHit && ev0Succ && k == 1u) {
				bWeight *= (int64_t) (e->succWeight + e->failWeight);
				continue;
			}
			bWeight *= (int64_t) (succ ? e->succWeight : e->failWeight);
			if (e->kind == SEARCH_CHANCE_PROTECT_2X) {
				ov.protect2x[e->simSide][e->flank] = succ ? 1 : -1;
			} else {
				ov.moveHit[e->simSide][e->flank] = succ ? 1 : -1;
			}
		}

		struct PoketopiaSimState nextSt = *ws;
		struct PoketopiaSimStepTrace trace;
		memset(&trace, 0, sizeof(trace));
		uint32_t rng = rngSeed;
		PoketopiaSimStepTurnTraceInternal(bdb, &nextSt, ja, &rng, &trace, &ov);
		int32_t leaf = (rolloutDepthRem == 0u)
			? (clk->nodesEvaluated++, PoketopiaAiBattleEvalState(bdb, w, &nextSt, 0u))
			: (isDoubles
				? SearchRolloutDoubles(bdb, w, &nextSt, rolloutDepthRem, rolloutSeed + (uint32_t) (mask * 7u), clk)
				: SearchRolloutSingles(bdb, w, &nextSt, rolloutDepthRem, rolloutSeed + (uint32_t) (mask * 7u), clk));
		int32_t val = SearchComputeTransitionShaping(bdb, w, ws, &nextSt, ja, &trace, 0u) + leaf;
		weightedValSum += val * bWeight;
		totalWeight += bWeight;
	}

	if (totalWeight <= 0) {
		return PoketopiaAiBattleEvalState(bdb, w, ws, 0u);
	}
	return (int32_t) (weightedValSum / totalWeight);
}

/*
 * Selects among closely tied top-K candidates using integer quadratic weights
 * so the AI mixes lines only in genuine coin-flip/read bands without ever
 * picking clearly inferior moves, delaying a guaranteed win, or mixing into
 * a consecutive-switch loop. Deterministic for a fixed searchSeed.
 */
static uint8_t SearchSelectMixedCandidate(
	const struct SearchPairAction* sortedCands,
	uint8_t candCount,
	uint8_t format,
	uint8_t effPolicy,
	uint8_t policyFlags,
	uint8_t selfConsecSwitches,
	uint32_t seedBase,
	uint16_t turnNumber) {
	if (!sortedCands || candCount < 2u) {
		return 0u;
	}
	if (effPolicy == POKE_AIB_POLICY_OPENING
			|| (policyFlags & POKE_AIB_POLICY_FLAG_DETERMINISTIC_SELECT) != 0u) {
		return 0u;
	}
	/* Do not randomize when the top line is already a forced/decisive win (e.g. turn-1 KO vs delayed Protect). */
	if (sortedCands[0].score >= 8000) {
		return 0u;
	}
	int32_t gapMax = (format == POKE_AI_FORMAT_DOUBLES)
		? SEARCH_MIXED_GAP_MAX_DOUBLES : SEARCH_MIXED_GAP_MAX_SINGLES;
	int32_t pad = (format == POKE_AI_FORMAT_DOUBLES)
		? SEARCH_MIXED_PAD_DOUBLES : SEARCH_MIXED_PAD_SINGLES;
	uint8_t limit = (candCount < SEARCH_MIXED_TOP_K) ? candCount : SEARCH_MIXED_TOP_K;
	uint32_t weights[SEARCH_MIXED_TOP_K] = { 0u, 0u, 0u };
	uint32_t totalW = 0u;
	uint8_t eligible = 0u;
	for (uint8_t k = 0u; k < limit; ++k) {
		int32_t gap = sortedCands[0].score - sortedCands[k].score;
		if (gap < 0 || gap > gapMax) {
			break;
		}
		if (k > 0u && selfConsecSwitches >= 1u
				&& (sortedCands[k].slot[0].actionType == POKE_SIM_ACT_SWITCH
					|| (format == POKE_AI_FORMAT_DOUBLES && sortedCands[k].slot[1].actionType == POKE_SIM_ACT_SWITCH))) {
			continue;
		}
		uint32_t d = (uint32_t) (gapMax + pad - gap);
		weights[k] = d * d;
		totalW += weights[k];
		eligible++;
	}
	if (eligible < 2u || totalW == 0u) {
		return 0u;
	}
	uint32_t rng = seedBase ^ ((uint32_t) turnNumber * 0x9E3779B1u) ^ 0x51F3A1D7u;
	if (rng == 0u) rng = 0x51F3A1D7u;
	uint32_t roll = NextXorshift32(&rng) % totalW;
	uint32_t acc = 0u;
	for (uint8_t k = 0u; k < limit; ++k) {
		if (weights[k] == 0u) {
			continue;
		}
		acc += weights[k];
		if (roll < acc) {
			return k;
		}
	}
	return 0u;
}

static bool SearchSinglesExpectiminimax(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaAiBattleThinkReq* req,
	const struct PoketopiaAiOppBehaviorHistory* oppHist,
	const struct SearchPimcWorld worlds[SEARCH_MAX_PIMC_WORLDS],
	uint8_t worldCount,
	uint8_t actingSide,
	struct SearchClock* clk,
	struct PoketopiaAiBattleThinkResult* out) {
	const struct PoketopiaSimState* root = &worlds[0].st;
	bool forbidSwitch = (req->selfSwitchForbiddenMask & 0x1u) != 0u;

	struct SearchScoredSlotAction aiBuf[SEARCH_MAX_SLOT_ACTIONS];
	uint8_t aiCount = GenerateLegalSlotActions(bdb, w, root, 0u, 0u, forbidSwitch, aiBuf, SEARCH_MAX_SLOT_ACTIONS);

	struct SearchPairAction cands[SEARCH_MAX_SLOT_ACTIONS];
	for (uint8_t i = 0; i < aiCount; ++i) {
		cands[i].slot[0] = aiBuf[i].act;
		memset(&cands[i].slot[1], 0, sizeof(cands[i].slot[1]));
		cands[i].slot[1].actionType = POKE_SIM_ACT_NONE;
		cands[i].score = aiBuf[i].preScore;
		cands[i].reasonCode = SearchClassifyReason(bdb, root, &aiBuf[i].act);
	}

	/* Fallback decision ready immediately even if cancelled before node 1. */
	SearchFillThinkDecision(&out->decisions[0], actingSide, &cands[0].slot[0], POKE_AIB_REASON_FALLBACK, 50u);
	out->ok = true;
	out->fallbackUsed = true;
	out->searchDepth = 0u;

	uint8_t bestIdxCommitted = 0u;
	int32_t bestScoreCommitted = cands[0].score;
	int32_t secondScoreCommitted = cands[0].score;
	uint8_t completedDepth = 0u;

	/* Depth 1: full legal AI actions x top-K opponent responses across PIMC worlds. */
	uint8_t effPolicy = (req->policyTier == POKE_AIB_POLICY_AUTO_MAX)
		? POKE_AIB_POLICY_OPTIMAL : req->policyTier;
	uint8_t maxDepth = (effPolicy == POKE_AIB_POLICY_OPENING) ? 1u
		: ((effPolicy == POKE_AIB_POLICY_STANDARD) ? 2u : 3u);
	uint8_t d1OppLimit = (effPolicy == POKE_AIB_POLICY_OPENING) ? 2u : 5u;
	bool depth1Complete = true;
	uint32_t seedBase = req->searchSeed ? req->searchSeed : (uint32_t) (req->turnNumber * 2654435761u + 17u);
	for (uint8_t i = 0; i < aiCount; ++i) {
		if (SearchShouldAbort(clk)) {
			depth1Complete = false;
			break;
		}
		int64_t worldSum = 0;
		uint32_t worldWeightSum = 0u;
		for (uint8_t wk = 0; wk < worldCount; ++wk) {
			if (SearchShouldAbort(clk)) {
				depth1Complete = false;
				break;
			}
			const struct PoketopiaSimState* ws = &worlds[wk].st;
			struct SearchScoredSlotAction oppBuf[SEARCH_MAX_SLOT_ACTIONS];
			uint8_t oppCount = GenerateLegalSlotActions(bdb, w, ws, 1u, 0u, false, oppBuf, d1OppLimit);
			int32_t oppTopPre = (oppCount > 0u) ? oppBuf[0].preScore : 0;
			int64_t weightedSum = 0;
			int64_t weightTotal = 0;
			int32_t minVal = INT32_MAX;
			for (uint8_t j = 0; j < oppCount; ++j) {
				if (SearchShouldAbort(clk)) {
					depth1Complete = false;
					break;
				}
				struct PoketopiaSimJointAction ja;
				memset(&ja, 0, sizeof(ja));
				ja.actions[0][0] = cands[i].slot[0];
				ja.actions[1][0] = oppBuf[j].act;
				uint32_t rng = seedBase ^ (uint32_t) (wk * 97u);
				int32_t val = SearchEvalTurnWithChanceEv(bdb, w, ws, &ja, rng, 0u, false, seedBase, clk);
				uint32_t ow = SearchComputeOppSlotWeight(
					bdb, ws, 0u, oppTopPre, &oppBuf[j].act, oppBuf[j].preScore, oppHist);
				weightedSum += (int64_t) val * (int64_t) ow;
				weightTotal += (int64_t) ow;
				if (val < minVal) minVal = val;
			}
			if (weightTotal > 0) {
				int32_t avg = (int32_t) (weightedSum / weightTotal);
				int32_t blend = (SEARCH_EV_WEIGHT_PCT * avg + SEARCH_MIN_WEIGHT_PCT * minVal) / 100;
				worldSum += (int64_t) blend * (int64_t) worlds[wk].weightPermille;
				worldWeightSum += worlds[wk].weightPermille;
			}
		}
		if (!depth1Complete) {
			break;
		}
		if (worldWeightSum > 0u) {
			cands[i].score = (int32_t) (worldSum / (int64_t) worldWeightSum);
		}
	}

	if (depth1Complete) {
		qsort(cands, aiCount, sizeof(cands[0]), ComparePairActionDesc);
		bestIdxCommitted = 0u;
		bestScoreCommitted = cands[0].score;
		secondScoreCommitted = (aiCount > 1u) ? cands[1].score : (cands[0].score - 100);
		completedDepth = 1u;
		out->fallbackUsed = false;
	}

	/* Iterative deepening: Depth 2 and Depth 3 on top-B beam actions (capped by HPTL policy tier). */
	for (uint8_t depth = 2u; depth <= maxDepth && depth1Complete; ++depth) {
		if (SearchPastSoftBudget(clk)) {
			break;
		}
		uint8_t beam = (aiCount < 6u) ? aiCount : 6u;
		uint8_t activeWorlds = (depth == 2u) ? (worldCount < 2u ? worldCount : 2u) : 1u;
		struct SearchPairAction nextBeam[6];
		memcpy(nextBeam, cands, beam * sizeof(nextBeam[0]));
		bool depthComplete = true;

		for (uint8_t i = 0; i < beam; ++i) {
			if (SearchShouldAbort(clk)) {
				depthComplete = false;
				break;
			}
			int64_t worldSum = 0;
			uint32_t worldWeightSum = 0u;
			for (uint8_t wk = 0; wk < activeWorlds; ++wk) {
				if (SearchShouldAbort(clk)) {
					depthComplete = false;
					break;
				}
				const struct PoketopiaSimState* ws = &worlds[wk].st;
				struct SearchScoredSlotAction oppBuf[SEARCH_MAX_SLOT_ACTIONS];
				uint8_t oppCount = GenerateLegalSlotActions(bdb, w, ws, 1u, 0u, false, oppBuf, (depth == 2u) ? 3u : 2u);
				int32_t oppTopPre = (oppCount > 0u) ? oppBuf[0].preScore : 0;
				int64_t weightedSum = 0;
				int64_t weightTotal = 0;
				int32_t minVal = INT32_MAX;
				for (uint8_t j = 0; j < oppCount; ++j) {
					if (SearchShouldAbort(clk)) {
						depthComplete = false;
						break;
					}
					struct PoketopiaSimJointAction ja;
					memset(&ja, 0, sizeof(ja));
					ja.actions[0][0] = nextBeam[i].slot[0];
					ja.actions[1][0] = oppBuf[j].act;
					uint32_t rng = seedBase ^ (uint32_t) (wk * 97u);
					int32_t val = SearchEvalTurnWithChanceEv(
						bdb, w, ws, &ja, rng, (uint8_t) (depth - 1u), false, seedBase + j, clk);
					uint32_t ow = SearchComputeOppSlotWeight(
						bdb, ws, 0u, oppTopPre, &oppBuf[j].act, oppBuf[j].preScore, oppHist);
					weightedSum += (int64_t) val * (int64_t) ow;
					weightTotal += (int64_t) ow;
					if (val < minVal) minVal = val;
				}
				if (!depthComplete) break;
				if (weightTotal > 0) {
					int32_t avg = (int32_t) (weightedSum / weightTotal);
					int32_t blend = (SEARCH_EV_WEIGHT_PCT * avg + SEARCH_MIN_WEIGHT_PCT * minVal) / 100;
					worldSum += (int64_t) blend * (int64_t) worlds[wk].weightPermille;
					worldWeightSum += worlds[wk].weightPermille;
				}
			}
			if (!depthComplete) break;
			if (worldWeightSum > 0u) {
				nextBeam[i].score = (int32_t) (worldSum / (int64_t) worldWeightSum);
			}
		}

		if (depthComplete) {
			qsort(nextBeam, beam, sizeof(nextBeam[0]), ComparePairActionDesc);
			memcpy(cands, nextBeam, beam * sizeof(nextBeam[0]));
			bestIdxCommitted = 0u;
			bestScoreCommitted = cands[0].score;
			secondScoreCommitted = (beam > 1u) ? cands[1].score : (cands[0].score - 100);
			completedDepth = depth;
		} else {
			break;
		}
	}

	/* OPENING policy mild deterministic softness; STANDARD/OPTIMAL apply tie-band mixed strategy only. */
	if (effPolicy == POKE_AIB_POLICY_OPENING && completedDepth >= 1u && aiCount >= 2u) {
		int32_t gap = cands[0].score - cands[1].score;
		if (gap <= 450 && cands[1].slot[0].actionType == POKE_SIM_ACT_MOVE
				&& cands[1].slot[0].gimmickReq == POKE_AIB_ROM_GIMMICK_NONE
				&& ((seedBase ^ (uint32_t) req->turnNumber) % 5u) < 2u) {
			bestIdxCommitted = 1u;
			bestScoreCommitted = cands[1].score;
		}
	} else if (completedDepth >= 1u && aiCount >= 2u) {
		uint8_t mixIdx = SearchSelectMixedCandidate(
			cands, aiCount, POKE_AI_FORMAT_SINGLES, effPolicy, req->policyFlags,
			root->consecutiveSwitches[0], seedBase, req->turnNumber);
		if (mixIdx < aiCount) {
			bestIdxCommitted = mixIdx;
			bestScoreCommitted = cands[mixIdx].score;
		}
	}

	uint8_t conf = SearchConfidenceFromMargin(bestScoreCommitted, secondScoreCommitted);
	SearchFillThinkDecision(&out->decisions[0], actingSide, &cands[bestIdxCommitted].slot[0],
		cands[bestIdxCommitted].reasonCode, conf);
	out->ok = true;
	out->timedOut = clk->timedOut;
	out->bestScore = bestScoreCommitted;
	out->nodesEvaluated = clk->nodesEvaluated;
	out->elapsedMs = SearchElapsedMs(clk);
	out->searchDepth = completedDepth;
	return true;
}

static bool SearchDoublesExpectiminimax(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleWeights* w,
	const struct PoketopiaAiBattleThinkReq* req,
	const struct PoketopiaAiOppBehaviorHistory* oppHist,
	const struct SearchPimcWorld worlds[SEARCH_MAX_PIMC_WORLDS],
	uint8_t worldCount,
	uint8_t actingSide,
	struct SearchClock* clk,
	struct PoketopiaAiBattleThinkResult* out) {
	const struct PoketopiaSimState* root = &worlds[0].st;
	bool forbid0 = (req->selfSwitchForbiddenMask & 0x1u) != 0u;
	bool forbid1 = (req->selfSwitchForbiddenMask & 0x2u) != 0u;

	struct SearchScoredSlotAction ai0[SEARCH_MAX_SLOT_ACTIONS];
	struct SearchScoredSlotAction ai1[SEARCH_MAX_SLOT_ACTIONS];
	uint8_t nAi0 = GenerateLegalSlotActions(bdb, w, root, 0u, 0u, forbid0, ai0, 6u);
	uint8_t nAi1 = GenerateLegalSlotActions(bdb, w, root, 0u, 1u, forbid1, ai1, 6u);

	struct SearchPairAction joints[SEARCH_MAX_JOINT_ACTIONS];
	uint8_t jointCount = 0u;
	for (uint8_t i0 = 0; i0 < nAi0 && jointCount < SEARCH_MAX_JOINT_ACTIONS; ++i0) {
		for (uint8_t i1 = 0; i1 < nAi1 && jointCount < SEARCH_MAX_JOINT_ACTIONS; ++i1) {
			if (!SearchPairLegal(&ai0[i0].act, &ai1[i1].act)) {
				continue;
			}
			joints[jointCount].slot[0] = ai0[i0].act;
			joints[jointCount].slot[1] = ai1[i1].act;
			joints[jointCount].score = ai0[i0].preScore + ai1[i1].preScore;
			joints[jointCount].reasonCode = (ai0[i0].act.targetSide == 0u || ai1[i1].act.targetSide == 0u)
				? POKE_AIB_REASON_PARTNER_COMBO
				: SearchClassifyReason(bdb, root, &ai0[i0].act);
			jointCount++;
		}
	}
	if (jointCount == 0u) {
		joints[0].slot[0] = ai0[0].act;
		joints[0].slot[1] = ai1[0].act;
		joints[0].slot[1].actionType = POKE_SIM_ACT_NONE;
		joints[0].score = 0;
		joints[0].reasonCode = POKE_AIB_REASON_FALLBACK;
		jointCount = 1u;
	}
	qsort(joints, jointCount, sizeof(joints[0]), ComparePairActionDesc);
	if (jointCount > 24u) {
		jointCount = 24u;
	}

	SearchFillThinkDecision(&out->decisions[0], actingSide, &joints[0].slot[0], POKE_AIB_REASON_FALLBACK, 50u);
	SearchFillThinkDecision(&out->decisions[1], actingSide, &joints[0].slot[1], POKE_AIB_REASON_FALLBACK, 50u);
	out->ok = true;
	out->fallbackUsed = true;
	out->searchDepth = 0u;

	uint8_t effPolicy = (req->policyTier == POKE_AIB_POLICY_AUTO_MAX)
		? POKE_AIB_POLICY_OPTIMAL : req->policyTier;
	uint8_t maxDepth = (effPolicy == POKE_AIB_POLICY_OPENING) ? 1u
		: ((effPolicy == POKE_AIB_POLICY_STANDARD) ? 2u : 3u);
	uint8_t oppJointKeep = (effPolicy == POKE_AIB_POLICY_OPENING) ? 2u : 6u;
	int32_t bestScoreCommitted = joints[0].score;
	int32_t secondScoreCommitted = joints[0].score;
	uint8_t completedDepth = 0u;
	bool depth1Complete = true;
	uint32_t seedBase = req->searchSeed ? req->searchSeed : (uint32_t) (req->turnNumber * 2654435761u + 37u);

	/* Pre-build top opponent joint responses sorted by state/history-weighted priors per world. */
	struct SearchPairAction oppJoints[SEARCH_MAX_PIMC_WORLDS][SEARCH_MAX_OPP_JOINT];
	uint32_t oppJointWeights[SEARCH_MAX_PIMC_WORLDS][SEARCH_MAX_OPP_JOINT];
	uint8_t oppJointCount[SEARCH_MAX_PIMC_WORLDS];
	memset(oppJointWeights, 0, sizeof(oppJointWeights));
	memset(oppJointCount, 0, sizeof(oppJointCount));
	for (uint8_t wk = 0; wk < worldCount; ++wk) {
		if (SearchShouldAbort(clk)) {
			depth1Complete = false;
			break;
		}
		const struct PoketopiaSimState* ws = &worlds[wk].st;
		struct SearchScoredSlotAction op0[SEARCH_MAX_SLOT_ACTIONS];
		struct SearchScoredSlotAction op1[SEARCH_MAX_SLOT_ACTIONS];
		uint8_t nOp0 = GenerateLegalSlotActions(bdb, w, ws, 1u, 0u, false, op0, 3u);
		uint8_t nOp1 = GenerateLegalSlotActions(bdb, w, ws, 1u, 1u, false, op1, 3u);
		int32_t topPre0 = (nOp0 > 0u) ? op0[0].preScore : 0;
		int32_t topPre1 = (nOp1 > 0u) ? op1[0].preScore : 0;
		uint32_t wOp0[4] = { 100u, 100u, 100u, 100u };
		uint32_t wOp1[4] = { 100u, 100u, 100u, 100u };
		bool protOp0[4] = { false, false, false, false };
		bool protOp1[4] = { false, false, false, false };
		const struct PoketopiaSimMon* om0 = SimGetActiveMon(ws, 1u, 0u);
		const struct PoketopiaSimMon* om1 = SimGetActiveMon(ws, 1u, 1u);
		for (uint8_t j0 = 0u; j0 < nOp0 && j0 < 4u; ++j0) {
			wOp0[j0] = SearchComputeOppSlotWeight(bdb, ws, 0u, topPre0, &op0[j0].act, op0[j0].preScore, oppHist);
			if (om0 && op0[j0].act.actionType == POKE_SIM_ACT_MOVE && op0[j0].act.moveSlot < POKE_AIB_MAX_MOVES) {
				protOp0[j0] = SimIsSingleProtectMove(bdb, ws, om0->moves[op0[j0].act.moveSlot]);
			}
		}
		for (uint8_t j1 = 0u; j1 < nOp1 && j1 < 4u; ++j1) {
			wOp1[j1] = SearchComputeOppSlotWeight(bdb, ws, 1u, topPre1, &op1[j1].act, op1[j1].preScore, oppHist);
			if (om1 && op1[j1].act.actionType == POKE_SIM_ACT_MOVE && op1[j1].act.moveSlot < POKE_AIB_MAX_MOVES) {
				protOp1[j1] = SimIsSingleProtectMove(bdb, ws, om1->moves[op1[j1].act.moveSlot]);
			}
		}

		struct SearchPairAction rawOpp[12];
		uint32_t rawW[12];
		uint8_t rawHasProt[12];
		uint8_t rc = 0u;
		for (uint8_t j0 = 0; j0 < nOp0 && rc < 12u; ++j0) {
			for (uint8_t j1 = 0; j1 < nOp1 && rc < 12u; ++j1) {
				if (!SearchPairLegal(&op0[j0].act, &op1[j1].act)) continue;
				uint32_t pairW = (op1[j1].act.actionType == POKE_SIM_ACT_NONE)
					? wOp0[j0]
					: ((op0[j0].act.actionType == POKE_SIM_ACT_NONE) ? wOp1[j1] : ((wOp0[j0] * wOp1[j1]) / 100u));
				if (pairW < 80u) pairW = 80u;
				rawOpp[rc].slot[0] = op0[j0].act;
				rawOpp[rc].slot[1] = op1[j1].act;
				/* Sort primarily by state/history prior weight, breaking ties with static preScore sum. */
				rawOpp[rc].score = (int32_t) (pairW * 64u) + ((op0[j0].preScore + op1[j1].preScore) / 4);
				rawOpp[rc].reasonCode = 0u;
				rawW[rc] = pairW;
				rawHasProt[rc] = (protOp0[j0] || protOp1[j1]) ? 1u : 0u;
				rc++;
			}
		}
		for (uint8_t a = 0u; a < rc; ++a) {
			for (uint8_t b = (uint8_t) (a + 1u); b < rc; ++b) {
				if (rawOpp[b].score > rawOpp[a].score) {
					struct SearchPairAction tp = rawOpp[a]; rawOpp[a] = rawOpp[b]; rawOpp[b] = tp;
					uint32_t tw = rawW[a]; rawW[a] = rawW[b]; rawW[b] = tw;
					uint8_t th = rawHasProt[a]; rawHasProt[a] = rawHasProt[b]; rawHasProt[b] = th;
				}
			}
		}
		uint8_t keep = (rc < oppJointKeep) ? rc : oppJointKeep;
		/* Guarantee Depth 2/3 top-3 opponent responses retain both Protect and non-Protect lines when available. */
		if (keep >= 3u) {
			bool top3HasProt = (rawHasProt[0] || rawHasProt[1] || rawHasProt[2]);
			bool top3HasNonProt = (!rawHasProt[0] || !rawHasProt[1] || !rawHasProt[2]);
			if (!top3HasProt || !top3HasNonProt) {
				uint8_t want = top3HasProt ? 0u : 1u;
				for (uint8_t j = 3u; j < keep; ++j) {
					if (rawHasProt[j] == want) {
						struct SearchPairAction tp = rawOpp[2]; rawOpp[2] = rawOpp[j]; rawOpp[j] = tp;
						uint32_t tw = rawW[2]; rawW[2] = rawW[j]; rawW[j] = tw;
						uint8_t th = rawHasProt[2]; rawHasProt[2] = rawHasProt[j]; rawHasProt[j] = th;
						break;
					}
				}
			}
		}
		for (uint8_t j = 0u; j < keep; ++j) {
			oppJoints[wk][j] = rawOpp[j];
			oppJointWeights[wk][j] = rawW[j];
		}
		oppJointCount[wk] = keep;
	}

	/* Depth 1: coordinated 2v2 joint action matrix across PIMC worlds. */
	for (uint8_t i = 0; i < jointCount && depth1Complete; ++i) {
		if (SearchShouldAbort(clk)) {
			depth1Complete = false;
			break;
		}
		int64_t worldSum = 0;
		uint32_t worldWeightSum = 0u;
		for (uint8_t wk = 0; wk < worldCount; ++wk) {
			if (SearchShouldAbort(clk)) {
				depth1Complete = false;
				break;
			}
			const struct PoketopiaSimState* ws = &worlds[wk].st;
			int64_t weightedSum = 0;
			int64_t weightTotal = 0;
			int32_t minVal = INT32_MAX;
			for (uint8_t j = 0; j < oppJointCount[wk]; ++j) {
				if (SearchShouldAbort(clk)) {
					depth1Complete = false;
					break;
				}
				struct PoketopiaSimJointAction ja;
				memset(&ja, 0, sizeof(ja));
				ja.actions[0][0] = joints[i].slot[0];
				ja.actions[0][1] = joints[i].slot[1];
				ja.actions[1][0] = oppJoints[wk][j].slot[0];
				ja.actions[1][1] = oppJoints[wk][j].slot[1];
				uint32_t rng = seedBase ^ (uint32_t) (wk * 97u);
				int32_t val = SearchEvalTurnWithChanceEv(bdb, w, ws, &ja, rng, 0u, true, seedBase, clk);
				uint32_t ow = oppJointWeights[wk][j] ? oppJointWeights[wk][j] : 100u;
				weightedSum += (int64_t) val * (int64_t) ow;
				weightTotal += (int64_t) ow;
				if (val < minVal) minVal = val;
			}
			if (weightTotal > 0) {
				int32_t avg = (int32_t) (weightedSum / weightTotal);
				int32_t blend = (SEARCH_EV_WEIGHT_PCT * avg + SEARCH_MIN_WEIGHT_PCT * minVal) / 100;
				worldSum += (int64_t) blend * (int64_t) worlds[wk].weightPermille;
				worldWeightSum += worlds[wk].weightPermille;
			}
		}
		if (!depth1Complete) break;
		if (worldWeightSum > 0u) {
			joints[i].score = (int32_t) (worldSum / (int64_t) worldWeightSum);
		}
	}

	if (depth1Complete) {
		qsort(joints, jointCount, sizeof(joints[0]), ComparePairActionDesc);
		bestScoreCommitted = joints[0].score;
		secondScoreCommitted = (jointCount > 1u) ? joints[1].score : (joints[0].score - 100);
		completedDepth = 1u;
		out->fallbackUsed = false;
	}

	/* Iterative deepening: Depth 2 (and Depth 3 when budget & HPTL policy permit) on top-5 joint pairs. */
	for (uint8_t depth = 2u; depth <= maxDepth && depth1Complete; ++depth) {
		if (SearchPastSoftBudget(clk)) {
			break;
		}
		uint8_t beam = (jointCount < 5u) ? jointCount : 5u;
		uint8_t activeWorlds = (depth == 2u) ? (worldCount < 2u ? worldCount : 2u) : 1u;
		struct SearchPairAction nextBeam[5];
		memcpy(nextBeam, joints, beam * sizeof(nextBeam[0]));
		bool depthComplete = true;

		for (uint8_t i = 0; i < beam; ++i) {
			if (SearchShouldAbort(clk)) {
				depthComplete = false;
				break;
			}
			int64_t worldSum = 0;
			uint32_t worldWeightSum = 0u;
			for (uint8_t wk = 0; wk < activeWorlds; ++wk) {
				if (SearchShouldAbort(clk)) {
					depthComplete = false;
					break;
				}
				const struct PoketopiaSimState* ws = &worlds[wk].st;
				uint8_t maxOp = (oppJointCount[wk] < 3u) ? oppJointCount[wk] : 3u;
				int64_t weightedSum = 0;
				int64_t weightTotal = 0;
				int32_t minVal = INT32_MAX;
				for (uint8_t j = 0; j < maxOp; ++j) {
					if (SearchShouldAbort(clk)) {
						depthComplete = false;
						break;
					}
					struct PoketopiaSimJointAction ja;
					memset(&ja, 0, sizeof(ja));
					ja.actions[0][0] = nextBeam[i].slot[0];
					ja.actions[0][1] = nextBeam[i].slot[1];
					ja.actions[1][0] = oppJoints[wk][j].slot[0];
					ja.actions[1][1] = oppJoints[wk][j].slot[1];
					uint32_t rng = seedBase ^ (uint32_t) (wk * 97u);
					int32_t val = SearchEvalTurnWithChanceEv(
						bdb, w, ws, &ja, rng, (uint8_t) (depth - 1u), true, seedBase + j, clk);
					uint32_t ow = oppJointWeights[wk][j] ? oppJointWeights[wk][j] : 100u;
					weightedSum += (int64_t) val * (int64_t) ow;
					weightTotal += (int64_t) ow;
					if (val < minVal) minVal = val;
				}
				if (!depthComplete) break;
				if (weightTotal > 0) {
					int32_t avg = (int32_t) (weightedSum / weightTotal);
					int32_t blend = (SEARCH_EV_WEIGHT_PCT * avg + SEARCH_MIN_WEIGHT_PCT * minVal) / 100;
					worldSum += (int64_t) blend * (int64_t) worlds[wk].weightPermille;
					worldWeightSum += worlds[wk].weightPermille;
				}
			}
			if (!depthComplete) break;
			if (worldWeightSum > 0u) {
				nextBeam[i].score = (int32_t) (worldSum / (int64_t) worldWeightSum);
			}
		}

		if (depthComplete) {
			qsort(nextBeam, beam, sizeof(nextBeam[0]), ComparePairActionDesc);
			memcpy(joints, nextBeam, beam * sizeof(nextBeam[0]));
			bestScoreCommitted = joints[0].score;
			secondScoreCommitted = (beam > 1u) ? joints[1].score : (joints[0].score - 100);
			completedDepth = depth;
		} else {
			break;
		}
	}

	uint8_t chosenJointIdx = 0u;
	if (effPolicy == POKE_AIB_POLICY_OPENING && completedDepth >= 1u && jointCount >= 2u) {
		int32_t gap = joints[0].score - joints[1].score;
		if (gap <= 450 && joints[1].slot[0].actionType == POKE_SIM_ACT_MOVE
				&& joints[1].slot[0].gimmickReq == POKE_AIB_ROM_GIMMICK_NONE
				&& joints[1].slot[1].gimmickReq == POKE_AIB_ROM_GIMMICK_NONE
				&& ((seedBase ^ (uint32_t) req->turnNumber) % 5u) < 2u) {
			chosenJointIdx = 1u;
			bestScoreCommitted = joints[1].score;
		}
	} else if (completedDepth >= 1u && jointCount >= 2u) {
		uint8_t mixIdx = SearchSelectMixedCandidate(
			joints, jointCount, POKE_AI_FORMAT_DOUBLES, effPolicy, req->policyFlags,
			root->consecutiveSwitches[0], seedBase, req->turnNumber);
		if (mixIdx < jointCount) {
			chosenJointIdx = mixIdx;
			bestScoreCommitted = joints[mixIdx].score;
		}
	}

	uint8_t conf = SearchConfidenceFromMargin(bestScoreCommitted, secondScoreCommitted);
	SearchFillThinkDecision(&out->decisions[0], actingSide, &joints[chosenJointIdx].slot[0], joints[chosenJointIdx].reasonCode, conf);
	SearchFillThinkDecision(&out->decisions[1], actingSide, &joints[chosenJointIdx].slot[1], joints[chosenJointIdx].reasonCode, conf);
	out->ok = true;
	out->timedOut = clk->timedOut;
	out->bestScore = bestScoreCommitted;
	out->nodesEvaluated = clk->nodesEvaluated;
	out->elapsedMs = SearchElapsedMs(clk);
	out->searchDepth = completedDepth;
	return true;
}

bool PoketopiaAiBattleDecide(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleThinkReq* req,
	struct PoketopiaAiBattleThinkResult* out) {
	if (!bdb || !req || !out) {
		if (out) {
			memset(out, 0, sizeof(*out));
		}
		return false;
	}
	memset(out, 0, sizeof(*out));
	if (req->format != POKE_AI_FORMAT_SINGLES && req->format != POKE_AI_FORMAT_DOUBLES) {
		return false;
	}

	uint8_t effPolicy = (req->policyTier == POKE_AIB_POLICY_AUTO_MAX)
		? POKE_AIB_POLICY_OPTIMAL : req->policyTier;
	uint32_t requested = (req->timeBudgetMs == 0u) ? POKE_AIB_TIME_SOFT_MAX_MS : req->timeBudgetMs;
	uint32_t hardMs = (requested < POKE_AIB_TIME_HARD_MAX_MS) ? requested : POKE_AIB_TIME_HARD_MAX_MS;
	uint32_t softMs = (requested < POKE_AIB_TIME_SOFT_MAX_MS) ? requested : POKE_AIB_TIME_SOFT_MAX_MS;
	if (effPolicy == POKE_AIB_POLICY_OPENING) {
		if (softMs > 150u) softMs = 150u;
		if (hardMs > 300u) hardMs = 300u;
	}
	uint32_t depthLaunchMs = (softMs * 7u) / 10u;

	struct SearchClock clk;
	memset(&clk, 0, sizeof(clk));
	clk.startMs = SearchNowMs();
	clk.softDeadlineMs = clk.startMs + depthLaunchMs;
	clk.hardDeadlineMs = clk.startMs + hardMs;
	clk.softBudgetMs = softMs;
	clk.cancelRequested = req->cancelRequested;

	struct PoketopiaAiBattleWeights fallbackW;
	const struct PoketopiaAiBattleWeights* wt = SearchResolveWeights(
		bdb, req->weightsOverride, req->format, req->baseState.balanceModeMask, &fallbackW);
	uint8_t actingSide = sess ? (sess->actingSide & 1u) : 1u;

	if (req->promptType != POKE_AIB_PROMPT_ACTION) {
		return SolveForcedSwitch(bdb, wt, req, actingSide, &clk, out);
	}

	struct SearchPimcWorld worlds[SEARCH_MAX_PIMC_WORLDS];
	uint8_t worldCount = SearchBuildPimcWorlds(bdb, sess, req, softMs, worlds);
	const struct PoketopiaAiOppBehaviorHistory* oppHist = (sess
		&& (req->policyFlags & POKE_AIB_POLICY_FLAG_DISABLE_HISTORY) == 0u)
		? &sess->oppBehavior : NULL;
	if (req->format == POKE_AI_FORMAT_DOUBLES) {
		return SearchDoublesExpectiminimax(bdb, wt, req, oppHist, worlds, worldCount, actingSide, &clk, out);
	}
	return SearchSinglesExpectiminimax(bdb, wt, req, oppHist, worlds, worldCount, actingSide, &clk, out);
}

static uint16_t WireReadLE16(const uint8_t* p) {
	return (uint16_t) p[0] | ((uint16_t) p[1] << 8);
}

static uint32_t WireReadLE32(const uint8_t* p) {
	return (uint32_t) p[0]
		| ((uint32_t) p[1] << 8)
		| ((uint32_t) p[2] << 16)
		| ((uint32_t) p[3] << 24);
}

static uint8_t WireMapRomWeatherToSim(uint8_t romWeather) {
	/* ROM MapWeatherCode: 1=RAIN, 2=SUN, 3=SAND, 4=SNOW. Sim: 1=SUN, 2=RAIN. */
	switch (romWeather) {
	case 1u: return POKE_SIM_WEATHER_RAIN;
	case 2u: return POKE_SIM_WEATHER_SUN;
	case 3u: return POKE_SIM_WEATHER_SAND;
	case 4u: return POKE_SIM_WEATHER_SNOW;
	default: return POKE_SIM_WEATHER_NONE;
	}
}

static uint8_t WireMapRomTerrainToSim(uint8_t romTerrain) {
	/* ROM enum BattleTerrain: 1=GRASSY, 2=MISTY, 3=ELECTRIC, 4=PSYCHIC. */
	switch (romTerrain) {
	case 1u: return POKE_SIM_TERRAIN_GRASSY;
	case 2u: return POKE_SIM_TERRAIN_MISTY;
	case 3u: return POKE_SIM_TERRAIN_ELECTRIC;
	case 4u: return POKE_SIM_TERRAIN_PSYCHIC;
	default: return POKE_SIM_TERRAIN_NONE;
	}
}

static uint8_t WireConvertRomGimmickMask(uint8_t romMask) {
	uint8_t outMask = 0u;
	for (uint16_t g = 1u; g <= POKE_AIB_ROM_GIMMICK_TERA; ++g) {
		if (romMask & (1u << g)) {
			outMask |= RomGimmickToBit(g);
		}
	}
	if ((outMask & POKE_AIB_GIMMICK_DYNAMAX) != 0u) {
		outMask |= POKE_AIB_GIMMICK_GMAX;
	}
	return outMask;
}

static uint8_t WireInferSelfCanGimmickMask(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaSimMon* mon,
	uint8_t monFlags) {
	if (!mon || mon->species == 0u || !sess) {
		return 0u;
	}
	/*
	 * Strict ROM usableGimmickMask gating:
	 *   bit 1 = MEGA, bit 2 = ULTRA_BURST, bit 3 = Z_MOVE, bit 4 = DYNAMAX, bit 5 = TERA.
	 * Never enable gimmicks when allowedGimmickMask is 0 or lacks the matching ROM bit.
	 */
	uint8_t allowed = sess->allowedGimmickMask;
	if (allowed == 0u) {
		return 0u;
	}
	uint8_t mask = 0u;
	uint32_t itFlags = SimGetItemFlags(bdb, mon->item);

	if ((allowed & (1u << POKE_AIB_ROM_GIMMICK_MEGA)) != 0u) {
		bool canMega = ((itFlags & POKE_AI_IFLAG_MEGA_STONE) != 0u);
		if (!canMega && bdb && bdb->baseDb) {
			for (uint16_t i = 0u; i < bdb->baseDb->formCount; ++i) {
				const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
				if (fm->baseSpecies == mon->species
						&& fm->kind == POKE_AI_FORM_MEGA_MOVE
						&& MovesContain(mon->moves, fm->triggerId)) {
					canMega = true;
					break;
				}
			}
		}
		if (canMega) {
			mask |= POKE_AIB_GIMMICK_MEGA;
		}
	}
	if ((allowed & (1u << POKE_AIB_ROM_GIMMICK_ULTRA_BURST)) != 0u && bdb && bdb->baseDb) {
		for (uint16_t i = 0u; i < bdb->baseDb->formCount; ++i) {
			const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
			if (fm->kind == POKE_AI_FORM_ULTRA_BURST
					&& fm->baseSpecies == mon->species
					&& fm->triggerId == mon->item) {
				mask |= POKE_AIB_GIMMICK_ULTRA_BURST;
				break;
			}
		}
	}
	if ((allowed & (1u << POKE_AIB_ROM_GIMMICK_Z_MOVE)) != 0u
			&& (itFlags & POKE_AI_IFLAG_Z_CRYSTAL) != 0u) {
		mask |= POKE_AIB_GIMMICK_ZMOVE;
	}
	if ((allowed & (1u << POKE_AIB_ROM_GIMMICK_DYNAMAX)) != 0u) {
		mask |= POKE_AIB_GIMMICK_DYNAMAX;
		if ((monFlags & POKE_AIB_SELF_FLAG_GMAX_FACTOR) != 0u) {
			mask |= POKE_AIB_GIMMICK_GMAX;
		}
	}
	if ((allowed & (1u << POKE_AIB_ROM_GIMMICK_TERA)) != 0u
			&& mon->teraType != SIM_T_NONE) {
		mask |= POKE_AIB_GIMMICK_TERA;
	}
	return mask;
}

static uint8_t WireComputeEffectiveTurnsOnField(
	const struct PoketopiaAiBattleSession* sess,
	uint8_t simSide,
	uint8_t flank,
	uint8_t partySlot,
	uint16_t turnNumber) {
	if (!sess || simSide > 1u || flank > 1u || partySlot >= POKE_AIB_MAX_PARTY) {
		return 0u;
	}
	if ((sess->freshlySwitchedMask[simSide] & (1u << partySlot)) != 0u) {
		return 0u;
	}
	if (sess->lastThinkValid) {
		uint8_t prevSlot = sess->activePartySlotPrev[simSide][flank];
		if (prevSlot == partySlot) {
			uint32_t delta = (turnNumber > sess->lastThinkTurn) ? (uint32_t) (turnNumber - sess->lastThinkTurn) : 0u;
			uint32_t total = (uint32_t) sess->activeTurnsOnField[simSide][partySlot] + delta;
			return (total > 255u) ? 255u : (uint8_t) total;
		}
		if (prevSlot != POKE_SIM_SLOT_NONE) {
			return 0u;
		}
	}
	if (turnNumber > 0u) {
		return (turnNumber >= 255u) ? 255u : (uint8_t) turnNumber;
	}
	return 0u;
}

static uint8_t WireComputeEffectiveDynamaxTurns(
	const struct PoketopiaAiBattleSession* sess,
	uint8_t simSide,
	uint8_t partySlot,
	uint16_t turnNumber) {
	if (!sess || simSide > 1u || partySlot >= POKE_AIB_MAX_PARTY) {
		return 2u;
	}
	uint8_t stored = sess->activeDynamaxTurns[simSide][partySlot];
	if (stored == 0u) {
		/* Already Dynamaxed without a prior GIMMICK_USED event: assume 2 turns remaining. */
		return 2u;
	}
	uint32_t delta = (sess->lastThinkValid && turnNumber > sess->lastThinkTurn)
		? (uint32_t) (turnNumber - sess->lastThinkTurn) : 0u;
	return (stored > delta) ? (uint8_t) (stored - delta) : 1u;
}

bool PoketopiaAiBattleBuildThinkReqFromPacket(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattlePacket* thinkPkt,
	const volatile bool* cancelRequested,
	struct PoketopiaAiBattleThinkReq* outReq) {
	if (!bdb || !sess || !thinkPkt || !outReq) {
		if (outReq) {
			memset(outReq, 0, sizeof(*outReq));
		}
		return false;
	}

	const uint8_t* raw = (const uint8_t*) thinkPkt;
	const uint8_t* tp = raw + 0x010u; /* offsetof(PoketopiaAiBattlePacket, payload.think) */

	struct PoketopiaAiBattleThinkReq req;
	memset(&req, 0, sizeof(req));
	req.format = sess->format;
	req.policyTier = sess->policyTier;
	req.aiStyleHint = sess->aiStyleHint;
	req.policyFlags = sess->policyFlags;
	req.turnNumber = WireReadLE16(tp + 0x00u);
	req.timeBudgetMs = WireReadLE16(tp + 0x02u);
	req.promptType = tp[0x04u];
	req.activeMask = tp[0x05u];
	req.slotOrderNeeded = tp[0x06u];
	req.searchSeed = sess->battleSeed ^ ((uint32_t) req.turnNumber * 2654435761u + 0x9E3779B9u);
	req.cancelRequested = cancelRequested;

	req.baseState.format = sess->format;
	req.baseState.balanceModeMask = sess->balanceModeMask;
	req.baseState.turnNumber = req.turnNumber;
	req.baseState.weather = WireMapRomWeatherToSim(tp[0x07u]);
	req.baseState.weatherTurns = tp[0x08u];
	req.baseState.terrain = WireMapRomTerrainToSim(tp[0x09u]);
	req.baseState.terrainTurns = tp[0x0Au];
	req.baseState.trickRoomTurns = tp[0x0Bu];
	req.baseState.gravityTurns = tp[0x0Cu];
	req.baseState.activeIdx[0][0] = POKE_SIM_SLOT_NONE;
	req.baseState.activeIdx[0][1] = POKE_SIM_SLOT_NONE;
	req.baseState.activeIdx[1][0] = POKE_SIM_SLOT_NONE;
	req.baseState.activeIdx[1][1] = POKE_SIM_SLOT_NONE;

	uint8_t actingSide = sess->actingSide & 1u;
	uint8_t allowedInternal = WireConvertRomGimmickMask(sess->allowedGimmickMask);
	for (uint8_t romSide = 0u; romSide < 2u; ++romSide) {
		uint8_t simSide = (romSide == actingSide) ? 0u : 1u;
		const uint8_t* scr = tp + 0x0Du + (romSide * 4u);
		req.baseState.sideReflect[simSide] = scr[0];
		req.baseState.sideLightScreen[simSide] = scr[1];
		req.baseState.sideAuroraVeil[simSide] = scr[2];
		req.baseState.sideTailwind[simSide] = scr[3];
		uint8_t haz = tp[0x15u + romSide];
		req.baseState.sideStealthRock[simSide] = (haz & (1u << 0)) ? 1u : 0u;
		req.baseState.sideSpikes[simSide] = (haz & (1u << 1)) ? 1u : 0u;
		req.baseState.sideToxicSpikes[simSide] = (haz & (1u << 2)) ? 1u : 0u;
		req.baseState.sideStickyWeb[simSide] = (haz & (1u << 3)) ? 1u : 0u;
	}

	uint8_t oppFaintedMask = tp[0xD8u];
	uint8_t oppGimmickUsedRom = tp[0xDAu];
	uint8_t selfGimmickUsedRom = tp[0xDBu];
	uint8_t selfAliveMask = tp[0xDCu];
	req.selfSwitchForbiddenMask = tp[0xDDu];
	req.forcedSwitchSlotMask = WireReadLE16(tp + 0xDEu);

	req.baseState.gimmickUsedMask[0] = sess->selfGimmickUsedMask | WireConvertRomGimmickMask(selfGimmickUsedRom);
	req.baseState.gimmickUsedMask[1] = sess->oppGimmickUsedMask | WireConvertRomGimmickMask(oppGimmickUsedRom);

	/* Populate AI side party from full-knowledge session self[]. */
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaAiBattleSelfSlot* src = &sess->self[i];
		struct PoketopiaSimMon* dst = &req.baseState.party[0][i];
		if (src->species == 0u) {
			continue;
		}
		dst->species = src->species;
		dst->baseSpecies = src->species;
		dst->item = src->item;
		dst->ability = src->ability;
		dst->passiveAbility = ((sess->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) != 0u
			&& src->passiveAbility != dst->ability) ? src->passiveAbility : 0u;
		memcpy(dst->moves, src->moves, sizeof(dst->moves));
		memcpy(dst->pp, src->pp, sizeof(dst->pp));
		dst->status1 = src->status1;
		dst->curHp = src->curHp;
		dst->maxHp = src->maxHp;
		dst->baseMaxHp = src->maxHp;
		memcpy(dst->stats, src->stats, sizeof(dst->stats));
		dst->level = src->level ? src->level : 50u;
		dst->teraType = src->teraType;
		const struct PoketopiaAiSpeciesMeta* sm = PoketopiaAiGetSpeciesMetaForMask(
			bdb->baseDb, sess->balanceModeMask, src->species);
		if (sm) {
			dst->type1 = sm->type1;
			dst->type2 = sm->type2;
			dst->baseType1 = sm->type1;
			dst->baseType2 = sm->type2;
		}
		dst->dynamaxLevel = 10u;
		dst->canGimmickMask = WireInferSelfCanGimmickMask(bdb, sess, dst, src->monFlags);
		dst->fainted = (dst->curHp == 0u || (selfAliveMask != 0u && (selfAliveMask & (1u << i)) == 0u)) ? 1u : 0u;
		if (dst->fainted) dst->curHp = 0u;
		req.baseState.partyCount[0] = (uint8_t) (i + 1u);
	}

	/* Populate opponent side party from MAP (highest posterior) hypothesis in sess->opp[]. */
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaAiOppBeliefSlot* slot = &sess->opp[i];
		struct PoketopiaSimMon* dst = &req.baseState.party[1][i];
		if (slot->species == 0u) {
			continue;
		}
		dst->species = slot->species;
		dst->baseSpecies = slot->species;
		dst->level = slot->level ? slot->level : 50u;
		dst->type1 = slot->publicType1;
		dst->type2 = slot->publicType2;
		const struct PoketopiaAiSpeciesMeta* effSp = PoketopiaAiGetSpeciesMetaForMask(
			bdb->baseDb, sess->balanceModeMask, slot->species);
		if (dst->type1 == 0u && effSp) {
			dst->type1 = effSp->type1;
			dst->type2 = effSp->type2;
		}
		dst->baseType1 = dst->type1;
		dst->baseType2 = dst->type2;

		uint8_t bestH = 0u;
		for (uint8_t h = 1u; h < slot->hypCount; ++h) {
			if (slot->hyps[h].posteriorPermille > slot->hyps[bestH].posteriorPermille) {
				bestH = h;
			}
		}
		if (slot->hypCount > 0u) {
			const struct PoketopiaAiSetHypothesis* h = &slot->hyps[bestH];
			dst->ability = slot->revealedAbility ? slot->revealedAbility : h->ability;
			dst->item = slot->itemKnockedOrLost ? 0u : (slot->revealedItem ? slot->revealedItem : h->item);
			memcpy(dst->moves, h->moves, sizeof(dst->moves));
			dst->teraType = slot->revealedTeraType ? slot->revealedTeraType : h->teraType;
			dst->canGimmickMask = (uint8_t) ((h->gimmickFlags & allowedInternal) | slot->revealedGimmickMask);
			uint16_t calcStats[6];
			/* Pass raw h->gimmickFlags so POKE_AIB_GIMMICK_SPEED_ZERO applies even when gimmicks are disabled. */
			if (effSp) {
				ComputeMonStats(effSp->baseStats, dst->level, h->nature, h->evPreset, h->gimmickFlags, calcStats);
			} else {
				static const uint8_t kDefBase[6] = { 80, 80, 80, 80, 80, 80 };
				ComputeMonStats(kDefBase, dst->level, h->nature, h->evPreset, h->gimmickFlags, calcStats);
			}
			dst->maxHp = calcStats[0];
			dst->baseMaxHp = calcStats[0];
			dst->curHp = calcStats[0];
			for (uint8_t k = 0; k < 5u; ++k) dst->stats[k] = calcStats[k + 1u];
		} else {
			dst->ability = slot->revealedAbility;
			dst->item = slot->itemKnockedOrLost ? 0u : slot->revealedItem;
			dst->teraType = slot->revealedTeraType;
			dst->maxHp = 150u;
			dst->baseMaxHp = 150u;
			dst->curHp = 150u;
			for (uint8_t k = 0; k < 5u; ++k) dst->stats[k] = 100u;
		}
		if ((sess->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) == 0u) {
			dst->passiveAbility = 0u;
		} else if (slot->revealedPassiveAbility != 0u) {
			dst->passiveAbility = (slot->revealedPassiveAbility == dst->ability)
				? 0u : slot->revealedPassiveAbility;
		} else if (slot->passivePriorPermille >= 500u) {
			dst->passiveAbility = PoketopiaAiGetPassiveForMask(
				bdb->baseDb, sess->balanceModeMask, slot->species, dst->ability);
		} else {
			dst->passiveAbility = 0u;
		}
		for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
			dst->pp[m] = dst->moves[m] ? 10u : 0u;
		}
		dst->dynamaxLevel = 10u;
		dst->fainted = (slot->fainted || (oppFaintedMask & (1u << i)) != 0u) ? 1u : 0u;
		if (dst->fainted) dst->curHp = 0u;
		req.baseState.partyCount[1] = (uint8_t) (i + 1u);
	}

	/* Overlay live active battler slots (ROM positions 0..3). */
	for (uint8_t pos = 0u; pos < 4u; ++pos) {
		if ((req.activeMask & (1u << pos)) == 0u) {
			continue;
		}
		const uint8_t* ap = tp + 0x18u + (pos * 48u);
		uint16_t sp = WireReadLE16(ap + 0x00u);
		uint8_t partySlot = ap[0x23u];
		if (sp == 0u || partySlot >= POKE_AIB_MAX_PARTY) {
			continue;
		}
		uint8_t romSide = pos & 1u;
		uint8_t flank = (uint8_t) (pos >> 1);
		uint8_t simSide = (romSide == actingSide) ? 0u : 1u;
		if (sess->format == POKE_AI_FORMAT_SINGLES && flank > 0u) {
			continue;
		}
		req.baseState.activeIdx[simSide][flank] = partySlot;
		struct PoketopiaSimMon* m = &req.baseState.party[simSide][partySlot];
		m->species = sp;
		uint16_t ab = WireReadLE16(ap + 0x02u);
		uint16_t it = WireReadLE16(ap + 0x04u);
		uint16_t passiveRaw = WireReadLE16(ap + 0x06u);
		uint16_t curHpRaw = WireReadLE16(ap + 0x08u);
		uint16_t maxHpRaw = WireReadLE16(ap + 0x0Au);
		uint16_t subHp = WireReadLE16(ap + 0x0Cu);
		uint16_t choiced = WireReadLE16(ap + 0x0Eu);
		uint32_t status1 = WireReadLE32(ap + 0x10u);
		uint8_t hpPct = ap[0x24u];
		uint8_t activeGimmick = ap[0x25u];
		uint8_t tera = ap[0x26u];
		uint8_t protStreak = ap[0x27u];
		uint8_t taunt = ap[0x28u];
		uint8_t encore = ap[0x29u];
		uint8_t disable = ap[0x2Au];
		uint8_t hpScaled = ap[0x2Bu];
		uint8_t transformed = ap[0x2Cu];
		uint8_t tOv0 = ap[0x2Du];
		uint8_t tOv1 = ap[0x2Eu];

		if (ab != 0u) m->ability = ab;
		if (it != 0u) m->item = it;
		if ((sess->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) == 0u) {
			m->passiveAbility = 0u;
		} else if (transformed != 0u) {
			/* Apply transformed battler's active passive_or_0 transiently; never persist to opp[]. */
			m->passiveAbility = (passiveRaw != 0u && passiveRaw != m->ability) ? passiveRaw : 0u;
		} else if (passiveRaw != 0u) {
			m->passiveAbility = (passiveRaw != m->ability) ? passiveRaw : 0u;
		}
		/* Enforce duplicate suppression even when passiveRaw == 0 and live ability overrides pre-fill. */
		if (m->passiveAbility == m->ability) {
			m->passiveAbility = 0u;
		}
		m->activeGimmick = activeGimmick;
		m->turnsOnField = WireComputeEffectiveTurnsOnField(sess, simSide, flank, partySlot, req.turnNumber);
		if (activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX) {
			m->dynamaxTurns = WireComputeEffectiveDynamaxTurns(sess, simSide, partySlot, req.turnNumber);
		} else {
			m->dynamaxTurns = 0u;
		}
		if (hpScaled != 0u) {
			if (m->baseMaxHp == 0u) {
				m->baseMaxHp = m->maxHp;
			}
			if (activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX) {
				m->maxHp = SimCalcDynamaxMaxHp(m->species, m->baseSpecies, m->baseMaxHp, m->dynamaxLevel);
			}
			if (hpPct == 0u) {
				m->curHp = 0u;
				m->fainted = 1u;
			} else {
				uint32_t scaled = ((uint32_t) m->maxHp * hpPct + 99u) / 100u;
				if (scaled < 1u) scaled = 1u;
				if (scaled > m->maxHp) scaled = m->maxHp;
				m->curHp = (uint16_t) scaled;
				m->fainted = 0u;
			}
		} else if (maxHpRaw > 0u) {
			if (activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX) {
				m->baseMaxHp = maxHpRaw;
			} else if (m->baseMaxHp == 0u || m->baseMaxHp > maxHpRaw) {
				m->baseMaxHp = maxHpRaw;
			}
			m->maxHp = maxHpRaw;
			m->curHp = (curHpRaw > maxHpRaw) ? maxHpRaw : curHpRaw;
			m->fainted = (m->curHp == 0u) ? 1u : 0u;
		}
		m->substituteHp = (subHp == 1u && hpScaled != 0u) ? (uint16_t) (m->maxHp / 4u) : subHp;
		m->choicedMove = choiced;
		m->status1 = status1;
		for (uint8_t s = 0; s < 7u; ++s) {
			m->statStages[s] = (int8_t) ap[0x1Cu + s];
		}
		if (tera != 0u) m->teraType = tera;
		m->protectStreak = protStreak;
		m->tauntTurns = taunt;
		m->encoreTurns = encore;
		m->disableTurns = disable;
		if (tOv0 != 0u) {
			m->type1 = tOv0;
			m->type2 = tOv1 ? tOv1 : tOv0;
		}
	}

	*outReq = req;
	return true;
}

void PoketopiaAiBattleSessionRecordTurnContext(
	struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st) {
	if (!sess || !bdb || !st) {
		return;
	}
	struct PoketopiaAiOppBehaviorHistory* h = &sess->oppBehavior;
	h->pendingActiveSlot[0] = POKE_SIM_SLOT_NONE;
	h->pendingActiveSlot[1] = POKE_SIM_SLOT_NONE;
	h->pendingThreatMask = 0u;
	h->pendingStreak1Mask = 0u;
	h->pendingResolvedMask = 0u;

	uint8_t maxFlanks = (st->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	for (uint8_t f = 0u; f < maxFlanks; ++f) {
		uint8_t slotIdx = st->activeIdx[1][f];
		const struct PoketopiaSimMon* om = SimGetActiveMon(st, 1u, f);
		if (!om || slotIdx >= POKE_AIB_MAX_PARTY) {
			continue;
		}
		h->pendingActiveSlot[f] = slotIdx;
		struct SearchLethalThreatInfo threat;
		SearchEvalSlotLethalThreat(bdb, st, 1u, f, &threat);
		if (threat.fasterLethal || threat.doubleThreat) {
			h->pendingThreatMask |= (uint8_t) (1u << f);
		}
		if (om->protectStreak == 1u) {
			h->pendingStreak1Mask |= (uint8_t) (1u << f);
		}
	}
}

void PoketopiaAiBattleSessionRecordThinkState(
	struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattlePacket* thinkPkt) {
	if (!sess || !thinkPkt) {
		return;
	}
	const uint8_t* tp = ((const uint8_t*) thinkPkt) + 0x010u;
	uint16_t turnNumber = WireReadLE16(tp + 0x00u);
	uint8_t promptType = tp[0x04u];
	uint8_t activeMask = tp[0x05u];
	uint8_t actingSide = sess->actingSide & 1u;

	/* Refresh pre-turn opponent threat snapshot once per action turn before advancing lastThinkTurn. */
	if (sess->db && sess->db->loaded && promptType == POKE_AIB_PROMPT_ACTION
			&& !(sess->lastThinkValid && turnNumber == sess->lastThinkTurn)) {
		struct PoketopiaAiBattleThinkReq ctxReq;
		if (PoketopiaAiBattleBuildThinkReqFromPacket(sess->db, sess, thinkPkt, NULL, &ctxReq)) {
			PoketopiaAiBattleSessionRecordTurnContext(sess, sess->db, &ctxReq.baseState);
		}
	}

	uint8_t nextPrev[2][2] = {
		{ POKE_SIM_SLOT_NONE, POKE_SIM_SLOT_NONE },
		{ POKE_SIM_SLOT_NONE, POKE_SIM_SLOT_NONE }
	};
	uint8_t nextTurns[2][POKE_AIB_MAX_PARTY];
	uint8_t nextDmax[2][POKE_AIB_MAX_PARTY];
	memcpy(nextTurns, sess->activeTurnsOnField, sizeof(nextTurns));
	memcpy(nextDmax, sess->activeDynamaxTurns, sizeof(nextDmax));

	for (uint8_t pos = 0u; pos < 4u; ++pos) {
		if ((activeMask & (1u << pos)) == 0u) {
			continue;
		}
		const uint8_t* ap = tp + 0x18u + (pos * 48u);
		uint16_t sp = WireReadLE16(ap + 0x00u);
		uint8_t partySlot = ap[0x23u];
		if (sp == 0u || partySlot >= POKE_AIB_MAX_PARTY) {
			continue;
		}
		uint8_t romSide = pos & 1u;
		uint8_t flank = (uint8_t) (pos >> 1);
		uint8_t simSide = (romSide == actingSide) ? 0u : 1u;
		if (sess->format == POKE_AI_FORMAT_SINGLES && flank > 0u) {
			continue;
		}
		nextPrev[simSide][flank] = partySlot;
		nextTurns[simSide][partySlot] = WireComputeEffectiveTurnsOnField(sess, simSide, flank, partySlot, turnNumber);
		if (ap[0x25u] == POKE_AIB_ROM_GIMMICK_DYNAMAX) {
			nextDmax[simSide][partySlot] = WireComputeEffectiveDynamaxTurns(sess, simSide, partySlot, turnNumber);
		} else {
			nextDmax[simSide][partySlot] = 0u;
		}
		sess->freshlySwitchedMask[simSide] &= (uint8_t) ~(1u << partySlot);
	}

	memcpy(sess->activePartySlotPrev, nextPrev, sizeof(nextPrev));
	memcpy(sess->activeTurnsOnField, nextTurns, sizeof(nextTurns));
	memcpy(sess->activeDynamaxTurns, nextDmax, sizeof(nextDmax));
	sess->lastThinkTurn = turnNumber;
	sess->lastThinkValid = 1u;
}

bool PoketopiaAiBattleDecideFromPacket(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattlePacket* thinkPkt,
	const volatile bool* cancelRequested,
	struct PoketopiaAiBattleThinkResult* out) {
	if (!bdb || !sess || !thinkPkt || !out) {
		if (out) {
			memset(out, 0, sizeof(*out));
		}
		return false;
	}
	struct PoketopiaAiBattleThinkReq req;
	if (!PoketopiaAiBattleBuildThinkReqFromPacket(bdb, sess, thinkPkt, cancelRequested, &req)) {
		memset(out, 0, sizeof(*out));
		return false;
	}
	return PoketopiaAiBattleDecide(bdb, sess, &req, out);
}
