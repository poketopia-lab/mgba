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
	if (JoinPath(path, sizeof(path), assetsDir, "abilities_symbols.tsv")
			&& FileExistsReadable(path) && !LoadSimAbilitySymbols(bdb, path)) {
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
		if (slot->species == 0u) {
			continue;
		}
		if (candCounts[i] == 0u) {
			/* Guarantee >= 1 valid hypothesis even when Layer 1/2/3 all lack this species. */
			struct PoketopiaAiSetHypothesis* h = &slot->hyps[0];
			memset(h, 0, sizeof(*h));
			h->ability = ResolveFallbackAbility(bdb, NULL, slot->species);
			h->priorScore = 1000u;
			h->posteriorPermille = 1000u;
			slot->hypCount = 1u;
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
#define SIM_MOVE_GUILLOTINE     12u
#define SIM_MOVE_SWORDS_DANCE   14u
#define SIM_MOVE_WHIRLWIND      18u
#define SIM_MOVE_HORN_DRILL     32u
#define SIM_MOVE_ROAR           46u
#define SIM_MOVE_DISABLE        50u
#define SIM_MOVE_LOW_KICK       67u
#define SIM_MOVE_SLEEP_POWDER   79u
#define SIM_MOVE_THUNDER_WAVE   86u
#define SIM_MOVE_EARTHQUAKE     89u
#define SIM_MOVE_FISSURE        90u
#define SIM_MOVE_TOXIC          92u
#define SIM_MOVE_AGILITY        97u
#define SIM_MOVE_RECOVER        105u
#define SIM_MOVE_LIGHT_SCREEN   113u
#define SIM_MOVE_HAZE           114u
#define SIM_MOVE_REFLECT        115u
#define SIM_MOVE_AMNESIA        133u
#define SIM_MOVE_SOFT_BOILED    135u
#define SIM_MOVE_SPORE          147u
#define SIM_MOVE_SUBSTITUTE     164u
#define SIM_MOVE_STRUGGLE       165u
#define SIM_MOVE_FLAIL          175u
#define SIM_MOVE_REVERSAL       179u
#define SIM_MOVE_PROTECT        182u
#define SIM_MOVE_SPIKES         191u
#define SIM_MOVE_DETECT         197u
#define SIM_MOVE_ENCORE         227u
#define SIM_MOVE_RAPID_SPIN     229u
#define SIM_MOVE_MORNING_SUN    234u
#define SIM_MOVE_SYNTHESIS      235u
#define SIM_MOVE_MOONLIGHT      236u
#define SIM_MOVE_FAKE_OUT       252u
#define SIM_MOVE_WILL_O_WISP    261u
#define SIM_MOVE_TAUNT          269u
#define SIM_MOVE_KNOCK_OFF      282u
#define SIM_MOVE_ERUPTION       284u
#define SIM_MOVE_SLACK_OFF      303u
#define SIM_MOVE_WATER_SPOUT    323u
#define SIM_MOVE_SHEER_COLD     329u
#define SIM_MOVE_IRON_DEFENSE   334u
#define SIM_MOVE_BULK_UP        339u
#define SIM_MOVE_CALM_MIND      347u
#define SIM_MOVE_DRAGON_DANCE   349u
#define SIM_MOVE_ROOST          355u
#define SIM_MOVE_GRAVITY        356u
#define SIM_MOVE_TAILWIND       366u
#define SIM_MOVE_U_TURN         369u
#define SIM_MOVE_WRING_OUT      378u
#define SIM_MOVE_TOXIC_SPIKES   390u
#define SIM_MOVE_NASTY_PLOT     417u
#define SIM_MOVE_DEFOG          432u
#define SIM_MOVE_TRICK_ROOM     433u
#define SIM_MOVE_STEALTH_ROCK   446u
#define SIM_MOVE_GRASS_KNOT     447u
#define SIM_MOVE_CRUSH_GRIP     462u
#define SIM_MOVE_WIDE_GUARD     469u
#define SIM_MOVE_QUICK_GUARD    501u
#define SIM_MOVE_CIRCLE_THROW   509u
#define SIM_MOVE_VOLT_SWITCH    521u
#define SIM_MOVE_DRAGON_TAIL    525u
#define SIM_MOVE_STICKY_WEB     564u
#define SIM_MOVE_PARTING_SHOT   575u
#define SIM_MOVE_KINGS_SHIELD   588u
#define SIM_MOVE_SPIKY_SHIELD   596u
#define SIM_MOVE_BANEFUL_BUNKER 624u
#define SIM_MOVE_AURORA_VEIL    657u
#define SIM_MOVE_OBSTRUCT       720u
#define SIM_MOVE_GRASSY_GLIDE   731u
#define SIM_MOVE_FLIP_TURN      740u
#define SIM_MOVE_DRAGON_ENERGY  748u
#define SIM_MOVE_TERA_BLAST     779u
#define SIM_MOVE_SILK_TRAP      780u
#define SIM_MOVE_BURNING_BULWARK 836u
#define SIM_MOVE_MAX_GUARD      883u

/* Specific ROM item IDs not uniquely identified by POKE_AI_IFLAG_* alone. */
#define SIM_ITEM_LEFTOVERS        472u
#define SIM_ITEM_BLACK_SLUDGE     487u
#define SIM_ITEM_ROCKY_HELMET     496u
#define SIM_ITEM_RED_CARD         498u
#define SIM_ITEM_HEAVY_DUTY_BOOTS 510u
#define SIM_ITEM_SITRUS_BERRY     523u

/* Species constants for invariant exceptions in Dynamax and Stellar Tera. */
#define SIM_SPECIES_SHEDINJA          292u
#define SIM_SPECIES_TERAPAGOS_STELLAR 1433u

static const struct PoketopiaAiMoveMeta* SimGetMoveMeta(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint16_t moveId) {
	if (!bdb || !bdb->baseDb || !bdb->baseDb->moves
			|| moveId == 0u || moveId >= POKE_AI_MAX_MOVES_CAP) {
		return NULL;
	}
	const struct PoketopiaAiMoveMeta* mm = &bdb->baseDb->moves[moveId];
	return mm->valid ? mm : NULL;
}

static uint32_t SimGetItemFlags(const struct PoketopiaAiBattleDatabase* bdb, uint16_t itemId) {
	if (!bdb || !bdb->baseDb || !bdb->baseDb->items
			|| itemId == 0u || itemId >= POKE_AI_MAX_ITEMS_CAP) {
		return 0u;
	}
	return bdb->baseDb->items[itemId].flags;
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
	uint16_t species) {
	if (!bdb || !bdb->baseDb || !bdb->baseDb->species
			|| species == 0u || species >= POKE_AI_MAX_SPECIES_CAP) {
		return NULL;
	}
	const struct PoketopiaAiSpeciesMeta* sm = &bdb->baseDb->species[species];
	return sm->valid ? sm : NULL;
}

static bool SimIsAbility(uint16_t abId, uint16_t targetId) {
	return targetId != 0u && abId == targetId;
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

static bool SimIsSingleProtectMove(const struct PoketopiaAiBattleDatabase* bdb, uint16_t moveId) {
	if (moveId == SIM_MOVE_MAX_GUARD) {
		return false;
	}
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, moveId);
	if (mm && (mm->flags & POKE_AI_MFLAG_PROTECT) != 0ULL) {
		return true;
	}
	return moveId == SIM_MOVE_PROTECT || moveId == SIM_MOVE_DETECT
		|| moveId == SIM_MOVE_SPIKY_SHIELD || moveId == SIM_MOVE_KINGS_SHIELD
		|| moveId == SIM_MOVE_BANEFUL_BUNKER || moveId == SIM_MOVE_OBSTRUCT
		|| moveId == SIM_MOVE_SILK_TRAP || moveId == SIM_MOVE_BURNING_BULWARK;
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

static bool SimMonHasType(const struct PoketopiaSimMon* mon, uint8_t t) {
	return mon->type1 == t || mon->type2 == t;
}

static bool SimMonHasBaseType(const struct PoketopiaSimMon* mon, uint8_t t) {
	uint8_t bt1 = mon->baseType1 ? mon->baseType1 : mon->type1;
	uint8_t bt2 = mon->baseType2 ? mon->baseType2 : mon->type2;
	return bt1 == t || bt2 == t;
}

static bool SimIsGrounded(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	const struct PoketopiaSimMon* mon) {
	if (st && st->gravityTurns > 0u) {
		return true;
	}
	if (SimMonHasType(mon, SIM_T_FLYING)) {
		return false;
	}
	if (bdb && SimIsAbility(mon->ability, bdb->simAbilities.levitate)) {
		return false;
	}
	if (SimGetItemFlags(bdb, mon->item) & POKE_AI_IFLAG_AIR_BALLOON) {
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

static bool SimApplyStatStageChange(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimMon* mon,
	uint8_t stageIdx,
	int8_t delta,
	bool fromSelf) {
	if (!mon || stageIdx >= 7u || delta == 0 || mon->fainted) {
		return false;
	}
	int8_t effDelta = delta;
	uint64_t abFlags = SimGetAbilityFlags(bdb, mon->ability);
	uint32_t itFlags = SimGetItemFlags(bdb, mon->item);
	if ((abFlags & POKE_AI_AFLAG_CONTRARY)
			|| (bdb && SimIsAbility(mon->ability, bdb->simAbilities.contrary))) {
		effDelta = (int8_t) (-effDelta);
	}
	if ((abFlags & POKE_AI_AFLAG_SIMPLE)
			|| (bdb && SimIsAbility(mon->ability, bdb->simAbilities.simple))) {
		effDelta = (int8_t) (effDelta * 2);
	}
	if (!fromSelf && effDelta < 0) {
		if ((abFlags & POKE_AI_AFLAG_CLEAR_BODY_LIKE)
				|| (itFlags & POKE_AI_IFLAG_CLEAR_AMULET)) {
			return false;
		}
	}
	int32_t next = (int32_t) mon->statStages[stageIdx] + effDelta;
	if (next > 6) next = 6;
	if (next < -6) next = -6;
	if (next == (int32_t) mon->statStages[stageIdx]) {
		return false;
	}
	mon->statStages[stageIdx] = (int8_t) next;
	return true;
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
	if (!mon || mon->fainted || amount == 0u || mon->curHp >= mon->maxHp) {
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
	uint32_t itFlags = SimGetItemFlags(bdb, mon->item);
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
	if (bdb) {
		const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
		if (st->weather == POKE_SIM_WEATHER_SUN && SimIsAbility(mon->ability, sa->chlorophyll)) spe *= 2u;
		else if (st->weather == POKE_SIM_WEATHER_RAIN && SimIsAbility(mon->ability, sa->swiftSwim)) spe *= 2u;
		else if (st->weather == POKE_SIM_WEATHER_SAND && SimIsAbility(mon->ability, sa->sandRush)) spe *= 2u;
		else if (st->weather == POKE_SIM_WEATHER_SNOW && SimIsAbility(mon->ability, sa->slushRush)) spe *= 2u;
		else if (st->terrain == POKE_SIM_TERRAIN_ELECTRIC && SimIsAbility(mon->ability, sa->surgeSurfer)) spe *= 2u;

		if ((mon->status1 & POKE_SIM_STATUS1_PARALYSIS) != 0u) {
			if (SimIsAbility(mon->ability, sa->quickFeet)) {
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
	const struct PoketopiaSimMon* atk,
	uint16_t moveId,
	bool isTera) {
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, moveId);
	uint8_t mvType = mm ? mm->type : SIM_T_NORMAL;
	if (moveId == SIM_MOVE_TERA_BLAST && isTera && atk->teraType != SIM_T_NONE) {
		return atk->teraType;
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
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, moveId);
	if (!mm) {
		return 0;
	}
	if (isDmax && mm->category == POKE_AI_CAT_STATUS) {
		return 4; /* MOVE_MAX_GUARD priority +4 */
	}
	int8_t prio = mm->priority;
	/* Dynamax suppresses Prankster +1 and Grassy Glide +1 priority modifiers. */
	if (!isDmax) {
		uint64_t abFlags = SimGetAbilityFlags(bdb, atk->ability);
		bool isPrankster = ((abFlags & POKE_AI_AFLAG_PRANKSTER) != 0ULL)
			|| (bdb && SimIsAbility(atk->ability, bdb->simAbilities.prankster));
		if (isPrankster && mm->category == POKE_AI_CAT_STATUS) {
			prio = (int8_t) (prio + 1);
		}
		if (moveId == SIM_MOVE_GRASSY_GLIDE
				&& st->terrain == POKE_SIM_TERRAIN_GRASSY
				&& SimIsGrounded(bdb, st, atk)) {
			prio = (int8_t) (prio + 1);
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
	bool isAdapt = bdb && SimIsAbility(atk->ability, bdb->simAbilities.adaptability);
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
	if (SimIsSingleProtectMove(bdb, prot)) {
		if (isZMove || isMaxMove) {
			return 64u; /* Exact 0.25x bleed through single-target Protect. */
		}
		bool hasUnseenOrDrill = false;
		if (bdb) {
			uint64_t af = SimGetAbilityFlags(bdb, atk->ability);
			hasUnseenOrDrill = ((af & POKE_AI_AFLAG_UNSEEN_FIST) != 0ULL)
				|| SimIsAbility(atk->ability, bdb->simAbilities.unseenFist)
				|| SimIsAbility(atk->ability, bdb->simAbilities.piercingDrill);
		}
		/* Champions rule: both Unseen Fist and Piercing Drill require contact moves (ROM battle_util.c:6785). */
		if (hasUnseenOrDrill && mm && (mm->flags & POKE_AI_MFLAG_CONTACT) != 0ULL) {
			return 64u; /* Champions rule: 0.25x bleed through single Protect. */
		}
		(void) moveId;
		return 0u;
	}
	return 256u;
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
	const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, moveId);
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

	uint8_t moveType = SimCalcMoveType(bdb, atk, moveId, isTera);
	uint16_t rawPower = mm->power;
	uint16_t effPower = rawPower;

	if (isZMove) {
		effPower = PoketopiaSimGetZMovePower(rawPower, SimIsOhkoMove(moveId));
	} else if (isDmax) {
		effPower = PoketopiaSimGetMaxMovePower(rawPower, moveType);
	} else {
		if (moveId == SIM_MOVE_TERA_BLAST && isTera && atk->teraType == SIM_T_STELLAR) {
			effPower = 100u;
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
		if (bdb && SimIsAbility(atk->ability, bdb->simAbilities.technician) && effPower <= 60u) {
			effPower = (uint16_t) ((effPower * 3u) / 2u);
		}
	}

	uint8_t effX4 = 4u;
	if (moveId == SIM_MOVE_TERA_BLAST && isTera && atk->teraType == SIM_T_STELLAR && defIsTera) {
		effX4 = 8u; /* Stellar Tera Blast is always super effective (2.0x) vs Terastallized target. */
	} else {
		effX4 = PoketopiaAiTypeEffX4(moveType, def->type1, def->type2);
	}
	/* Scrappy / Mind's Eye bypass Ghost immunity for Normal/Fighting attacks. */
	if (effX4 == 0u && bdb && (moveType == SIM_T_NORMAL || moveType == SIM_T_FIGHTING)
			&& (SimIsAbility(atk->ability, bdb->simAbilities.scrappy)
				|| SimIsAbility(atk->ability, bdb->simAbilities.mindsEye))
			&& SimMonHasType(def, SIM_T_GHOST)) {
		uint8_t otherType = (def->type1 == SIM_T_GHOST) ? def->type2 : def->type1;
		effX4 = (otherType == SIM_T_GHOST) ? 4u : PoketopiaAiTypeEffX4(moveType, otherType, otherType);
	}
	/* Ability type immunity (e.g. Levitate, Water Absorb, Flash Fire). */
	if (effX4 > 0u) {
		uint8_t immType = SimGetAbilityImmuneType(bdb, def->ability);
		if (immType != 0u && immType == moveType && !(moveType == SIM_T_GROUND && st->gravityTurns > 0u)) {
			effX4 = 0u;
		}
		if (moveType == SIM_T_GROUND && !SimIsGrounded(bdb, st, def)) {
			effX4 = 0u;
		}
	}

	int8_t effPrio = SimCalcMovePriority(bdb, st, atk, moveId, isDmax);
	uint16_t protScale = SimCalcProtectScale256(bdb, atk, def, moveId, mm, effPrio, isZMove, isDmax);
	bool isCrit = forceCrit || ((mm->flags & POKE_AI_MFLAG_ALWAYS_CRIT) != 0ULL);

	out->typeEffX4 = effX4;
	out->protectScale256 = protScale;
	out->effectivePower = effPower;
	out->isCrit = isCrit ? 1u : 0u;
	out->hits = (uint8_t) ((!isZMove && !isDmax && (mm->flags & POKE_AI_MFLAG_MULTI_HIT)) ? 2u : 1u);

	if (effX4 == 0u || protScale == 0u) {
		return;
	}

	bool isPhys = (mm->category == POKE_AI_CAT_PHYSICAL);
	bool ignoreDefStages = isCrit || (bdb && SimIsAbility(atk->ability, bdb->simAbilities.unaware));
	bool ignoreAtkStages = bdb && SimIsAbility(def->ability, bdb->simAbilities.unaware);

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

	uint32_t atkItemFlags = SimGetItemFlags(bdb, atk->item);
	uint32_t defItemFlags = SimGetItemFlags(bdb, def->item);

	/* Choice Band/Specs and Gorilla Tactics disabled during Dynamax. */
	if (isPhys && !isDmax && (atkItemFlags & POKE_AI_IFLAG_CHOICE_BAND)) {
		effAtk = (effAtk * 3u) / 2u;
	}
	if (!isPhys && !isDmax && (atkItemFlags & POKE_AI_IFLAG_CHOICE_SPECS)) {
		effAtk = (effAtk * 3u) / 2u;
	}
	if (bdb) {
		const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
		if (isPhys && !isDmax && SimIsAbility(atk->ability, sa->gorillaTactics)) {
			effAtk = (effAtk * 3u) / 2u;
		}
		if (isPhys && (SimIsAbility(atk->ability, sa->hugePower)
				|| SimIsAbility(atk->ability, sa->purePower))) {
			effAtk *= 2u;
		}
		if (isPhys && (atk->status1 & POKE_SIM_STATUS1_BURN) && SimIsAbility(atk->ability, sa->guts)) {
			effAtk = (effAtk * 3u) / 2u;
		}
		if (!isPhys && st->weather == POKE_SIM_WEATHER_SUN && SimIsAbility(atk->ability, sa->solarPower)) {
			effAtk = (effAtk * 3u) / 2u;
		}
		if (isPhys && SimIsAbility(def->ability, sa->furCoat)) {
			effDef *= 2u;
		}
		if (!isPhys && SimIsAbility(def->ability, sa->iceScales)) {
			effDef *= 2u;
		}
	}
	if (!isPhys && (defItemFlags & POKE_AI_IFLAG_ASSAULT_VEST)) {
		effDef = (effDef * 3u) / 2u;
	}
	if (defItemFlags & POKE_AI_IFLAG_EVIOLITE) {
		effDef = (effDef * 3u) / 2u;
	}
	if (isPhys && st->weather == POKE_SIM_WEATHER_SNOW && SimMonHasType(def, SIM_T_ICE)) {
		effDef = (effDef * 3u) / 2u; /* Gen 9 Snow boosts Ice-type Defense by 1.5x. */
	}
	if (!isPhys && st->weather == POKE_SIM_WEATHER_SAND && SimMonHasType(def, SIM_T_ROCK)) {
		effDef = (effDef * 3u) / 2u;
	}

	uint8_t lv = atk->level ? atk->level : 50u;
	uint32_t baseDmg = (((2u * (uint32_t) lv) / 5u + 2u) * (uint32_t) effPower * effAtk) / effDef;
	baseDmg = (baseDmg / 50u) + 2u;

	uint32_t spreadQ12 = 4096u;
	bool isSpread = (mm->targetKind == POKE_AI_MTARGET_ALL_FOES
		|| mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY
		|| (mm->flags & POKE_AI_MFLAG_SPREAD_ATK) != 0ULL);
	if (st->format == POKE_AI_FORMAT_DOUBLES && isSpread && !isZMove && !isDmax) {
		uint8_t tgtCount = (spreadTargetCountOverride > 0u)
			? spreadTargetCountOverride
			: SimCountLivingTargets(st, atkSide, atkFlank, mm->targetKind);
		if (tgtCount >= 2u) {
			spreadQ12 = 3072u; /* Exact 0.75x spread modifier. */
		}
	}

	uint32_t weatherQ12 = 4096u;
	if (st->weather == POKE_SIM_WEATHER_SUN) {
		if (moveType == SIM_T_FIRE) weatherQ12 = 6144u;
		else if (moveType == SIM_T_WATER) weatherQ12 = 2048u;
	} else if (st->weather == POKE_SIM_WEATHER_RAIN) {
		if (moveType == SIM_T_WATER) weatherQ12 = 6144u;
		else if (moveType == SIM_T_FIRE) weatherQ12 = 2048u;
	}

	uint32_t stabQ12 = SimCalcStabQ12(bdb, st, atkSide, atk, moveType, isTera);
	bool applyBurn = isPhys && ((atk->status1 & POKE_SIM_STATUS1_BURN) != 0u)
		&& !(bdb && SimIsAbility(atk->ability, bdb->simAbilities.guts));

	uint32_t screenQ12 = 4096u;
	bool bypassScreens = bdb && SimIsAbility(atk->ability, bdb->simAbilities.infiltrator);
	if (!bypassScreens) {
		bool hasScreen = (st->sideAuroraVeil[defSide] > 0u)
			|| (isPhys && st->sideReflect[defSide] > 0u)
			|| (!isPhys && st->sideLightScreen[defSide] > 0u);
		if (hasScreen) {
			screenQ12 = (st->format == POKE_AI_FORMAT_DOUBLES) ? 2732u : 2048u; /* ~0.667x / 0.5x */
		}
	}

	uint32_t terrainQ12 = 4096u;
	if (st->terrain == POKE_SIM_TERRAIN_ELECTRIC && moveType == SIM_T_ELECTRIC && SimIsGrounded(bdb, st, atk)) {
		terrainQ12 = 5325u; /* 1.3x */
	} else if (st->terrain == POKE_SIM_TERRAIN_GRASSY && SimIsGrounded(bdb, st, atk) && moveType == SIM_T_GRASS) {
		terrainQ12 = 5325u;
	} else if (st->terrain == POKE_SIM_TERRAIN_PSYCHIC && SimIsGrounded(bdb, st, atk) && moveType == SIM_T_PSYCHIC) {
		terrainQ12 = 5325u;
	} else if (st->terrain == POKE_SIM_TERRAIN_MISTY && moveType == SIM_T_DRAGON && SimIsGrounded(bdb, st, def)) {
		terrainQ12 = 2048u;
	} else if (st->terrain == POKE_SIM_TERRAIN_GRASSY && moveId == SIM_MOVE_EARTHQUAKE && SimIsGrounded(bdb, st, def)) {
		terrainQ12 = 2048u;
	}

	uint32_t miscQ12 = 4096u;
	if (atkItemFlags & POKE_AI_IFLAG_LIFE_ORB) {
		miscQ12 = SimMulQ12(miscQ12, 5324u); /* ~1.3x */
	}
	if (bdb && def->curHp == def->maxHp) {
		const struct PoketopiaAiSimAbilityIds* sa = &bdb->simAbilities;
		if (SimIsAbility(def->ability, sa->multiscale)
				|| SimIsAbility(def->ability, sa->shadowShield)
				|| SimIsAbility(def->ability, sa->teraShell)) {
			miscQ12 = SimMulQ12(miscQ12, 2048u);
		}
	}

	if (sampleRollPct >= 85u && sampleRollPct <= 100u && outRolledDmg) {
		uint16_t d = SimComputeRollDamage(
			baseDmg, sampleRollPct, spreadQ12, weatherQ12, isCrit, stabQ12, effX4,
			applyBurn, screenQ12, terrainQ12, miscQ12, protScale);
		*outRolledDmg = d;
		out->minDamage = d;
		out->expectedDamage = d;
		out->maxDamage = d;
		return;
	}

	uint32_t sum = 0u;
	uint16_t minD = 0xFFFFu;
	uint16_t maxD = 0u;
	for (uint32_t r = 85u; r <= 100u; ++r) {
		uint16_t d = SimComputeRollDamage(
			baseDmg, r, spreadQ12, weatherQ12, isCrit, stabQ12, effX4,
			applyBurn, screenQ12, terrainQ12, miscQ12, protScale);
		if (d < minD) minD = d;
		if (d > maxD) maxD = d;
		sum += d;
	}
	out->minDamage = minD;
	out->expectedDamage = (uint16_t) (sum / 16u);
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
	struct PoketopiaSimMon* mon,
	const struct PoketopiaAiFormMeta* fm) {
	const struct PoketopiaAiSpeciesMeta* oldSp = SimGetSpeciesMeta(bdb, mon->species);
	const struct PoketopiaAiSpeciesMeta* newSp = SimGetSpeciesMeta(bdb, fm->targetSpecies);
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
	struct PoketopiaSimMon* mon) {
	if (!bdb || !bdb->baseDb || !mon || mon->fainted) {
		return false;
	}
	for (uint16_t i = 0; i < bdb->baseDb->formCount; ++i) {
		const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
		if (fm->kind == POKE_AI_FORM_PRIMAL
				&& fm->baseSpecies == mon->species
				&& fm->triggerId == mon->item) {
			return SimApplyFormEntry(bdb, mon, fm);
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
			if (match && SimApplyFormEntry(bdb, mon, fm)) {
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
				if (SimApplyFormEntry(bdb, mon, fm)) {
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

static bool SimTryActivateDynamax(
	struct PoketopiaSimState* st,
	uint8_t side,
	struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted) return false;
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
	if (mon->baseSpecies == SIM_SPECIES_SHEDINJA || mon->species == SIM_SPECIES_SHEDINJA || mon->maxHp <= 1u) {
		mon->maxHp = 1u;
		mon->curHp = (mon->curHp > 0u) ? 1u : 0u;
	} else {
		uint32_t lvl = (mon->dynamaxLevel <= 10u) ? mon->dynamaxLevel : 10u;
		uint32_t factorNum = 30u + lvl; /* (1.5 + 0.05 * lvl) = (30 + lvl) / 20 */
		uint32_t newMax = ((uint32_t) mon->baseMaxHp * factorNum) / 20u;
		uint32_t newCur = ((uint32_t) mon->curHp * factorNum) / 20u;
		if (newMax > 65535u) newMax = 65535u;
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

static void SimApplySwitchInEffects(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank) {
	struct PoketopiaSimMon* mon = SimGetActiveMonMut(st, side, flank);
	if (!mon) {
		return;
	}
	/* Primal Reversion runs automatically on switch-in without consuming gimmick bits. */
	SimTryPrimalReversion(bdb, mon);

	/* Entry hazards (skipped if holding Heavy-Duty Boots). */
	if (mon->item != SIM_ITEM_HEAVY_DUTY_BOOTS) {
		uint16_t refHp = mon->baseMaxHp ? mon->baseMaxHp : mon->maxHp;
		if (st->sideStealthRock[side] > 0u) {
			uint8_t effX4 = PoketopiaAiTypeEffX4(SIM_T_ROCK, mon->type1, mon->type2);
			uint16_t srDmg = (uint16_t) (((uint32_t) refHp * (uint32_t) effX4) / 32u);
			if (srDmg == 0u && effX4 > 0u) srDmg = 1u;
			SimDealDirectDamage(mon, srDmg);
		}
		if (!mon->fainted && SimIsGrounded(bdb, st, mon)) {
			if (st->sideSpikes[side] > 0u) {
				uint32_t div = (st->sideSpikes[side] == 1u) ? 8u : ((st->sideSpikes[side] == 2u) ? 6u : 4u);
				uint16_t spDmg = (uint16_t) (refHp / div);
				if (spDmg == 0u) spDmg = 1u;
				SimDealDirectDamage(mon, spDmg);
			}
			if (!mon->fainted && st->sideToxicSpikes[side] > 0u) {
				if (SimMonHasType(mon, SIM_T_POISON)) {
					st->sideToxicSpikes[side] = 0u;
				} else if (!SimMonHasType(mon, SIM_T_STEEL) && mon->status1 == 0u) {
					if (st->sideToxicSpikes[side] >= 2u) {
						mon->status1 = POKE_SIM_STATUS1_TOXIC_POISON;
						mon->toxicCounter = 1u;
					} else {
						mon->status1 = POKE_SIM_STATUS1_POISON;
					}
				}
			}
			if (!mon->fainted && st->sideStickyWeb[side] > 0u) {
				SimApplyStatStageChange(bdb, mon, 4u, -1, false);
			}
		}
	}
	if (mon->fainted) {
		return;
	}

	uint64_t abFlags = SimGetAbilityFlags(bdb, mon->ability);
	if ((abFlags & POKE_AI_AFLAG_INTIMIDATE)
			|| (bdb && SimIsAbility(mon->ability, bdb->simAbilities.intimidate))) {
		uint8_t oppSide = (uint8_t) (side ^ 1u);
		for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
			struct PoketopiaSimMon* foe = SimGetActiveMonMut(st, oppSide, f);
			if (!foe) continue;
			if (bdb && (SimIsAbility(foe->ability, bdb->simAbilities.innerFocus)
					|| SimIsAbility(foe->ability, bdb->simAbilities.oblivious)
					|| SimIsAbility(foe->ability, bdb->simAbilities.ownTempo))) {
				continue;
			}
			SimApplyStatStageChange(bdb, foe, 0u, -1, false);
		}
	}
	if (abFlags & POKE_AI_AFLAG_SUN_SETTER) { st->weather = POKE_SIM_WEATHER_SUN; st->weatherTurns = 5u; }
	else if (abFlags & POKE_AI_AFLAG_RAIN_SETTER) { st->weather = POKE_SIM_WEATHER_RAIN; st->weatherTurns = 5u; }
	else if (abFlags & POKE_AI_AFLAG_SAND_SETTER) { st->weather = POKE_SIM_WEATHER_SAND; st->weatherTurns = 5u; }
	else if (abFlags & POKE_AI_AFLAG_SNOW_SETTER) { st->weather = POKE_SIM_WEATHER_SNOW; st->weatherTurns = 5u; }

	if (abFlags & POKE_AI_AFLAG_ETERR_SETTER) { st->terrain = POKE_SIM_TERRAIN_ELECTRIC; st->terrainTurns = 5u; }
	else if (abFlags & POKE_AI_AFLAG_GTERR_SETTER) { st->terrain = POKE_SIM_TERRAIN_GRASSY; st->terrainTurns = 5u; }
	else if (abFlags & POKE_AI_AFLAG_PTERR_SETTER) { st->terrain = POKE_SIM_TERRAIN_PSYCHIC; st->terrainTurns = 5u; }
	else if (abFlags & POKE_AI_AFLAG_MTERR_SETTER) { st->terrain = POKE_SIM_TERRAIN_MISTY; st->terrainTurns = 5u; }
}

static bool SimPerformSwitch(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t side,
	uint8_t flank,
	uint8_t dstPartySlot,
	bool countVoluntary) {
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
	}
	st->activeIdx[side][flank] = dstPartySlot;
	incoming->turnsOnField = 0u;
	incoming->protectedMove = 0u;
	incoming->flinched = 0u;
	if (countVoluntary) {
		st->consecutiveSwitches[side]++;
		st->totalSwitches[side]++;
	}
	SimApplySwitchInEffects(bdb, st, side, flank);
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
	uint8_t moveType) {
	uint8_t foeSide = (uint8_t) (atkSide ^ 1u);
	switch (moveType) {
	case SIM_T_FIRE:     st->weather = POKE_SIM_WEATHER_SUN; st->weatherTurns = 5u; break;
	case SIM_T_WATER:    st->weather = POKE_SIM_WEATHER_RAIN; st->weatherTurns = 5u; break;
	case SIM_T_ROCK:     st->weather = POKE_SIM_WEATHER_SAND; st->weatherTurns = 5u; break;
	case SIM_T_ICE:      st->weather = POKE_SIM_WEATHER_SNOW; st->weatherTurns = 5u; break;
	case SIM_T_ELECTRIC: st->terrain = POKE_SIM_TERRAIN_ELECTRIC; st->terrainTurns = 5u; break;
	case SIM_T_GRASS:    st->terrain = POKE_SIM_TERRAIN_GRASSY; st->terrainTurns = 5u; break;
	case SIM_T_PSYCHIC:  st->terrain = POKE_SIM_TERRAIN_PSYCHIC; st->terrainTurns = 5u; break;
	case SIM_T_FAIRY:    st->terrain = POKE_SIM_TERRAIN_MISTY; st->terrainTurns = 5u; break;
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
			SimApplyStatStageChange(bdb, SimGetActiveMonMut(st, atkSide, f), idx, 1, true);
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
			SimApplyStatStageChange(bdb, SimGetActiveMonMut(st, foeSide, f), idx, -1, false);
		}
		break;
	}
	default:
		break;
	}
}

static bool SimCheckProtectRoll(struct PoketopiaSimMon* mon, uint32_t* rng) {
	if (mon->protectStreak == 0u) {
		mon->protectStreak = 1u;
		return true;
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

static void SimTrySitrusBerry(struct PoketopiaSimMon* mon) {
	if (!mon || mon->fainted || mon->item != SIM_ITEM_SITRUS_BERRY) {
		return;
	}
	/* Gen 8 / ROM parity: <=50% threshold checks current maxHp, heal uses non-Dynamax baseMaxHp. */
	if ((uint32_t) mon->curHp * 2u <= (uint32_t) mon->maxHp) {
		uint16_t refHp = SimRefMaxHp(mon);
		uint16_t heal = (uint16_t) (refHp / 4u);
		if (heal == 0u) heal = 1u;
		SimHealHp(mon, heal);
		mon->item = 0u;
	}
}

static void SimExecuteStatusMove(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	uint8_t atkSide,
	uint8_t atkFlank,
	uint8_t tgtSide,
	uint8_t tgtFlank,
	uint16_t moveId,
	bool isMaxGuard,
	uint32_t* rng) {
	struct PoketopiaSimMon* atk = SimGetActiveMonMut(st, atkSide, atkFlank);
	if (!atk) {
		return;
	}
	if (isMaxGuard || SimIsSingleProtectMove(bdb, moveId)
			|| moveId == SIM_MOVE_WIDE_GUARD || moveId == SIM_MOVE_QUICK_GUARD) {
		if (SimCheckProtectRoll(atk, rng)) {
			atk->protectedMove = isMaxGuard ? SIM_MOVE_MAX_GUARD : moveId;
		}
		return;
	}
	atk->protectStreak = 0u;
	uint8_t foeSide = (uint8_t) (atkSide ^ 1u);
	struct PoketopiaSimMon* def = SimGetActiveMonMut(st, tgtSide, tgtFlank);

	if (SimIsPhazeMove(moveId)) {
		if (!def || def->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX) {
			return; /* Phazing fails against Dynamaxed targets. */
		}
		uint8_t repl = SimFindBenchReplacement(st, tgtSide);
		if (repl != POKE_SIM_SLOT_NONE) {
			SimPerformSwitch(bdb, st, tgtSide, tgtFlank, repl, false);
		}
		return;
	}

	switch (moveId) {
	case SIM_MOVE_STEALTH_ROCK: st->sideStealthRock[foeSide] = 1u; break;
	case SIM_MOVE_SPIKES: if (st->sideSpikes[foeSide] < 3u) st->sideSpikes[foeSide]++; break;
	case SIM_MOVE_TOXIC_SPIKES: if (st->sideToxicSpikes[foeSide] < 2u) st->sideToxicSpikes[foeSide]++; break;
	case SIM_MOVE_STICKY_WEB: st->sideStickyWeb[foeSide] = 1u; break;
	case SIM_MOVE_REFLECT: st->sideReflect[atkSide] = (SimGetItemFlags(bdb, atk->item) & POKE_AI_IFLAG_LIGHT_CLAY) ? 8u : 5u; break;
	case SIM_MOVE_LIGHT_SCREEN: st->sideLightScreen[atkSide] = (SimGetItemFlags(bdb, atk->item) & POKE_AI_IFLAG_LIGHT_CLAY) ? 8u : 5u; break;
	case SIM_MOVE_AURORA_VEIL:
		if (st->weather == POKE_SIM_WEATHER_SNOW) {
			st->sideAuroraVeil[atkSide] = (SimGetItemFlags(bdb, atk->item) & POKE_AI_IFLAG_LIGHT_CLAY) ? 8u : 5u;
		}
		break;
	case SIM_MOVE_TAILWIND: st->sideTailwind[atkSide] = 4u; break;
	case SIM_MOVE_TRICK_ROOM: st->trickRoomTurns = st->trickRoomTurns > 0u ? 0u : 5u; break;
	case SIM_MOVE_GRAVITY: st->gravityTurns = 5u; break;
	case SIM_MOVE_SWORDS_DANCE: SimApplyStatStageChange(bdb, atk, 0u, 2, true); break;
	case SIM_MOVE_NASTY_PLOT: SimApplyStatStageChange(bdb, atk, 2u, 2, true); break;
	case SIM_MOVE_IRON_DEFENSE: SimApplyStatStageChange(bdb, atk, 1u, 2, true); break;
	case SIM_MOVE_AMNESIA: SimApplyStatStageChange(bdb, atk, 3u, 2, true); break;
	case SIM_MOVE_AGILITY: SimApplyStatStageChange(bdb, atk, 4u, 2, true); break;
	case SIM_MOVE_CALM_MIND:
		SimApplyStatStageChange(bdb, atk, 2u, 1, true);
		SimApplyStatStageChange(bdb, atk, 3u, 1, true);
		break;
	case SIM_MOVE_BULK_UP:
		SimApplyStatStageChange(bdb, atk, 0u, 1, true);
		SimApplyStatStageChange(bdb, atk, 1u, 1, true);
		break;
	case SIM_MOVE_DRAGON_DANCE:
		SimApplyStatStageChange(bdb, atk, 0u, 1, true);
		SimApplyStatStageChange(bdb, atk, 4u, 1, true);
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
		for (uint8_t s = 0; s < 2u; ++s) {
			st->sideStealthRock[s] = 0u;
			st->sideSpikes[s] = 0u;
			st->sideToxicSpikes[s] = 0u;
			st->sideStickyWeb[s] = 0u;
		}
		st->sideReflect[foeSide] = 0u;
		st->sideLightScreen[foeSide] = 0u;
		st->sideAuroraVeil[foeSide] = 0u;
		break;
	case SIM_MOVE_TAUNT:
		if (def && def->protectedMove == 0u) def->tauntTurns = 3u;
		break;
	case SIM_MOVE_ENCORE:
		if (def && def->protectedMove == 0u && def->lastMove != 0u) {
			def->encoreTurns = 3u;
			def->encoredMove = def->lastMove;
		}
		break;
	case SIM_MOVE_DISABLE:
		if (def && def->protectedMove == 0u && def->lastMove != 0u) {
			def->disableTurns = 4u;
			def->disabledMove = def->lastMove;
		}
		break;
	case SIM_MOVE_WILL_O_WISP:
		if (def && def->protectedMove == 0u && def->status1 == 0u && !SimMonHasType(def, SIM_T_FIRE)) {
			def->status1 = POKE_SIM_STATUS1_BURN;
		}
		break;
	case SIM_MOVE_TOXIC:
		if (def && def->protectedMove == 0u && def->status1 == 0u
				&& !SimMonHasType(def, SIM_T_POISON) && !SimMonHasType(def, SIM_T_STEEL)) {
			def->status1 = POKE_SIM_STATUS1_TOXIC_POISON;
			def->toxicCounter = 1u;
		}
		break;
	case SIM_MOVE_THUNDER_WAVE:
		if (def && def->protectedMove == 0u && def->status1 == 0u
				&& !SimMonHasType(def, SIM_T_GROUND) && !SimMonHasType(def, SIM_T_ELECTRIC)) {
			def->status1 = POKE_SIM_STATUS1_PARALYSIS;
		}
		break;
	case SIM_MOVE_SPORE:
	case SIM_MOVE_SLEEP_POWDER:
		if (def && def->protectedMove == 0u && def->status1 == 0u && !SimMonHasType(def, SIM_T_GRASS)) {
			def->status1 = 2u;
		}
		break;
	case SIM_MOVE_PARTING_SHOT:
		if (def && def->protectedMove == 0u) {
			SimApplyStatStageChange(bdb, def, 0u, -1, false);
			SimApplyStatStageChange(bdb, def, 2u, -1, false);
			uint8_t repl = SimFindBenchReplacement(st, atkSide);
			if (repl != POKE_SIM_SLOT_NONE) {
				SimPerformSwitch(bdb, st, atkSide, atkFlank, repl, false);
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
	uint8_t spreadTargetCount,
	uint32_t* rng,
	struct PoketopiaSimStepTrace* trace) {
	struct PoketopiaSimMon* atk = SimGetActiveMonMut(st, atkSide, atkFlank);
	struct PoketopiaSimMon* def = SimGetActiveMonMut(st, defSide, defFlank);
	if (!atk || !def || !mm) {
		return false;
	}

	uint8_t gimmickArg = isZMove ? POKE_AIB_ROM_GIMMICK_Z_MOVE
		: (isMaxMove ? POKE_AIB_ROM_GIMMICK_DYNAMAX : POKE_AIB_ROM_GIMMICK_NONE);
	uint32_t rollPct = 85u + (NextXorshift32(rng) % 16u);
	uint16_t dmg = 0u;
	struct PoketopiaSimDamageResult calc;
	SimCalcDamageCore(bdb, st, atkSide, atkFlank, defSide, defFlank, moveId, gimmickArg, false,
		rollPct, spreadTargetCount, &dmg, &calc);

	if (calc.typeEffX4 == 0u || calc.protectScale256 == 0u) {
		SimRecordDamageLog(trace, atkSide, atkFlank, defSide, defFlank, moveId,
			0u, calc.typeEffX4, calc.protectScale256, calc.effectivePower, true);
		return false;
	}

	/* Accuracy check skipped for Z-Moves and Max Moves (both always hit). */
	if (!isZMove && !isMaxMove && mm->accuracy > 0u && mm->accuracy < 100u) {
		if ((NextXorshift32(rng) % 100u) >= mm->accuracy) {
			SimRecordDamageLog(trace, atkSide, atkFlank, defSide, defFlank, moveId,
				0u, calc.typeEffX4, calc.protectScale256, calc.effectivePower, true);
			return false;
		}
	}

	if (dmg == 0u) {
		dmg = 1u;
	}

	bool hitSub = false;
	if (def->substituteHp > 0u) {
		hitSub = true;
		if (dmg >= def->substituteHp) {
			def->substituteHp = 0u;
		} else {
			def->substituteHp = (uint16_t) (def->substituteHp - dmg);
		}
	} else {
		uint32_t defItemFlags = SimGetItemFlags(bdb, def->item);
		bool hasSash = ((defItemFlags & POKE_AI_IFLAG_FOCUS_SASH) != 0u)
			|| (bdb && SimIsAbility(def->ability, bdb->simAbilities.sturdy));
		if (hasSash && def->curHp == def->maxHp && def->maxHp > 1u && dmg >= def->curHp) {
			dmg = (uint16_t) (def->curHp - 1u);
			if (defItemFlags & POKE_AI_IFLAG_FOCUS_SASH) {
				def->item = 0u;
			}
		}
		SimDealDirectDamage(def, dmg);
	}

	SimRecordDamageLog(trace, atkSide, atkFlank, defSide, defFlank, moveId,
		dmg, calc.typeEffX4, calc.protectScale256, calc.effectivePower, false);

	/* Secondary effects on non-substitute hit against living defender. */
	if (!hitSub && !def->fainted) {
		/* Weakness Policy: +2 Atk / +2 SpA and consumed on SE hit (works on ally!). */
		if (calc.typeEffX4 >= 8u && (SimGetItemFlags(bdb, def->item) & POKE_AI_IFLAG_WEAKNESS_POLICY)) {
			SimApplyStatStageChange(bdb, def, 0u, 2, true);
			SimApplyStatStageChange(bdb, def, 2u, 2, true);
			def->item = 0u;
		}
		SimTrySitrusBerry(def);

		/* Fake Out flinches on turn 0 unless target is Dynamaxed or anti-flinch. */
		if (!isZMove && !isMaxMove && def->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX
				&& ((mm->flags & POKE_AI_MFLAG_FAKE_OUT) != 0ULL || moveId == SIM_MOVE_FAKE_OUT)) {
			uint64_t defAbFlags = SimGetAbilityFlags(bdb, def->ability);
			bool antiFlinch = ((defAbFlags & POKE_AI_AFLAG_ANTI_FLINCH) != 0ULL)
				|| (bdb && SimIsAbility(def->ability, bdb->simAbilities.innerFocus));
			if (!antiFlinch) {
				def->flinched = 1u;
			}
		}

		if (!isZMove && !isMaxMove && moveId == SIM_MOVE_KNOCK_OFF && def->item != 0u) {
			uint32_t dif = SimGetItemFlags(bdb, def->item);
			if ((dif & (POKE_AI_IFLAG_MEGA_STONE | POKE_AI_IFLAG_Z_CRYSTAL)) == 0u) {
				def->item = 0u;
			}
		}
		if (!isZMove && !isMaxMove && moveId == SIM_MOVE_RAPID_SPIN) {
			st->sideStealthRock[atkSide] = 0u;
			st->sideSpikes[atkSide] = 0u;
			st->sideToxicSpikes[atkSide] = 0u;
			st->sideStickyWeb[atkSide] = 0u;
			SimApplyStatStageChange(bdb, atk, 4u, 1, true);
		}
		if (!isZMove && !isMaxMove && SimIsPhazeMove(moveId)
				&& def->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX) {
			uint8_t repl = SimFindBenchReplacement(st, defSide);
			if (repl != POKE_SIM_SLOT_NONE) {
				SimPerformSwitch(bdb, st, defSide, defFlank, repl, false);
			}
		}
		if (!isZMove && !isMaxMove && def->item == SIM_ITEM_RED_CARD
				&& atk->activeGimmick != POKE_AIB_ROM_GIMMICK_DYNAMAX && !atk->fainted) {
			def->item = 0u;
			uint8_t repl = SimFindBenchReplacement(st, atkSide);
			if (repl != POKE_SIM_SLOT_NONE) {
				SimPerformSwitch(bdb, st, atkSide, atkFlank, repl, false);
			}
		}
	}

	if (isMaxMove) {
		SimApplyMaxMoveSecondary(bdb, st, atkSide, moveType);
	}
	return true;
}

struct SimOrderSlot {
	uint8_t side;
	uint8_t flank;
	int8_t priority;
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
	/* Per-mon EoT healing, status/weather chip, Dynamax countdown, volatile decay. */
	for (uint8_t s = 0; s < 2u; ++s) {
		for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
			struct PoketopiaSimMon* mon = SimGetActiveMonMut(st, s, f);
			if (!mon) continue;

			uint16_t refHp = SimRefMaxHp(mon);
			if (mon->item == SIM_ITEM_LEFTOVERS) {
				uint16_t h = (uint16_t) (refHp / 16u);
				SimHealHp(mon, h ? h : 1u);
			} else if (mon->item == SIM_ITEM_BLACK_SLUDGE) {
				uint16_t amt = (uint16_t) (refHp / (SimMonHasType(mon, SIM_T_POISON) ? 16u : 8u));
				if (amt == 0u) amt = 1u;
				if (SimMonHasType(mon, SIM_T_POISON)) SimHealHp(mon, amt);
				else SimDealDirectDamage(mon, amt);
			}

			bool magicGuard = bdb && SimIsAbility(mon->ability, bdb->simAbilities.magicGuard);
			if (!mon->fainted && !magicGuard) {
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
				if (!mon->fainted && st->weather == POKE_SIM_WEATHER_SAND
						&& !SimMonHasType(mon, SIM_T_ROCK)
						&& !SimMonHasType(mon, SIM_T_GROUND)
						&& !SimMonHasType(mon, SIM_T_STEEL)) {
					uint16_t chip = (uint16_t) (refHp / 16u);
					SimDealDirectDamage(mon, chip ? chip : 1u);
				}
			}

			if (!mon->fainted) {
				if (mon->tauntTurns > 0u) mon->tauntTurns--;
				if (mon->throatChopTurns > 0u) mon->throatChopTurns--;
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
				if (mon->turnsOnField < 255u) mon->turnsOnField++;
			}
		}
	}

	if (st->weatherTurns > 0u && --st->weatherTurns == 0u) st->weather = POKE_SIM_WEATHER_NONE;
	if (st->terrainTurns > 0u && --st->terrainTurns == 0u) st->terrain = POKE_SIM_TERRAIN_NONE;
	if (st->trickRoomTurns > 0u) st->trickRoomTurns--;
	if (st->gravityTurns > 0u) st->gravityTurns--;
	for (uint8_t s = 0; s < 2u; ++s) {
		if (st->sideReflect[s] > 0u) st->sideReflect[s]--;
		if (st->sideLightScreen[s] > 0u) st->sideLightScreen[s]--;
		if (st->sideAuroraVeil[s] > 0u) st->sideAuroraVeil[s]--;
		if (st->sideTailwind[s] > 0u) st->sideTailwind[s]--;
	}
}

bool PoketopiaSimStepTurnTrace(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	const struct PoketopiaSimJointAction* act,
	uint32_t* rngState,
	struct PoketopiaSimStepTrace* trace) {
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

	/* Clear turn-local protection/flinch flags before processing turn actions. */
	for (uint8_t s = 0; s < 2u; ++s) {
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			struct PoketopiaSimMon* m = SimGetActiveMonMut(st, s, f);
			if (m) {
				m->protectedMove = 0u;
				m->flinched = 0u;
			}
		}
	}

	/* Phase 0a: Execute switches before gimmick activation and moves. */
	for (uint8_t s = 0; s < 2u; ++s) {
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			const struct PoketopiaSimSlotAction* sa = &act->actions[s][f];
			if (sa->actionType == POKE_SIM_ACT_SWITCH) {
				SimPerformSwitch(bdb, st, s, f, sa->switchPartySlot, true);
			}
		}
	}

	/* Phase 0b: Activate Mega/Ultra Burst/Dynamax/Tera BEFORE sorting Speed! */
	struct SimOrderSlot order[4];
	uint8_t orderCount = 0u;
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
			slot->priority = SimCalcMovePriority(bdb, st, mon, mvId, isDmax);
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
		}
	}

	/* Phase 2: Execute sorted move actions. */
	for (uint8_t i = 0; i < orderCount; ++i) {
		uint8_t s = order[i].side;
		uint8_t f = order[i].flank;
		struct PoketopiaSimMon* atk = SimGetActiveMonMut(st, s, f);
		if (!atk || atk->flinched) {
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
		const struct PoketopiaAiMoveMeta* mm = SimGetMoveMeta(bdb, mvId);
		if (!mm) {
			continue;
		}
		/* Executing a move resets the voluntary switch streak. */
		st->consecutiveSwitches[s] = 0u;

		/* Assault Vest blocks status moves unconditionally (including Z-Status) per ROM battle_util.c:1492. */
		uint32_t atkItFlags = SimGetItemFlags(bdb, atk->item);
		bool isStatus = (mm->category == POKE_AI_CAT_STATUS);
		if (isStatus && (atkItFlags & POKE_AI_IFLAG_ASSAULT_VEST) != 0u) {
			continue;
		}
		/* Re-verify and consume Z-Move only when the move actually executes (post-flinch/sleep/KO/AV). */
		if (useZ) {
			if (SimCanUseZMove(bdb, st, s, atk)) {
				st->gimmickUsedMask[s] |= POKE_AIB_GIMMICK_ZMOVE;
				atk->hasUsedGimmick |= POKE_AIB_GIMMICK_ZMOVE;
			} else {
				useZ = false;
				if (!isDmax && atk->encoreTurns > 0u && atk->encoredMove != 0u) {
					mvId = atk->encoredMove;
					mm = SimGetMoveMeta(bdb, mvId);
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
						|| (bdb && SimIsAbility(atk->ability, bdb->simAbilities.gorillaTactics)))) {
				continue;
			}
			/* Taunt blocks status moves including MOVE_MAX_GUARD. */
			if (isStatus && atk->tauntTurns > 0u) {
				continue;
			}
		}

		const struct PoketopiaSimSlotAction* sa = &act->actions[s][f];
		if (sa->moveSlot < POKE_AIB_MAX_MOVES && atk->pp[sa->moveSlot] > 0u) {
			atk->pp[sa->moveSlot]--;
		}
		atk->lastMove = mvId;
		if (!isDmax && !useZ && ((atkItFlags & (POKE_AI_IFLAG_CHOICE_BAND | POKE_AI_IFLAG_CHOICE_SPECS | POKE_AI_IFLAG_CHOICE_SCARF))
				|| (bdb && SimIsAbility(atk->ability, bdb->simAbilities.gorillaTactics)))) {
			atk->choicedMove = mvId;
		}

		if (isStatus) {
			SimExecuteStatusMove(bdb, st, s, f, sa->targetSide, sa->targetFlank, mvId, isDmax, rng);
			continue;
		}

		/* Fake Out only succeeds on turnsOnField == 0. */
		if (!useZ && !isDmax && ((mm->flags & POKE_AI_MFLAG_FAKE_OUT) != 0ULL || mvId == SIM_MOVE_FAKE_OUT)
				&& atk->turnsOnField > 0u) {
			continue;
		}

		atk->protectStreak = 0u;
		bool isTera = (atk->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA);
		uint8_t moveType = SimCalcMoveType(bdb, atk, mvId, isTera);

		bool isSpread = (st->format == POKE_AI_FORMAT_DOUBLES) && !useZ && !isDmax
			&& (mm->targetKind == POKE_AI_MTARGET_ALL_FOES
				|| mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY
				|| (mm->flags & POKE_AI_MFLAG_SPREAD_ATK) != 0ULL);

		bool anyHitLanded = false;
		if (isSpread) {
			/* Snapshot living target count once so KOing target 1 preserves 0.75x on target 2. */
			uint8_t spreadTargetCount = SimCountLivingTargets(st, s, f, mm->targetKind);
			if (mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY) {
				for (uint8_t ts = 0; ts < 2u; ++ts) {
					for (uint8_t tf = 0; tf < maxFlanks; ++tf) {
						if (ts == s && tf == f) continue;
						if (SimGetActiveMon(st, ts, tf)) {
							if (SimExecuteHitOnTarget(bdb, st, s, f, ts, tf, mvId, moveType, mm,
									false, false, spreadTargetCount, rng, trace)) {
								anyHitLanded = true;
							}
						}
					}
				}
			} else {
				uint8_t foeSide = (uint8_t) (s ^ 1u);
				for (uint8_t tf = 0; tf < maxFlanks; ++tf) {
					if (SimGetActiveMon(st, foeSide, tf)) {
						if (SimExecuteHitOnTarget(bdb, st, s, f, foeSide, tf, mvId, moveType, mm,
								false, false, spreadTargetCount, rng, trace)) {
							anyHitLanded = true;
						}
					}
				}
			}
		} else {
			uint8_t ts = (sa->targetSide < 2u) ? sa->targetSide : (uint8_t) (s ^ 1u);
			uint8_t tf = (sa->targetFlank < maxFlanks) ? sa->targetFlank : 0u;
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
			anyHitLanded = SimExecuteHitOnTarget(bdb, st, s, f, ts, tf, mvId, moveType, mm,
				useZ, isDmax, 1u, rng, trace);
		}

		/* Life Orb 10% recoil (based on non-Dynamax baseMaxHp) applied ONCE per move if any hit landed. */
		if (anyHitLanded && !atk->fainted
				&& (SimGetItemFlags(bdb, atk->item) & POKE_AI_IFLAG_LIFE_ORB) != 0u
				&& !(bdb && SimIsAbility(atk->ability, bdb->simAbilities.magicGuard))) {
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

		/* Damaging pivot moves switch attacker out after hitting. */
		if (!useZ && !isDmax && !atk->fainted
				&& (mvId == SIM_MOVE_U_TURN || mvId == SIM_MOVE_VOLT_SWITCH || mvId == SIM_MOVE_FLIP_TURN)) {
			uint8_t repl = SimFindBenchReplacement(st, s);
			if (repl != POKE_SIM_SLOT_NONE) {
				SimPerformSwitch(bdb, st, s, f, repl, false);
			}
		}
	}

	/* Phase 3: End-of-turn timers, weather/status chip, Dynamax expiry. */
	SimApplyEndOfTurn(bdb, st);
	st->turnNumber++;
	st->turnsSimulated++;
	return true;
}

bool PoketopiaSimStepTurn(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* st,
	const struct PoketopiaSimJointAction* act,
	uint32_t* rngState) {
	return PoketopiaSimStepTurnTrace(bdb, st, act, rngState, NULL);
}
