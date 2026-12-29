/* Copyright (c) 2026 Poketopia Lab
 *
 * Host-side Battle AI — 3-layer set knowledge loader and public-observation
 * Bayesian belief tracker implementation.
 * See include/mgba/internal/gba/poketopia_ai_battle.h for API contracts.
 */
#include <mgba/internal/gba/poketopia_ai_battle.h>

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
		char* cols[15];
		size_t ncols = SplitTabColumns(s, cols, 15u);
		if (ncols != 14u) {
			ok = false;
			break;
		}
		uint32_t v[14];
		for (size_t i = 0; i < 14u; ++i) {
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
				|| v[5] > 24u || v[6] >= POKE_AI_NUM_TYPES || v[13] == 0u) {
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
		char* cols[12];
		size_t ncols = SplitTabColumns(s, cols, 12u);
		if (ncols != 11u) {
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
		uint32_t sid = 0, psid = 0, fmt = 0, ab = 0, it = 0, tera = 0, pit = 0, wt = 0;
		if (!ParseUint32Strict(cols[1], &sid)
				|| !ParseUint32Strict(cols[2], &psid)
				|| !ParseUint32Strict(cols[3], &fmt)
				|| !ParseUint32Strict(cols[4], &ab)
				|| !ParseUint32Strict(cols[5], &it)
				|| !ParseUint32Strict(cols[6], &tera)
				|| !ParseUint32Strict(cols[9], &pit)
				|| !ParseUint32Strict(cols[10], &wt)) {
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
				|| wt == 0u) {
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
			&& FileExistsReadable(path) && !PoketopiaAiBattleLoadWeightsTsv(&bdb->weightsSingles, path)) {
		PoketopiaAiBattleDbDeinit(bdb);
		return false;
	}
	if (JoinPath(path, sizeof(path), assetsDir, "battle_weights_doubles.tsv")
			&& FileExistsReadable(path) && !PoketopiaAiBattleLoadWeightsTsv(&bdb->weightsDoubles, path)) {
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
	memset(bdb, 0, sizeof(*bdb));
}

/* ---------- Layer 3 / ROM metadata lookups ---------- */

static const struct PoketopiaAiSpeciesBuildEntry* LookupSpeciesBuild(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint16_t species,
	uint8_t format) {
	if (!bdb || species == 0u || species >= POKE_AI_MAX_SPECIES_CAP) {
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

static uint16_t ResolveFallbackAbility(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiSpeciesBuildEntry* build,
	uint16_t species) {
	if (build && build->ability != 0u) {
		return build->ability;
	}
	if (bdb && bdb->baseDb && bdb->baseDb->species && species < POKE_AI_MAX_SPECIES_CAP
			&& bdb->baseDb->species[species].valid) {
		for (uint8_t i = 0; i < 3u; ++i) {
			if (bdb->baseDb->species[species].abilities[i] != 0u) {
				return bdb->baseDb->species[species].abilities[i];
			}
		}
	}
	return 0u;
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
	uint32_t baseWeight,
	uint8_t sourcePriority,
	uint8_t maxVariants,
	struct HypothesisCandidate* cands,
	uint8_t* candCount) {
	uint16_t ab = arch->ability != 0u ? arch->ability : ResolveFallbackAbility(bdb, build, arch->species);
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
	return (ca->teraType > cb->teraType) - (ca->teraType < cb->teraType);
}

/*
 * Synthesizes partner_item_id hypotheses on slot partnerSlot by cloning up to
 * two top existing candidates (or Layer 3 build) with partnerItem equipped.
 */
static void ApplyPartnerItemBoost(
	struct PoketopiaAiOppBeliefSlot* partnerSlot,
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t format,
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
		c.ability = ResolveFallbackAbility(bdb, build, partnerSlot->species);
		c.item = partnerItem;
		c.teraType = build->teraType;
		c.gimmickFlags = (build->teraType != 0u) ? POKE_AIB_GIMMICK_TERA : 0u;
		c.sourcePriority = POKE_AIB_SRC_COMBO;
		c.rawWeight = boost;
		memcpy(c.moves, build->moves, sizeof(c.moves));
		AddOrMergeCandidate(partnerCands, partnerCandCount, &c);
	}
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
	sess->db = bdb;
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
	sess->poolId = req->poolId;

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
		slot->revealedPassiveAbility = req->oppPublicPassive[i];
	}

	if (!bdb || !bdb->loaded) {
		return;
	}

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
			ExpandArchetypeCandidates(
				bdb, arch, build,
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
			struct HypothesisCandidate c;
			memset(&c, 0, sizeof(c));
			c.ability = ns->ability != 0u ? ns->ability : ResolveFallbackAbility(bdb, build, sp);
			c.item = ns->item;
			c.teraType = ns->teraType;
			c.nature = ns->nature;
			c.evPreset = ns->evPreset;
			c.gimmickFlags = ns->gimmickFlags;
			c.sourcePriority = POKE_AIB_SRC_LAYER1;
			memcpy(c.moves, ns->moves, sizeof(c.moves));
			if (req->poolId != POKE_AIB_POOL_ID_UNKNOWN && ns->poolId == req->poolId) {
				c.rawWeight = (uint32_t) ns->weight * 20u;
			} else if (req->poolId != POKE_AIB_POOL_ID_UNKNOWN) {
				c.rawWeight = (uint32_t) ns->weight;
			} else {
				c.rawWeight = (uint32_t) ns->weight;
			}
			AddOrMergeCandidate(candPools[i], &candCounts[i], &c);
		}

		if (build) {
			struct HypothesisCandidate c;
			memset(&c, 0, sizeof(c));
			c.ability = ResolveFallbackAbility(bdb, build, sp);
			c.item = build->item;
			c.teraType = build->teraType;
			c.gimmickFlags = (build->teraType != 0u) ? POKE_AIB_GIMMICK_TERA : 0u;
			c.sourcePriority = POKE_AIB_SRC_LAYER3;
			c.rawWeight = (candCounts[i] == 0u) ? 1000u : 150u;
			memcpy(c.moves, build->moves, sizeof(c.moves));
			AddOrMergeCandidate(candPools[i], &candCounts[i], &c);
		} else if (candCounts[i] == 0u && bdb->baseDb && bdb->baseDb->species && bdb->baseDb->species[sp].valid) {
			/* Defensive minimal entry when Layer 3 row is unexpectedly missing. */
			struct HypothesisCandidate c;
			memset(&c, 0, sizeof(c));
			c.ability = ResolveFallbackAbility(bdb, NULL, sp);
			c.sourcePriority = POKE_AIB_SRC_LAYER3;
			c.rawWeight = 1000u;
			AddOrMergeCandidate(candPools[i], &candCounts[i], &c);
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
				bdb, arch, build,
				(uint32_t) arch->priorWeight * 16u,
				POKE_AIB_SRC_COMBO, 6u,
				candPools[i], &candCounts[i]);

			/* Boost/synthesize partner_item_id on every matching partner slot. */
			if (arch->partnerItem != 0u) {
				for (uint8_t j = 0; j < POKE_AIB_MAX_PARTY; ++j) {
					if (j != i && sess->opp[j].species == arch->partnerSpecies) {
						ApplyPartnerItemBoost(
							&sess->opp[j], bdb, req->format,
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
		if (slot->species == 0u || candCounts[i] == 0u) {
			continue;
		}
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
	uint8_t type1,
	uint8_t type2,
	uint8_t format,
	uint16_t moveId) {
	if (!baseDb || !baseDb->moves || moveId == 0u || moveId >= POKE_AI_MAX_MOVES_CAP) {
		return 1u;
	}
	const struct PoketopiaAiMoveMeta* mm = &baseDb->moves[moveId];
	if (!mm->valid) {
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

struct RankedMove {
	uint16_t moveId;
	uint32_t score;
};

static int CompareRankedMovesDesc(const void* a, const void* b) {
	const struct RankedMove* ma = (const struct RankedMove*) a;
	const struct RankedMove* mb = (const struct RankedMove*) b;
	if (ma->score != mb->score) {
		return (ma->score > mb->score) ? -1 : 1;
	}
	return (ma->moveId > mb->moveId) - (ma->moveId < mb->moveId);
}

/*
 * Rebuilds 2..4 fallback hypotheses from Layer 3 + learnset_csv when observed
 * evidence zeroes out every existing hypothesis, preserving all revealed facts.
 */
static void RebuildFallbackFromLayer3(
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaAiOppBeliefSlot* slot) {
	const struct PoketopiaAiSpeciesBuildEntry* build = LookupSpeciesBuild(bdb, slot->species, sess->format);
	const struct PoketopiaAiDatabase* baseDb = bdb ? bdb->baseDb : NULL;

	uint8_t t1 = slot->publicType1;
	uint8_t t2 = slot->publicType2;
	if (t1 == 0u && baseDb && baseDb->species && slot->species < POKE_AI_MAX_SPECIES_CAP
			&& baseDb->species[slot->species].valid) {
		t1 = baseDb->species[slot->species].type1;
		t2 = baseDb->species[slot->species].type2;
	}

	uint16_t baseAb = slot->revealedAbility != 0u
		? slot->revealedAbility : ResolveFallbackAbility(bdb, build, slot->species);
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

	/* Collect a prioritized filler pool starting with Layer 3 build moves, then top learnset moves. */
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
		if (bdb && bdb->learnsetPool && build->learnsetCount > 0u) {
			struct RankedMove ranked[64];
			uint8_t rCount = 0u;
			/* Scan full learnset keeping top 64 moves by utility score without VLAs. */
			for (uint32_t i = 0; i < build->learnsetCount; ++i) {
				uint16_t mv = bdb->learnsetPool[build->learnsetStart + i];
				bool skip = false;
				for (uint8_t r = 0; r < slot->revealedMoveCount; ++r) {
					if (slot->revealedMoves[r] == mv) { skip = true; break; }
				}
				for (uint8_t f = 0; f < fillerCount; ++f) {
					if (filler[f] == mv) { skip = true; break; }
				}
				if (skip) continue;
				uint32_t sc = ScoreLearnsetMoveUtility(baseDb, t1, t2, sess->format, mv);
				if (rCount < 64u) {
					ranked[rCount].moveId = mv;
					ranked[rCount].score = sc;
					rCount++;
				} else {
					uint8_t worst = 0u;
					for (uint8_t w = 1u; w < 64u; ++w) {
						if (ranked[w].score < ranked[worst].score) worst = w;
					}
					if (sc > ranked[worst].score) {
						ranked[worst].moveId = mv;
						ranked[worst].score = sc;
					}
				}
			}
			qsort(ranked, (size_t) rCount, sizeof(ranked[0]), CompareRankedMovesDesc);
			for (uint8_t i = 0; i < rCount && fillerCount < 32u; ++i) {
				filler[fillerCount++] = ranked[i].moveId;
			}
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
		if (slot->revealedAbility == 0u && baseDb && baseDb->species
				&& slot->species < POKE_AI_MAX_SPECIES_CAP && baseDb->species[slot->species].valid) {
			for (uint8_t a = 0; a < 3u && abCount < 3u; ++a) {
				uint16_t candAb = baseDb->species[slot->species].abilities[a];
				if (candAb == 0u) continue;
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

	/* Ignore self-side events except tracking our own used gimmick bitmask. */
	if (ev->battler < 4u) {
		bool isOpponent = ((ev->battler & 1u) != (sess->actingSide & 1u));
		if (!isOpponent) {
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
	switch (ev->eventType) {
	case POKE_AIB_EVT_SWITCH_IN:
		slot->seen = 1u;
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
		}
		break;
	case POKE_AIB_EVT_ABILITY_REVEALED:
		slot->seen = 1u;
		if (ev->arg0 != 0u && ev->arg0 < POKE_AI_MAX_ABILITIES_CAP) {
			if (ev->flags & POKE_AIB_EVT_FLAG_PASSIVE) {
				slot->revealedPassiveAbility = ev->arg0;
			} else if (slot->revealedAbility != ev->arg0) {
				slot->revealedAbility = ev->arg0;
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
		struct PoketopiaSimOppMon* m = &outOpp[i];
		m->species = slot->species;
		m->level = slot->level ? slot->level : 50u;
		m->type1 = slot->publicType1;
		m->type2 = slot->publicType2;
		if (m->type1 == 0u && slot->revealPolicy == POKE_AI_POLICY_PUBLIC
				&& baseDb && baseDb->species && slot->species < POKE_AI_MAX_SPECIES_CAP
				&& baseDb->species[slot->species].valid) {
			m->type1 = baseDb->species[slot->species].type1;
			m->type2 = baseDb->species[slot->species].type2;
		}
		m->ability = slot->revealedAbility != 0u ? slot->revealedAbility : h->ability;
		m->passiveAbility = slot->revealedPassiveAbility;
		m->item = slot->itemKnockedOrLost ? 0u
			: (slot->revealedItem != 0u ? slot->revealedItem : h->item);
		m->teraType = slot->revealedTeraType != 0u ? slot->revealedTeraType : h->teraType;
		m->nature = h->nature;
		m->evPreset = h->evPreset;
		m->gimmickFlags = h->gimmickFlags | slot->revealedGimmickMask;
		m->fainted = slot->fainted;
		memcpy(m->moves, h->moves, sizeof(m->moves));

		if (baseDb && baseDb->species && slot->species < POKE_AI_MAX_SPECIES_CAP
				&& baseDb->species[slot->species].valid) {
			ComputeMonStats(
				baseDb->species[slot->species].baseStats,
				m->level, m->nature, m->evPreset, m->gimmickFlags, m->stats);
		} else {
			static const uint8_t kDefaultBase[6] = { 80, 80, 80, 80, 80, 80 };
			ComputeMonStats(kDefaultBase, m->level, m->nature, m->evPreset, m->gimmickFlags, m->stats);
		}
	}
}
