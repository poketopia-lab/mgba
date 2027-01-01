/* Copyright (c) 2026 Poketopia Lab
 *
 * Host-side competitive AI team-selection engine implementation.
 * See include/mgba/internal/gba/poketopia_ai_select.h for architecture flow.
 */
#include <mgba/internal/gba/poketopia_ai_select.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Type ID constants matching emerald-poketopia include/constants/pokemon.h. */
#define T_NONE     0u
#define T_NORMAL   1u
#define T_FIGHTING 2u
#define T_FLYING   3u
#define T_POISON   4u
#define T_GROUND   5u
#define T_ROCK     6u
#define T_BUG      7u
#define T_GHOST    8u
#define T_STEEL    9u
#define T_MYSTERY  10u
#define T_FIRE     11u
#define T_WATER    12u
#define T_GRASS    13u
#define T_ELECTRIC 14u
#define T_PSYCHIC  15u
#define T_ICE      16u
#define T_DRAGON   17u
#define T_DARK     18u
#define T_FAIRY    19u
#define T_STELLAR  20u

/* Plan-level active weather and terrain state identifiers. */
#define POKE_AI_WEATHER_NONE 0u
#define POKE_AI_WEATHER_SUN  1u
#define POKE_AI_WEATHER_RAIN 2u
#define POKE_AI_WEATHER_SAND 3u
#define POKE_AI_WEATHER_SNOW 4u

#define POKE_AI_TERRAIN_NONE     0u
#define POKE_AI_TERRAIN_ELECTRIC 1u
#define POKE_AI_TERRAIN_GRASSY   2u
#define POKE_AI_TERRAIN_PSYCHIC  3u
#define POKE_AI_TERRAIN_MISTY    4u

/*
 * Single-type effectiveness chart scaled by 2: 0 = 0x, 1 = 0.5x, 2 = 1x, 4 = 2x.
 * Mirrors emerald-poketopia src/data/types_info.h (Gen 6+ matchups).
 */
static const uint8_t sTypeChartX2[POKE_AI_NUM_TYPES][POKE_AI_NUM_TYPES] = {
	/*              N0 No Fi Fl Po Gr Ro Bu Gh St My Fr Wa Gr El Ps Ic Dr Da Fa Stl */
	/* NONE     */ { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 },
	/* NORMAL   */ { 2, 2, 2, 2, 2, 2, 1, 2, 0, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 },
	/* FIGHTING */ { 2, 4, 2, 1, 1, 2, 4, 1, 0, 4, 2, 2, 2, 2, 2, 1, 4, 2, 4, 1, 2 },
	/* FLYING   */ { 2, 2, 4, 2, 2, 2, 1, 4, 2, 1, 2, 2, 2, 4, 1, 2, 2, 2, 2, 2, 2 },
	/* POISON   */ { 2, 2, 2, 2, 1, 1, 1, 2, 1, 0, 2, 2, 2, 4, 2, 2, 2, 2, 2, 4, 2 },
	/* GROUND   */ { 2, 2, 2, 0, 4, 2, 4, 1, 2, 4, 2, 4, 2, 1, 4, 2, 2, 2, 2, 2, 2 },
	/* ROCK     */ { 2, 2, 1, 4, 2, 1, 2, 4, 2, 1, 2, 4, 2, 2, 2, 2, 4, 2, 2, 2, 2 },
	/* BUG      */ { 2, 2, 1, 1, 1, 2, 2, 2, 1, 1, 2, 1, 2, 4, 2, 4, 2, 2, 4, 1, 2 },
	/* GHOST    */ { 2, 0, 2, 2, 2, 2, 2, 2, 4, 2, 2, 2, 2, 2, 2, 4, 2, 2, 1, 2, 2 },
	/* STEEL    */ { 2, 2, 2, 2, 2, 2, 4, 2, 2, 1, 2, 1, 1, 2, 1, 2, 4, 2, 2, 4, 2 },
	/* MYSTERY  */ { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 },
	/* FIRE     */ { 2, 2, 2, 2, 2, 2, 1, 4, 2, 4, 2, 1, 1, 4, 2, 2, 4, 1, 2, 2, 2 },
	/* WATER    */ { 2, 2, 2, 2, 2, 4, 4, 2, 2, 2, 2, 4, 1, 1, 2, 2, 2, 1, 2, 2, 2 },
	/* GRASS    */ { 2, 2, 2, 1, 1, 4, 4, 1, 2, 1, 2, 1, 4, 1, 2, 2, 2, 1, 2, 2, 2 },
	/* ELECTRIC */ { 2, 2, 2, 4, 2, 0, 2, 2, 2, 2, 2, 2, 4, 1, 1, 2, 2, 1, 2, 2, 2 },
	/* PSYCHIC  */ { 2, 2, 4, 2, 4, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 1, 2, 2, 0, 2, 2 },
	/* ICE      */ { 2, 2, 2, 4, 2, 4, 2, 2, 2, 1, 2, 1, 1, 4, 2, 2, 1, 4, 2, 2, 2 },
	/* DRAGON   */ { 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 4, 2, 0, 2 },
	/* DARK     */ { 2, 2, 1, 2, 2, 2, 2, 2, 4, 2, 2, 2, 2, 2, 2, 4, 2, 2, 1, 1, 2 },
	/* FAIRY    */ { 2, 2, 4, 2, 1, 2, 2, 2, 2, 1, 2, 1, 2, 2, 2, 2, 2, 4, 4, 2, 2 },
	/* STELLAR  */ { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 },
};

static int32_t ClampI32(int32_t v, int32_t lo, int32_t hi) {
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

/*
 * Converts a battle type ID into its single-bit immunity mask.
 *
 * Args:
 *   t: Type ID (T_NONE..T_STELLAR).
 * Returns:
 *   (1u << t) for standard elemental types; 0u for T_NONE, T_MYSTERY, T_STELLAR, or out-of-range IDs.
 * Preconditions:
 *   None.
 * Postconditions:
 *   Return value fits within bits 1..19 of uint32_t.
 */
static inline uint32_t TypeMaskBit(uint8_t t) {
	return (t != T_NONE && t < POKE_AI_NUM_TYPES && t != T_MYSTERY && t != T_STELLAR) ? (1u << t) : 0u;
}

/*
 * Checks whether an immunity bitmask grants immunity to atkType.
 *
 * Args:
 *   mask: Bitmask built from TypeMaskBit() entries (normal ability, passive ability, Air Balloon).
 *   atkType: Attacking move or STAB type ID.
 * Returns:
 *   true when atkType is a standard elemental type whose bit is set in mask; false otherwise.
 * Preconditions:
 *   None.
 * Postconditions:
 *   Does not mutate any state; returns false for T_NONE/T_MYSTERY/T_STELLAR.
 */
static inline bool HasImmuneType(uint32_t mask, uint8_t atkType) {
	return (TypeMaskBit(atkType) & mask) != 0u;
}

static uint16_t EstimateLv50Hp(uint8_t baseHp, uint8_t invest) {
	/* Lv50 formula: base + 60 + 15 (31 IV) + invest (0..32). */
	return (uint16_t) (baseHp + 75u + invest);
}

static uint16_t EstimateLv50Stat(uint8_t baseStat, uint8_t invest, int naturePct) {
	/* Lv50 formula: (base + 5 + 15 (31 IV) + invest) * naturePct / 100. */
	uint32_t raw = (uint32_t) baseStat + 20u + invest;
	return (uint16_t) ((raw * (uint32_t) naturePct) / 100u);
}

uint8_t PoketopiaAiTypeEffX4(uint8_t atkType, uint8_t defType1, uint8_t defType2) {
	/* Guard: invalid or hidden types default to neutral 1x (4). */
	if (atkType >= POKE_AI_NUM_TYPES || atkType == T_NONE || atkType == T_MYSTERY || atkType == T_STELLAR) {
		return 4u;
	}
	if (defType1 == T_NONE || defType1 >= POKE_AI_NUM_TYPES || defType1 == T_MYSTERY) {
		return 4u;
	}

	uint8_t e1 = sTypeChartX2[atkType][defType1];
	uint8_t e2 = 2u;
	if (defType2 != T_NONE && defType2 != defType1 && defType2 < POKE_AI_NUM_TYPES && defType2 != T_MYSTERY) {
		e2 = sTypeChartX2[atkType][defType2];
	}
	/* Product of two x2 values yields exact x4 scale (0, 1, 2, 4, 8, 16). */
	return (uint8_t) (e1 * e2);
}

void PoketopiaAiSetDefaultWeights(struct PoketopiaAiWeights* outWeights) {
	if (!outWeights) {
		return;
	}
	memset(outWeights, 0, sizeof(*outWeights));
	outWeights->expectedWeightPct = 65;
	outWeights->worstCaseWeightPct = 35;
	outWeights->oppTopK = 5;
	outWeights->oppDiversityPenalty = 45;

	outWeights->leadDamageWeight = 160;
	outWeights->leadSpeedWeight = 48;
	outWeights->leadDisruptWeight = 34;

	outWeights->sharedWeaknessAllPenalty = 140;
	outWeights->sharedWeaknessMostPenalty = 42;
	outWeights->defensiveResistBonus = 22;
	outWeights->offenseWallStuckPenalty = 85;
	outWeights->offenseCoverageBonus = 22;
	outWeights->physSpecSkewPenalty = 22;

	outWeights->selfComboFullWeight = 100;
	outWeights->selfComboLeadBonusPct = 45;
	outWeights->selfComboOrphanPenalty = 115;
	outWeights->comboDisruptDampenPct = 45;
	outWeights->comboAntiDisruptRestorePct = 65;

	outWeights->noSpeedAnswerPenalty = 55;
	outWeights->speedControlMatchBonus = 28;

	outWeights->rosterHintBonus = 18;

	outWeights->singlesDeadDoublesMovePenalty = 40;
	outWeights->singlesLeadMatchupWeight = 165;
}

/* -------------------------------------------------------------------------
 * TSV loaders (strict tab parsing, resilient against missing optional files)
 * ------------------------------------------------------------------------- */

static void StripLineEnding(char* s) {
	size_t n = strlen(s);
	while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) {
		s[--n] = '\0';
	}
}

static bool LoadMovesMeta(struct PoketopiaAiDatabase* db, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	char line[256];
	uint32_t loaded = 0;
	while (fgets(line, sizeof(line), fp)) {
		unsigned id = 0, type = 0, cat = 0, power = 0, acc = 0, target = 0;
		int prio = 0;
		unsigned long long flags = 0;
		if (sscanf(line, "%u\t%u\t%u\t%u\t%u\t%d\t%u\t%llx",
				&id, &type, &cat, &power, &acc, &prio, &target, &flags) == 8) {
			if (id < POKE_AI_MAX_MOVES_CAP) {
				struct PoketopiaAiMoveMeta* m = &db->moves[id];
				m->valid = 1u;
				m->type = (uint8_t) type;
				m->category = (uint8_t) cat;
				m->power = (uint8_t) (power > 255u ? 255u : power);
				m->accuracy = (uint8_t) (acc > 100u ? 100u : acc);
				m->priority = (int8_t) ClampI32(prio, -7, 7);
				m->targetKind = (uint8_t) target;
				m->flags = (uint64_t) flags;
				loaded++;
			}
		}
	}
	fclose(fp);
	return loaded > 0;
}

static bool LoadAbilitiesMeta(struct PoketopiaAiDatabase* db, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	char line[128];
	while (fgets(line, sizeof(line), fp)) {
		unsigned id = 0, immType = 0;
		unsigned long long flags = 0;
		if (sscanf(line, "%u\t%llx\t%u", &id, &flags, &immType) == 3) {
			if (id < POKE_AI_MAX_ABILITIES_CAP) {
				db->abilities[id].valid = 1u;
				db->abilities[id].flags = (uint64_t) flags;
				db->abilities[id].immuneType = (uint8_t) immType;
			}
		}
	}
	fclose(fp);
	return true;
}

static bool LoadItemsMeta(struct PoketopiaAiDatabase* db, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	char line[128];
	while (fgets(line, sizeof(line), fp)) {
		unsigned id = 0;
		unsigned flags = 0;
		if (sscanf(line, "%u\t%x", &id, &flags) == 2) {
			if (id < POKE_AI_MAX_ITEMS_CAP) {
				db->items[id].valid = 1u;
				db->items[id].flags = (uint32_t) flags;
			}
		}
	}
	fclose(fp);
	return true;
}

static bool LoadSpeciesMeta(struct PoketopiaAiDatabase* db, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return false;
	}
	char line[512];
	uint32_t loaded = 0;
	while (fgets(line, sizeof(line), fp)) {
		unsigned id = 0, t1 = 0, t2 = 0, hp = 0, atk = 0, dfn = 0, spa = 0, spd = 0, spe = 0;
		unsigned ab0 = 0, ab1 = 0, ab2 = 0, canEvo = 0;
		unsigned long long rflags = 0;
		unsigned iaff = 0;
		char scoresBuf[128];
		scoresBuf[0] = '\0';
		int n = sscanf(line,
			"%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%llx\t%x\t%127s",
			&id, &t1, &t2, &hp, &atk, &dfn, &spa, &spd, &spe,
			&ab0, &ab1, &ab2, &canEvo, &rflags, &iaff, scoresBuf);
		if (n == 16 && id < POKE_AI_MAX_SPECIES_CAP) {
			struct PoketopiaAiSpeciesMeta* sp = &db->species[id];
			sp->valid = 1u;
			sp->type1 = (uint8_t) t1;
			sp->type2 = (uint8_t) t2;
			sp->baseStats[0] = (uint8_t) hp;
			sp->baseStats[1] = (uint8_t) atk;
			sp->baseStats[2] = (uint8_t) dfn;
			sp->baseStats[3] = (uint8_t) spa;
			sp->baseStats[4] = (uint8_t) spd;
			sp->baseStats[5] = (uint8_t) spe;
			sp->abilities[0] = (uint16_t) ab0;
			sp->abilities[1] = (uint16_t) ab1;
			sp->abilities[2] = (uint16_t) ab2;
			sp->canEvolve = (uint8_t) canEvo;
			sp->roleFlags = (uint64_t) rflags;
			sp->itemAffFlags = (uint32_t) iaff;

			/* Parse 12 comma-separated 0..100 role scores. */
			char* p = scoresBuf;
			for (int k = 0; k < POKE_AI_RS_COUNT && p && *p; ++k) {
				char* endp = NULL;
				long val = strtol(p, &endp, 10);
				sp->roleScores[k] = (uint8_t) ClampI32((int32_t) val, 0, 100);
				if (endp && *endp == ',') {
					p = endp + 1;
				} else {
					break;
				}
			}
			loaded++;
		}
	}
	fclose(fp);
	return loaded > 0;
}

static void LoadMetaOverrides(struct PoketopiaAiDatabase* db, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return;
	}
	char line[384];
	while (fgets(line, sizeof(line), fp)) {
		StripLineEnding(line);
		if (line[0] == '\0' || line[0] == '#') {
			continue;
		}
		if (strncmp(line, "MON\t", 4) == 0) {
			unsigned sid = 0;
			int bonus = 0;
			unsigned long long extraFlags = 0;
			char movesBuf[128];
			movesBuf[0] = '\0';
			int n = sscanf(line + 4, "%u\t%d\t%llx\t%127s", &sid, &bonus, &extraFlags, movesBuf);
			if (n >= 3 && sid < POKE_AI_MAX_SPECIES_CAP && db->species[sid].valid) {
				struct PoketopiaAiSpeciesMeta* sp = &db->species[sid];
				sp->metaThreatBonus = (int8_t) ClampI32(bonus, -40, 60);
				sp->metaExtraRoleFlags |= (uint64_t) extraFlags;
				sp->metaMoveCount = 0;
				if (n == 4) {
					char* p = movesBuf;
					while (p && *p && sp->metaMoveCount < POKE_AI_MAX_MOVES) {
						char* endp = NULL;
						unsigned long mid = strtoul(p, &endp, 10);
						if (mid > 0 && mid < POKE_AI_MAX_MOVES_CAP) {
							sp->metaMoves[sp->metaMoveCount++] = (uint16_t) mid;
						}
						if (endp && *endp == ',') {
							p = endp + 1;
						} else {
							break;
						}
					}
				}
			}
		} else if (strncmp(line, "PAIR\t", 5) == 0 && db->pairOverrideCount < POKE_AI_MAX_PAIR_OVERRIDES) {
			unsigned s1 = 0, s2 = 0;
			int bonus = 0;
			char tag[32];
			tag[0] = '\0';
			if (sscanf(line + 5, "%u\t%u\t%d\t%31s", &s1, &s2, &bonus, tag) >= 3) {
				struct PoketopiaAiPairOverride* po = &db->pairOverrides[db->pairOverrideCount++];
				po->speciesA = (uint16_t) s1;
				po->speciesB = (uint16_t) s2;
				po->bonus = (int16_t) ClampI32(bonus, -60, 100);
				snprintf(po->tag, sizeof(po->tag), "%s", tag);
			}
		} else if (strncmp(line, "TERA\t", 5) == 0) {
			unsigned sid = 0;
			int bonus = 0;
			char typesBuf[64];
			typesBuf[0] = '\0';
			if (sscanf(line + 5, "%u\t%63s\t%d", &sid, typesBuf, &bonus) == 3
					&& sid < POKE_AI_MAX_SPECIES_CAP && db->species[sid].valid) {
				struct PoketopiaAiSpeciesMeta* sp = &db->species[sid];
				uint8_t tCount = 0;
				uint8_t parsedTypes[2] = { 0, 0 };
				char* p = typesBuf;
				while (p && *p && tCount < 2) {
					char* endp = NULL;
					unsigned long tid = strtoul(p, &endp, 10);
					if (tid > 0 && tid < POKE_AI_NUM_TYPES) {
						parsedTypes[tCount++] = (uint8_t) tid;
					}
					if (endp && *endp == ',') {
						p = endp + 1;
					} else {
						break;
					}
				}
				if (tCount > 0) {
					sp->metaTeraTypes[0] = parsedTypes[0];
					sp->metaTeraTypes[1] = parsedTypes[1];
					sp->metaTeraBonus = (int8_t) ClampI32(bonus, -20, 30);
				}
			}
		} else if (strncmp(line, "AB_PREF\t", 8) == 0) {
			unsigned sid = 0, abId = 0;
			int bonus = 0;
			if (sscanf(line + 8, "%u\t%u\t%d", &sid, &abId, &bonus) == 3
					&& sid < POKE_AI_MAX_SPECIES_CAP && db->species[sid].valid
					&& abId > 0 && abId < POKE_AI_MAX_ABILITIES_CAP) {
				struct PoketopiaAiSpeciesMeta* sp = &db->species[sid];
				sp->metaPrefAbility = (uint16_t) abId;
				sp->metaPrefAbilityBonus = (int8_t) ClampI32(bonus, 0, 40);
			}
		}
	}
	fclose(fp);
}

/*
 * Loads auto-extracted form-change (Mega/Primal/Ultra Burst) and Gigantamax
 * tables into db->forms[] and db->gmax[]. Missing file is tolerated so callers
 * running against older asset bundles keep formCount == 0 cleanly.
 * Precondition: db->gmax != NULL.
 */
static void LoadFormsGimmickMeta(struct PoketopiaAiDatabase* db, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return;
	}
	char line[256];
	while (fgets(line, sizeof(line), fp)) {
		StripLineEnding(line);
		if (line[0] == '\0' || line[0] == '#') {
			continue;
		}
		if (strncmp(line, "FORM\t", 5) == 0) {
			/* Silently stop inserting past POKE_AI_MAX_FORM_ENTRIES; generator enforces the same cap. */
			if (db->formCount >= POKE_AI_MAX_FORM_ENTRIES) {
				continue;
			}
			unsigned baseId = 0, kind = 0, targetId = 0, triggerId = 0, flags = 0;
			if (sscanf(line + 5, "%u\t%u\t%u\t%u\t%x",
					&baseId, &kind, &targetId, &triggerId, &flags) == 5
					&& baseId > 0 && baseId < POKE_AI_MAX_SPECIES_CAP && db->species[baseId].valid
					&& targetId > 0 && targetId < POKE_AI_MAX_SPECIES_CAP && db->species[targetId].valid
					&& kind >= POKE_AI_FORM_MEGA_ITEM && kind <= POKE_AI_FORM_ULTRA_BURST
					&& triggerId > 0
					&& triggerId < (kind == POKE_AI_FORM_MEGA_MOVE
						? POKE_AI_MAX_MOVES_CAP : POKE_AI_MAX_ITEMS_CAP)) {
				struct PoketopiaAiFormMeta* fm = &db->forms[db->formCount++];
				fm->baseSpecies = (uint16_t) baseId;
				fm->targetSpecies = (uint16_t) targetId;
				fm->triggerId = (uint16_t) triggerId;
				fm->kind = (uint8_t) kind;
				fm->flags = (uint8_t) (flags & 0xFFu);
			}
		} else if (strncmp(line, "GMAX\t", 5) == 0) {
			unsigned baseId = 0, gmaxId = 0, gmaxMoveId = 0, gmaxTypeId = 0, effClass = 0;
			if (sscanf(line + 5, "%u\t%u\t%u\t%u\t%u",
					&baseId, &gmaxId, &gmaxMoveId, &gmaxTypeId, &effClass) == 5
					&& baseId > 0 && baseId < POKE_AI_MAX_SPECIES_CAP && db->species[baseId].valid
					&& gmaxId > 0 && gmaxId < POKE_AI_MAX_SPECIES_CAP
					&& gmaxMoveId > 0 && gmaxMoveId < POKE_AI_MAX_MOVES_CAP
					&& gmaxTypeId > 0 && gmaxTypeId < POKE_AI_NUM_TYPES
					&& effClass >= POKE_AI_GMAX_AURORA_VEIL && effClass <= POKE_AI_GMAX_OTHER) {
				struct PoketopiaAiGmaxMeta* gm = &db->gmax[baseId];
				gm->valid = 1u;
				gm->moveType = (uint8_t) gmaxTypeId;
				gm->effectClass = (uint8_t) effClass;
				gm->gmaxSpecies = (uint16_t) gmaxId;
				gm->gmaxMoveId = (uint16_t) gmaxMoveId;
			}
		}
	}
	fclose(fp);
}

static void LoadWeightsConfig(struct PoketopiaAiDatabase* db, const char* path) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return;
	}
	char line[256];
	struct PoketopiaAiWeights* w = &db->weights;
	while (fgets(line, sizeof(line), fp)) {
		StripLineEnding(line);
		if (line[0] == '\0' || line[0] == '#') {
			continue;
		}
		char key[64];
		int val = 0;
		if (sscanf(line, "%63s\t%d", key, &val) != 2) {
			continue;
		}
		if (strcmp(key, "expected_weight_pct") == 0) w->expectedWeightPct = ClampI32(val, 0, 100);
		else if (strcmp(key, "worst_case_weight_pct") == 0) w->worstCaseWeightPct = ClampI32(val, 0, 100);
		else if (strcmp(key, "opp_top_k") == 0) w->oppTopK = ClampI32(val, 1, (int32_t) POKE_AI_MAX_OPP_TOP_K);
		else if (strcmp(key, "opp_diversity_penalty") == 0) w->oppDiversityPenalty = val;
		else if (strcmp(key, "lead_damage_weight") == 0) w->leadDamageWeight = val;
		else if (strcmp(key, "lead_speed_weight") == 0) w->leadSpeedWeight = val;
		else if (strcmp(key, "lead_disrupt_weight") == 0) w->leadDisruptWeight = val;
		else if (strcmp(key, "shared_weakness_all_penalty") == 0) w->sharedWeaknessAllPenalty = val;
		else if (strcmp(key, "shared_weakness_most_penalty") == 0) w->sharedWeaknessMostPenalty = val;
		else if (strcmp(key, "defensive_resist_bonus") == 0) w->defensiveResistBonus = val;
		else if (strcmp(key, "offense_wall_stuck_penalty") == 0) w->offenseWallStuckPenalty = val;
		else if (strcmp(key, "offense_coverage_bonus") == 0) w->offenseCoverageBonus = val;
		else if (strcmp(key, "phys_spec_skew_penalty") == 0) w->physSpecSkewPenalty = val;
		else if (strcmp(key, "self_combo_full_weight") == 0) w->selfComboFullWeight = val;
		else if (strcmp(key, "self_combo_lead_bonus_pct") == 0) w->selfComboLeadBonusPct = val;
		else if (strcmp(key, "self_combo_orphan_penalty") == 0) w->selfComboOrphanPenalty = val;
		else if (strcmp(key, "combo_disrupt_dampen_pct") == 0) w->comboDisruptDampenPct = val;
		else if (strcmp(key, "combo_anti_disrupt_restore_pct") == 0) w->comboAntiDisruptRestorePct = val;
		else if (strcmp(key, "no_speed_answer_penalty") == 0) w->noSpeedAnswerPenalty = val;
		else if (strcmp(key, "speed_control_match_bonus") == 0) w->speedControlMatchBonus = val;
		else if (strcmp(key, "roster_hint_bonus") == 0) w->rosterHintBonus = val;
		else if (strcmp(key, "singles_dead_doubles_move_penalty") == 0) w->singlesDeadDoublesMovePenalty = val;
		else if (strcmp(key, "singles_lead_matchup_weight") == 0) w->singlesLeadMatchupWeight = val;
	}
	fclose(fp);
}

/* Sentinels and bitflags matching emerald-poketopia gen_balance.py output. */
#define BALANCE_ABILITY_KEEP           0xFFFFu
#define BALANCE_MOVE_FLAG_POWER        (1u << 0)
#define BALANCE_MOVE_FLAG_ACCURACY     (1u << 1)
#define BALANCE_MOVE_FLAG_PP           (1u << 2)
#define BALANCE_MOVE_FLAG_TYPE         (1u << 3)
#define BALANCE_MOVE_FLAG_PRIORITY     (1u << 4)

struct AbilitySymbolEntry {
	uint16_t id;
	char symbol[48];
};

/*
 * Splits a mutable TSV line in place on '\t' characters.
 *
 * Args:
 *   line: NUL-terminated mutable line buffer (line ending already stripped).
 *   cols: Output pointer array receiving column starts.
 *   maxCols: Capacity of cols.
 * Returns:
 *   Number of tab-separated fields captured (capped at maxCols).
 * Preconditions:
 *   line != NULL && cols != NULL && maxCols > 0.
 * Postconditions:
 *   Every captured delimiter is replaced with '\0'; trailing empty fields are preserved.
 * Edge cases:
 *   Empty input yields 1 empty field; lines with more than maxCols fields truncate at maxCols.
 */
static size_t SplitTsvFields(char* line, char** cols, size_t maxCols) {
	if (!line || !cols || maxCols == 0u) {
		return 0u;
	}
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
	/* Return total populated field pointers. */
	return count;
}

/*
 * Parses a decimal integer token strictly (optional leading '-' allowed).
 *
 * Args:
 *   tok: NUL-terminated input token.
 *   outVal: Destination integer pointer.
 * Returns:
 *   true when tok is a non-empty valid base-10 integer; false otherwise.
 * Preconditions:
 *   tok != NULL && outVal != NULL.
 * Postconditions:
 *   *outVal is written only when true is returned.
 * Edge cases:
 *   Rejects empty strings, trailing non-digits, and hex prefixes like "0x".
 */
static bool ParseDecimalInt(const char* tok, long* outVal) {
	if (!tok || !tok[0] || !outVal) {
		return false;
	}
	char* endp = NULL;
	long val = strtol(tok, &endp, 10);
	/* Reject empty parse or trailing junk characters. */
	if (endp == tok || *endp != '\0') {
		return false;
	}
	*outVal = val;
	return true;
}

/*
 * Parses a TYPE_* symbol (or decimal ID) into POKE_AI type constants (0..20).
 *
 * Args:
 *   tok: Type symbol string such as "TYPE_BUG", or numeric ID string.
 * Returns:
 *   Numeric type ID in [0..POKE_AI_NUM_TYPES - 1]; returns T_NONE (0) if unknown.
 * Preconditions:
 *   tok != NULL.
 * Postconditions:
 *   Never returns a value >= POKE_AI_NUM_TYPES.
 * Edge cases:
 *   Empty strings and unrecognized names safely return T_NONE (keep vanilla).
 */
static uint8_t ParseTypeSymbol(const char* tok) {
	static const struct {
		const char* name;
		uint8_t id;
	} kTypes[] = {
		{ "TYPE_NONE", T_NONE },
		{ "TYPE_NORMAL", T_NORMAL },
		{ "TYPE_FIGHTING", T_FIGHTING },
		{ "TYPE_FLYING", T_FLYING },
		{ "TYPE_POISON", T_POISON },
		{ "TYPE_GROUND", T_GROUND },
		{ "TYPE_ROCK", T_ROCK },
		{ "TYPE_BUG", T_BUG },
		{ "TYPE_GHOST", T_GHOST },
		{ "TYPE_STEEL", T_STEEL },
		{ "TYPE_MYSTERY", T_MYSTERY },
		{ "TYPE_FIRE", T_FIRE },
		{ "TYPE_WATER", T_WATER },
		{ "TYPE_GRASS", T_GRASS },
		{ "TYPE_ELECTRIC", T_ELECTRIC },
		{ "TYPE_PSYCHIC", T_PSYCHIC },
		{ "TYPE_ICE", T_ICE },
		{ "TYPE_DRAGON", T_DRAGON },
		{ "TYPE_DARK", T_DARK },
		{ "TYPE_FAIRY", T_FAIRY },
		{ "TYPE_STELLAR", T_STELLAR },
	};
	if (!tok || !tok[0]) {
		return T_NONE;
	}
	/* Match canonical TYPE_* macro names emitted by gen_balance.py. */
	for (size_t i = 0u; i < sizeof(kTypes) / sizeof(kTypes[0]); ++i) {
		if (strcmp(tok, kTypes[i].name) == 0) {
			return kTypes[i].id;
		}
	}
	/* Accept numeric fallback if a synthetic table supplies raw IDs. */
	long raw = 0;
	if (ParseDecimalInt(tok, &raw) && raw >= 0 && raw < (long) POKE_AI_NUM_TYPES) {
		return (uint8_t) raw;
	}
	/* Unknown type tokens safely keep vanilla typing. */
	return T_NONE;
}

/*
 * Loads optional abilities_symbols.tsv (<id>\t<ABILITY_SYMBOL>) into a temporary heap table.
 *
 * Args:
 *   path: Path to abilities_symbols.tsv.
 *   outEntries: Receives heap-allocated array (caller must free), or NULL if absent/empty.
 * Returns:
 *   Number of loaded symbol entries (0 if file is missing or OOM occurs).
 * Preconditions:
 *   path != NULL && outEntries != NULL.
 * Postconditions:
 *   On return, *outEntries is either NULL (when return is 0) or owns the returned count entries.
 * Edge cases:
 *   Skips comment/blank lines and ignores IDs >= POKE_AI_MAX_ABILITIES_CAP.
 */
static size_t LoadAbilitySymbols(const char* path, struct AbilitySymbolEntry** outEntries) {
	*outEntries = NULL;
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return 0u;
	}

	/* Pass 1: count valid symbol rows for exact single allocation. */
	char line[128];
	size_t cap = 0u;
	while (fgets(line, sizeof(line), fp)) {
		StripLineEnding(line);
		if (line[0] == '\0' || line[0] == '#') {
			continue;
		}
		cap++;
	}
	if (cap == 0u) {
		fclose(fp);
		return 0u;
	}

	struct AbilitySymbolEntry* entries = calloc(cap, sizeof(*entries));
	if (!entries) {
		fclose(fp);
		return 0u;
	}

	/* Pass 2: populate numeric ID -> ABILITY_* symbol entries. */
	rewind(fp);
	size_t count = 0u;
	while (fgets(line, sizeof(line), fp) && count < cap) {
		StripLineEnding(line);
		if (line[0] == '\0' || line[0] == '#') {
			continue;
		}
		char* cols[2];
		if (SplitTsvFields(line, cols, 2u) != 2u) {
			continue;
		}
		long id = -1;
		if (!ParseDecimalInt(cols[0], &id) || id < 0 || id >= (long) POKE_AI_MAX_ABILITIES_CAP) {
			continue;
		}
		entries[count].id = (uint16_t) id;
		snprintf(entries[count].symbol, sizeof(entries[count].symbol), "%s", cols[1]);
		count++;
	}
	fclose(fp);

	if (count == 0u) {
		free(entries);
		return 0u;
	}
	*outEntries = entries;
	/* Return populated entry count owned by caller. */
	return count;
}

/*
 * Resolves a balance_species.tsv ability cell to a numeric ability ID or KEEP sentinel.
 *
 * Args:
 *   tok: Cell string (e.g. "CUSTOM_BALANCE_ABILITY_KEEP", "ABILITY_NONE", or "ABILITY_DROUGHT").
 *   syms: Optional temporary symbol table from LoadAbilitySymbols (may be NULL).
 *   symCount: Number of valid entries in syms.
 *   outUnresolved: Set to true when a non-sentinel ABILITY_* token could not be resolved.
 * Returns:
 *   Numeric ability ID (< POKE_AI_MAX_ABILITIES_CAP), 0 for ABILITY_NONE, or 0xFFFF to keep vanilla.
 * Preconditions:
 *   tok != NULL.
 * Postconditions:
 *   Unrecognized symbols never clear a species slot to ABILITY_NONE; they return KEEP (0xFFFF).
 * Edge cases:
 *   Empty strings return KEEP (0xFFFF); decimal integers within range are accepted directly.
 */
static uint16_t ParseAbilitySymbol(
	const char* tok,
	const struct AbilitySymbolEntry* syms,
	size_t symCount,
	bool* outUnresolved) {
	if (!tok || !tok[0] || strcmp(tok, "CUSTOM_BALANCE_ABILITY_KEEP") == 0) {
		return BALANCE_ABILITY_KEEP;
	}
	if (strcmp(tok, "ABILITY_NONE") == 0) {
		return 0u;
	}
	long raw = 0;
	if (ParseDecimalInt(tok, &raw) && raw >= 0 && raw < (long) POKE_AI_MAX_ABILITIES_CAP) {
		return (uint16_t) raw;
	}
	/* Look up compiled enum ID from abilities_symbols.tsv without hardcoding IDs in C. */
	for (size_t i = 0u; i < symCount; ++i) {
		if (strcmp(tok, syms[i].symbol) == 0) {
			return syms[i].id;
		}
	}
	if (outUnresolved) {
		*outUnresolved = true;
	}
	/* Fail safe by keeping the vanilla ability slot when symbol resolution is unavailable. */
	return BALANCE_ABILITY_KEEP;
}

/*
 * Computes rounded integer percentage score clamped to [0, 100] without libm.
 *
 * Args:
 *   scaledValue: Numerator multiplied by scale.
 *   scale: Positive divisor (e.g. 100 or 10000).
 * Returns:
 *   Integer rounded half away from zero, clamped into [0..100].
 * Preconditions:
 *   scale > 0.
 * Postconditions:
 *   Return value is always in [0, 100].
 * Edge cases:
 *   Negative scaledValue rounds correctly before clamping to 0.
 */
static uint8_t RoundClampScoreScaled(int32_t scaledValue, int32_t scale) {
	int32_t half = scale / 2;
	int32_t rounded = (scaledValue >= 0) ? ((scaledValue + half) / scale) : ((scaledValue - half) / scale);
	return (uint8_t) ClampI32(rounded, 0, 100);
}

/*
 * Computes bitwise union of PoketopiaAiAbilityMeta flags across a species' 3 ability slots.
 *
 * Args:
 *   db: Database with abilities[] populated.
 *   abilities: Array of 3 ability IDs (0 entries ignored).
 * Returns:
 *   OR-combined POKE_AI_AFLAG_* bitmask across all valid slots.
 * Preconditions:
 *   db != NULL && db->abilities != NULL && abilities != NULL.
 * Postconditions:
 *   Does not mutate db.
 * Edge cases:
 *   Out-of-range or unflagged ability IDs contribute 0.
 */
static uint64_t UnionAbilityFlags(const struct PoketopiaAiDatabase* db, const uint16_t abilities[3]) {
	uint64_t mask = 0ULL;
	for (int a = 0; a < 3; ++a) {
		uint16_t abId = abilities[a];
		if (abId == 0u || abId >= POKE_AI_MAX_ABILITIES_CAP || !db->abilities[abId].valid) {
			continue;
		}
		mask |= db->abilities[abId].flags;
	}
	return mask;
}

/*
 * Updates a single species role flag based on gained/lost ability flags while preserving
 * non-ability sources when preserveIfSet is true.
 *
 * Args:
 *   roleFlags: Pointer to species roleFlags bitmask to update.
 *   roleBit: Target POKE_AI_RFLAG_* bit.
 *   oldAbUnion: Vanilla species ability-flag union.
 *   newAbUnion: Overridden species ability-flag union.
 *   abMask: POKE_AI_AFLAG_* mask mapping to roleBit.
 *   preserveIfSet: When true, refuses to clear roleBit (for composite move-derived flags).
 * Preconditions:
 *   roleFlags != NULL.
 * Postconditions:
 *   Sets roleBit when newAbUnion matches abMask; clears it when oldAbUnion matched and newAbUnion no longer does.
 * Edge cases:
 *   Unrelated role flags remain completely untouched.
 */
static void SyncAbilityRoleFlag(
	uint64_t* roleFlags,
	uint64_t roleBit,
	uint64_t oldAbUnion,
	uint64_t newAbUnion,
	uint64_t abMask,
	bool preserveIfSet) {
	if (newAbUnion & abMask) {
		*roleFlags |= roleBit;
	} else if ((oldAbUnion & abMask) && !preserveIfSet) {
		*roleFlags &= ~roleBit;
	}
}

/*
 * Builds one precomputed PoketopiaAiSpeciesMeta view applying stats/types and/or abilities.
 * Mirrors ai_meta_gen.py formulas for roleScores[PHYS_OFF..SPEED_TIER], ability-derived
 * roleFlags, and stat/ability-derived itemAffFlags.
 *
 * Args:
 *   db: Database containing loaded abilities[] and base species[].
 *   baseSp: Vanilla species metadata (already overlaid with meta_overrides.tsv if enabled).
 *   ov: Raw sparse balance override values.
 *   applyStatsTypes: True when POKE_AI_BALANCE_MASK_STATS_TYPES is enabled.
 *   applyAbilities: True when POKE_AI_BALANCE_MASK_ABILITIES is enabled.
 *   outMeta: Destination precomputed metadata struct.
 * Preconditions:
 *   db != NULL && baseSp != NULL && ov != NULL && outMeta != NULL.
 * Postconditions:
 *   Preserves all meta_overrides.tsv fields (metaThreatBonus, metaMoves, metaTera*, metaPref*).
 * Edge cases:
 *   baseStats[i] == 0 and type1/type2 == 0 preserve vanilla values; ability 0xFFFF preserves
 *   vanilla while ability 0 (ABILITY_NONE) explicitly clears the slot.
 */
static void BuildBalanceSpeciesMetaView(
	const struct PoketopiaAiDatabase* db,
	const struct PoketopiaAiSpeciesMeta* baseSp,
	const struct PoketopiaAiBalanceSpeciesOverride* ov,
	bool applyStatsTypes,
	bool applyAbilities,
	struct PoketopiaAiSpeciesMeta* outMeta) {
	*outMeta = *baseSp;

	/* Apply non-zero base stat and type overrides when STATS_TYPES bit is active. */
	if (applyStatsTypes) {
		for (int st = 0; st < 6; ++st) {
			if (ov->baseStats[st] > 0u) {
				outMeta->baseStats[st] = ov->baseStats[st];
			}
		}
		if (ov->type1 != T_NONE) {
			outMeta->type1 = ov->type1;
		}
		if (ov->type2 != T_NONE) {
			outMeta->type2 = ov->type2;
		}
	}

	uint64_t oldAbUnion = UnionAbilityFlags(db, baseSp->abilities);
	/* Apply non-KEEP ability overrides (0 explicitly clears a slot to ABILITY_NONE). */
	if (applyAbilities) {
		for (int a = 0; a < 3; ++a) {
			if (ov->abilities[a] != BALANCE_ABILITY_KEEP) {
				outMeta->abilities[a] = ov->abilities[a];
			}
		}
	}
	uint64_t newAbUnion = UnionAbilityFlags(db, outMeta->abilities);

	/* Recompute stat- and ability-dependent core role scores (matching ai_meta_gen.py). */
	int32_t hp = (int32_t) outMeta->baseStats[0];
	int32_t atk = (int32_t) outMeta->baseStats[1];
	int32_t dfn = (int32_t) outMeta->baseStats[2];
	int32_t spa = (int32_t) outMeta->baseStats[3];
	int32_t spd = (int32_t) outMeta->baseStats[4];
	int32_t spe = (int32_t) outMeta->baseStats[5];
	int32_t evoBulkBonus = outMeta->canEvolve ? 150000 : 0;
	int32_t physOffBonus = (newAbUnion & POKE_AI_AFLAG_OFFENSIVE_BOOST) ? 2200 : 0;
	int32_t specOffBonus = (newAbUnion & POKE_AI_AFLAG_OFFENSIVE_BOOST) ? 1500 : 0;

	outMeta->roleScores[POKE_AI_RS_PHYS_OFF] = RoundClampScoreScaled((atk - 35) * 85 + physOffBonus, 100);
	outMeta->roleScores[POKE_AI_RS_SPEC_OFF] = RoundClampScoreScaled((spa - 35) * 85 + specOffBonus, 100);
	outMeta->roleScores[POKE_AI_RS_PHYS_BULK] = RoundClampScoreScaled(hp * dfn * 85 + evoBulkBonus, 10000);
	outMeta->roleScores[POKE_AI_RS_SPEC_BULK] = RoundClampScoreScaled(hp * spd * 85 + evoBulkBonus, 10000);
	outMeta->roleScores[POKE_AI_RS_SPEED_TIER] = RoundClampScoreScaled((spe - 20) * 85, 100);

	/* Reconcile ability-derived roleFlags and support/disrupt score deltas. */
	if (applyAbilities) {
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_INTIMIDATE, oldAbUnion, newAbUnion, POKE_AI_AFLAG_INTIMIDATE, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_PRANKSTER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_PRANKSTER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_SUN_SETTER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_SUN_SETTER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_RAIN_SETTER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_RAIN_SETTER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_SAND_SETTER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_SAND_SETTER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_SNOW_SETTER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_SNOW_SETTER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_SUN_ABUSER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_SUN_ABUSER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_RAIN_ABUSER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_RAIN_ABUSER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_SAND_ABUSER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_SAND_ABUSER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_SNOW_ABUSER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_SNOW_ABUSER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_ETERR_SETTER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_ETERR_SETTER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_GTERR_SETTER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_GTERR_SETTER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_PTERR_SETTER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_PTERR_SETTER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_MTERR_SETTER, oldAbUnion, newAbUnion, POKE_AI_AFLAG_MTERR_SETTER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_TERRAIN_ABUSER, oldAbUnion, newAbUnion,
			POKE_AI_AFLAG_ETERR_ABUSER | POKE_AI_AFLAG_GTERR_ABUSER,
			(outMeta->roleFlags & POKE_AI_RFLAG_EXPANDING_FORCE) != 0ULL);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_JUSTIFIED_TARGET, oldAbUnion, newAbUnion, POKE_AI_AFLAG_JUSTIFIED_LIKE, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_ANGER_POINT_TARGET, oldAbUnion, newAbUnion, POKE_AI_AFLAG_ANGER_POINT, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_NEG_ABILITY_MON, oldAbUnion, newAbUnion, POKE_AI_AFLAG_NEGATIVE_ABILITY, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_NEUTRALIZING_GAS, oldAbUnion, newAbUnion, POKE_AI_AFLAG_NEUTRALIZING_GAS, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_HIGH_VALUE_SWAP, oldAbUnion, newAbUnion, POKE_AI_AFLAG_HIGH_VALUE_SWAP, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_TATSUGIRI, oldAbUnion, newAbUnion, POKE_AI_AFLAG_COMMANDER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_ANTI_FLINCH_TAUNT, oldAbUnion, newAbUnion,
			POKE_AI_AFLAG_ANTI_FLINCH | POKE_AI_AFLAG_ANTI_TAUNT, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_PRIORITY_BLOCKER, oldAbUnion, newAbUnion,
			POKE_AI_AFLAG_PRIORITY_BLOCK | POKE_AI_AFLAG_PTERR_SETTER, false);
		SyncAbilityRoleFlag(&outMeta->roleFlags, POKE_AI_RFLAG_DEFIANT_COMPETITIVE, oldAbUnion, newAbUnion,
			POKE_AI_AFLAG_DEFIANT_COMPETITIVE, false);

		int32_t supDelta = 0;
		int32_t disDelta = 0;
		if ((newAbUnion & POKE_AI_AFLAG_INTIMIDATE) && !(oldAbUnion & POKE_AI_AFLAG_INTIMIDATE)) {
			supDelta += 25;
			disDelta += 35;
		} else if ((oldAbUnion & POKE_AI_AFLAG_INTIMIDATE) && !(newAbUnion & POKE_AI_AFLAG_INTIMIDATE)) {
			supDelta -= 25;
			disDelta -= 35;
		}
		if ((newAbUnion & POKE_AI_AFLAG_PRANKSTER) && !(oldAbUnion & POKE_AI_AFLAG_PRANKSTER)) {
			supDelta += 35;
			disDelta += 25;
			if (outMeta->roleScores[POKE_AI_RS_TW_SCORE] > 0u && outMeta->roleScores[POKE_AI_RS_TW_SCORE] < 95u) {
				outMeta->roleScores[POKE_AI_RS_TW_SCORE] = 95u;
			}
		} else if ((oldAbUnion & POKE_AI_AFLAG_PRANKSTER) && !(newAbUnion & POKE_AI_AFLAG_PRANKSTER)) {
			supDelta -= 35;
			disDelta -= 25;
		}
		if ((newAbUnion & POKE_AI_AFLAG_SHADOW_TRAP) && !(oldAbUnion & POKE_AI_AFLAG_SHADOW_TRAP)) {
			disDelta += 30;
		} else if ((oldAbUnion & POKE_AI_AFLAG_SHADOW_TRAP) && !(newAbUnion & POKE_AI_AFLAG_SHADOW_TRAP)) {
			disDelta -= 30;
		}
		outMeta->roleScores[POKE_AI_RS_SUPPORT] = (uint8_t) ClampI32((int32_t) outMeta->roleScores[POKE_AI_RS_SUPPORT] + supDelta, 0, 100);
		outMeta->roleScores[POKE_AI_RS_DISRUPT] = (uint8_t) ClampI32((int32_t) outMeta->roleScores[POKE_AI_RS_DISRUPT] + disDelta, 0, 100);
	}

	/* Refresh purely stat-derived wall/TR-sweeper role flags and item affinity flags. */
	uint8_t oldPhysBulk = baseSp->roleScores[POKE_AI_RS_PHYS_BULK];
	uint8_t oldSpecBulk = baseSp->roleScores[POKE_AI_RS_SPEC_BULK];
	if (outMeta->roleScores[POKE_AI_RS_PHYS_BULK] >= 65u && outMeta->roleScores[POKE_AI_RS_SPEC_BULK] >= 65u) {
		outMeta->roleFlags |= POKE_AI_RFLAG_WALL_BULKY;
	} else if (oldPhysBulk >= 65u && oldSpecBulk >= 65u) {
		outMeta->roleFlags &= ~POKE_AI_RFLAG_WALL_BULKY;
	}

	int32_t maxOff = (atk >= spa) ? atk : spa;
	if (spe <= 60 && maxOff >= 95) {
		outMeta->roleFlags |= POKE_AI_RFLAG_TR_SWEEPER;
	} else {
		outMeta->roleFlags &= ~POKE_AI_RFLAG_TR_SWEEPER;
	}

	int32_t bulkSum = hp + dfn + spd;
	uint32_t iaff = outMeta->itemAffFlags;
	const uint32_t kStatItemAffMask =
		POKE_AI_IFLAG_EVIOLITE | POKE_AI_IFLAG_FOCUS_SASH | POKE_AI_IFLAG_CHOICE_SCARF
		| POKE_AI_IFLAG_CHOICE_BAND | POKE_AI_IFLAG_CHOICE_SPECS | POKE_AI_IFLAG_ASSAULT_VEST
		| POKE_AI_IFLAG_CLEAR_AMULET | POKE_AI_IFLAG_LIFE_ORB;
	iaff &= ~kStatItemAffMask;
	if (outMeta->canEvolve && bulkSum >= 180) iaff |= POKE_AI_IFLAG_EVIOLITE;
	if (maxOff >= 95 && spe >= 95 && bulkSum <= 215) iaff |= POKE_AI_IFLAG_FOCUS_SASH;
	if (maxOff >= 95 && spe >= 75 && spe <= 110) iaff |= POKE_AI_IFLAG_CHOICE_SCARF;
	if (atk >= 110 && atk >= spa + 20) iaff |= POKE_AI_IFLAG_CHOICE_BAND;
	if (spa >= 110 && spa >= atk + 20) iaff |= POKE_AI_IFLAG_CHOICE_SPECS;
	if (bulkSum >= 250 && maxOff >= 85 && outMeta->roleScores[POKE_AI_RS_SUPPORT] < 50u) iaff |= POKE_AI_IFLAG_ASSAULT_VEST;
	if (atk >= 100 && !(newAbUnion & POKE_AI_AFLAG_CLEAR_BODY_LIKE)) iaff |= POKE_AI_IFLAG_CLEAR_AMULET;
	if (maxOff >= 105) iaff |= POKE_AI_IFLAG_LIFE_ORB;
	outMeta->itemAffFlags = iaff;
}

/*
 * Loads optional balance_species.tsv into sparse db->balanceSpeciesIdx/Pool arrays.
 * Missing files return true with count 0 so vanilla bundles keep working seamlessly.
 *
 * Args:
 *   db: Database already populated with base species[], abilities[], and meta_overrides.tsv.
 *   path: Path to balance_species.tsv emitted by gen_balance.py --out-tsv-dir.
 *   syms: Optional temporary ability symbol lookup array from LoadAbilitySymbols.
 *   symCount: Number of valid entries in syms.
 * Returns:
 *   true on clean load or absent file; false only on heap allocation failure.
 * Preconditions:
 *   db != NULL && db->species != NULL && db->abilities != NULL && path != NULL.
 * Postconditions:
 *   Populates statsOnlyMeta, abilitiesOnlyMeta, and fullBalanceMeta for each valid override row.
 * Edge cases:
 *   Header row ("species_id\t...") and comments are skipped; unknown species IDs are ignored.
 *   Unresolved ABILITY_* symbols fall back to KEEP (0xFFFF) with a single stderr warning.
 */
static bool LoadBalanceSpeciesOverrides(
	struct PoketopiaAiDatabase* db,
	const char* path,
	const struct AbilitySymbolEntry* syms,
	size_t symCount) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return true;
	}

	/* Pass 1: count candidate data rows to size the compact pool exactly. */
	char line[512];
	size_t cap = 0u;
	while (fgets(line, sizeof(line), fp)) {
		StripLineEnding(line);
		if (line[0] == '\0' || line[0] == '#' || strncmp(line, "species_id\t", 11) == 0) {
			continue;
		}
		cap++;
	}
	if (cap == 0u) {
		fclose(fp);
		return true;
	}

	uint16_t* idxMap = calloc(POKE_AI_MAX_SPECIES_CAP, sizeof(*idxMap));
	struct PoketopiaAiBalanceSpeciesOverride* pool = calloc(cap, sizeof(*pool));
	if (!idxMap || !pool) {
		free(idxMap);
		free(pool);
		fclose(fp);
		return false;
	}

	/* Pass 2: parse exact gen_balance.py schema (13 tab-separated columns). */
	rewind(fp);
	uint16_t count = 0u;
	bool warnedUnresolved = false;
	while (fgets(line, sizeof(line), fp) && count < cap) {
		StripLineEnding(line);
		if (line[0] == '\0' || line[0] == '#' || strncmp(line, "species_id\t", 11) == 0) {
			continue;
		}
		char* cols[13];
		if (SplitTsvFields(line, cols, 13u) != 13u) {
			continue;
		}
		long sid = -1;
		if (!ParseDecimalInt(cols[0], &sid) || sid <= 0 || sid >= (long) POKE_AI_MAX_SPECIES_CAP) {
			continue;
		}
		if (!db->species[sid].valid) {
			continue;
		}

		struct PoketopiaAiBalanceSpeciesOverride* ov = &pool[count];
		ov->valid = 1u;
		for (int st = 0; st < 6; ++st) {
			long v = 0;
			if (ParseDecimalInt(cols[2 + st], &v) && v > 0 && v <= 255) {
				ov->baseStats[st] = (uint8_t) v;
			}
		}
		ov->type1 = ParseTypeSymbol(cols[8]);
		ov->type2 = ParseTypeSymbol(cols[9]);
		for (int a = 0; a < 3; ++a) {
			bool unresolved = false;
			ov->abilities[a] = ParseAbilitySymbol(cols[10 + a], syms, symCount, &unresolved);
			if (unresolved && !warnedUnresolved) {
				fprintf(stderr, "poketopia_ai_select: unresolved ability symbol '%s' (is abilities_symbols.tsv present?)\n", cols[10 + a]);
				warnedUnresolved = true;
			}
		}

		const struct PoketopiaAiSpeciesMeta* baseSp = &db->species[sid];
		BuildBalanceSpeciesMetaView(db, baseSp, ov, true, false, &ov->statsOnlyMeta);
		BuildBalanceSpeciesMetaView(db, baseSp, ov, false, true, &ov->abilitiesOnlyMeta);
		BuildBalanceSpeciesMetaView(db, baseSp, ov, true, true, &ov->fullBalanceMeta);

		/* Store 1-based pool index so zero indicates no override. */
		count++;
		idxMap[sid] = count;
	}
	fclose(fp);

	if (count == 0u) {
		free(idxMap);
		free(pool);
		return true;
	}
	db->balanceSpeciesIdx = idxMap;
	db->balanceSpeciesPool = pool;
	db->balanceSpeciesCount = count;
	/* Sparse tables populated cleanly. */
	return true;
}

/*
 * Loads an optional move override TSV (champions_moves.tsv or balance_moves.tsv)
 * into sparse outIdx/outPool arrays, optionally layering on top of a prior sparse table.
 * Missing files return true with count 0 so vanilla bundles keep working seamlessly.
 *
 * Args:
 *   db: Database already populated with base moves[].
 *   path: Path to move override TSV emitted by gen_balance.py --out-tsv-dir.
 *   baseIdx/basePool/baseCount: Optional prior sparse override layer (e.g. Champions)
 *     used as the starting move metadata before applying this TSV's flagged fields.
 *   outIdx/outPool/outCount: Destination sparse table outputs owned by db.
 * Returns:
 *   true on clean load or absent file; false only on heap allocation failure.
 */
static bool LoadMoveOverrideTable(
	const struct PoketopiaAiDatabase* db,
	const char* path,
	const uint16_t* baseIdx,
	const struct PoketopiaAiMoveMeta* basePool,
	uint16_t baseCount,
	uint16_t** outIdx,
	struct PoketopiaAiMoveMeta** outPool,
	uint16_t* outCount) {
	FILE* fp = fopen(path, "r");
	if (!fp) {
		return true;
	}

	/* Pass 1: count candidate data rows for exact pool allocation. */
	char line[256];
	size_t cap = 0u;
	while (fgets(line, sizeof(line), fp)) {
		StripLineEnding(line);
		if (line[0] == '\0' || line[0] == '#' || strncmp(line, "move_id\t", 8) == 0) {
			continue;
		}
		cap++;
	}
	if (cap == 0u) {
		fclose(fp);
		return true;
	}

	uint16_t* idxMap = calloc(POKE_AI_MAX_MOVES_CAP, sizeof(*idxMap));
	struct PoketopiaAiMoveMeta* pool = calloc(cap, sizeof(*pool));
	if (!idxMap || !pool) {
		free(idxMap);
		free(pool);
		fclose(fp);
		return false;
	}

	/* Pass 2: parse exact gen_balance.py schema (8 tab-separated columns; decimal flags). */
	rewind(fp);
	uint16_t count = 0u;
	while (fgets(line, sizeof(line), fp) && count < cap) {
		StripLineEnding(line);
		if (line[0] == '\0' || line[0] == '#' || strncmp(line, "move_id\t", 8) == 0) {
			continue;
		}
		char* cols[8];
		if (SplitTsvFields(line, cols, 8u) != 8u) {
			continue;
		}
		long mid = -1;
		long power = 0;
		long acc = 0;
		long prio = 0;
		long flagsRaw = 0;
		if (!ParseDecimalInt(cols[0], &mid) || mid <= 0 || mid >= (long) POKE_AI_MAX_MOVES_CAP) {
			continue;
		}
		if (!db->moves[mid].valid) {
			continue;
		}
		if (!ParseDecimalInt(cols[2], &power) || !ParseDecimalInt(cols[3], &acc)
			|| !ParseDecimalInt(cols[6], &prio) || !ParseDecimalInt(cols[7], &flagsRaw)) {
			continue;
		}

		uint32_t flags = (uint32_t) flagsRaw;
		struct PoketopiaAiMoveMeta mv = db->moves[mid];
		if (baseIdx && basePool && baseIdx[mid] != 0u && baseIdx[mid] <= baseCount) {
			mv = basePool[baseIdx[mid] - 1u];
		}
		if (flags & BALANCE_MOVE_FLAG_POWER) {
			mv.power = (uint8_t) ClampI32((int32_t) power, 0, 255);
		}
		if (flags & BALANCE_MOVE_FLAG_ACCURACY) {
			mv.accuracy = (uint8_t) ClampI32((int32_t) acc, 0, 100);
		}
		if (flags & BALANCE_MOVE_FLAG_TYPE) {
			uint8_t parsedType = ParseTypeSymbol(cols[5]);
			if (parsedType != T_NONE) {
				mv.type = parsedType;
			}
		}
		if (flags & BALANCE_MOVE_FLAG_PRIORITY) {
			mv.priority = (int8_t) ClampI32((int32_t) prio, -7, 7);
		}

		/* Keep PRIORITY_ATK and SPREAD_ATK flags coherent with overridden priority/power. */
		if (mv.category != POKE_AI_CAT_STATUS && mv.power > 0u && mv.priority >= 1
			&& !(mv.flags & POKE_AI_MFLAG_FAKE_OUT)) {
			mv.flags |= POKE_AI_MFLAG_PRIORITY_ATK;
		} else {
			mv.flags &= ~POKE_AI_MFLAG_PRIORITY_ATK;
		}
		if (flags & BALANCE_MOVE_FLAG_POWER) {
			if (mv.category != POKE_AI_CAT_STATUS && mv.power >= 55u
				&& (mv.targetKind == POKE_AI_MTARGET_ALL_FOES || mv.targetKind == POKE_AI_MTARGET_FOES_AND_ALLY)) {
				mv.flags |= POKE_AI_MFLAG_SPREAD_ATK;
			} else {
				mv.flags &= ~POKE_AI_MFLAG_SPREAD_ATK;
			}
		}

		pool[count] = mv;
		/* Store 1-based pool index so zero indicates no override. */
		count++;
		idxMap[mid] = count;
	}
	fclose(fp);

	if (count == 0u) {
		free(idxMap);
		free(pool);
		return true;
	}
	*outIdx = idxMap;
	*outPool = pool;
	*outCount = count;
	/* Sparse move table populated cleanly. */
	return true;
}

/*
 * Loads optional passive_abilities.tsv into dense db->passiveAbilities[] indexed by species ID.
 * Missing files return true with db->passiveAbilities left NULL so older asset bundles fall back cleanly.
 *
 * Args:
 *   db: Target database struct; owns allocated db->passiveAbilities upon success.
 *   path: Path to passive_abilities.tsv emitted by gen_passive.py.
 * Returns:
 *   true on clean load or absent/empty file; false only on heap allocation failure.
 * Preconditions:
 *   db != NULL && path != NULL.
 * Postconditions:
 *   On success with >= 1 valid row, db->passiveAbilities[species] holds the passive ability ID
 *   (or 0 for ABILITY_NONE); otherwise db->passiveAbilities remains NULL.
 * Edge cases:
 *   Skips header row ("species_id\t..."), blank/comment lines, and out-of-range species or ability IDs.
 */
static bool LoadPassiveAbilities(struct PoketopiaAiDatabase* db, const char* path) {
	FILE* fp = fopen(path, "r");
	/* Absent optional file is valid: keep passiveAbilities == NULL for graceful fallback. */
	if (!fp) {
		return true;
	}

	uint16_t* table = calloc(POKE_AI_MAX_SPECIES_CAP, sizeof(*table));
	/* Return false strictly on heap allocation failure. */
	if (!table) {
		fclose(fp);
		return false;
	}

	/* Parse gen_passive.py schema: species_id, species_symbol, passive_ability_id, symbol, tier, source. */
	char line[256];
	uint32_t count = 0u;
	while (fgets(line, sizeof(line), fp)) {
		StripLineEnding(line);
		if (line[0] == '\0' || line[0] == '#' || strncmp(line, "species_id\t", 11) == 0) {
			continue;
		}
		char* cols[6];
		if (SplitTsvFields(line, cols, 6u) < 3u) {
			continue;
		}
		long sid = -1;
		long abId = -1;
		if (!ParseDecimalInt(cols[0], &sid) || !ParseDecimalInt(cols[2], &abId)) {
			continue;
		}
		if (sid <= 0 || sid >= (long) POKE_AI_MAX_SPECIES_CAP
			|| abId <= 0 || abId >= (long) POKE_AI_MAX_ABILITIES_CAP) {
			continue;
		}
		table[sid] = (uint16_t) abId;
		count++;
	}
	fclose(fp);

	/* Release table when file contained no valid species rows so fallback stays fast. */
	if (count == 0u) {
		free(table);
		return true;
	}
	db->passiveAbilities = table;
	return true;
}

bool PoketopiaAiDbInit(struct PoketopiaAiDatabase* db, const char* assetsDir, bool loadOverrides) {
	/* Guard: require valid destination and assets directory path. */
	if (!db || !assetsDir || !assetsDir[0]) {
		return false;
	}
	memset(db, 0, sizeof(*db));
	PoketopiaAiSetDefaultWeights(&db->weights);

	/* Allocate dense lookup tables on host heap (roughly ~240 KB total). */
	db->moves = calloc(POKE_AI_MAX_MOVES_CAP, sizeof(*db->moves));
	db->abilities = calloc(POKE_AI_MAX_ABILITIES_CAP, sizeof(*db->abilities));
	db->items = calloc(POKE_AI_MAX_ITEMS_CAP, sizeof(*db->items));
	db->species = calloc(POKE_AI_MAX_SPECIES_CAP, sizeof(*db->species));
	db->gmax = calloc(POKE_AI_MAX_SPECIES_CAP, sizeof(*db->gmax));
	if (!db->moves || !db->abilities || !db->items || !db->species || !db->gmax) {
		PoketopiaAiDbDeinit(db);
		return false;
	}

	char path[512];
	snprintf(path, sizeof(path), "%s/moves_ai_meta.tsv", assetsDir);
	bool movesOk = LoadMovesMeta(db, path);
	snprintf(path, sizeof(path), "%s/abilities_ai_meta.tsv", assetsDir);
	LoadAbilitiesMeta(db, path);
	snprintf(path, sizeof(path), "%s/items_ai_meta.tsv", assetsDir);
	LoadItemsMeta(db, path);
	snprintf(path, sizeof(path), "%s/species_battle_meta.tsv", assetsDir);
	bool speciesOk = LoadSpeciesMeta(db, path);

	if (!movesOk || !speciesOk) {
		PoketopiaAiDbDeinit(db);
		return false;
	}

	/* Load structural form/G-Max metadata even when competitive overrides are disabled. */
	snprintf(path, sizeof(path), "%s/forms_gimmick_meta.tsv", assetsDir);
	LoadFormsGimmickMeta(db, path);

	if (loadOverrides) {
		snprintf(path, sizeof(path), "%s/meta_overrides.tsv", assetsDir);
		LoadMetaOverrides(db, path);
	}
	snprintf(path, sizeof(path), "%s/weights_config.tsv", assetsDir);
	LoadWeightsConfig(db, path);

	/* Load optional balance overlays AFTER meta_overrides.tsv so precomputed views retain meta* fields. */
	struct AbilitySymbolEntry* abSyms = NULL;
	snprintf(path, sizeof(path), "%s/abilities_symbols.tsv", assetsDir);
	size_t abSymCount = LoadAbilitySymbols(path, &abSyms);

	snprintf(path, sizeof(path), "%s/balance_species.tsv", assetsDir);
	bool balSpOk = LoadBalanceSpeciesOverrides(db, path, abSyms, abSymCount);
	free(abSyms);

	snprintf(path, sizeof(path), "%s/champions_moves.tsv", assetsDir);
	bool chMvOk = LoadMoveOverrideTable(
		db, path, NULL, NULL, 0u,
		&db->championsMoveIdx, &db->championsMovePool, &db->championsMoveCount);
	snprintf(path, sizeof(path), "%s/balance_moves.tsv", assetsDir);
	bool balMvOk = LoadMoveOverrideTable(
		db, path, NULL, NULL, 0u,
		&db->balanceMoveIdx, &db->balanceMovePool, &db->balanceMoveCount);
	bool combMvOk = true;
	if (chMvOk && balMvOk && db->championsMoveIdx && db->balanceMoveIdx) {
		combMvOk = LoadMoveOverrideTable(
			db, path, db->championsMoveIdx, db->championsMovePool, db->championsMoveCount,
			&db->combinedMoveIdx, &db->combinedMovePool, &db->combinedMoveCount);
	}
	snprintf(path, sizeof(path), "%s/passive_abilities.tsv", assetsDir);
	bool pasOk = LoadPassiveAbilities(db, path);
	if (!balSpOk || !chMvOk || !balMvOk || !combMvOk || !pasOk) {
		PoketopiaAiDbDeinit(db);
		return false;
	}

	db->loaded = true;
	return true;
}

void PoketopiaAiDbDeinit(struct PoketopiaAiDatabase* db) {
	if (!db) {
		return;
	}
	free(db->moves);
	free(db->abilities);
	free(db->items);
	free(db->species);
	free(db->gmax);
	free(db->balanceSpeciesIdx);
	free(db->balanceSpeciesPool);
	free(db->championsMoveIdx);
	free(db->championsMovePool);
	free(db->balanceMoveIdx);
	free(db->balanceMovePool);
	free(db->combinedMoveIdx);
	free(db->combinedMovePool);
	free(db->passiveAbilities);
	memset(db, 0, sizeof(*db));
}

/* -------------------------------------------------------------------------
 * Internal working profiles for self (full data) and opponent (public data)
 * ------------------------------------------------------------------------- */

struct SelfMonProfile {
	bool valid;
	uint16_t species;
	uint8_t type1;
	uint8_t type2;
	uint8_t teraType;
	uint32_t immuneTypeMask;
	uint16_t stats[6]; /* HP, Atk, Def, SpA, SpD, Spe */
	uint16_t moves[POKE_AI_MAX_MOVES];
	uint64_t moveFlags;
	uint64_t normalAbilityFlags; /* Normal-only ability flags for Skill Swap / Entrainment preservation */
	uint64_t abilityFlags;       /* Combined normal | passive ability flags */
	uint32_t itemFlags;
	uint64_t speciesRoleFlags;
	uint8_t atkMoveCount;
	uint8_t physMoveCount;
	uint8_t specMoveCount;
	uint8_t deadDoublesMoveCount;
	bool isPassiveSupport;
	int32_t orphanPenalty;
	int32_t baseQuality;

	/* Optional pre-computed transformed profile (Mega / Primal / Ultra Burst) */
	uint8_t formKind;          /* 0=none, POKE_AI_FORM_MEGA_ITEM..ULTRA_BURST */
	uint16_t formTargetSpecies;
	uint8_t formType1;
	uint8_t formType2;
	uint32_t formImmuneTypeMask;
	uint16_t formStats[6];     /* HP unchanged; Atk..Spe += (targetBase - baseBase) * level / 50 */
	uint64_t formAbilityFlags;
	int32_t formBaseQuality;
	int32_t deltaMega;         /* Incremental gain for Mega / Primal */
	int32_t deltaDmax;         /* Incremental gain for Gigantamax / Dynamax */
	int32_t deltaZ;            /* Incremental gain for Z-Move / Ultra Burst */
	uint8_t gimmickFlags;      /* Copied from req->selfParty[i].gimmickFlags */
	uint8_t gmaxEffectClass;   /* From db->gmax[species] if G-Max factor + allowed */
};

struct OppMonProfile {
	bool valid;
	uint16_t species;
	uint8_t type1;
	uint8_t type2;
	bool typeHidden;
	uint32_t immuneTypeLikelyMask; /* Shared/high-confidence normal immunity bits OR public passive immunity */
	uint16_t passiveAbility;       /* Public species passive when POKE_AI_BALANCE_MASK_PASSIVE is set; else 0 */
	uint16_t estHp;
	uint16_t estAtk;
	uint16_t estDef;
	uint16_t estSpA;
	uint16_t estSpD;
	uint16_t estSpeFast;
	uint16_t estSpeMid;
	uint16_t estSpeSlow;
	uint64_t roleFlags;
	uint32_t itemAffFlags;
	uint8_t roleScores[POKE_AI_RS_COUNT];
	uint16_t projMoves[POKE_AI_MAX_MOVES];
	uint8_t projMoveCount;
	uint16_t primaryAbility;
	uint16_t secondaryAbility;
	uint8_t primaryAbWeightPct; /* 50..100 */
	uint64_t effAbilityFlags;   /* Weighted plausible ability flags for opponent mon */
	int32_t contextThreat;
	int32_t complementScore;
	int32_t baseQuality;

	/* Opponent gimmick comparative marginal utility and 4-axis Tera deduction */
	uint8_t megaFormKind;
	uint16_t megaTargetSpecies;
	int32_t deltaMega;
	uint8_t megaProbPct;       /* 0..85 across the 6 opponent mons */
	int32_t deltaDmax;
	uint8_t dmaxProbPct;       /* 0..85 across the 6 opponent mons */
	int32_t deltaZ;
	uint8_t zProbPct;          /* 0..85 across the 6 opponent mons */
	uint8_t predTera[2];       /* Top 2 theoretically deduced Tera types (0 if none/hidden) */
	int32_t predTeraScore[2];
};

struct FieldState {
	uint8_t activeWeather;
	uint8_t activeWeatherMask; /* Bitmask (1u << POKE_AI_WEATHER_*) brought by either side */
	bool weatherContested;
	uint8_t activeTerrain;
	bool terrainContested;
};

struct PairEdge {
	int32_t score;
	uint32_t comboMask;
	bool leadPreferred;
};

struct SelectionPlan {
	uint8_t indices[POKE_AI_MAX_PARTY];
	uint8_t count;
};

struct RosterContext {
	const struct PoketopiaAiDatabase* db;
	const struct PoketopiaAiSelectRequest* req;
	uint8_t pickCount;
	bool isDoubles;
	uint8_t effGimmickMask; /* Resolved POKE_AI_GIMMICK_* bitmask (0x3E when legacy 0x00) */
	uint8_t balanceModeMask; /* POKE_AI_BALANCE_MASK_* bitmask (0 = vanilla) */
	uint8_t oppPrimaryMegaIdx;
	uint8_t oppPrimaryDmaxIdx;
	uint8_t oppPrimaryTeraIdx;

	struct SelfMonProfile self[POKE_AI_MAX_PARTY];
	struct OppMonProfile opp[POKE_AI_MAX_PARTY];

	/* Directed synergy selfEdge[i][j] (sum of [i][j] and [j][i] represents unordered pair). */
	struct PairEdge selfEdge[POKE_AI_MAX_PARTY][POKE_AI_MAX_PARTY];
	struct PairEdge oppEdge[POKE_AI_MAX_PARTY][POKE_AI_MAX_PARTY];

	uint32_t detectedSelfComboMask;
	uint32_t detectedOppComboMask;

	struct PoketopiaAiOppPlanSummary oppPlans[POKE_AI_MAX_OPP_TOP_K];
	uint8_t oppPlanCount;
};

static inline bool AllowMega(const struct RosterContext* ctx) {
	return (ctx->effGimmickMask & POKE_AI_GIMMICK_MEGA) != 0u;
}

static inline bool AllowUltra(const struct RosterContext* ctx) {
	return (ctx->effGimmickMask & POKE_AI_GIMMICK_ULTRA_BURST) != 0u;
}

static inline bool AllowZ(const struct RosterContext* ctx) {
	return (ctx->effGimmickMask & POKE_AI_GIMMICK_Z_MOVE) != 0u;
}

static inline bool AllowDmax(const struct RosterContext* ctx) {
	return (ctx->effGimmickMask & POKE_AI_GIMMICK_DYNAMAX) != 0u;
}

static inline bool AllowTera(const struct RosterContext* ctx) {
	return (ctx->effGimmickMask & POKE_AI_GIMMICK_TERA) != 0u;
}

/*
 * Returns effective item flags for a self mon after stripping fallback Mega/Z
 * multiplier flags when real transformed stats are active or the gimmick is banned.
 */
static inline uint32_t SelfEffectiveItemFlags(const struct RosterContext* ctx, const struct SelfMonProfile* sm) {
	uint32_t flags = sm->itemFlags;
	if (!AllowMega(ctx) || sm->formKind == POKE_AI_FORM_MEGA_ITEM || sm->formKind == POKE_AI_FORM_PRIMAL) {
		flags &= ~POKE_AI_IFLAG_MEGA_STONE;
	}
	if (!AllowZ(ctx) || sm->formKind == POKE_AI_FORM_ULTRA_BURST) {
		flags &= ~POKE_AI_IFLAG_Z_CRYSTAL;
	}
	return flags;
}

/*
 * Computes base intrinsic combat quality on consistent stat/ability/BST scaling
 * for both base and transformed (Mega/Primal/Ultra Burst) self profiles.
 *
 * Args:
 *   stats: Runtime or transformed Lv50 stats [HP, Atk, Def, SpA, SpD, Spe].
 *   abFlags: Combined active POKE_AI_AFLAG_* bitmask (normal | passive).
 *   itemFlags: Effective held-item POKE_AI_IFLAG_* bitmask.
 *   bst: Species base stat total.
 *   applyFallbackBstBonus: True only when legacy Mega/Z BST fallback applies without forms_gimmick_meta.
 *   dualOffBoost: True when both normal and passive abilities grant POKE_AI_AFLAG_OFFENSIVE_BOOST.
 *   dualDefTrait: True when both normal and passive abilities grant POKE_AI_AFLAG_DEFENSIVE_TRAIT.
 * Returns:
 *   Integer combat quality score; identical to vanilla when dualOffBoost and dualDefTrait are false.
 * Preconditions:
 *   stats != NULL.
 * Postconditions:
 *   Does not mutate any state.
 */
static int32_t ComputeSelfBaseQuality(
	const uint16_t stats[6],
	uint64_t abFlags,
	uint32_t itemFlags,
	int32_t bst,
	bool applyFallbackBstBonus,
	bool dualOffBoost,
	bool dualDefTrait) {
	int32_t offMax = (stats[1] > stats[3]) ? (int32_t) stats[1] : (int32_t) stats[3];
	int32_t effOff = offMax;
	if (abFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST) {
		effOff = (effOff * 122) / 100;
	}
	/* Apply capped second offensive multiplier when both normal and passive boost offense. */
	if (dualOffBoost) {
		effOff = (effOff * 114) / 100;
	}
	if (itemFlags & (POKE_AI_IFLAG_CHOICE_BAND | POKE_AI_IFLAG_CHOICE_SPECS)) {
		effOff = (effOff * 125) / 100;
	} else if (itemFlags & POKE_AI_IFLAG_LIFE_ORB) {
		effOff = (effOff * 118) / 100;
	} else if (itemFlags & (POKE_AI_IFLAG_BOOSTER_ENERGY | POKE_AI_IFLAG_POWER_HERB)) {
		effOff = (effOff * 115) / 100;
	}

	int32_t effBulk = ((int32_t) stats[0] * ((int32_t) stats[2] + (int32_t) stats[4])) / 500;
	if (abFlags & POKE_AI_AFLAG_DEFENSIVE_TRAIT) {
		effBulk = (effBulk * 118) / 100;
	}
	/* Apply capped second bulk multiplier when both normal and passive confer defensive traits. */
	if (dualDefTrait) {
		effBulk = (effBulk * 112) / 100;
	}
	if (itemFlags & (POKE_AI_IFLAG_ASSAULT_VEST | POKE_AI_IFLAG_EVIOLITE)) {
		effBulk = (effBulk * 120) / 100;
	}

	int32_t effSpe = (itemFlags & POKE_AI_IFLAG_CHOICE_SCARF)
		? (((int32_t) stats[5] * 135) / 100)
		: (int32_t) stats[5];

	int32_t effBst = bst;
	if (applyFallbackBstBonus && (itemFlags & (POKE_AI_IFLAG_MEGA_STONE | POKE_AI_IFLAG_Z_CRYSTAL))) {
		effBst += 95;
	}
	int32_t bstTier = (effBst > 520) ? (((effBst - 520) * 55) / 100) : 0;
	return (effOff / 3) + (effBulk / 4) + (effSpe / 4) + bstTier;
}

/*
 * Returns species metadata for the active balanceModeMask in O(1) without mutating db.
 *
 * Args:
 *   db: Loaded AI database.
 *   balanceModeMask: POKE_AI_BALANCE_MASK_* bitmask (0 returns vanilla metadata).
 *   species: Numeric species ID.
 * Returns:
 *   Pointer to valid metadata view, or NULL when species is 0, out of range, or invalid.
 * Preconditions:
 *   db != NULL && db->species != NULL.
 * Postconditions:
 *   Returned pointer remains valid until PoketopiaAiDbDeinit(db).
 * Edge cases:
 *   When balance TSVs were absent at init, falls back to vanilla db->species[species].
 */
const struct PoketopiaAiSpeciesMeta* PoketopiaAiGetSpeciesMetaForMask(
	const struct PoketopiaAiDatabase* db,
	uint8_t balanceModeMask,
	uint16_t species) {
	/* Guard: NULL database/backing array, invalid, or missing species returns NULL. */
	if (!db || !db->species || species == 0 || species >= POKE_AI_MAX_SPECIES_CAP || !db->species[species].valid) {
		return NULL;
	}
	uint8_t effMask = balanceModeMask & (POKE_AI_BALANCE_MASK_STATS_TYPES | POKE_AI_BALANCE_MASK_ABILITIES);
	if (effMask == 0u || !db->balanceSpeciesIdx || !db->balanceSpeciesPool) {
		return &db->species[species];
	}
	uint16_t slot = db->balanceSpeciesIdx[species];
	if (slot == 0u || slot > db->balanceSpeciesCount) {
		return &db->species[species];
	}
	const struct PoketopiaAiBalanceSpeciesOverride* ov = &db->balanceSpeciesPool[slot - 1u];
	/* Select precomputed overlay matching STATS_TYPES and/or ABILITIES bits. */
	if (effMask == (POKE_AI_BALANCE_MASK_STATS_TYPES | POKE_AI_BALANCE_MASK_ABILITIES)) {
		return &ov->fullBalanceMeta;
	}
	if (effMask & POKE_AI_BALANCE_MASK_STATS_TYPES) {
		return &ov->statsOnlyMeta;
	}
	/* Only ABILITIES bit is active. */
	return &ov->abilitiesOnlyMeta;
}

/*
 * Returns move metadata for the active balanceModeMask in O(1) without mutating db.
 *
 * Args:
 *   db: Loaded AI database.
 *   balanceModeMask: POKE_AI_BALANCE_MASK_* bitmask (POKE_AI_BALANCE_MASK_MOVES selects override).
 *   move: Numeric move ID.
 * Returns:
 *   Pointer to valid move metadata, or NULL when move is 0, out of range, or invalid.
 * Preconditions:
 *   db != NULL && db->moves != NULL.
 * Postconditions:
 *   Returned pointer remains valid until PoketopiaAiDbDeinit(db).
 * Edge cases:
 *   When balance_moves.tsv was absent or MOVES bit is clear, returns vanilla db->moves[move].
 */
const struct PoketopiaAiMoveMeta* PoketopiaAiGetMoveMetaForMask(
	const struct PoketopiaAiDatabase* db,
	uint8_t balanceModeMask,
	uint16_t move) {
	/* Guard: NULL database/backing array, invalid, or missing move returns NULL. */
	if (!db || !db->moves || move == 0 || move >= POKE_AI_MAX_MOVES_CAP || !db->moves[move].valid) {
		return NULL;
	}
	bool useCh = (balanceModeMask & POKE_AI_BALANCE_MASK_CHAMPIONS) != 0u;
	bool useBal = (balanceModeMask & POKE_AI_BALANCE_MASK_MOVES) != 0u;
	if (useCh && useBal && db->combinedMoveIdx && db->combinedMovePool) {
		uint16_t slot = db->combinedMoveIdx[move];
		if (slot != 0u && slot <= db->combinedMoveCount) {
			return &db->combinedMovePool[slot - 1u];
		}
	}
	if (useBal && db->balanceMoveIdx && db->balanceMovePool) {
		uint16_t slot = db->balanceMoveIdx[move];
		if (slot != 0u && slot <= db->balanceMoveCount) {
			return &db->balanceMovePool[slot - 1u];
		}
	}
	if (useCh && db->championsMoveIdx && db->championsMovePool) {
		uint16_t slot = db->championsMoveIdx[move];
		if (slot != 0u && slot <= db->championsMoveCount) {
			return &db->championsMovePool[slot - 1u];
		}
	}
	/* Fall back to exact vanilla move metadata. */
	return &db->moves[move];
}

static const struct PoketopiaAiAbilityMeta* GetAbilityMeta(const struct PoketopiaAiDatabase* db, uint16_t ability) {
	if (ability == 0 || ability >= POKE_AI_MAX_ABILITIES_CAP || !db->abilities[ability].valid) {
		return NULL;
	}
	return &db->abilities[ability];
}

/*
 * Returns the active passive ability ID for species under balanceModeMask in O(1),
 * applying runtime duplicate suppression against normalAbility.
 *
 * Args:
 *   db: Loaded AI database (read-only).
 *   balanceModeMask: POKE_AI_BALANCE_MASK_* bitmask (bit 5 POKE_AI_BALANCE_MASK_PASSIVE enables lookup).
 *   species: Numeric species ID.
 *   normalAbility: Runtime normal ability ID (pass 0u when evaluating opponent species-level passive).
 * Returns:
 *   Active passive ability ID (> 0), or 0u when passive mode is disabled, table is absent,
 *   species is out of range, species has no passive, or passive equals normalAbility.
 * Preconditions:
 *   db != NULL.
 * Postconditions:
 *   Does not mutate db.
 */
uint16_t PoketopiaAiGetPassiveForMask(
	const struct PoketopiaAiDatabase* db,
	uint8_t balanceModeMask,
	uint16_t species,
	uint16_t normalAbility) {
	/* Guard: NULL db, bit 5 off, missing passive table, or invalid species ID disables passive evaluation. */
	if (!db
		|| !(balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE)
		|| !db->passiveAbilities
		|| species == 0u
		|| species >= POKE_AI_MAX_SPECIES_CAP) {
		return 0u;
	}
	uint16_t pas = db->passiveAbilities[species];
	/* Runtime duplicate suppression: identical normal and passive abilities do not stack. */
	if (pas == 0u || pas == normalAbility) {
		return 0u;
	}
	return pas;
}

static uint32_t GetItemFlags(const struct PoketopiaAiDatabase* db, uint16_t item) {
	if (item == 0 || item >= POKE_AI_MAX_ITEMS_CAP || !db->items[item].valid) {
		return 0u;
	}
	return db->items[item].flags;
}

static int32_t LookupPairOverrideBonus(const struct PoketopiaAiDatabase* db, uint16_t sA, uint16_t sB) {
	for (uint16_t i = 0; i < db->pairOverrideCount; ++i) {
		const struct PoketopiaAiPairOverride* po = &db->pairOverrides[i];
		if ((po->speciesA == sA && po->speciesB == sB) || (po->speciesA == sB && po->speciesB == sA)) {
			return po->bonus;
		}
	}
	return 0;
}

/*
 * Computes an approximate Lv50 damage percentage (0..160) from a concrete move
 * against a defender profile, accounting for STAB, type chart, immunity,
 * item/ability scaling, and active weather/terrain field multipliers.
 *
 * Precondition:
 *   When defTypeHidden is true, defType1/defType2 are treated as unknown and
 *   type-dependent weather defense bonuses (Ice in Snow, Rock in Sand) are suppressed.
 */
static int32_t CalcDamagePctField(
	uint8_t moveType,
	uint8_t moveCat,
	uint8_t movePower,
	uint64_t moveFlags,
	uint8_t atkType1,
	uint8_t atkType2,
	uint32_t atkImmuneTypeMask,
	uint16_t atkStat,
	uint64_t atkAbFlags,
	uint32_t atkItemFlags,
	uint8_t defType1,
	uint8_t defType2,
	bool defTypeHidden,
	uint32_t defImmuneTypeMask,
	uint16_t defHp,
	uint16_t defStat,
	uint64_t defAbFlags,
	uint32_t defItemFlags,
	const struct FieldState* field) {
	/* Guard: status/none moves or zero-power/zero-stat entries deal no direct damage. */
	if (moveCat == POKE_AI_CAT_NONE || moveCat == POKE_AI_CAT_STATUS || movePower == 0 || defHp == 0 || defStat == 0) {
		return 0;
	}
	if (HasImmuneType(defImmuneTypeMask, moveType)) {
		return 0;
	}

	uint8_t effX4 = PoketopiaAiTypeEffX4(moveType, defType1, defType2);
	if (effX4 == 0) {
		return 0;
	}

	uint32_t effAtk = atkStat;
	uint32_t effDef = defStat;

	/* Apply common battle stat modifiers conservatively. */
	if (atkAbFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST) {
		effAtk = (effAtk * 125u) / 100u;
	}
	if (moveCat == POKE_AI_CAT_PHYSICAL && (atkItemFlags & POKE_AI_IFLAG_CHOICE_BAND)) {
		effAtk = (effAtk * 150u) / 100u;
	} else if (moveCat == POKE_AI_CAT_SPECIAL && (atkItemFlags & POKE_AI_IFLAG_CHOICE_SPECS)) {
		effAtk = (effAtk * 150u) / 100u;
	} else if (atkItemFlags & POKE_AI_IFLAG_LIFE_ORB) {
		effAtk = (effAtk * 130u) / 100u;
	} else if (atkItemFlags & POKE_AI_IFLAG_BOOSTER_ENERGY) {
		effAtk = (effAtk * 120u) / 100u;
	} else if (atkItemFlags & (POKE_AI_IFLAG_MEGA_STONE | POKE_AI_IFLAG_Z_CRYSTAL)) {
		effAtk = (effAtk * 118u) / 100u;
	}

	if (moveCat == POKE_AI_CAT_SPECIAL && (defItemFlags & POKE_AI_IFLAG_ASSAULT_VEST)) {
		effDef = (effDef * 150u) / 100u;
	}
	if (defItemFlags & POKE_AI_IFLAG_EVIOLITE) {
		effDef = (effDef * 150u) / 100u;
	}
	if (defItemFlags & POKE_AI_IFLAG_MEGA_STONE) {
		effDef = (effDef * 112u) / 100u;
	}
	if (defAbFlags & POKE_AI_AFLAG_DEFENSIVE_TRAIT) {
		effDef = (effDef * 118u) / 100u;
	}

	/* Defensive weather stat boosts (never applied to hidden-type defenders to prevent leakage). */
	if (field && !defTypeHidden) {
		if ((field->activeWeatherMask & (1u << POKE_AI_WEATHER_SNOW))
			&& moveCat == POKE_AI_CAT_PHYSICAL
			&& (defType1 == T_ICE || defType2 == T_ICE)) {
			effDef = (effDef * 150u) / 100u;
		}
		if ((field->activeWeatherMask & (1u << POKE_AI_WEATHER_SAND))
			&& moveCat == POKE_AI_CAT_SPECIAL
			&& (defType1 == T_ROCK || defType2 == T_ROCK)) {
			effDef = (effDef * 150u) / 100u;
		}
	}

	/* Standard Lv50 base damage formula: (((22 * power * A / D) / 50) + 2). */
	uint32_t dmg = ((22u * (uint32_t) movePower * effAtk) / (effDef > 0u ? effDef : 1u)) / 50u + 2u;
	if (moveType != T_NONE && (moveType == atkType1 || moveType == atkType2)) {
		dmg = (dmg * 3u) / 2u;
	}
	dmg = (dmg * (uint32_t) effX4) / 4u;

	/* Weather and terrain attack scaling (contested weather halves the multiplier delta). */
	if (field) {
		if (field->activeWeather == POKE_AI_WEATHER_SUN) {
			if (moveType == T_FIRE) {
				dmg = (dmg * (field->weatherContested ? 120u : 140u)) / 100u;
			} else if (moveType == T_WATER) {
				dmg = (dmg * (field->weatherContested ? 80u : 60u)) / 100u;
			}
		} else if (field->activeWeather == POKE_AI_WEATHER_RAIN) {
			if (moveType == T_WATER) {
				dmg = (dmg * (field->weatherContested ? 120u : 140u)) / 100u;
			} else if (moveType == T_FIRE) {
				dmg = (dmg * (field->weatherContested ? 80u : 60u)) / 100u;
			}
		}

		bool atkGrounded = (atkType1 != T_FLYING && atkType2 != T_FLYING
			&& !HasImmuneType(atkImmuneTypeMask, T_GROUND)
			&& !(atkItemFlags & POKE_AI_IFLAG_AIR_BALLOON));
		if (field->activeTerrain == POKE_AI_TERRAIN_ELECTRIC && atkGrounded && moveType == T_ELECTRIC) {
			dmg = (dmg * (field->terrainContested ? 112u : 125u)) / 100u;
		} else if (field->activeTerrain == POKE_AI_TERRAIN_PSYCHIC && atkGrounded && moveType == T_PSYCHIC) {
			dmg = (dmg * (field->terrainContested ? 112u : 125u)) / 100u;
		} else if (field->activeTerrain == POKE_AI_TERRAIN_GRASSY) {
			if (atkGrounded && moveType == T_GRASS) {
				dmg = (dmg * (field->terrainContested ? 112u : 125u)) / 100u;
			}
			if (moveType == T_GROUND && (moveFlags & POKE_AI_MFLAG_HITS_ALLY)) {
				dmg = (dmg * 65u) / 100u;
			}
		}
	}

	int32_t pct = (int32_t) ((dmg * 100u) / (uint32_t) defHp);
	return ClampI32(pct, 0, 160);
}

/*
 * Computes best expected damage percentage from AI mon s against opponent mon o,
 * handling transformed Mega/Primal/Ultra self stats, optional opponent Tera override,
 * and Body Press (Defense-based) / Foul Play (target Attack-based) scaling.
 */
static int32_t BestSelfAttackPct(
	const struct RosterContext* ctx,
	uint8_t sIdx,
	bool useSelfForm,
	uint8_t oIdx,
	uint8_t defTeraOverride,
	const struct FieldState* field) {
	const struct SelfMonProfile* s = &ctx->self[sIdx];
	const struct OppMonProfile* o = &ctx->opp[oIdx];
	uint8_t sT1 = useSelfForm ? s->formType1 : s->type1;
	uint8_t sT2 = useSelfForm ? s->formType2 : s->type2;
	uint32_t sImmMask = useSelfForm ? s->formImmuneTypeMask : s->immuneTypeMask;
	uint64_t sAb = useSelfForm ? s->formAbilityFlags : s->abilityFlags;
	const uint16_t* sStats = useSelfForm ? s->formStats : s->stats;
	uint32_t sItem = SelfEffectiveItemFlags(ctx, s);

	uint8_t dT1 = (defTeraOverride != T_NONE) ? defTeraOverride : o->type1;
	uint8_t dT2 = (defTeraOverride != T_NONE) ? defTeraOverride : o->type2;
	bool dHidden = (defTeraOverride != T_NONE) ? false : o->typeHidden;

	int32_t best = 0;
	for (uint8_t m = 0; m < POKE_AI_MAX_MOVES; ++m) {
		const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(ctx->db, ctx->balanceModeMask, s->moves[m]);
		if (!mm || mm->category == POKE_AI_CAT_NONE || mm->category == POKE_AI_CAT_STATUS) {
			continue;
		}
		uint8_t power = mm->power;
		/* Treat variable-power signature attacks (e.g. Low Kick, Gyro Ball, Stored Power) as moderate base power. */
		if (power == 0) {
			power = (mm->flags & POKE_AI_MFLAG_STORED_POWER) ? 40u : 70u;
		}
		if (mm->flags & POKE_AI_MFLAG_MULTI_HIT) {
			power = (uint8_t) ClampI32((int32_t) power * 3, 40, 130);
		}
		if (mm->flags & POKE_AI_MFLAG_ALWAYS_CRIT) {
			power = (uint8_t) ClampI32(((int32_t) power * 3) / 2, 40, 150);
		}
		if (ctx->isDoubles && (mm->flags & POKE_AI_MFLAG_SPREAD_ATK)) {
			/* Spread attacks hit both foes (0.75x x 2 = 1.50x total output); reward dual pressure conservatively. */
			power = (uint8_t) ClampI32(((int32_t) power * 95) / 100, 40, 155);
		}

		uint16_t atkStat = (mm->category == POKE_AI_CAT_PHYSICAL) ? sStats[1] : sStats[3];
		if (mm->flags & POKE_AI_MFLAG_BODY_PRESS) {
			atkStat = sStats[2];
			if (sAb & POKE_AI_AFLAG_DEFENSIVE_TRAIT) {
				atkStat = (uint16_t) (((uint32_t) atkStat * 125u) / 100u);
			}
		} else if (mm->flags & POKE_AI_MFLAG_FOUL_PLAY) {
			atkStat = o->estAtk;
		}
		uint16_t defStat = (mm->category == POKE_AI_CAT_PHYSICAL) ? o->estDef : o->estSpD;
		int32_t pct = CalcDamagePctField(
			mm->type, mm->category, power, mm->flags,
			sT1, sT2, sImmMask, atkStat, sAb, sItem,
			dT1, dT2, dHidden, o->immuneTypeLikelyMask, o->estHp, defStat,
			o->effAbilityFlags, (o->itemAffFlags & POKE_AI_IFLAG_EVIOLITE), field);
		if (pct > best) {
			best = pct;
		}
	}
	return best;
}

/*
 * Computes expected offensive pressure from opponent mon o against AI mon s
 * using ONLY public species info, contextual ability priors, and optional representative moves.
 */
static int32_t BestOppPublicAttackPct(
	const struct RosterContext* ctx,
	uint8_t oIdx,
	uint8_t sIdx,
	bool useSelfForm,
	const struct FieldState* field) {
	const struct OppMonProfile* o = &ctx->opp[oIdx];
	const struct SelfMonProfile* s = &ctx->self[sIdx];
	uint8_t sT1 = useSelfForm ? s->formType1 : s->type1;
	uint8_t sT2 = useSelfForm ? s->formType2 : s->type2;
	uint32_t sImmMask = useSelfForm ? s->formImmuneTypeMask : s->immuneTypeMask;
	uint64_t sAb = useSelfForm ? s->formAbilityFlags : s->abilityFlags;
	const uint16_t* sStats = useSelfForm ? s->formStats : s->stats;
	uint32_t sItem = SelfEffectiveItemFlags(ctx, s);
	int32_t best = 0;

	/* First evaluate representative moves if provided by meta_overrides.tsv. */
	for (uint8_t m = 0; m < o->projMoveCount; ++m) {
		const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(ctx->db, ctx->balanceModeMask, o->projMoves[m]);
		if (!mm || mm->category == POKE_AI_CAT_NONE || mm->category == POKE_AI_CAT_STATUS) {
			continue;
		}
		uint8_t power = mm->power > 0 ? mm->power : 75u;
		if (mm->flags & POKE_AI_MFLAG_MULTI_HIT) {
			power = (uint8_t) ClampI32((int32_t) power * 3, 45, 130);
		}
		if (mm->flags & POKE_AI_MFLAG_ALWAYS_CRIT) {
			power = (uint8_t) ClampI32(((int32_t) power * 3) / 2, 45, 150);
		}
		uint16_t atkStat = (mm->category == POKE_AI_CAT_PHYSICAL) ? o->estAtk : o->estSpA;
		if (mm->flags & POKE_AI_MFLAG_BODY_PRESS) {
			atkStat = o->estDef;
			if (o->effAbilityFlags & POKE_AI_AFLAG_DEFENSIVE_TRAIT) {
				atkStat = (uint16_t) (((uint32_t) atkStat * 125u) / 100u);
			}
		} else if (mm->flags & POKE_AI_MFLAG_FOUL_PLAY) {
			atkStat = sStats[1];
		}
		uint16_t defStat = (mm->category == POKE_AI_CAT_PHYSICAL) ? sStats[2] : sStats[4];
		int32_t pct = CalcDamagePctField(
			mm->type, mm->category, power, mm->flags,
			o->type1, o->type2, o->immuneTypeLikelyMask, atkStat, o->effAbilityFlags, 0u,
			sT1, sT2, false, sImmMask, sStats[0], defStat,
			sAb, sItem, field);
		if (pct > best) {
			best = pct;
		}
	}

	/* Always also evaluate generic STAB attacks from public types (covers 100% of minors). */
	uint8_t stabCat = (o->estAtk >= o->estSpA) ? POKE_AI_CAT_PHYSICAL : POKE_AI_CAT_SPECIAL;
	uint16_t atkStat = (stabCat == POKE_AI_CAT_PHYSICAL) ? o->estAtk : o->estSpA;
	uint16_t defStat = (stabCat == POKE_AI_CAT_PHYSICAL) ? sStats[2] : sStats[4];

	if (!o->typeHidden) {
		uint8_t types[2] = { o->type1, o->type2 };
		for (int t = 0; t < 2; ++t) {
			if (types[t] == T_NONE || (t == 1 && types[1] == types[0])) {
				continue;
			}
			int32_t pct = CalcDamagePctField(
				types[t], stabCat, 85u, 0ULL,
				o->type1, o->type2, o->immuneTypeLikelyMask, atkStat, o->effAbilityFlags, 0u,
				sT1, sT2, false, sImmMask, sStats[0], defStat,
				sAb, sItem, field);
			if (pct > best) {
				best = pct;
			}
		}
	} else {
		/* Hidden-type mon (e.g. Arceus): neutral STAB estimate so AI neither ignores nor cheats. */
		int32_t pct = CalcDamagePctField(
			T_NONE, stabCat, 90u, 0ULL,
			T_NONE, T_NONE, 0u, atkStat, o->effAbilityFlags, 0u,
			sT1, sT2, false, 0u, sStats[0], defStat,
			sAb, sItem, field);
		pct = (pct * 135) / 100;
		if (pct > best) {
			best = pct;
		}
	}
	return best;
}

/* -------------------------------------------------------------------------
 * Stage 1: Analyze AI's own 6-mon roster & detect exact 6x6 combo synergy
 * ------------------------------------------------------------------------- */

static void AnalyzeSelfParty(struct RosterContext* ctx) {
	const struct PoketopiaAiSelectRequest* req = ctx->req;
	const struct PoketopiaAiDatabase* db = ctx->db;

	for (uint8_t i = 0; i < req->selfCount && i < POKE_AI_MAX_PARTY; ++i) {
		const struct PoketopiaAiMonFull* src = &req->selfParty[i];
		struct SelfMonProfile* dst = &ctx->self[i];
		if (src->species == 0) {
			continue;
		}
		const struct PoketopiaAiSpeciesMeta* sp = PoketopiaAiGetSpeciesMetaForMask(db, ctx->balanceModeMask, src->species);
		dst->valid = true;
		dst->species = src->species;
		dst->teraType = src->teraType;
		dst->type1 = (src->type1 != T_NONE) ? src->type1 : (sp ? sp->type1 : T_NORMAL);
		dst->type2 = (src->type2 != T_NONE) ? src->type2 : (sp ? sp->type2 : dst->type1);
		dst->speciesRoleFlags = sp ? sp->roleFlags : 0ULL;

		/* Fill stats from runtime truth, falling back to Lv50 estimate if zero. */
		for (int st = 0; st < 6; ++st) {
			if (src->stats[st] > 0) {
				dst->stats[st] = src->stats[st];
			} else if (sp) {
				dst->stats[st] = (st == 0)
					? EstimateLv50Hp(sp->baseStats[0], 16u)
					: EstimateLv50Stat(sp->baseStats[st], 16u, 100);
			} else {
				dst->stats[st] = 100u;
			}
		}

		const struct PoketopiaAiAbilityMeta* am = GetAbilityMeta(db, src->ability);
		if (am) {
			dst->normalAbilityFlags = am->flags;
			dst->abilityFlags = am->flags;
			dst->immuneTypeMask |= TypeMaskBit(am->immuneType);
		}
		/* Merge species passive ability when POKE_AI_BALANCE_MASK_PASSIVE (bit 5) is active and slot is eligible. */
		bool selfPasEligible = ((req->selfPassiveEligibleMask & POKE_AI_PASSIVE_MASK_EXPLICIT) == 0u)
			|| ((req->selfPassiveEligibleMask & (1u << i)) != 0u);
		uint16_t pasAb = selfPasEligible
			? PoketopiaAiGetPassiveForMask(db, ctx->balanceModeMask, src->species, src->ability)
			: 0u;
		const struct PoketopiaAiAbilityMeta* pam = GetAbilityMeta(db, pasAb);
		if (pam) {
			dst->abilityFlags |= pam->flags;
			dst->immuneTypeMask |= TypeMaskBit(pam->immuneType);
		}
		bool dualOffBoost = (am && (am->flags & POKE_AI_AFLAG_OFFENSIVE_BOOST))
			&& (pam && (pam->flags & POKE_AI_AFLAG_OFFENSIVE_BOOST));
		bool dualDefTrait = (am && (am->flags & POKE_AI_AFLAG_DEFENSIVE_TRAIT))
			&& (pam && (pam->flags & POKE_AI_AFLAG_DEFENSIVE_TRAIT));

		dst->itemFlags = GetItemFlags(db, src->item);
		if (dst->itemFlags & POKE_AI_IFLAG_AIR_BALLOON) {
			dst->immuneTypeMask |= TypeMaskBit(T_GROUND);
		}

		for (uint8_t m = 0; m < POKE_AI_MAX_MOVES; ++m) {
			dst->moves[m] = src->moves[m];
			const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(db, ctx->balanceModeMask, src->moves[m]);
			if (!mm) {
				continue;
			}
			dst->moveFlags |= mm->flags;
			if (mm->category != POKE_AI_CAT_NONE && mm->category != POKE_AI_CAT_STATUS) {
				dst->atkMoveCount++;
				if (mm->category == POKE_AI_CAT_PHYSICAL) dst->physMoveCount++;
				else dst->specMoveCount++;
			}
			if (mm->flags & (POKE_AI_MFLAG_REDIRECT | POKE_AI_MFLAG_WIDE_GUARD | POKE_AI_MFLAG_QUICK_GUARD | POKE_AI_MFLAG_ALLY_BOOST)) {
				dst->deadDoublesMoveCount++;
			}
		}

		/* Pre-resolve matching transformed form (Mega / Primal / Ultra Burst) before scoring
		 * so baseQuality avoids double-counting the fallback +95 Mega BST bonus. */
		dst->gimmickFlags = src->gimmickFlags;
		bool hasFlyingAtk = false;
		for (uint8_t m = 0; m < POKE_AI_MAX_MOVES; ++m) {
			const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(db, ctx->balanceModeMask, dst->moves[m]);
			if (mm && mm->category != POKE_AI_CAT_NONE && mm->category != POKE_AI_CAT_STATUS && mm->type == T_FLYING) {
				hasFlyingAtk = true;
			}
		}

		const struct PoketopiaAiFormMeta* matchedForm = NULL;
		const struct PoketopiaAiSpeciesMeta* targetSp = NULL;
		if (sp) {
			for (uint16_t f = 0; f < db->formCount; ++f) {
				const struct PoketopiaAiFormMeta* fm = &db->forms[f];
				if (fm->baseSpecies != src->species) {
					continue;
				}
				bool match = false;
				if ((fm->kind == POKE_AI_FORM_MEGA_ITEM || fm->kind == POKE_AI_FORM_PRIMAL)
					&& AllowMega(ctx) && src->item == fm->triggerId) {
					match = true;
				} else if (fm->kind == POKE_AI_FORM_MEGA_MOVE && AllowMega(ctx)) {
					for (uint8_t m = 0; m < POKE_AI_MAX_MOVES; ++m) {
						if (src->moves[m] == fm->triggerId) {
							match = true;
							break;
						}
					}
				} else if (fm->kind == POKE_AI_FORM_ULTRA_BURST
					&& AllowUltra(ctx) && src->item == fm->triggerId) {
					match = true;
				}
				if (match) {
					const struct PoketopiaAiSpeciesMeta* candSp = PoketopiaAiGetSpeciesMetaForMask(db, ctx->balanceModeMask, fm->targetSpecies);
					if (candSp) {
						matchedForm = fm;
						targetSp = candSp;
						break;
					}
				}
			}
		}

		int32_t bst = 0;
		if (sp) {
			for (int st = 0; st < 6; ++st) {
				bst += (int32_t) sp->baseStats[st];
			}
		}
		uint32_t effBaseItemFlags = dst->itemFlags;
		if (!AllowMega(ctx) || (matchedForm && (matchedForm->kind == POKE_AI_FORM_MEGA_ITEM || matchedForm->kind == POKE_AI_FORM_PRIMAL))) {
			effBaseItemFlags &= ~POKE_AI_IFLAG_MEGA_STONE;
		}
		if (!AllowZ(ctx) || (matchedForm && matchedForm->kind == POKE_AI_FORM_ULTRA_BURST)) {
			effBaseItemFlags &= ~POKE_AI_IFLAG_Z_CRYSTAL;
		}
		bool useFallbackBst = !matchedForm
			&& (effBaseItemFlags & POKE_AI_IFLAG_MEGA_STONE)
			&& db->formCount == 0u;
		dst->baseQuality = ComputeSelfBaseQuality(
			dst->stats, dst->abilityFlags, effBaseItemFlags, bst, useFallbackBst,
			dualOffBoost, dualDefTrait);

		/* Mark low-offense / single-attack utility supports to guard against passive support stacking. */
		int32_t offMax = (dst->stats[1] > dst->stats[3]) ? (int32_t) dst->stats[1] : (int32_t) dst->stats[3];
		bool hasPowerItem = (effBaseItemFlags & (
			POKE_AI_IFLAG_CHOICE_BAND | POKE_AI_IFLAG_CHOICE_SPECS | POKE_AI_IFLAG_LIFE_ORB
			| POKE_AI_IFLAG_Z_CRYSTAL | POKE_AI_IFLAG_POWER_HERB)) != 0u
			|| (matchedForm != NULL);
		bool hasOffBoost = (dst->abilityFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST) != 0u;
		dst->isPassiveSupport = (dst->atkMoveCount <= 1u)
			|| (dst->atkMoveCount <= 2u && offMax < 145 && !hasPowerItem && !hasOffBoost);

		/* Populate pre-computed transformed profile and incremental Mega/Primal/Ultra delta. */
		if (matchedForm && targetSp && sp) {
			uint8_t level = (src->level > 0u) ? src->level : 50u;
			dst->formKind = matchedForm->kind;
			dst->formTargetSpecies = matchedForm->targetSpecies;
			dst->formType1 = targetSp->type1;
			dst->formType2 = targetSp->type2;
			dst->formStats[0] = dst->stats[0]; /* HP never changes on Mega/Primal/Ultra. */
			int32_t targetBst = 0;
			for (int st = 0; st < 6; ++st) {
				targetBst += (int32_t) targetSp->baseStats[st];
				if (st >= 1) {
					int32_t d = ((int32_t) targetSp->baseStats[st] - (int32_t) sp->baseStats[st]) * (int32_t) level / 50;
					dst->formStats[st] = (uint16_t) ClampI32((int32_t) dst->stats[st] + d, 1, 999);
				}
			}
			const struct PoketopiaAiAbilityMeta* tam = GetAbilityMeta(db, targetSp->abilities[0]);
			uint16_t formPasAb = PoketopiaAiGetPassiveForMask(
				db, ctx->balanceModeMask, matchedForm->targetSpecies, targetSp->abilities[0]);
			const struct PoketopiaAiAbilityMeta* fpam = GetAbilityMeta(db, formPasAb);
			dst->formAbilityFlags = (tam ? tam->flags : 0ULL) | (fpam ? fpam->flags : 0ULL);
			dst->formImmuneTypeMask = (tam ? TypeMaskBit(tam->immuneType) : 0u)
				| (fpam ? TypeMaskBit(fpam->immuneType) : 0u);
			if (matchedForm->kind == POKE_AI_FORM_MEGA_MOVE && (dst->itemFlags & POKE_AI_IFLAG_AIR_BALLOON)) {
				dst->formImmuneTypeMask |= TypeMaskBit(T_GROUND);
			}
			bool formDualOff = (tam && (tam->flags & POKE_AI_AFLAG_OFFENSIVE_BOOST))
				&& (fpam && (fpam->flags & POKE_AI_AFLAG_OFFENSIVE_BOOST));
			bool formDualDef = (tam && (tam->flags & POKE_AI_AFLAG_DEFENSIVE_TRAIT))
				&& (fpam && (fpam->flags & POKE_AI_AFLAG_DEFENSIVE_TRAIT));
			dst->formBaseQuality = ComputeSelfBaseQuality(
				dst->formStats, dst->formAbilityFlags, effBaseItemFlags, targetBst, false,
				formDualOff, formDualDef);

			int32_t dm = dst->formBaseQuality - dst->baseQuality;
			if (dm < 0) dm = 0;
			if ((dst->formAbilityFlags & POKE_AI_AFLAG_SHADOW_TRAP) && !(dst->abilityFlags & POKE_AI_AFLAG_SHADOW_TRAP)) {
				dm += 45;
			}
			if ((dst->formAbilityFlags & (POKE_AI_AFLAG_SUN_SETTER | POKE_AI_AFLAG_RAIN_SETTER))
				&& !(dst->abilityFlags & (POKE_AI_AFLAG_SUN_SETTER | POKE_AI_AFLAG_RAIN_SETTER))) {
				dm += 30;
			}
			if ((dst->formAbilityFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST) && !(dst->abilityFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST)) {
				dm += 25;
			}
			if (matchedForm->kind == POKE_AI_FORM_PRIMAL) {
				dm += 35;
			}
			if (matchedForm->kind == POKE_AI_FORM_ULTRA_BURST) {
				dst->deltaZ = (dm > 0) ? dm : 1;
			} else {
				dst->deltaMega = dm;
			}
		} else if (AllowZ(ctx) && (dst->itemFlags & POKE_AI_IFLAG_Z_CRYSTAL)) {
			dst->deltaZ = dst->isPassiveSupport ? 12 : 35;
		}

		/* Compute self Gigantamax / Dynamax incremental gain (1 Dynamax per battle). */
		if (AllowDmax(ctx)) {
			const struct PoketopiaAiGmaxMeta* gm = (src->species < POKE_AI_MAX_SPECIES_CAP && db->gmax)
				? &db->gmax[src->species] : NULL;
			/* Match CanDynamax(): require both G-Max factor and CAN_DYNAMAX, and exclude Mega/Z holders. */
			if (gm && gm->valid
				&& (src->gimmickFlags & POKE_AI_SELF_GFLAG_GIGANTAMAX)
				&& (src->gimmickFlags & POKE_AI_SELF_GFLAG_CAN_DYNAMAX)
				&& dst->formKind == 0
				&& !(dst->itemFlags & POKE_AI_IFLAG_Z_CRYSTAL)) {
				dst->gmaxEffectClass = gm->effectClass;
				switch (gm->effectClass) {
				case POKE_AI_GMAX_AURORA_VEIL:
					dst->deltaDmax = 85
						+ ((dst->itemFlags & POKE_AI_IFLAG_LIGHT_CLAY) ? 25 : 0)
						+ (ctx->isDoubles ? 15 : 0);
					break;
				case POKE_AI_GMAX_RESIDUAL_DOT:
					dst->deltaDmax = 55;
					break;
				case POKE_AI_GMAX_PIERCE_PROTECT:
					dst->deltaDmax = ctx->isDoubles ? 42 : 25;
					break;
				case POKE_AI_GMAX_TEAM_HEAL_BUFF:
					dst->deltaDmax = 32;
					break;
				case POKE_AI_GMAX_TRAP_STATUS:
					dst->deltaDmax = dst->isPassiveSupport ? 10 : 22;
					break;
				case POKE_AI_GMAX_HAZARD_FIELD:
					dst->deltaDmax = 18;
					break;
				default:
					dst->deltaDmax = 15;
					break;
				}
			} else if ((src->gimmickFlags & POKE_AI_SELF_GFLAG_CAN_DYNAMAX)
				&& !dst->isPassiveSupport && dst->formKind == 0
				&& !(dst->itemFlags & POKE_AI_IFLAG_Z_CRYSTAL)) {
				int32_t d = (offMax >= 140 || (dst->itemFlags & POKE_AI_IFLAG_WEAKNESS_POLICY)) ? 18 : 8;
				if (dst->itemFlags & POKE_AI_IFLAG_WEAKNESS_POLICY) d += 25;
				if (hasFlyingAtk) d += 14;
				dst->deltaDmax = d;
			}
		}

		/* Compute orphan dependency for combo-reliant pieces. */
		if (dst->abilityFlags & POKE_AI_AFLAG_COMMANDER) {
			dst->orphanPenalty = 135;
		} else if (dst->abilityFlags & POKE_AI_AFLAG_NEGATIVE_ABILITY) {
			dst->orphanPenalty = 85;
		} else if (dst->atkMoveCount <= 1 && (dst->moveFlags & (POKE_AI_MFLAG_SIMPLE_BEAM | POKE_AI_MFLAG_ABILITY_SWAP | POKE_AI_MFLAG_BEAT_UP | POKE_AI_MFLAG_REDIRECT | POKE_AI_MFLAG_ALLY_BOOST))) {
			dst->orphanPenalty = 65;
		} else if (dst->stats[5] <= 75 && !(dst->moveFlags & (POKE_AI_MFLAG_PRIORITY_ATK | POKE_AI_MFLAG_TRICK_ROOM | POKE_AI_MFLAG_FAKE_OUT))) {
			/* Slow sweeper only penalizes if a Trick Room setter exists on the roster. */
			dst->orphanPenalty = 35;
		}
	}

	/* Build exact 6x6 self combo edges across all 16 structural categories. */
	for (uint8_t i = 0; i < req->selfCount && i < POKE_AI_MAX_PARTY; ++i) {
		const struct SelfMonProfile* a = &ctx->self[i];
		if (!a->valid) continue;
		for (uint8_t j = 0; j < req->selfCount && j < POKE_AI_MAX_PARTY; ++j) {
			const struct SelfMonProfile* b = &ctx->self[j];
			if (i == j || !b->valid) continue;

			struct PairEdge* e = &ctx->selfEdge[i][j];
			bool aFaster = (a->stats[5] >= b->stats[5]);

			if (ctx->isDoubles) {
				/* 1. Beat Up + Justified/Stamina/Rattled/Rage Fist (Whimsicott+Terrakion, Maushold+Annihilape, minors). */
				if ((a->moveFlags & POKE_AI_MFLAG_BEAT_UP)
					&& ((b->abilityFlags & POKE_AI_AFLAG_JUSTIFIED_LIKE) || (b->moveFlags & POKE_AI_MFLAG_RAGE_FIST))) {
					e->score += aFaster ? 100 : 50;
					e->comboMask |= POKE_AI_COMBO_BEAT_UP;
					e->leadPreferred = true;
				}

				/* 2. Guaranteed Crit + Anger Point. */
				if ((a->moveFlags & POKE_AI_MFLAG_ALWAYS_CRIT) && (b->abilityFlags & POKE_AI_AFLAG_ANGER_POINT)) {
					e->score += aFaster ? 95 : 50;
					e->comboMask |= POKE_AI_COMBO_CRIT_ANGER;
					e->leadPreferred = true;
				}

				/* 3. Self Weakness Policy / Steam Engine activation (exact move type vs ally weakness). */
				if ((b->itemFlags & POKE_AI_IFLAG_WEAKNESS_POLICY) || (b->abilityFlags & POKE_AI_AFLAG_STEAM_ENGINE)) {
					int32_t bestWp = 0;
					for (uint8_t m = 0; m < POKE_AI_MAX_MOVES; ++m) {
						const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(db, ctx->balanceModeMask, a->moves[m]);
						if (!mm || mm->category == POKE_AI_CAT_NONE || mm->category == POKE_AI_CAT_STATUS || (mm->flags & POKE_AI_MFLAG_FAKE_OUT)) {
							continue;
						}
						if (mm->targetKind != POKE_AI_MTARGET_SINGLE_FOE && mm->targetKind != POKE_AI_MTARGET_FOES_AND_ALLY) {
							continue;
						}
						uint8_t eff = PoketopiaAiTypeEffX4(mm->type, b->type1, b->type2);
						bool steamHit = (b->abilityFlags & POKE_AI_AFLAG_STEAM_ENGINE) && (mm->type == T_WATER || mm->type == T_FIRE);
						bool wpHit = (b->itemFlags & POKE_AI_IFLAG_WEAKNESS_POLICY) && eff >= 8u;
						if (steamHit || wpHit) {
							bool lowChip = (mm->power > 0 && mm->power <= 65) || (mm->flags & POKE_AI_MFLAG_LOW_POW_WP_TRIGGER);
							if (lowChip || steamHit) {
								int32_t pts = 65;
								if (aFaster || mm->priority >= 1) pts += 30;
								if (mm->power <= 50) pts += 15;
								if (steamHit && wpHit) pts += 25; /* Coalossal Steam Engine + WP */
								if (pts > bestWp) bestWp = pts;
							}
						}
					}
					if (bestWp > 0) {
						e->score += bestWp;
						e->comboMask |= POKE_AI_COMBO_SELF_WP;
						e->leadPreferred = true;
					}
				}

				/* 4a. Simple Beam + Setup / Stored Power sweeper. */
				if ((a->moveFlags & POKE_AI_MFLAG_SIMPLE_BEAM)
					&& (b->moveFlags & (POKE_AI_MFLAG_SETUP_ATK | POKE_AI_MFLAG_SETUP_SPA | POKE_AI_MFLAG_SETUP_BULK))) {
					int32_t pts = 85;
					if (b->moveFlags & POKE_AI_MFLAG_STORED_POWER) pts += 30;
					if (aFaster) pts += 15;
					e->score += pts;
					e->comboMask |= POKE_AI_COMBO_SIMPLE_BEAM;
					e->leadPreferred = true;
				}

				/* 4b. Ability Swap (normal-only) / Neutralizing Gas (normal + passive) vs Negative Ability or High-Value donor. */
				bool gasSuppressesNeg = ((a->abilityFlags & POKE_AI_AFLAG_NEUTRALIZING_GAS) != 0ULL)
					&& ((b->abilityFlags & POKE_AI_AFLAG_NEGATIVE_ABILITY) != 0ULL);
				bool swapSuppressesNeg = ((a->moveFlags & POKE_AI_MFLAG_ABILITY_SWAP) != 0ULL)
					&& ((b->normalAbilityFlags & POKE_AI_AFLAG_NEGATIVE_ABILITY) != 0ULL);
				if (gasSuppressesNeg || swapSuppressesNeg) {
					e->score += 105;
					e->comboMask |= POKE_AI_COMBO_ABILITY_SWAP;
					e->leadPreferred = true;
				} else if ((a->moveFlags & POKE_AI_MFLAG_ABILITY_SWAP)
					&& ((a->normalAbilityFlags & POKE_AI_AFLAG_HIGH_VALUE_SWAP)
						|| (b->normalAbilityFlags & POKE_AI_AFLAG_HIGH_VALUE_SWAP))) {
					e->score += 70;
					e->comboMask |= POKE_AI_COMBO_ABILITY_SWAP;
					e->leadPreferred = true;
				}

				/* 5. Commander Duo (Dondozo + Tatsugiri): lead together for immediate Turn-1 activation. */
				if ((a->speciesRoleFlags & POKE_AI_RFLAG_DONDOZO) && (b->abilityFlags & POKE_AI_AFLAG_COMMANDER)) {
					e->score += 135;
					e->comboMask |= POKE_AI_COMBO_COMMANDER;
					e->leadPreferred = true;
				}

				/* 10. Redirection (Follow Me / Rage Powder) + Trick Room or Setup. */
				if ((a->moveFlags & POKE_AI_MFLAG_REDIRECT)
					&& (b->moveFlags & (POKE_AI_MFLAG_TRICK_ROOM | POKE_AI_MFLAG_SETUP_ATK | POKE_AI_MFLAG_SETUP_SPA | POKE_AI_MFLAG_SETUP_BULK))) {
					e->score += 48;
					e->comboMask |= POKE_AI_COMBO_REDIRECT_SETUP;
					e->leadPreferred = true;
				}

				/* 11. Fake Out + Speed Control / Setup. */
				if ((a->moveFlags & POKE_AI_MFLAG_FAKE_OUT)
					&& (b->moveFlags & (POKE_AI_MFLAG_TRICK_ROOM | POKE_AI_MFLAG_TAILWIND | POKE_AI_MFLAG_SETUP_ATK | POKE_AI_MFLAG_SETUP_SPA))) {
					e->score += 24;
					e->comboMask |= POKE_AI_COMBO_FAKE_OUT_SETUP;
					e->leadPreferred = true;
				}

				/* 13. Perish Song + Shadow Tag / Trap (true alternate win condition, works for minors too). */
				if ((a->moveFlags & POKE_AI_MFLAG_PERISH_SONG)
					&& ((b->abilityFlags & POKE_AI_AFLAG_SHADOW_TRAP) || (b->moveFlags & POKE_AI_MFLAG_TRAP))) {
					int32_t ptPts = (b->abilityFlags & POKE_AI_AFLAG_SHADOW_TRAP) ? 145 : 105;
					if (a->moveFlags & POKE_AI_MFLAG_PROTECT) ptPts += 15;
					if (b->moveFlags & POKE_AI_MFLAG_PROTECT) ptPts += 15;
					e->score += ptPts;
					e->comboMask |= POKE_AI_COMBO_PERISH_TRAP;
					e->leadPreferred = true;
				}

				/* 14. Ally-hitting Spread Move (EQ/Surf/Discharge) + Telepathy / Type Immunity (or anti-synergy). */
				if (a->moveFlags & POKE_AI_MFLAG_HITS_ALLY) {
					for (uint8_t m = 0; m < POKE_AI_MAX_MOVES; ++m) {
						const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(db, ctx->balanceModeMask, a->moves[m]);
						if (!mm || !(mm->flags & POKE_AI_MFLAG_HITS_ALLY) || mm->power < 55u) {
							continue;
						}
						uint8_t eff = PoketopiaAiTypeEffX4(mm->type, b->type1, b->type2);
						bool immune = (b->abilityFlags & POKE_AI_AFLAG_TELEPATHY)
							|| HasImmuneType(b->immuneTypeMask, mm->type)
							|| eff == 0u;
						if (immune) {
							e->score += 26;
							e->comboMask |= POKE_AI_COMBO_SPREAD_IMMUNE;
							break;
						}
					}
				}

				/* 16. Ally Boost (Coaching / Decorate / Helping Hand / After You) + strong sweeper. */
				if ((a->moveFlags & POKE_AI_MFLAG_ALLY_BOOST) && !b->isPassiveSupport && b->baseQuality >= 110) {
					e->score += 14;
					e->comboMask |= POKE_AI_COMBO_ALLY_BOOST;
					e->leadPreferred = true;
				}
			}

			/* --- Singles & Doubles shared structural combos --- */

			/* 6. Trick Room setter + slow high-offense sweeper. */
			if ((a->moveFlags & POKE_AI_MFLAG_TRICK_ROOM) && b->stats[5] <= 75u
				&& (b->stats[1] >= 125u || b->stats[3] >= 125u)) {
				int32_t trPts = ctx->isDoubles ? 68 : 24;
				if (b->stats[5] <= 55u) trPts += ctx->isDoubles ? 16 : 8;
				e->score += trPts;
				e->comboMask |= POKE_AI_COMBO_TRICK_ROOM;
				if (ctx->isDoubles) e->leadPreferred = true;
			}

			/* 7. Tailwind setter + mid-to-fast attacker (minimal value in 3v3 Singles). */
			if ((a->moveFlags & POKE_AI_MFLAG_TAILWIND) && b->stats[5] >= 80u
				&& !b->isPassiveSupport && (b->stats[1] >= 125u || b->stats[3] >= 125u)) {
				int32_t twPts = ctx->isDoubles ? 54 : 10;
				if (ctx->isDoubles && (a->abilityFlags & (POKE_AI_AFLAG_PRANKSTER | POKE_AI_AFLAG_GALE_WINGS))) twPts += 16;
				e->score += twPts;
				e->comboMask |= POKE_AI_COMBO_TAILWIND;
				if (ctx->isDoubles) e->leadPreferred = true;
			}

			/* 8. Weather 4x (Sun, Rain, Sand, Snow) setter + abuser or matching STAB/move. */
			bool sunPair = ((a->abilityFlags & POKE_AI_AFLAG_SUN_SETTER) || ((a->abilityFlags & POKE_AI_AFLAG_PRANKSTER) && (a->moveFlags & POKE_AI_MFLAG_WEATHER_SUN)))
				&& ((b->abilityFlags & POKE_AI_AFLAG_SUN_ABUSER) || b->type1 == T_FIRE || b->type2 == T_FIRE);
			bool rainPair = ((a->abilityFlags & POKE_AI_AFLAG_RAIN_SETTER) || ((a->abilityFlags & POKE_AI_AFLAG_PRANKSTER) && (a->moveFlags & POKE_AI_MFLAG_WEATHER_RAIN)))
				&& ((b->abilityFlags & POKE_AI_AFLAG_RAIN_ABUSER) || b->type1 == T_WATER || b->type2 == T_WATER);
			bool sandPair = (a->abilityFlags & POKE_AI_AFLAG_SAND_SETTER)
				&& ((b->abilityFlags & POKE_AI_AFLAG_SAND_ABUSER) || b->type1 == T_ROCK || b->type2 == T_ROCK);
			bool snowPair = (a->abilityFlags & POKE_AI_AFLAG_SNOW_SETTER)
				&& ((b->abilityFlags & POKE_AI_AFLAG_SNOW_ABUSER) || b->type1 == T_ICE || b->type2 == T_ICE);
			if (sunPair || rainPair || sandPair || snowPair) {
				bool abilityAbuser = (sunPair && (b->abilityFlags & POKE_AI_AFLAG_SUN_ABUSER))
					|| (rainPair && (b->abilityFlags & POKE_AI_AFLAG_RAIN_ABUSER))
					|| (sandPair && (b->abilityFlags & POKE_AI_AFLAG_SAND_ABUSER))
					|| (snowPair && (b->abilityFlags & POKE_AI_AFLAG_SNOW_ABUSER));
				bool autoWeather = (a->abilityFlags & (
					POKE_AI_AFLAG_SUN_SETTER | POKE_AI_AFLAG_RAIN_SETTER
					| POKE_AI_AFLAG_SAND_SETTER | POKE_AI_AFLAG_SNOW_SETTER)) != 0ULL;
				int32_t wPts;
				if (ctx->isDoubles) {
					wPts = abilityAbuser ? 74 : ((snowPair || rainPair) ? 34 : 22);
				} else {
					wPts = abilityAbuser ? 42 : 14;
				}
				e->score += wPts;
				e->comboMask |= POKE_AI_COMBO_WEATHER;
				if (ctx->isDoubles && (abilityAbuser || snowPair || (autoWeather && !b->isPassiveSupport))) {
					e->leadPreferred = true;
				}
			}

			/* 9. Terrain 4x (Electric, Grassy, Psychic, Misty) setter + abuser. */
			bool eTerrPair = (a->abilityFlags & POKE_AI_AFLAG_ETERR_SETTER)
				&& ((b->abilityFlags & POKE_AI_AFLAG_ETERR_ABUSER) || b->type1 == T_ELECTRIC || b->type2 == T_ELECTRIC);
			bool gTerrPair = (a->abilityFlags & POKE_AI_AFLAG_GTERR_SETTER)
				&& ((b->abilityFlags & POKE_AI_AFLAG_GTERR_ABUSER) || b->type1 == T_GRASS || b->type2 == T_GRASS);
			bool pTerrPair = (a->abilityFlags & POKE_AI_AFLAG_PTERR_SETTER)
				&& ((b->moveFlags & POKE_AI_MFLAG_EXPANDING_FORCE) || b->type1 == T_PSYCHIC || b->type2 == T_PSYCHIC);
			if (eTerrPair || gTerrPair || pTerrPair) {
				int32_t tPts;
				if (ctx->isDoubles) {
					tPts = 46;
					if (pTerrPair && (b->moveFlags & POKE_AI_MFLAG_EXPANDING_FORCE)) tPts = 90;
					else if (eTerrPair && (b->abilityFlags & POKE_AI_AFLAG_ETERR_ABUSER)) tPts = 68;
				} else {
					tPts = (pTerrPair && (b->moveFlags & POKE_AI_MFLAG_EXPANDING_FORCE)) ? 24 : 18;
				}
				e->score += tPts;
				e->comboMask |= POKE_AI_COMBO_TERRAIN;
				if (ctx->isDoubles && tPts >= 65) e->leadPreferred = true;
			}

			/* 12. Screens (Aurora Veil / Dual Screens) + Setup sweeper or Light Clay high-value carry. */
			if (a->moveFlags & POKE_AI_MFLAG_SCREENS) {
				if (b->moveFlags & (POKE_AI_MFLAG_SETUP_ATK | POKE_AI_MFLAG_SETUP_SPA | POKE_AI_MFLAG_SETUP_BULK)) {
					int32_t scPts = (a->itemFlags & POKE_AI_IFLAG_LIGHT_CLAY) ? 52 : 40;
					e->score += ctx->isDoubles ? scPts : (scPts / 2);
					e->comboMask |= POKE_AI_COMBO_SCREENS_SETUP;
					if (ctx->isDoubles) e->leadPreferred = true;
				} else if (ctx->isDoubles && (a->itemFlags & POKE_AI_IFLAG_LIGHT_CLAY) && !b->isPassiveSupport && b->baseQuality >= 120) {
					e->score += 24;
					e->comboMask |= POKE_AI_COMBO_SCREENS_SETUP;
					e->leadPreferred = true;
				}
			}

			/* 15. Pivot + Defensive Switch-in covering pivot's weakness. */
			if ((a->moveFlags & POKE_AI_MFLAG_PIVOT) && (b->speciesRoleFlags & POKE_AI_RFLAG_WALL_BULKY)) {
				int32_t covered = 0;
				for (uint8_t atkT = 1; atkT < POKE_AI_NUM_TYPES; ++atkT) {
					if (atkT == T_MYSTERY || atkT == T_STELLAR) continue;
					if (PoketopiaAiTypeEffX4(atkT, a->type1, a->type2) >= 8u
						&& (PoketopiaAiTypeEffX4(atkT, b->type1, b->type2) <= 2u
							|| HasImmuneType(b->immuneTypeMask, atkT))) {
						covered++;
					}
				}
				if (covered >= 1) {
					int32_t pvPts = 10 + covered * 3;
					e->score += ctx->isDoubles ? pvPts : (pvPts / 2);
					e->comboMask |= POKE_AI_COMBO_PIVOT_CYCLE;
				}
			}

			/* Optional pair override refinement. */
			int32_t ov = LookupPairOverrideBonus(db, a->species, b->species);
			if (ov > 0 && ctx->isDoubles) {
				e->score += ov / 3;
				e->comboMask |= POKE_AI_COMBO_PAIR_OVERRIDE;
			}

			ctx->detectedSelfComboMask |= e->comboMask;
		}
	}

	/* Clear slow-sweeper orphan penalty if no TR setter exists, and grant Sun G-Max bonus if Sun exists. */
	bool rosterHasTR = false;
	bool rosterHasSun = false;
	for (uint8_t i = 0; i < req->selfCount && i < POKE_AI_MAX_PARTY; ++i) {
		if (!ctx->self[i].valid) continue;
		if (ctx->self[i].moveFlags & POKE_AI_MFLAG_TRICK_ROOM) {
			rosterHasTR = true;
		}
		if ((ctx->self[i].abilityFlags & POKE_AI_AFLAG_SUN_SETTER)
			|| (ctx->self[i].formKind != 0 && (ctx->self[i].formAbilityFlags & POKE_AI_AFLAG_SUN_SETTER))) {
			rosterHasSun = true;
		}
	}
	for (uint8_t i = 0; i < req->selfCount && i < POKE_AI_MAX_PARTY; ++i) {
		if (!ctx->self[i].valid) continue;
		if (!rosterHasTR && ctx->self[i].orphanPenalty == 35) {
			ctx->self[i].orphanPenalty = 0;
		}
		if (rosterHasSun
			&& ctx->self[i].gmaxEffectClass == POKE_AI_GMAX_RESIDUAL_DOT
			&& (ctx->self[i].abilityFlags & POKE_AI_AFLAG_SUN_ABUSER)) {
			ctx->self[i].deltaDmax += 25;
		}
	}
}

/*
 * Scores one legal ability candidate for an opponent public species using base
 * competitive utility, teammate weather/terrain context, and optional AB_PREF prior.
 * Precondition: db != NULL && sp != NULL && abId > 0.
 */
static int32_t ScoreOpponentAbilityCandidate(
	const struct PoketopiaAiDatabase* db,
	const struct PoketopiaAiSpeciesMeta* sp,
	uint16_t abId,
	bool oppHasSun,
	bool oppHasRain,
	bool oppHasSand,
	bool oppHasSnow,
	bool oppHasETerr) {
	const struct PoketopiaAiAbilityMeta* am = GetAbilityMeta(db, abId);
	uint64_t f = am ? am->flags : 0ULL;
	uint8_t maxOff = (sp->baseStats[1] >= sp->baseStats[3]) ? sp->baseStats[1] : sp->baseStats[3];
	int32_t score = 0;

	if (f & POKE_AI_AFLAG_INTIMIDATE) {
		score += 55;
	}
	if (f & POKE_AI_AFLAG_PRANKSTER) {
		score += 50 + ((int32_t) sp->roleScores[POKE_AI_RS_SUPPORT] * 40) / 100;
	}
	if (f & (POKE_AI_AFLAG_SUN_SETTER | POKE_AI_AFLAG_RAIN_SETTER | POKE_AI_AFLAG_SAND_SETTER
		| POKE_AI_AFLAG_SNOW_SETTER | POKE_AI_AFLAG_ETERR_SETTER | POKE_AI_AFLAG_GTERR_SETTER
		| POKE_AI_AFLAG_PTERR_SETTER)) {
		score += 55;
	}
	if (f & POKE_AI_AFLAG_SHADOW_TRAP) {
		score += 55;
	}
	/* Conditional weather-only offense (Sand Force / Solar Power) only scores when its weather is active. */
	bool condWeatherOff = (f & POKE_AI_AFLAG_OFFENSIVE_BOOST)
		&& (f & (POKE_AI_AFLAG_SAND_ABUSER | POKE_AI_AFLAG_SUN_ABUSER));
	if ((f & POKE_AI_AFLAG_OFFENSIVE_BOOST) && !condWeatherOff) {
		score += (maxOff >= 85u) ? 48 : 22;
	}
	if (f & POKE_AI_AFLAG_UNSEEN_FIST) {
		score += 48;
	}
	if (f & POKE_AI_AFLAG_DEFENSIVE_TRAIT) {
		score += 42;
	}
	if (f & POKE_AI_AFLAG_PRIORITY_BLOCK) {
		score += 42;
	}
	if (f & POKE_AI_AFLAG_TYPE_IMMUNE) {
		score += 30;
	}
	if (f & POKE_AI_AFLAG_REDIRECT_ABILITY) {
		score += 20;
	}
	if (f & (POKE_AI_AFLAG_ANTI_FLINCH | POKE_AI_AFLAG_ANTI_TAUNT
		| POKE_AI_AFLAG_CLEAR_BODY_LIKE | POKE_AI_AFLAG_DEFIANT_COMPETITIVE)) {
		score += 28;
	}
	if (f & POKE_AI_AFLAG_COMMANDER) {
		score += 50;
	}
	if (f & POKE_AI_AFLAG_NEUTRALIZING_GAS) {
		score += 40;
	}
	if (f & POKE_AI_AFLAG_NEGATIVE_ABILITY) {
		score -= 40;
	}

	/* Teammate context synergy: true WEATHER_SPEED doublers lead over conditional offense and passive traits. */
	if (oppHasSand && (f & POKE_AI_AFLAG_SAND_ABUSER)) {
		if (f & POKE_AI_AFLAG_WEATHER_SPEED) score += 68;
		else if (condWeatherOff) score += 38;
	}
	if (oppHasRain && (f & POKE_AI_AFLAG_RAIN_ABUSER)) {
		score += (f & POKE_AI_AFLAG_WEATHER_SPEED) ? 68 : 24;
	}
	if (oppHasSnow && (f & POKE_AI_AFLAG_SNOW_ABUSER)) {
		score += (f & POKE_AI_AFLAG_WEATHER_SPEED) ? 68 : 20;
	}
	if (oppHasSun && (f & POKE_AI_AFLAG_SUN_ABUSER)) {
		if (f & POKE_AI_AFLAG_WEATHER_SPEED) {
			score += (maxOff >= 95u) ? 68 : 18;
		} else if (condWeatherOff) {
			score += (maxOff >= 95u) ? 50 : 18;
		}
	}
	if (oppHasETerr && (f & POKE_AI_AFLAG_ETERR_ABUSER)) {
		score += (f & POKE_AI_AFLAG_WEATHER_SPEED) ? 68 : 48;
	}

	if (sp->metaPrefAbility == abId) {
		score += sp->metaPrefAbilityBonus;
	}
	return score;
}

/*
 * Infers primary/secondary plausible abilities and effective ability flags for
 * every opponent mon strictly from the 6 public species in Team Preview.
 * Uses teammate-only (j != i) setter presence so setters do not self-promote
 * their own hidden abuser ability (e.g. Hippowdon Sand Force over Sand Stream).
 */
static void InferOpponentContextualAbilities(struct RosterContext* ctx) {
	const struct PoketopiaAiSelectRequest* req = ctx->req;
	const struct PoketopiaAiDatabase* db = ctx->db;

	bool oppHasSunSetter = false;
	bool oppHasRainSetter = false;
	bool oppHasSandSetter = false;
	bool oppHasSnowSetter = false;
	bool oppHasETerrSetter = false;
	bool oppHasGTerrSetter = false;
	bool oppHasPTerrSetter = false;
	uint8_t sunSetterCount = 0;
	uint8_t rainSetterCount = 0;
	uint8_t sandSetterCount = 0;
	uint8_t snowSetterCount = 0;
	uint8_t eTerrSetterCount = 0;

	for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
		const struct OppMonProfile* o = &ctx->opp[i];
		if (!o->valid) continue;
		if (o->roleFlags & POKE_AI_RFLAG_SUN_SETTER) { oppHasSunSetter = true; sunSetterCount++; }
		if (o->roleFlags & POKE_AI_RFLAG_RAIN_SETTER) { oppHasRainSetter = true; rainSetterCount++; }
		if (o->roleFlags & POKE_AI_RFLAG_SAND_SETTER) { oppHasSandSetter = true; sandSetterCount++; }
		if (o->roleFlags & POKE_AI_RFLAG_SNOW_SETTER) { oppHasSnowSetter = true; snowSetterCount++; }
		if (o->roleFlags & POKE_AI_RFLAG_ETERR_SETTER) { oppHasETerrSetter = true; eTerrSetterCount++; }
		if (o->roleFlags & POKE_AI_RFLAG_GTERR_SETTER) oppHasGTerrSetter = true;
		if (o->roleFlags & POKE_AI_RFLAG_PTERR_SETTER) oppHasPTerrSetter = true;
	}
	(void) oppHasGTerrSetter;
	(void) oppHasPTerrSetter;

	for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
		struct OppMonProfile* o = &ctx->opp[i];
		if (!o->valid) continue;
		const struct PoketopiaAiSpeciesMeta* sp = PoketopiaAiGetSpeciesMetaForMask(db, ctx->balanceModeMask, o->species);
		if (!sp) continue;

		/* Deduplicate non-zero legal abilities preserving slot order for deterministic ties. */
		uint16_t candIds[3];
		int32_t candScores[3];
		uint8_t candCount = 0;

		const struct PoketopiaAiAbilityMeta* opam = GetAbilityMeta(db, o->passiveAbility);
		uint64_t opf = opam ? opam->flags : 0ULL;

		/* A mon whose own passive sets weather/terrain can activate its own normal abuser simultaneously. */
		bool otherSun = (oppHasSunSetter && (sunSetterCount > 1u || !(o->roleFlags & POKE_AI_RFLAG_SUN_SETTER)))
			|| ((opf & POKE_AI_AFLAG_SUN_SETTER) != 0ULL);
		bool otherRain = (oppHasRainSetter && (rainSetterCount > 1u || !(o->roleFlags & POKE_AI_RFLAG_RAIN_SETTER)))
			|| ((opf & POKE_AI_AFLAG_RAIN_SETTER) != 0ULL);
		bool otherSand = (oppHasSandSetter && (sandSetterCount > 1u || !(o->roleFlags & POKE_AI_RFLAG_SAND_SETTER)))
			|| ((opf & POKE_AI_AFLAG_SAND_SETTER) != 0ULL);
		bool otherSnow = (oppHasSnowSetter && (snowSetterCount > 1u || !(o->roleFlags & POKE_AI_RFLAG_SNOW_SETTER)))
			|| ((opf & POKE_AI_AFLAG_SNOW_SETTER) != 0ULL);
		bool otherETerr = (oppHasETerrSetter && (eTerrSetterCount > 1u || !(o->roleFlags & POKE_AI_RFLAG_ETERR_SETTER)))
			|| ((opf & POKE_AI_AFLAG_ETERR_SETTER) != 0ULL);

		for (int a = 0; a < 3; ++a) {
			uint16_t abId = sp->abilities[a];
			if (abId == 0) continue;
			bool dup = false;
			for (uint8_t c = 0; c < candCount; ++c) {
				if (candIds[c] == abId) { dup = true; break; }
			}
			if (dup) continue;
			candIds[candCount] = abId;
			candScores[candCount] = ScoreOpponentAbilityCandidate(
				db, sp, abId, otherSun, otherRain, otherSand, otherSnow, otherETerr);
			candCount++;
		}
		if (candCount == 0) continue;

		/* Select highest and second-highest candidates deterministically (strict > preserves slot order). */
		uint8_t best1 = 0;
		for (uint8_t c = 1; c < candCount; ++c) {
			if (candScores[c] > candScores[best1]) best1 = c;
		}
		o->primaryAbility = candIds[best1];

		if (candCount == 1u) {
			o->secondaryAbility = 0u;
			o->primaryAbWeightPct = 100u;
		} else {
			uint8_t best2 = (best1 == 0u) ? 1u : 0u;
			for (uint8_t c = 0; c < candCount; ++c) {
				if (c == best1) continue;
				if (candScores[c] > candScores[best2]) best2 = c;
			}
			o->secondaryAbility = candIds[best2];
			int32_t gap = candScores[best1] - candScores[best2];
			if (gap >= 25) o->primaryAbWeightPct = 85u;
			else if (gap >= 10) o->primaryAbWeightPct = 75u;
			else o->primaryAbWeightPct = 60u;
		}

		const struct PoketopiaAiAbilityMeta* am1 = GetAbilityMeta(db, o->primaryAbility);
		o->effAbilityFlags = am1 ? am1->flags : 0ULL;
		if (o->secondaryAbility != 0u && o->primaryAbWeightPct <= 65u) {
			const struct PoketopiaAiAbilityMeta* am2 = GetAbilityMeta(db, o->secondaryAbility);
			if (am2) o->effAbilityFlags |= am2->flags;
		}
		/* Merge deterministic species passive flags unless single legal normal ability duplicates passive. */
		if (o->passiveAbility != 0u && opam) {
			bool dupOnly = (o->primaryAbility == o->passiveAbility && o->secondaryAbility == 0u);
			if (!dupOnly) {
				o->effAbilityFlags |= opam->flags;
			}
		}

		/* Keep hidden-type mons strictly neutral; OR clear favorites (>= 75% weight, e.g. Storm Drain / Lightning Rod). */
		if (!o->typeHidden && o->primaryAbWeightPct >= 75u
			&& am1 && am1->immuneType != T_NONE) {
			o->immuneTypeLikelyMask |= TypeMaskBit(am1->immuneType);
		}

		/* Boost speed estimate & threat strictly for true WEATHER_SPEED doublers in active weather/terrain. */
		uint8_t maxOff = (sp->baseStats[1] >= sp->baseStats[3]) ? sp->baseStats[1] : sp->baseStats[3];
		bool activeWeatherSpeed = (o->effAbilityFlags & POKE_AI_AFLAG_WEATHER_SPEED)
			&& (((o->effAbilityFlags & POKE_AI_AFLAG_SAND_ABUSER) && oppHasSandSetter)
				|| ((o->effAbilityFlags & POKE_AI_AFLAG_RAIN_ABUSER) && oppHasRainSetter)
				|| ((o->effAbilityFlags & POKE_AI_AFLAG_SUN_ABUSER) && oppHasSunSetter && maxOff >= 95u)
				|| ((o->effAbilityFlags & POKE_AI_AFLAG_SNOW_ABUSER) && oppHasSnowSetter)
				|| ((o->effAbilityFlags & POKE_AI_AFLAG_ETERR_ABUSER) && oppHasETerrSetter));
		if (activeWeatherSpeed) {
			o->estSpeFast = (uint16_t) (((uint32_t) o->estSpeFast * 175u) / 100u);
			o->contextThreat += 18;
		}
		if (o->effAbilityFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST) {
			o->contextThreat += 10;
		}
	}
}

/*
 * Scores opponent 6-mon comparative marginal gains for Mega/Primal, G-Max/Dynamax,
 * and Z-Move/Ultra Burst strictly from public species info and allowedGimmickMask.
 * Hidden-type mons (POKE_AI_POLICY_HIDDEN) are skipped to prevent metadata leaks.
 */
static void AnalyzeOpponentGimmickDeltas(struct RosterContext* ctx) {
	const struct PoketopiaAiSelectRequest* req = ctx->req;
	const struct PoketopiaAiDatabase* db = ctx->db;

	bool oppHasSand = false;
	bool oppHasSun = false;
	for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
		const struct OppMonProfile* o = &ctx->opp[i];
		if (!o->valid) continue;
		if (o->effAbilityFlags & POKE_AI_AFLAG_SAND_SETTER) oppHasSand = true;
		if (o->effAbilityFlags & POKE_AI_AFLAG_SUN_SETTER) oppHasSun = true;
	}

	/* 1. Opponent Mega / Primal comparative marginal utility (Delta Mega). */
	if (AllowMega(ctx)) {
		uint8_t bestMegaIdx = POKE_AI_SLOT_NONE;
		uint8_t secondMegaIdx = POKE_AI_SLOT_NONE;
		uint8_t firstPrimalIdx = POKE_AI_SLOT_NONE;
		uint64_t bestMegaAbFlags = 0ULL;
		uint64_t secondMegaAbFlags = 0ULL;

		for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
			struct OppMonProfile* o = &ctx->opp[i];
			if (!o->valid || o->typeHidden) continue;
			const struct PoketopiaAiSpeciesMeta* baseSp = PoketopiaAiGetSpeciesMetaForMask(db, ctx->balanceModeMask, o->species);
			if (!baseSp) continue;

			int32_t baseBst = 0;
			for (int st = 0; st < 6; ++st) baseBst += (int32_t) baseSp->baseStats[st];
			int32_t baseOff = (o->estAtk >= o->estSpA) ? (int32_t) o->estAtk : (int32_t) o->estSpA;
			int32_t baseBulk = ((int32_t) o->estHp * ((int32_t) o->estDef + (int32_t) o->estSpD)) / 600;
			int32_t basePowerRaw = baseOff + baseBulk + (int32_t) o->estSpeMid;

			int32_t bestDelta = INT32_MIN;
			uint8_t bestKind = 0u;
			uint16_t bestTarget = 0u;
			uint64_t bestTargetAb = 0ULL;

			for (uint16_t f = 0; f < db->formCount; ++f) {
				const struct PoketopiaAiFormMeta* fm = &db->forms[f];
				if (fm->baseSpecies != o->species) continue;
				if (fm->kind != POKE_AI_FORM_MEGA_ITEM
					&& fm->kind != POKE_AI_FORM_MEGA_MOVE
					&& fm->kind != POKE_AI_FORM_PRIMAL) {
					continue;
				}
				const struct PoketopiaAiSpeciesMeta* tSp = PoketopiaAiGetSpeciesMetaForMask(db, ctx->balanceModeMask, fm->targetSpecies);
				if (!tSp) continue;

				uint16_t mAtk = (uint16_t) ClampI32((int32_t) o->estAtk + ((int32_t) tSp->baseStats[1] - (int32_t) baseSp->baseStats[1]), 1, 999);
				uint16_t mDef = (uint16_t) ClampI32((int32_t) o->estDef + ((int32_t) tSp->baseStats[2] - (int32_t) baseSp->baseStats[2]), 1, 999);
				uint16_t mSpA = (uint16_t) ClampI32((int32_t) o->estSpA + ((int32_t) tSp->baseStats[3] - (int32_t) baseSp->baseStats[3]), 1, 999);
				uint16_t mSpD = (uint16_t) ClampI32((int32_t) o->estSpD + ((int32_t) tSp->baseStats[4] - (int32_t) baseSp->baseStats[4]), 1, 999);
				uint16_t mSpe = (uint16_t) ClampI32((int32_t) o->estSpeMid + ((int32_t) tSp->baseStats[5] - (int32_t) baseSp->baseStats[5]), 1, 999);

				int32_t mOff = (mAtk >= mSpA) ? (int32_t) mAtk : (int32_t) mSpA;
				int32_t mBulk = ((int32_t) o->estHp * ((int32_t) mDef + (int32_t) mSpD)) / 600;
				int32_t megaPower = mOff + mBulk + (int32_t) mSpe;
				int32_t basePower = basePowerRaw;

				const struct PoketopiaAiAbilityMeta* tam = GetAbilityMeta(db, tSp->abilities[0]);
				uint16_t tPasAb = PoketopiaAiGetPassiveForMask(db, ctx->balanceModeMask, fm->targetSpecies, tSp->abilities[0]);
				const struct PoketopiaAiAbilityMeta* tpam = GetAbilityMeta(db, tPasAb);
				uint64_t tAbFlags = (tam ? tam->flags : 0ULL) | (tpam ? tpam->flags : 0ULL);
				bool tDualOff = (tam && (tam->flags & POKE_AI_AFLAG_OFFENSIVE_BOOST))
					&& (tpam && (tpam->flags & POKE_AI_AFLAG_OFFENSIVE_BOOST));

				/* Item opportunity cost: MEGA_MOVE (Rayquaza) retains Life Orb/Sash. */
				if (fm->kind == POKE_AI_FORM_MEGA_ITEM) basePower += 38;
				else if (fm->kind == POKE_AI_FORM_PRIMAL) basePower += 15;

				/* Context opportunity cost: high-BST mons losing Speed or active weather/offense traits. */
				if (baseBst >= 600 && tSp->baseStats[5] < baseSp->baseStats[5]) {
					basePower += 45;
				}
				if ((o->effAbilityFlags & POKE_AI_AFLAG_WEATHER_SPEED) && (o->effAbilityFlags & POKE_AI_AFLAG_SAND_ABUSER) && oppHasSand) {
					basePower += 45;
				}
				if ((o->effAbilityFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST) && !(tAbFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST)) {
					basePower += 35;
				}
				if ((o->effAbilityFlags & POKE_AI_AFLAG_INTIMIDATE) && !(tAbFlags & POKE_AI_AFLAG_INTIMIDATE)) {
					/* Intimidate still triggers on entry before Mega evolving, so cost is modest. */
					basePower += 12;
				}

				/* Mega ability spike rewards. */
				if ((tAbFlags & POKE_AI_AFLAG_SHADOW_TRAP) && !(o->effAbilityFlags & POKE_AI_AFLAG_SHADOW_TRAP)) {
					megaPower += 55;
				}
				if ((tAbFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST) && !(o->effAbilityFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST)) {
					megaPower += 42;
				}
				if (tDualOff) {
					megaPower += 18;
				}
				if (tpam && (tpam->flags & POKE_AI_AFLAG_DEFENSIVE_TRAIT)
					&& !(o->effAbilityFlags & POKE_AI_AFLAG_DEFENSIVE_TRAIT)) {
					megaPower += 14;
				}
				if ((tAbFlags & (POKE_AI_AFLAG_SUN_SETTER | POKE_AI_AFLAG_RAIN_SETTER))
					&& !(o->effAbilityFlags & (POKE_AI_AFLAG_SUN_SETTER | POKE_AI_AFLAG_RAIN_SETTER))) {
					megaPower += 38;
				}
				if (oppHasSand && (tAbFlags & POKE_AI_AFLAG_SAND_ABUSER) && (tAbFlags & POKE_AI_AFLAG_OFFENSIVE_BOOST)) {
					megaPower += 15;
				}

				int32_t delta = megaPower - basePower;
				if (delta > bestDelta) {
					bestDelta = delta;
					bestKind = fm->kind;
					bestTarget = fm->targetSpecies;
					bestTargetAb = tAbFlags;
				}
			}

			if (bestKind == 0u) continue;
			o->megaFormKind = bestKind;
			o->megaTargetSpecies = bestTarget;
			o->deltaMega = bestDelta;

			if (bestKind == POKE_AI_FORM_PRIMAL) {
				if (bestDelta > 0) {
					o->megaProbPct = 85u;
					if (firstPrimalIdx == POKE_AI_SLOT_NONE) firstPrimalIdx = i;
				}
			} else if (bestDelta > 20) {
				if (bestMegaIdx == POKE_AI_SLOT_NONE || bestDelta > ctx->opp[bestMegaIdx].deltaMega) {
					secondMegaIdx = bestMegaIdx;
					secondMegaAbFlags = bestMegaAbFlags;
					bestMegaIdx = i;
					bestMegaAbFlags = bestTargetAb;
				} else if (secondMegaIdx == POKE_AI_SLOT_NONE || bestDelta > ctx->opp[secondMegaIdx].deltaMega) {
					secondMegaIdx = i;
					secondMegaAbFlags = bestTargetAb;
				}
			}
		}

		if (bestMegaIdx != POKE_AI_SLOT_NONE) {
			int32_t d1 = ctx->opp[bestMegaIdx].deltaMega;
			int32_t d2 = (secondMegaIdx != POKE_AI_SLOT_NONE) ? ctx->opp[secondMegaIdx].deltaMega : INT32_MIN;
			if (secondMegaIdx == POKE_AI_SLOT_NONE || d1 >= d2 + 25) {
				ctx->opp[bestMegaIdx].megaProbPct = 80u;
			} else {
				ctx->opp[bestMegaIdx].megaProbPct = 60u;
				ctx->opp[secondMegaIdx].megaProbPct = 30u;
			}
			ctx->oppPrimaryMegaIdx = bestMegaIdx;
		} else if (firstPrimalIdx != POKE_AI_SLOT_NONE) {
			ctx->oppPrimaryMegaIdx = firstPrimalIdx;
		}

		for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
			struct OppMonProfile* o = &ctx->opp[i];
			if (!o->valid || o->megaProbPct == 0u || o->deltaMega <= 0) continue;
			o->contextThreat += (o->deltaMega * (int32_t) o->megaProbPct) / 200;
			if (o->megaProbPct >= 50u) {
				uint64_t tAb = (i == bestMegaIdx) ? bestMegaAbFlags : ((i == secondMegaIdx) ? secondMegaAbFlags : 0ULL);
				if (tAb & POKE_AI_AFLAG_SHADOW_TRAP) {
					o->roleFlags |= POKE_AI_RFLAG_PERISH_TRAPPER;
				}
				if (tAb & POKE_AI_AFLAG_SUN_SETTER) {
					o->contextThreat += 12;
				}
			}
		}
	}

	/* 2. Opponent Gigantamax / Dynamax comparative marginal utility (Delta DMax). */
	if (AllowDmax(ctx)) {
		uint8_t bestDmaxIdx = POKE_AI_SLOT_NONE;
		uint8_t secondDmaxIdx = POKE_AI_SLOT_NONE;

		for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
			struct OppMonProfile* o = &ctx->opp[i];
			if (!o->valid || o->typeHidden) continue;
			int32_t d = 0;
			const struct PoketopiaAiGmaxMeta* gm = (o->species < POKE_AI_MAX_SPECIES_CAP && db->gmax)
				? &db->gmax[o->species] : NULL;
			if (gm && gm->valid) {
				switch (gm->effectClass) {
				case POKE_AI_GMAX_AURORA_VEIL:
					d = 90;
					break;
				case POKE_AI_GMAX_RESIDUAL_DOT:
					d = 60;
					if ((o->effAbilityFlags & POKE_AI_AFLAG_SUN_ABUSER) && oppHasSun) d += 35;
					break;
				case POKE_AI_GMAX_PIERCE_PROTECT:
					d = 48;
					break;
				case POKE_AI_GMAX_TEAM_HEAL_BUFF:
					d = 32;
					break;
				case POKE_AI_GMAX_TRAP_STATUS:
					d = (o->roleScores[POKE_AI_RS_SUPPORT] >= 65u) ? 10 : 20;
					break;
				case POKE_AI_GMAX_HAZARD_FIELD:
					d = 18;
					break;
				default:
					d = 16;
					break;
				}
				/* Only high-value offensive G-Max forms stack the sweeper DMax bonus;
				 * HAZARD_FIELD (Drednaw) and TRAP_STATUS (Grimmsnarl) remain modest. */
				if ((gm->effectClass == POKE_AI_GMAX_RESIDUAL_DOT
						|| gm->effectClass == POKE_AI_GMAX_PIERCE_PROTECT
						|| gm->effectClass == POKE_AI_GMAX_TEAM_HEAL_BUFF)
					&& (o->roleScores[POKE_AI_RS_PHYS_OFF] >= 70u || o->roleScores[POKE_AI_RS_SPEC_OFF] >= 70u)
					&& o->roleScores[POKE_AI_RS_SUPPORT] < 50u) {
					d += 22;
				}
			} else if ((o->roleScores[POKE_AI_RS_PHYS_OFF] >= 70u || o->roleScores[POKE_AI_RS_SPEC_OFF] >= 70u)
				&& o->roleScores[POKE_AI_RS_SUPPORT] < 50u) {
				d = 22;
				if (o->type1 == T_FLYING || o->type2 == T_FLYING) d += 14;
				if ((o->roleFlags & POKE_AI_RFLAG_WP_RECEIVER) && o->roleScores[POKE_AI_RS_WP_TARGET] >= 65u) d += 14;
			}
			o->deltaDmax = d;
			if (d >= 35) {
				if (bestDmaxIdx == POKE_AI_SLOT_NONE || d > ctx->opp[bestDmaxIdx].deltaDmax) {
					secondDmaxIdx = bestDmaxIdx;
					bestDmaxIdx = i;
				} else if (secondDmaxIdx == POKE_AI_SLOT_NONE || d > ctx->opp[secondDmaxIdx].deltaDmax) {
					secondDmaxIdx = i;
				}
			}
		}

		if (bestDmaxIdx != POKE_AI_SLOT_NONE) {
			ctx->opp[bestDmaxIdx].dmaxProbPct = 75u;
			ctx->oppPrimaryDmaxIdx = bestDmaxIdx;
			if (secondDmaxIdx != POKE_AI_SLOT_NONE
				&& ctx->opp[bestDmaxIdx].deltaDmax < ctx->opp[secondDmaxIdx].deltaDmax + 25) {
				ctx->opp[secondDmaxIdx].dmaxProbPct = 25u;
			}
		}
		for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
			struct OppMonProfile* o = &ctx->opp[i];
			if (!o->valid || o->dmaxProbPct == 0u || o->deltaDmax <= 0) continue;
			o->contextThreat += (o->deltaDmax * (int32_t) o->dmaxProbPct) / 250;
		}
	}

	/* 3. Opponent Z-Move / Ultra Burst marginal utility (Delta Z). */
	if (AllowUltra(ctx) || AllowZ(ctx)) {
		uint8_t bestZIdx = POKE_AI_SLOT_NONE;
		bool hasUltra = false;
		for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
			struct OppMonProfile* o = &ctx->opp[i];
			if (!o->valid || o->typeHidden) continue;
			bool isUltra = false;
			if (AllowUltra(ctx)) {
				for (uint16_t f = 0; f < db->formCount; ++f) {
					if (db->forms[f].baseSpecies == o->species && db->forms[f].kind == POKE_AI_FORM_ULTRA_BURST) {
						isUltra = true;
						break;
					}
				}
			}
			if (isUltra) {
				o->deltaZ = 95;
				o->zProbPct = 80u;
				o->contextThreat += 30;
				hasUltra = true;
			} else if (AllowZ(ctx)) {
				uint8_t maxOffScore = (o->roleScores[POKE_AI_RS_PHYS_OFF] >= o->roleScores[POKE_AI_RS_SPEC_OFF])
					? o->roleScores[POKE_AI_RS_PHYS_OFF] : o->roleScores[POKE_AI_RS_SPEC_OFF];
				if (o->roleScores[POKE_AI_RS_SETUP] >= 65u || maxOffScore >= 75u) {
					o->deltaZ = (o->roleScores[POKE_AI_RS_SETUP] >= 65u) ? 40 : 25;
					if (bestZIdx == POKE_AI_SLOT_NONE || o->deltaZ > ctx->opp[bestZIdx].deltaZ) {
						bestZIdx = i;
					}
				}
			}
		}
		if (!hasUltra && bestZIdx != POKE_AI_SLOT_NONE) {
			ctx->opp[bestZIdx].zProbPct = 60u;
		}
	}
}

/*
 * Deduces top-2 likely Tera types per opponent mon using 4 first-principles axes:
 * weakness flip (AI-weighted), type-intrinsic immunities, weather/terrain offense,
 * and lightweight meta prior. Hidden-type mons (typeHidden) remain strictly [0, 0].
 */
static void DeduceOpponentTeraTypes(struct RosterContext* ctx) {
	if (!AllowTera(ctx)) {
		return;
	}
	const struct PoketopiaAiSelectRequest* req = ctx->req;
	const struct PoketopiaAiDatabase* db = ctx->db;

	uint8_t selfHasAtkType[POKE_AI_NUM_TYPES];
	memset(selfHasAtkType, 0, sizeof(selfHasAtkType));
	bool selfHasSleep = false;
	for (uint8_t s = 0; s < req->selfCount && s < POKE_AI_MAX_PARTY; ++s) {
		const struct SelfMonProfile* sm = &ctx->self[s];
		if (!sm->valid) continue;
		if (sm->type1 > T_NONE && sm->type1 < POKE_AI_NUM_TYPES) selfHasAtkType[sm->type1] = 1u;
		if (sm->type2 > T_NONE && sm->type2 < POKE_AI_NUM_TYPES) selfHasAtkType[sm->type2] = 1u;
		if (sm->moveFlags & POKE_AI_MFLAG_SLEEP) selfHasSleep = true;
		for (uint8_t m = 0; m < POKE_AI_MAX_MOVES; ++m) {
			const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(db, ctx->balanceModeMask, sm->moves[m]);
			if (mm && mm->category != POKE_AI_CAT_NONE && mm->category != POKE_AI_CAT_STATUS
				&& mm->type > T_NONE && mm->type < POKE_AI_NUM_TYPES) {
				selfHasAtkType[mm->type] = 1u;
			}
		}
	}

	bool oppHasSun = false;
	bool oppHasRain = false;
	bool oppHasETerr = false;
	bool oppHasPTerr = false;
	bool oppHasGTerr = false;
	for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
		const struct OppMonProfile* o = &ctx->opp[i];
		if (!o->valid) continue;
		if (o->effAbilityFlags & POKE_AI_AFLAG_SUN_SETTER) oppHasSun = true;
		if (o->effAbilityFlags & POKE_AI_AFLAG_RAIN_SETTER) oppHasRain = true;
		if (o->effAbilityFlags & POKE_AI_AFLAG_ETERR_SETTER) oppHasETerr = true;
		if (o->effAbilityFlags & POKE_AI_AFLAG_PTERR_SETTER) oppHasPTerr = true;
		if (o->effAbilityFlags & POKE_AI_AFLAG_GTERR_SETTER) oppHasGTerr = true;
	}

	int32_t bestTeraThreat = INT32_MIN;
	for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
		struct OppMonProfile* o = &ctx->opp[i];
		if (!o->valid || o->typeHidden) continue;
		const struct PoketopiaAiSpeciesMeta* sp = PoketopiaAiGetSpeciesMetaForMask(db, ctx->balanceModeMask, o->species);

		uint8_t top1T = 0u, top2T = 0u;
		int32_t top1S = INT32_MIN, top2S = INT32_MIN;
		uint16_t maxEstOff = (o->estAtk >= o->estSpA) ? o->estAtk : o->estSpA;
		bool fightWeak = (PoketopiaAiTypeEffX4(T_FIGHTING, o->type1, o->type2) >= 8u)
			|| (PoketopiaAiTypeEffX4(T_NORMAL, o->type1, o->type2) >= 8u);

		for (uint8_t t = T_NORMAL; t <= T_FAIRY; ++t) {
			if (t == T_MYSTERY) continue;
			int32_t score = 0;

			/* Axis 1: Defensive weakness flip weighted 2x against AI roster's attacking types. */
			for (uint8_t atkT = T_NORMAL; atkT <= T_FAIRY; ++atkT) {
				if (atkT == T_MYSTERY) continue;
				uint8_t origEff = HasImmuneType(o->immuneTypeLikelyMask, atkT) ? 0u : PoketopiaAiTypeEffX4(atkT, o->type1, o->type2);
				uint8_t newEff = HasImmuneType(o->immuneTypeLikelyMask, atkT) ? 0u : PoketopiaAiTypeEffX4(atkT, t, t);
				int32_t wt = selfHasAtkType[atkT] ? 2 : 1;
				if (origEff >= 16u) {
					if (newEff <= 2u) score += 26 * wt;
					else if (newEff == 4u) score += 14 * wt;
				} else if (origEff >= 8u) {
					if (newEff <= 2u) score += 10 * wt;
					else if (newEff == 4u) score += 4 * wt;
				}
				if (newEff >= 8u && selfHasAtkType[atkT]) {
					score -= 6;
				}
			}

			/* Axis 2: Type-intrinsic status/trap/priority immunities. */
			if (t == T_FIRE && o->estAtk >= o->estSpA + 10u && o->estAtk >= 130u) {
				score += 18;
			}
			if (t == T_GHOST) {
				score += fightWeak ? 16 : 10;
			}
			if (t == T_GRASS) {
				score += selfHasSleep ? 14 : 10;
			}
			if ((o->roleScores[POKE_AI_RS_PHYS_BULK] >= 65u || o->roleScores[POKE_AI_RS_TR_SCORE] >= 55u)
				&& (t == T_FAIRY || t == T_STEEL || t == T_WATER)) {
				score += 8;
			}

			/* Axis 3: Offensive STAB / weather / terrain synergy. */
			if ((t == o->type1 || t == o->type2) && maxEstOff >= 145u) {
				score += 10;
			}
			if (maxEstOff >= 130u) {
				if ((oppHasSun || (o->effAbilityFlags & POKE_AI_AFLAG_SUN_SETTER)) && t == T_FIRE) score += 22;
				if ((oppHasRain || (o->effAbilityFlags & POKE_AI_AFLAG_RAIN_SETTER)) && t == T_WATER) score += 20;
				if ((oppHasETerr || (o->effAbilityFlags & POKE_AI_AFLAG_ETERR_SETTER)) && t == T_ELECTRIC) score += 18;
				if ((oppHasPTerr || (o->effAbilityFlags & POKE_AI_AFLAG_PTERR_SETTER)) && t == T_PSYCHIC) score += 16;
				if ((oppHasGTerr || (o->effAbilityFlags & POKE_AI_AFLAG_GTERR_SETTER)) && t == T_GRASS) score += 14;
			}

			/* Axis 4: Lightweight meta prior overlay (zero under --no-overrides). */
			if (sp && sp->metaTeraBonus != 0) {
				if (sp->metaTeraTypes[0] == t) score += sp->metaTeraBonus;
				else if (sp->metaTeraTypes[1] == t) score += (sp->metaTeraBonus * 2) / 3;
			}

			if (score > top1S) {
				top2S = top1S;
				top2T = top1T;
				top1S = score;
				top1T = t;
			} else if (score > top2S) {
				top2S = score;
				top2T = t;
			}
		}

		o->predTera[0] = top1T;
		o->predTera[1] = top2T;
		o->predTeraScore[0] = (top1S > INT32_MIN) ? top1S : 0;
		o->predTeraScore[1] = (top2S > INT32_MIN) ? top2S : 0;

		int32_t prio = o->contextThreat + (o->predTeraScore[0] / 2);
		if (prio > bestTeraThreat) {
			bestTeraThreat = prio;
			ctx->oppPrimaryTeraIdx = i;
		}
	}
}

/* -------------------------------------------------------------------------
 * Stage 2: Analyze opponent's 6-mon public preview & infer adoption context
 * ------------------------------------------------------------------------- */

static void AnalyzeOpponentParty(struct RosterContext* ctx) {
	const struct PoketopiaAiSelectRequest* req = ctx->req;
	const struct PoketopiaAiDatabase* db = ctx->db;

	for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
		const struct PoketopiaAiMonPublic* src = &req->oppParty[i];
		struct OppMonProfile* dst = &ctx->opp[i];
		if (src->species == 0) {
			continue;
		}
		const struct PoketopiaAiSpeciesMeta* sp = PoketopiaAiGetSpeciesMetaForMask(db, ctx->balanceModeMask, src->species);
		dst->valid = true;
		dst->species = src->species;
		dst->typeHidden = (src->typeDisplayPolicy == POKE_AI_POLICY_HIDDEN);
		if (dst->typeHidden) {
			/* Strictly treat hidden types as unknown neutral — never peek plate/memory type. */
			dst->type1 = T_NONE;
			dst->type2 = T_NONE;
		} else {
			dst->type1 = (src->type1 != T_NONE) ? src->type1 : (sp ? sp->type1 : T_NORMAL);
			dst->type2 = (src->type2 != T_NONE) ? src->type2 : (sp ? sp->type2 : dst->type1);
		}

		if (sp) {
			dst->estHp = EstimateLv50Hp(sp->baseStats[0], 16u);
			dst->estAtk = EstimateLv50Stat(sp->baseStats[1], 24u, sp->baseStats[1] >= sp->baseStats[3] ? 105 : 100);
			dst->estDef = EstimateLv50Stat(sp->baseStats[2], 12u, 100);
			dst->estSpA = EstimateLv50Stat(sp->baseStats[3], 24u, sp->baseStats[3] > sp->baseStats[1] ? 105 : 100);
			dst->estSpD = EstimateLv50Stat(sp->baseStats[4], 12u, 100);
			dst->estSpeFast = EstimateLv50Stat(sp->baseStats[5], 32u, 110);
			dst->estSpeMid = EstimateLv50Stat(sp->baseStats[5], 16u, 100);
			dst->estSpeSlow = EstimateLv50Stat(sp->baseStats[5], 0u, 90);
			dst->roleFlags = sp->roleFlags | sp->metaExtraRoleFlags;
			dst->itemAffFlags = sp->itemAffFlags;
			memcpy(dst->roleScores, sp->roleScores, sizeof(dst->roleScores));
			dst->projMoveCount = sp->metaMoveCount;
			memcpy(dst->projMoves, sp->metaMoves, sizeof(dst->projMoves));

			/* Infer deterministic ability immunity only when ALL legal abilities share it (e.g. Levitate-only). */
			uint8_t sharedImm = 0xFFu;
			int validAbs = 0;
			for (int a = 0; a < 3; ++a) {
				if (sp->abilities[a] == 0) continue;
				validAbs++;
				const struct PoketopiaAiAbilityMeta* am = GetAbilityMeta(db, sp->abilities[a]);
				uint8_t imm = am ? am->immuneType : T_NONE;
				if (sharedImm == 0xFFu) sharedImm = imm;
				else if (sharedImm != imm) sharedImm = T_NONE;
			}
			dst->immuneTypeLikelyMask = (validAbs > 0 && sharedImm != 0xFFu) ? TypeMaskBit(sharedImm) : 0u;

			int32_t offMax = (dst->estAtk > dst->estSpA) ? (int32_t) dst->estAtk : (int32_t) dst->estSpA;
			int32_t bulk = ((int32_t) dst->estHp * ((int32_t) dst->estDef + (int32_t) dst->estSpD)) / 600;
			dst->baseQuality = (offMax / 4) + (bulk / 5) + sp->metaThreatBonus;
		} else {
			dst->estHp = 155u;
			dst->estAtk = 120u;
			dst->estDef = 100u;
			dst->estSpA = 120u;
			dst->estSpD = 100u;
			dst->estSpeFast = 130u;
			dst->estSpeMid = 105u;
			dst->estSpeSlow = 85u;
			dst->baseQuality = 40;
		}

		/* Merge deterministic public species passive when POKE_AI_BALANCE_MASK_PASSIVE (bit 5) is active and slot is unlocked. */
		bool oppPasEligible = ((req->oppPassiveEligibleMask & POKE_AI_PASSIVE_MASK_EXPLICIT) == 0u)
			|| ((req->oppPassiveEligibleMask & (1u << i)) != 0u);
		dst->passiveAbility = oppPasEligible
			? PoketopiaAiGetPassiveForMask(db, ctx->balanceModeMask, src->species, 0u)
			: 0u;
		/* Suppress passive when every legal normal ability equals it (guaranteed runtime duplicate). */
		if (sp && dst->passiveAbility != 0u) {
			int nonZeroAb = 0;
			int matchAb = 0;
			for (int a = 0; a < 3; ++a) {
				if (sp->abilities[a] == 0u) continue;
				nonZeroAb++;
				if (sp->abilities[a] == dst->passiveAbility) matchAb++;
			}
			if (nonZeroAb > 0 && nonZeroAb == matchAb) {
				dst->passiveAbility = 0u;
			}
		}
		const struct PoketopiaAiAbilityMeta* pam = GetAbilityMeta(db, dst->passiveAbility);
		if (pam) {
			uint64_t normAbUnion = sp ? UnionAbilityFlags(db, sp->abilities) : 0ULL;
			uint64_t pf = pam->flags;

			/* Sync passive ability flags into opponent public roleFlags (excluding normal-only swap traits). */
			if (pf & POKE_AI_AFLAG_INTIMIDATE) dst->roleFlags |= POKE_AI_RFLAG_INTIMIDATE;
			if (pf & POKE_AI_AFLAG_PRANKSTER) dst->roleFlags |= POKE_AI_RFLAG_PRANKSTER;
			if (pf & POKE_AI_AFLAG_SUN_SETTER) dst->roleFlags |= POKE_AI_RFLAG_SUN_SETTER;
			if (pf & POKE_AI_AFLAG_RAIN_SETTER) dst->roleFlags |= POKE_AI_RFLAG_RAIN_SETTER;
			if (pf & POKE_AI_AFLAG_SAND_SETTER) dst->roleFlags |= POKE_AI_RFLAG_SAND_SETTER;
			if (pf & POKE_AI_AFLAG_SNOW_SETTER) dst->roleFlags |= POKE_AI_RFLAG_SNOW_SETTER;
			if (pf & POKE_AI_AFLAG_SUN_ABUSER) dst->roleFlags |= POKE_AI_RFLAG_SUN_ABUSER;
			if (pf & POKE_AI_AFLAG_RAIN_ABUSER) dst->roleFlags |= POKE_AI_RFLAG_RAIN_ABUSER;
			if (pf & POKE_AI_AFLAG_SAND_ABUSER) dst->roleFlags |= POKE_AI_RFLAG_SAND_ABUSER;
			if (pf & POKE_AI_AFLAG_SNOW_ABUSER) dst->roleFlags |= POKE_AI_RFLAG_SNOW_ABUSER;
			if (pf & POKE_AI_AFLAG_ETERR_SETTER) dst->roleFlags |= POKE_AI_RFLAG_ETERR_SETTER;
			if (pf & POKE_AI_AFLAG_GTERR_SETTER) dst->roleFlags |= POKE_AI_RFLAG_GTERR_SETTER;
			if (pf & POKE_AI_AFLAG_PTERR_SETTER) {
				dst->roleFlags |= POKE_AI_RFLAG_PTERR_SETTER | POKE_AI_RFLAG_PRIORITY_BLOCKER;
			}
			if (pf & POKE_AI_AFLAG_MTERR_SETTER) dst->roleFlags |= POKE_AI_RFLAG_MTERR_SETTER;
			if (pf & (POKE_AI_AFLAG_ETERR_ABUSER | POKE_AI_AFLAG_GTERR_ABUSER)) {
				dst->roleFlags |= POKE_AI_RFLAG_TERRAIN_ABUSER;
			}
			if (pf & POKE_AI_AFLAG_JUSTIFIED_LIKE) dst->roleFlags |= POKE_AI_RFLAG_JUSTIFIED_TARGET;
			if (pf & POKE_AI_AFLAG_STEAM_ENGINE) {
				dst->roleFlags |= POKE_AI_RFLAG_WP_RECEIVER;
				if (dst->roleScores[POKE_AI_RS_WP_TARGET] < 88u) {
					dst->roleScores[POKE_AI_RS_WP_TARGET] = 88u;
				}
			}
			if (pf & POKE_AI_AFLAG_ANGER_POINT) dst->roleFlags |= POKE_AI_RFLAG_ANGER_POINT_TARGET;
			if (pf & POKE_AI_AFLAG_NEUTRALIZING_GAS) dst->roleFlags |= POKE_AI_RFLAG_NEUTRALIZING_GAS;
			if (pf & (POKE_AI_AFLAG_ANTI_FLINCH | POKE_AI_AFLAG_ANTI_TAUNT)) {
				dst->roleFlags |= POKE_AI_RFLAG_ANTI_FLINCH_TAUNT;
			}
			if (pf & POKE_AI_AFLAG_PRIORITY_BLOCK) dst->roleFlags |= POKE_AI_RFLAG_PRIORITY_BLOCKER;
			if (pf & POKE_AI_AFLAG_DEFIANT_COMPETITIVE) dst->roleFlags |= POKE_AI_RFLAG_DEFIANT_COMPETITIVE;
			if (pf & POKE_AI_AFLAG_SHADOW_TRAP) dst->roleFlags |= POKE_AI_RFLAG_PERISH_TRAPPER;

			/* Apply role-score deltas mirroring BuildBalanceSpeciesMetaView when passive adds new traits. */
			if ((pf & POKE_AI_AFLAG_OFFENSIVE_BOOST) && !(normAbUnion & POKE_AI_AFLAG_OFFENSIVE_BOOST)) {
				dst->roleScores[POKE_AI_RS_PHYS_OFF] = (uint8_t) ClampI32((int32_t) dst->roleScores[POKE_AI_RS_PHYS_OFF] + 22, 0, 100);
				dst->roleScores[POKE_AI_RS_SPEC_OFF] = (uint8_t) ClampI32((int32_t) dst->roleScores[POKE_AI_RS_SPEC_OFF] + 15, 0, 100);
			}
			int32_t supDelta = 0;
			int32_t disDelta = 0;
			if ((pf & POKE_AI_AFLAG_INTIMIDATE) && !(normAbUnion & POKE_AI_AFLAG_INTIMIDATE)) {
				supDelta += 25;
				disDelta += 35;
			}
			if ((pf & POKE_AI_AFLAG_PRANKSTER) && !(normAbUnion & POKE_AI_AFLAG_PRANKSTER)) {
				supDelta += 35;
				disDelta += 25;
				if (dst->roleScores[POKE_AI_RS_TW_SCORE] > 0u && dst->roleScores[POKE_AI_RS_TW_SCORE] < 95u) {
					dst->roleScores[POKE_AI_RS_TW_SCORE] = 95u;
				}
			}
			if ((pf & POKE_AI_AFLAG_SHADOW_TRAP) && !(normAbUnion & POKE_AI_AFLAG_SHADOW_TRAP)) {
				disDelta += 30;
			}
			if (supDelta != 0) {
				dst->roleScores[POKE_AI_RS_SUPPORT] = (uint8_t) ClampI32((int32_t) dst->roleScores[POKE_AI_RS_SUPPORT] + supDelta, 0, 100);
			}
			if (disDelta != 0) {
				dst->roleScores[POKE_AI_RS_DISRUPT] = (uint8_t) ClampI32((int32_t) dst->roleScores[POKE_AI_RS_DISRUPT] + disDelta, 0, 100);
			}

			/* Guard passive immunity lookup against hidden-type leakage. */
			if (!dst->typeHidden && pam->immuneType != T_NONE) {
				dst->immuneTypeLikelyMask |= TypeMaskBit(pam->immuneType);
			}

			/* Adjust base combat threat for passive offensive/defensive powerhouses (e.g. Ledian Huge Power). */
			if (pf & POKE_AI_AFLAG_OFFENSIVE_BOOST) {
				dst->baseQuality += (normAbUnion & POKE_AI_AFLAG_OFFENSIVE_BOOST) ? 12 : 20;
			}
			if (pf & POKE_AI_AFLAG_DEFENSIVE_TRAIT) {
				dst->baseQuality += (normAbUnion & POKE_AI_AFLAG_DEFENSIVE_TRAIT) ? 8 : 12;
			}
		}
		dst->contextThreat = dst->baseQuality;
	}

	/* Infer contextual ability priorities and comparative Mega/DMax/Z deltas before pairing edges. */
	InferOpponentContextualAbilities(ctx);

	/* Open Team Sheet override: replace probabilistic move/ability/item/nature guesses
	 * with exact disclosed OTS data while keeping EV/IV spreads strictly unknown. */
	if ((req->sheetFlags & POKE_AI_SELECT_SHEET_OPEN) != 0u) {
		static const uint8_t kSelNatureStatIdx[5] = { 1u, 2u, 5u, 3u, 4u }; /* Atk, Def, Spe, SpA, SpD */
		for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
			struct OppMonProfile* o = &ctx->opp[i];
			const struct PoketopiaAiMonOts* ots = &req->oppOts[i];
			if (!o->valid || (ots->flags & POKE_AI_SELECT_OTS_FLAG_VALID) == 0u) {
				continue;
			}

			/* Exact 4 disclosed moves replace species meta projections. */
			o->projMoveCount = 0u;
			memset(o->projMoves, 0, sizeof(o->projMoves));
			for (uint8_t m = 0; m < POKE_AI_MAX_MOVES; ++m) {
				uint16_t mv = ots->moves[m];
				if (mv == 0u) {
					continue;
				}
				o->projMoves[o->projMoveCount++] = mv;
				const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(db, ctx->balanceModeMask, mv);
				if (mm) {
					if (mm->flags & POKE_AI_MFLAG_TRICK_ROOM) o->roleFlags |= POKE_AI_RFLAG_TR_SETTER;
					if (mm->flags & POKE_AI_MFLAG_TAILWIND) o->roleFlags |= POKE_AI_RFLAG_TW_SETTER;
					if (mm->flags & POKE_AI_MFLAG_FAKE_OUT) o->roleFlags |= POKE_AI_RFLAG_FAKE_OUT_USER;
					if (mm->flags & POKE_AI_MFLAG_REDIRECT) o->roleFlags |= POKE_AI_RFLAG_REDIRECTOR;
					if (mm->flags & POKE_AI_MFLAG_WIDE_GUARD) o->roleFlags |= POKE_AI_RFLAG_WIDE_GUARD_USER;
					if (mm->flags & POKE_AI_MFLAG_SLEEP) o->roleFlags |= POKE_AI_RFLAG_SLEEP_USER;
				}
			}

			/* Exact disclosed ability (plus passive) locks immunity and ability flags. */
			const struct PoketopiaAiAbilityMeta* am = GetAbilityMeta(db, ots->ability);
			const struct PoketopiaAiAbilityMeta* pam = GetAbilityMeta(db, o->passiveAbility);
			o->effAbilityFlags = (am ? am->flags : 0ULL) | (pam ? pam->flags : 0ULL);
			o->immuneTypeLikelyMask = 0u;
			if (am && am->immuneType != T_NONE) {
				o->immuneTypeLikelyMask |= TypeMaskBit(am->immuneType);
			}
			if (pam && pam->immuneType != T_NONE) {
				o->immuneTypeLikelyMask |= TypeMaskBit(pam->immuneType);
			}

			/* Exact disclosed item replaces generic item affinity guesses. */
			uint32_t exactItemFlags = GetItemFlags(db, ots->item);
			o->itemAffFlags = exactItemFlags;
			if (exactItemFlags & POKE_AI_IFLAG_CHOICE_SCARF) {
				o->estSpeFast = (uint16_t) ((o->estSpeFast * 3u) / 2u);
				o->estSpeMid = (uint16_t) ((o->estSpeMid * 3u) / 2u);
			}

			/* Exact mint-resolved nature adjusts neutral stat estimates (+/-10%, zero EV peeking). */
			const struct PoketopiaAiSpeciesMeta* sp = PoketopiaAiGetSpeciesMetaForMask(db, ctx->balanceModeMask, o->species);
			if (sp && ots->nature <= 24u) {
				uint8_t plusStat = kSelNatureStatIdx[ots->nature / 5u];
				uint8_t minusStat = kSelNatureStatIdx[ots->nature % 5u];
				int natMod[6] = { 100, 100, 100, 100, 100, 100 };
				if (plusStat != minusStat) {
					natMod[plusStat] = 110;
					natMod[minusStat] = 90;
				}
				o->estAtk = EstimateLv50Stat(sp->baseStats[1], 20u, natMod[1]);
				o->estDef = EstimateLv50Stat(sp->baseStats[2], 12u, natMod[2]);
				o->estSpA = EstimateLv50Stat(sp->baseStats[3], 20u, natMod[3]);
				o->estSpD = EstimateLv50Stat(sp->baseStats[4], 12u, natMod[4]);
				o->estSpeFast = EstimateLv50Stat(sp->baseStats[5], 32u, natMod[5]);
				o->estSpeMid = EstimateLv50Stat(sp->baseStats[5], 16u, natMod[5]);
				o->estSpeSlow = EstimateLv50Stat(sp->baseStats[5], 0u, natMod[5]);
				if (exactItemFlags & POKE_AI_IFLAG_CHOICE_SCARF) {
					o->estSpeFast = (uint16_t) ((o->estSpeFast * 3u) / 2u);
					o->estSpeMid = (uint16_t) ((o->estSpeMid * 3u) / 2u);
				}
			}
		}
	}

	AnalyzeOpponentGimmickDeltas(ctx);

	/* Infer opponent 6x6 adoption context (combo pairs across minors & staples alike). */
	for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
		const struct OppMonProfile* a = &ctx->opp[i];
		if (!a->valid) continue;
		for (uint8_t j = 0; j < req->oppCount && j < POKE_AI_MAX_PARTY; ++j) {
			const struct OppMonProfile* b = &ctx->opp[j];
			if (i == j || !b->valid) continue;

			struct PairEdge* e = &ctx->oppEdge[i][j];
			bool aFaster = (a->estSpeFast >= b->estSpeMid);

			if (ctx->isDoubles) {
				if ((a->roleFlags & POKE_AI_RFLAG_BEAT_UP_USER) && (b->roleFlags & POKE_AI_RFLAG_JUSTIFIED_TARGET) && aFaster) {
					e->score += 75;
					e->comboMask |= POKE_AI_COMBO_BEAT_UP;
					e->leadPreferred = true;
				}
				if ((a->roleFlags & POKE_AI_RFLAG_CRIT_TRIGGER_USER) && (b->roleFlags & POKE_AI_RFLAG_ANGER_POINT_TARGET) && aFaster) {
					e->score += 70;
					e->comboMask |= POKE_AI_COMBO_CRIT_ANGER;
					e->leadPreferred = true;
				}
				if ((a->roleFlags & POKE_AI_RFLAG_WP_TRIGGER_USER) && (b->roleFlags & POKE_AI_RFLAG_WP_RECEIVER) && aFaster
					&& b->roleScores[POKE_AI_RS_WP_TARGET] >= 65u) {
					e->score += 48;
					e->comboMask |= POKE_AI_COMBO_SELF_WP;
					e->leadPreferred = true;
				}
				if ((a->roleFlags & POKE_AI_RFLAG_SIMPLE_BEAM_USER) && (b->roleFlags & POKE_AI_RFLAG_SETUP_SWEEPER)) {
					e->score += (b->roleFlags & POKE_AI_RFLAG_STORED_POWER_USER) ? 80 : 58;
					e->comboMask |= POKE_AI_COMBO_SIMPLE_BEAM;
					e->leadPreferred = true;
				}
				if ((a->roleFlags & (POKE_AI_RFLAG_ABILITY_SWAP_USER | POKE_AI_RFLAG_NEUTRALIZING_GAS))
					&& (b->roleFlags & POKE_AI_RFLAG_NEG_ABILITY_MON)) {
					e->score += 90;
					e->comboMask |= POKE_AI_COMBO_ABILITY_SWAP;
					e->leadPreferred = true;
				}
				if ((a->roleFlags & POKE_AI_RFLAG_DONDOZO) && (b->roleFlags & POKE_AI_RFLAG_TATSUGIRI)) {
					e->score += 115;
					e->comboMask |= POKE_AI_COMBO_COMMANDER;
				}
				if ((a->roleFlags & POKE_AI_RFLAG_REDIRECTOR) && (b->roleFlags & (POKE_AI_RFLAG_TR_SETTER | POKE_AI_RFLAG_SETUP_SWEEPER))) {
					e->score += 55;
					e->comboMask |= POKE_AI_COMBO_REDIRECT_SETUP;
					e->leadPreferred = true;
				}
				if ((a->roleFlags & POKE_AI_RFLAG_FAKE_OUT_USER) && (b->roleFlags & (POKE_AI_RFLAG_TR_SETTER | POKE_AI_RFLAG_TW_SETTER))) {
					e->score += 42;
					e->comboMask |= POKE_AI_COMBO_FAKE_OUT_SETUP;
					e->leadPreferred = true;
				}
				if ((a->roleFlags & POKE_AI_RFLAG_PERISH_TRAPPER) && (b->roleFlags & POKE_AI_RFLAG_PERISH_TRAPPER)) {
					e->score += 55;
					e->comboMask |= POKE_AI_COMBO_PERISH_TRAP;
					e->leadPreferred = true;
				}
			}

			/* Singles & Doubles shared inferred opponent synergies. */
			if ((a->roleFlags & POKE_AI_RFLAG_TR_SETTER) && (b->roleFlags & POKE_AI_RFLAG_TR_SWEEPER)) {
				e->score += ctx->isDoubles ? 68 : 42;
				e->comboMask |= POKE_AI_COMBO_TRICK_ROOM;
				if (ctx->isDoubles) e->leadPreferred = true;
			}
			if ((a->roleFlags & POKE_AI_RFLAG_TW_SETTER) && b->roleScores[POKE_AI_RS_SPEED_TIER] >= 45u
				&& (b->roleScores[POKE_AI_RS_PHYS_OFF] >= 55u || b->roleScores[POKE_AI_RS_SPEC_OFF] >= 55u)) {
				e->score += ctx->isDoubles ? 55 : 22;
				e->comboMask |= POKE_AI_COMBO_TAILWIND;
				if (ctx->isDoubles) e->leadPreferred = true;
			}
			bool oppWeather =
				(((a->effAbilityFlags & POKE_AI_AFLAG_RAIN_SETTER) && (b->effAbilityFlags & POKE_AI_AFLAG_RAIN_ABUSER))
				|| ((a->effAbilityFlags & POKE_AI_AFLAG_SUN_SETTER) && (b->effAbilityFlags & POKE_AI_AFLAG_SUN_ABUSER))
				|| ((a->effAbilityFlags & POKE_AI_AFLAG_SAND_SETTER) && (b->effAbilityFlags & POKE_AI_AFLAG_SAND_ABUSER))
				|| ((a->effAbilityFlags & POKE_AI_AFLAG_SNOW_SETTER) && (b->effAbilityFlags & POKE_AI_AFLAG_SNOW_ABUSER)));
			if (oppWeather) {
				e->score += 78;
				e->comboMask |= POKE_AI_COMBO_WEATHER;
				if (ctx->isDoubles) e->leadPreferred = true;
			}
			bool oppTerrain =
				(((a->effAbilityFlags & POKE_AI_AFLAG_PTERR_SETTER) && (b->roleFlags & POKE_AI_RFLAG_EXPANDING_FORCE))
				|| ((a->effAbilityFlags & POKE_AI_AFLAG_ETERR_SETTER) && (b->effAbilityFlags & POKE_AI_AFLAG_ETERR_ABUSER))
				|| ((a->effAbilityFlags & POKE_AI_AFLAG_GTERR_SETTER) && (b->roleFlags & POKE_AI_RFLAG_TERRAIN_ABUSER)));
			if (oppTerrain) {
				e->score += 72;
				e->comboMask |= POKE_AI_COMBO_TERRAIN;
				if (ctx->isDoubles) e->leadPreferred = true;
			}

			int32_t ov = LookupPairOverrideBonus(db, a->species, b->species);
			if (ov > 0 && ctx->isDoubles) {
				e->score += ov;
				e->comboMask |= POKE_AI_COMBO_PAIR_OVERRIDE;
				e->leadPreferred = true;
			}

			if (e->score > 0) {
				ctx->opp[i].contextThreat += e->score / 3;
				ctx->opp[j].contextThreat += (e->score * 2) / 5;
				ctx->detectedOppComboMask |= e->comboMask;
			}
		}
	}

	/* Identify type-complement defensive pivots inside opponent's 6-mon team. */
	for (uint8_t atkT = 1; atkT < POKE_AI_NUM_TYPES; ++atkT) {
		if (atkT == T_MYSTERY || atkT == T_STELLAR) continue;
		uint8_t weakCount = 0;
		for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
			if (!ctx->opp[i].valid || ctx->opp[i].typeHidden) continue;
			if (PoketopiaAiTypeEffX4(atkT, ctx->opp[i].type1, ctx->opp[i].type2) >= 8u) {
				weakCount++;
			}
		}
		if (weakCount < 2u) continue;
		for (uint8_t j = 0; j < req->oppCount && j < POKE_AI_MAX_PARTY; ++j) {
			if (!ctx->opp[j].valid || ctx->opp[j].typeHidden) continue;
			uint8_t eff = PoketopiaAiTypeEffX4(atkT, ctx->opp[j].type1, ctx->opp[j].type2);
			if (eff <= 2u || HasImmuneType(ctx->opp[j].immuneTypeLikelyMask, atkT)) {
				ctx->opp[j].complementScore += (int32_t) (weakCount * 6u);
			}
		}
	}
	for (uint8_t j = 0; j < req->oppCount && j < POKE_AI_MAX_PARTY; ++j) {
		if (ctx->opp[j].valid) {
			ctx->opp[j].contextThreat += ctx->opp[j].complementScore / 3;
		}
	}

	/* Deduce top-2 likely Tera types after full contextThreat is assembled. */
	DeduceOpponentTeraTypes(ctx);
}

/* -------------------------------------------------------------------------
 * Plan enumerator (Singles: lead + bench combinations, max 60;
 *                  Doubles: lead pair + bench combinations, max 90)
 * ------------------------------------------------------------------------- */

static uint16_t EnumeratePlans(uint8_t rosterCount, uint8_t pickCount, bool isDoubles, struct SelectionPlan* outPlans, uint16_t maxPlans) {
	if (rosterCount == 0 || pickCount == 0 || maxPlans == 0) {
		return 0;
	}
	if (pickCount > rosterCount) {
		pickCount = rosterCount;
	}
	uint16_t nPlans = 0;

	if (!isDoubles || pickCount == 1u) {
		/* Singles (or 1-mon pick): choose lead l, then combinations of (pickCount - 1) bench slots. */
		for (uint8_t l = 0; l < rosterCount; ++l) {
			uint8_t rem[POKE_AI_MAX_PARTY];
			uint8_t remCount = 0;
			for (uint8_t i = 0; i < rosterCount; ++i) {
				if (i != l) rem[remCount++] = i;
			}
			uint8_t needBench = (uint8_t) (pickCount - 1u);
			if (needBench == 0u) {
				if (nPlans < maxPlans) {
					outPlans[nPlans].indices[0] = l;
					outPlans[nPlans].count = 1u;
					nPlans++;
				}
				continue;
			}
			/* Enumerate all bitmasks over rem[0..remCount-1] with popcount == needBench. */
			uint32_t limit = 1u << remCount;
			for (uint32_t mask = 0; mask < limit; ++mask) {
				uint8_t bits = 0;
				for (uint8_t k = 0; k < remCount; ++k) {
					if (mask & (1u << k)) bits++;
				}
				if (bits != needBench) continue;
				if (nPlans >= maxPlans) return nPlans;
				struct SelectionPlan* pl = &outPlans[nPlans++];
				pl->indices[0] = l;
				uint8_t pos = 1u;
				for (uint8_t k = 0; k < remCount; ++k) {
					if (mask & (1u << k)) pl->indices[pos++] = rem[k];
				}
				pl->count = pos;
			}
		}
		return nPlans;
	}

	/* Doubles (pickCount >= 2): choose unordered lead pair (l1 < l2), then bench combinations. */
	for (uint8_t l1 = 0; l1 < rosterCount; ++l1) {
		for (uint8_t l2 = (uint8_t) (l1 + 1u); l2 < rosterCount; ++l2) {
			uint8_t rem[POKE_AI_MAX_PARTY];
			uint8_t remCount = 0;
			for (uint8_t i = 0; i < rosterCount; ++i) {
				if (i != l1 && i != l2) rem[remCount++] = i;
			}
			uint8_t needBench = (uint8_t) (pickCount - 2u);
			if (needBench == 0u) {
				if (nPlans < maxPlans) {
					outPlans[nPlans].indices[0] = l1;
					outPlans[nPlans].indices[1] = l2;
					outPlans[nPlans].count = 2u;
					nPlans++;
				}
				continue;
			}
			uint32_t limit = 1u << remCount;
			for (uint32_t mask = 0; mask < limit; ++mask) {
				uint8_t bits = 0;
				for (uint8_t k = 0; k < remCount; ++k) {
					if (mask & (1u << k)) bits++;
				}
				if (bits != needBench) continue;
				if (nPlans >= maxPlans) return nPlans;
				struct SelectionPlan* pl = &outPlans[nPlans++];
				pl->indices[0] = l1;
				pl->indices[1] = l2;
				uint8_t pos = 2u;
				for (uint8_t k = 0; k < remCount; ++k) {
					if (mask & (1u << k)) pl->indices[pos++] = rem[k];
				}
				pl->count = pos;
			}
		}
	}
	return nPlans;
}

/* -------------------------------------------------------------------------
 * Stage 3: Project Opponent's Top-K likely team-preview plans
 * ------------------------------------------------------------------------- */

static int32_t ScoreOpponentProjectedPlan(
	const struct RosterContext* ctx,
	const struct SelectionPlan* pl,
	uint32_t* outComboMask) {
	int32_t score = 0;
	uint32_t cmask = 0u;
	uint8_t leadCount = ctx->isDoubles ? (pl->count >= 2u ? 2u : pl->count) : 1u;

	/* Individual public threat + matchup against AI's public species/types. */
	for (uint8_t i = 0; i < pl->count; ++i) {
		uint8_t oi = pl->indices[i];
		const struct OppMonProfile* o = &ctx->opp[oi];
		score += o->contextThreat;
		if (!ctx->isDoubles && (o->roleFlags & POKE_AI_RFLAG_TATSUGIRI)) {
			score -= 90;
		}
		if (o->roleFlags & POKE_AI_RFLAG_NEG_ABILITY_MON) {
			bool hasEnabler = false;
			for (uint8_t j = 0; j < pl->count; ++j) {
				if (j != i && (ctx->opp[pl->indices[j]].roleFlags & (POKE_AI_RFLAG_ABILITY_SWAP_USER | POKE_AI_RFLAG_NEUTRALIZING_GAS))) {
					hasEnabler = true;
				}
			}
			if (!hasEnabler) score -= 90;
		}

		/* Approximate opponent's public matchup against AI's 6 public species. */
		int32_t pubMatch = 0;
		for (uint8_t s = 0; s < ctx->req->selfCount && s < POKE_AI_MAX_PARTY; ++s) {
			if (!ctx->self[s].valid) continue;
			if (!o->typeHidden) {
				uint8_t e1 = PoketopiaAiTypeEffX4(o->type1, ctx->self[s].type1, ctx->self[s].type2);
				uint8_t e2 = PoketopiaAiTypeEffX4(o->type2, ctx->self[s].type1, ctx->self[s].type2);
				uint8_t bestOff = (e1 > e2) ? e1 : e2;
				if (bestOff >= 8u) pubMatch += 12;
				else if (bestOff <= 2u) pubMatch -= 6;

				uint8_t d1 = PoketopiaAiTypeEffX4(ctx->self[s].type1, o->type1, o->type2);
				uint8_t d2 = PoketopiaAiTypeEffX4(ctx->self[s].type2, o->type1, o->type2);
				uint8_t worstDef = (d1 > d2) ? d1 : d2;
				if (worstDef >= 8u) pubMatch -= 10;
				else if (worstDef <= 2u) pubMatch += 7;
			}
		}
		score += pubMatch;
	}

	/* Pair combo synergy within opponent's projected selection. */
	for (uint8_t a = 0; a < pl->count; ++a) {
		for (uint8_t b = 0; b < pl->count; ++b) {
			if (a == b) continue;
			const struct PairEdge* e = &ctx->oppEdge[pl->indices[a]][pl->indices[b]];
			if (e->score > 0) {
				bool bothLead = (a < leadCount && b < leadCount);
				int32_t pts = e->score;
				if (bothLead && e->leadPreferred) {
					pts = (pts * 145) / 100;
				}
				score += pts;
				cmask |= e->comboMask;
			}
		}
	}

	/* Penalize selecting Tatsugiri without Dondozo in opponent's projection. */
	for (uint8_t a = 0; a < pl->count; ++a) {
		if (ctx->opp[pl->indices[a]].roleFlags & POKE_AI_RFLAG_TATSUGIRI) {
			bool hasDondozo = false;
			for (uint8_t b = 0; b < pl->count; ++b) {
				if (b != a && (ctx->opp[pl->indices[b]].roleFlags & POKE_AI_RFLAG_DONDOZO)) {
					hasDondozo = true;
				}
			}
			if (!hasDondozo) score -= 110;
		}
	}

	/* Basic defensive type-complement check for opponent's plan. */
	for (uint8_t s = 0; s < ctx->req->selfCount && s < POKE_AI_MAX_PARTY; ++s) {
		if (!ctx->self[s].valid) continue;
		uint8_t stypes[2] = { ctx->self[s].type1, ctx->self[s].type2 };
		for (int t = 0; t < 2; ++t) {
			if (stypes[t] == T_NONE || (t == 1 && stypes[1] == stypes[0])) continue;
			uint8_t weakAll = 0;
			for (uint8_t i = 0; i < pl->count; ++i) {
				const struct OppMonProfile* o = &ctx->opp[pl->indices[i]];
				if (!o->typeHidden && PoketopiaAiTypeEffX4(stypes[t], o->type1, o->type2) >= 8u) {
					weakAll++;
				}
			}
			if (weakAll == pl->count && pl->count >= 2u) {
				score -= 32;
			}
		}
	}

	if (outComboMask) {
		*outComboMask = cmask;
	}
	return score;
}

static void GenerateOpponentTopPlans(struct RosterContext* ctx) {
	uint8_t oppPick = ctx->isDoubles ? 4u : 3u;
	if (oppPick > ctx->req->oppCount) {
		oppPick = ctx->req->oppCount;
	}

	struct SelectionPlan allPlans[POKE_AI_MAX_PLANS];
	int32_t rawScores[POKE_AI_MAX_PLANS];
	uint32_t comboMasks[POKE_AI_MAX_PLANS];
	bool chosen[POKE_AI_MAX_PLANS];
	memset(chosen, 0, sizeof(chosen));

	uint16_t nPlans = EnumeratePlans(ctx->req->oppCount, oppPick, ctx->isDoubles, allPlans, POKE_AI_MAX_PLANS);
	if (nPlans == 0) {
		return;
	}
	for (uint16_t i = 0; i < nPlans; ++i) {
		int32_t sc = ScoreOpponentProjectedPlan(ctx, &allPlans[i], &comboMasks[i]);
		/* BO3 Game 2/3 adaptation: weight opponent plans containing publicly observed prior picks & leads higher. */
		if ((ctx->req->sheetFlags & POKE_AI_SELECT_SHEET_BO3) != 0u
		 && (ctx->req->bo3PrevOppPickedMask != 0u || ctx->req->bo3PrevOppLeadMask != 0u)) {
			uint8_t bo3LeadCnt = ctx->isDoubles ? (allPlans[i].count >= 2u ? 2u : allPlans[i].count) : 1u;
			for (uint8_t s = 0; s < allPlans[i].count; ++s) {
				uint8_t slot = allPlans[i].indices[s];
				if (slot < POKE_AI_MAX_PARTY) {
					uint8_t bit = (uint8_t) (1u << slot);
					if (ctx->req->bo3PrevOppPickedMask & bit) {
						sc += 22;
					}
					if (s < bo3LeadCnt && (ctx->req->bo3PrevOppLeadMask & bit)) {
						sc += 28;
					}
				}
			}
		}
		rawScores[i] = sc;
	}

	uint8_t maxK = (uint8_t) ClampI32(ctx->db->weights.oppTopK, 1, (int32_t) POKE_AI_MAX_OPP_TOP_K);
	if (maxK > nPlans) {
		maxK = (uint8_t) nPlans;
	}
	uint8_t leadCount = ctx->isDoubles ? (oppPick >= 2u ? 2u : oppPick) : 1u;

	/* Iteratively select Top-K opponent plans with diversity penalty on duplicate leads/cores. */
	ctx->oppPlanCount = 0;
	for (uint8_t k = 0; k < maxK; ++k) {
		int32_t bestAdj = INT32_MIN;
		uint16_t bestIdx = 0;
		bool found = false;

		for (uint16_t i = 0; i < nPlans; ++i) {
			if (chosen[i]) continue;
			int32_t adj = rawScores[i];
			for (uint8_t prev = 0; prev < ctx->oppPlanCount; ++prev) {
				const struct PoketopiaAiOppPlanSummary* pp = &ctx->oppPlans[prev];
				/* Check lead overlap & overall roster overlap. */
				uint8_t leadOverlap = 0;
				uint8_t totalOverlap = 0;
				for (uint8_t a = 0; a < allPlans[i].count; ++a) {
					for (uint8_t b = 0; b < pp->count; ++b) {
						if (allPlans[i].indices[a] == pp->indices[b]) {
							totalOverlap++;
							if (a < leadCount && b < leadCount) leadOverlap++;
						}
					}
				}
				if (leadOverlap == leadCount) {
					adj -= ctx->db->weights.oppDiversityPenalty * 2;
				} else if (leadOverlap > 0) {
					adj -= ctx->db->weights.oppDiversityPenalty / 2;
				}
				if (totalOverlap == allPlans[i].count) {
					adj -= ctx->db->weights.oppDiversityPenalty;
				}
			}
			if (!found || adj > bestAdj) {
				bestAdj = adj;
				bestIdx = i;
				found = true;
			}
		}
		if (!found) break;
		chosen[bestIdx] = true;

		struct PoketopiaAiOppPlanSummary* dst = &ctx->oppPlans[ctx->oppPlanCount++];
		memset(dst, 0, sizeof(*dst));
		dst->count = allPlans[bestIdx].count;
		memcpy(dst->indices, allPlans[bestIdx].indices, dst->count);
		dst->planScore = rawScores[bestIdx];
		dst->comboMask = comboMasks[bestIdx];
	}

	/* Convert Top-K plan scores into normalized probability weights (sum = 1000). */
	int32_t maxScore = ctx->oppPlans[0].planScore;
	for (uint8_t k = 1; k < ctx->oppPlanCount; ++k) {
		if (ctx->oppPlans[k].planScore > maxScore) maxScore = ctx->oppPlans[k].planScore;
	}
	int32_t rawW[POKE_AI_MAX_OPP_TOP_K];
	int32_t sumW = 0;
	for (uint8_t k = 0; k < ctx->oppPlanCount; ++k) {
		int32_t diff = maxScore - ctx->oppPlans[k].planScore;
		/* Smooth integer decay: every 40 score points halves relative weight (floor 60). */
		int32_t w = 1000 - (diff * 6);
		if (w < 60) w = 60;
		rawW[k] = w;
		sumW += w;
	}
	int32_t assigned = 0;
	for (uint8_t k = 0; k < ctx->oppPlanCount; ++k) {
		int32_t wp = (sumW > 0) ? ((rawW[k] * 1000) / sumW) : (1000 / ctx->oppPlanCount);
		ctx->oppPlans[k].weightPermille = wp;
		assigned += wp;
	}
	if (ctx->oppPlanCount > 0) {
		ctx->oppPlans[0].weightPermille += (1000 - assigned);
	}
}

/* -------------------------------------------------------------------------
 * Stage 4: Evaluate AI Plan A_i vs Opponent Projected Plan P_k
 * ------------------------------------------------------------------------- */

struct MatchupBreakdown {
	int32_t total;
	int32_t leadScore;
	int32_t defenseScore;
	int32_t offenseScore;
	int32_t comboScore;
	uint32_t activeComboMask;
};

static uint8_t ExtractWeatherFromAbilityFlags(uint64_t abFlags) {
	if (abFlags & POKE_AI_AFLAG_SUN_SETTER) return POKE_AI_WEATHER_SUN;
	if (abFlags & POKE_AI_AFLAG_RAIN_SETTER) return POKE_AI_WEATHER_RAIN;
	if (abFlags & POKE_AI_AFLAG_SAND_SETTER) return POKE_AI_WEATHER_SAND;
	if (abFlags & POKE_AI_AFLAG_SNOW_SETTER) return POKE_AI_WEATHER_SNOW;
	return POKE_AI_WEATHER_NONE;
}

static uint8_t ExtractTerrainFromAbilityFlags(uint64_t abFlags) {
	if (abFlags & POKE_AI_AFLAG_ETERR_SETTER) return POKE_AI_TERRAIN_ELECTRIC;
	if (abFlags & POKE_AI_AFLAG_GTERR_SETTER) return POKE_AI_TERRAIN_GRASSY;
	if (abFlags & POKE_AI_AFLAG_PTERR_SETTER) return POKE_AI_TERRAIN_PSYCHIC;
	if (abFlags & POKE_AI_AFLAG_MTERR_SETTER) return POKE_AI_TERRAIN_MISTY;
	return POKE_AI_TERRAIN_NONE;
}

/*
 * Resolves which members inside a selected AI plan activate transformed forms
 * (enforcing the 1-Mega-per-battle constraint while letting Primal and Ultra
 * Burst activate independently). Writes bestMegaSlot/bestDmaxSlot/bestZSlot as
 * indices into selfPlan[0..selfPlan->count-1].
 */
static void ResolveSelfPlanForms(
	const struct RosterContext* ctx,
	const struct SelectionPlan* selfPlan,
	bool useFormOut[POKE_AI_MAX_PARTY],
	uint8_t* outBestMegaPos,
	uint8_t* outBestDmaxPos,
	uint8_t* outBestZPos) {
	uint8_t bestMegaPos = POKE_AI_SLOT_NONE;
	int32_t bestMegaD = 0;
	uint8_t bestDmaxPos = POKE_AI_SLOT_NONE;
	int32_t bestDmaxD = 0;
	uint8_t bestZPos = POKE_AI_SLOT_NONE;
	int32_t bestZD = 0;

	for (uint8_t a = 0; a < selfPlan->count; ++a) {
		useFormOut[a] = false;
		const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
		if (AllowMega(ctx)
			&& (sm->formKind == POKE_AI_FORM_MEGA_ITEM || sm->formKind == POKE_AI_FORM_MEGA_MOVE)
			&& sm->deltaMega > bestMegaD) {
			bestMegaD = sm->deltaMega;
			bestMegaPos = a;
		} else if (AllowMega(ctx) && sm->formKind == POKE_AI_FORM_PRIMAL) {
			useFormOut[a] = true;
		} else if (AllowUltra(ctx) && sm->formKind == POKE_AI_FORM_ULTRA_BURST) {
			useFormOut[a] = true;
		}
		if (AllowDmax(ctx) && sm->deltaDmax > bestDmaxD) {
			bestDmaxD = sm->deltaDmax;
			bestDmaxPos = a;
		}
		if ((AllowZ(ctx) || AllowUltra(ctx)) && sm->deltaZ > bestZD) {
			bestZD = sm->deltaZ;
			bestZPos = a;
		}
	}
	if (bestMegaPos != POKE_AI_SLOT_NONE) {
		useFormOut[bestMegaPos] = true;
	}
	if (outBestMegaPos) *outBestMegaPos = bestMegaPos;
	if (outBestDmaxPos) *outBestDmaxPos = bestDmaxPos;
	if (outBestZPos) *outBestZPos = bestZPos;
}

/*
 * Computes active plan-level weather and terrain state from automatic setters
 * brought by both sides (including winning Mega/Primal transformed abilities).
 */
static struct FieldState ComputePlanFieldState(
	const struct RosterContext* ctx,
	const struct SelectionPlan* selfPlan,
	const bool selfUseForm[POKE_AI_MAX_PARTY],
	const struct PoketopiaAiOppPlanSummary* oppPlan) {
	struct FieldState fs;
	memset(&fs, 0, sizeof(fs));

	uint8_t selfWeather = POKE_AI_WEATHER_NONE;
	uint16_t selfWeatherSpe = UINT16_MAX;
	uint8_t selfTerrain = POKE_AI_TERRAIN_NONE;
	uint16_t selfTerrainSpe = UINT16_MAX;
	for (uint8_t a = 0; a < selfPlan->count; ++a) {
		const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
		uint64_t ab = selfUseForm[a] ? sm->formAbilityFlags : sm->abilityFlags;
		uint16_t spe = selfUseForm[a] ? sm->formStats[5] : sm->stats[5];
		uint8_t wt = ExtractWeatherFromAbilityFlags(ab);
		if (wt != POKE_AI_WEATHER_NONE) {
			fs.activeWeatherMask |= (uint8_t) (1u << wt);
			if (selfWeather == POKE_AI_WEATHER_NONE) {
				selfWeather = wt;
				selfWeatherSpe = spe;
			}
		}
		uint8_t tr = ExtractTerrainFromAbilityFlags(ab);
		if (tr != POKE_AI_TERRAIN_NONE && selfTerrain == POKE_AI_TERRAIN_NONE) {
			selfTerrain = tr;
			selfTerrainSpe = spe;
		}
	}

	uint8_t oppWeather = POKE_AI_WEATHER_NONE;
	uint16_t oppWeatherSpe = UINT16_MAX;
	uint8_t oppTerrain = POKE_AI_TERRAIN_NONE;
	uint16_t oppTerrainSpe = UINT16_MAX;
	for (uint8_t b = 0; b < oppPlan->count; ++b) {
		const struct OppMonProfile* om = &ctx->opp[oppPlan->indices[b]];
		uint8_t wt = ExtractWeatherFromAbilityFlags(om->effAbilityFlags);
		if (wt != POKE_AI_WEATHER_NONE) {
			fs.activeWeatherMask |= (uint8_t) (1u << wt);
			if (oppWeather == POKE_AI_WEATHER_NONE) {
				oppWeather = wt;
				oppWeatherSpe = om->estSpeMid;
			}
		}
		uint8_t tr = ExtractTerrainFromAbilityFlags(om->effAbilityFlags);
		if (tr != POKE_AI_TERRAIN_NONE && oppTerrain == POKE_AI_TERRAIN_NONE) {
			oppTerrain = tr;
			oppTerrainSpe = om->estSpeMid;
		}
	}

	if (selfWeather != POKE_AI_WEATHER_NONE && oppWeather != POKE_AI_WEATHER_NONE && selfWeather != oppWeather) {
		fs.weatherContested = true;
		/* Slower setter wins weather on simultaneous turn-1 activation. */
		fs.activeWeather = (selfWeatherSpe <= oppWeatherSpe) ? selfWeather : oppWeather;
	} else {
		fs.activeWeather = (selfWeather != POKE_AI_WEATHER_NONE) ? selfWeather : oppWeather;
	}

	if (selfTerrain != POKE_AI_TERRAIN_NONE && oppTerrain != POKE_AI_TERRAIN_NONE && selfTerrain != oppTerrain) {
		fs.terrainContested = true;
		fs.activeTerrain = (selfTerrainSpe <= oppTerrainSpe) ? selfTerrain : oppTerrain;
	} else {
		fs.activeTerrain = (selfTerrain != POKE_AI_TERRAIN_NONE) ? selfTerrain : oppTerrain;
	}
	return fs;
}

/*
 * Scores self Terastallization value against one projected opponent plan
 * across defensive flip, offensive STAB/field boost, and type-intrinsic immunities.
 */
static int32_t CalcSelfTeraValue(
	const struct RosterContext* ctx,
	uint8_t sIdx,
	bool useSelfForm,
	const struct PoketopiaAiOppPlanSummary* oppPlan,
	const struct FieldState* field,
	bool oppHasBurnUser,
	bool oppLeadFakeOut,
	bool oppHasTrapper,
	bool oppHasPowderUser,
	bool oppHasPranksterDisrupt,
	uint8_t* outIntent) {
	if (!AllowTera(ctx)) {
		if (outIntent) *outIntent = POKE_AI_TERA_INTENT_AUTO;
		return 0;
	}
	const struct SelfMonProfile* sm = &ctx->self[sIdx];
	uint8_t tt = sm->teraType;
	if (tt == T_NONE || tt >= POKE_AI_NUM_TYPES || tt == T_MYSTERY || tt == T_STELLAR) {
		if (outIntent) *outIntent = POKE_AI_TERA_INTENT_AUTO;
		return 0;
	}

	uint8_t curT1 = useSelfForm ? sm->formType1 : sm->type1;
	uint8_t curT2 = useSelfForm ? sm->formType2 : sm->type2;
	uint32_t curImmMask = useSelfForm ? sm->formImmuneTypeMask : sm->immuneTypeMask;
	uint32_t curItem = SelfEffectiveItemFlags(ctx, sm);

	int32_t defPts = 0;
	int32_t offPts = 0;
	int32_t statPts = 0;

	/* Defensive weakness flip against opponent public STABs. */
	for (uint8_t b = 0; b < oppPlan->count; ++b) {
		const struct OppMonProfile* om = &ctx->opp[oppPlan->indices[b]];
		if (om->typeHidden) continue;
		uint8_t types[2] = { om->type1, om->type2 };
		for (int t = 0; t < 2; ++t) {
			uint8_t atkT = types[t];
			if (atkT == T_NONE || (t == 1 && atkT == types[0])) continue;
			uint8_t origEff = HasImmuneType(curImmMask, atkT) ? 0u : PoketopiaAiTypeEffX4(atkT, curT1, curT2);
			uint8_t newEff = HasImmuneType(curImmMask, atkT) ? 0u : PoketopiaAiTypeEffX4(atkT, tt, tt);
			if (origEff >= 16u) {
				if (newEff <= 2u) defPts += 26;
				else if (newEff == 4u) defPts += 14;
			} else if (origEff >= 8u) {
				if (newEff <= 2u) defPts += 10;
				else if (newEff == 4u) defPts += 4;
			}
		}
	}

	/* Offensive Tera STAB boost + weather/terrain amplification. */
	bool hasTeraMove = false;
	for (uint8_t m = 0; m < POKE_AI_MAX_MOVES; ++m) {
		const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(ctx->db, ctx->balanceModeMask, sm->moves[m]);
		if (mm && mm->category != POKE_AI_CAT_NONE && mm->category != POKE_AI_CAT_STATUS && mm->type == tt) {
			hasTeraMove = true;
			break;
		}
	}
	if (hasTeraMove) {
		bool alreadyStab = (tt == curT1 || tt == curT2);
		offPts += alreadyStab ? 18 : 12;
		bool grounded = (tt != T_FLYING && !HasImmuneType(curImmMask, T_GROUND) && !(curItem & POKE_AI_IFLAG_AIR_BALLOON));
		if ((field->activeWeather == POKE_AI_WEATHER_SUN && tt == T_FIRE)
			|| (field->activeWeather == POKE_AI_WEATHER_RAIN && tt == T_WATER)
			|| (grounded && field->activeTerrain == POKE_AI_TERRAIN_ELECTRIC && tt == T_ELECTRIC)
			|| (grounded && field->activeTerrain == POKE_AI_TERRAIN_PSYCHIC && tt == T_PSYCHIC)
			|| (grounded && field->activeTerrain == POKE_AI_TERRAIN_GRASSY && tt == T_GRASS)) {
			offPts += 10;
		}
	}

	/* Type-intrinsic status/trap/priority immunity. */
	if (tt == T_FIRE && oppHasBurnUser && sm->physMoveCount >= sm->specMoveCount && sm->physMoveCount > 0u) {
		statPts += 14;
	}
	if (tt == T_GHOST && (oppLeadFakeOut || oppHasTrapper)) {
		statPts += 14;
	}
	if (tt == T_GRASS && oppHasPowderUser) {
		statPts += 14;
	}
	if (tt == T_DARK && oppHasPranksterDisrupt) {
		statPts += 10;
	}

	int32_t total = defPts + offPts + statPts;
	if (sm->isPassiveSupport) {
		total /= 2;
	}
	if (outIntent) {
		if (total <= 0) *outIntent = POKE_AI_TERA_INTENT_AUTO;
		else if (defPts >= offPts && defPts >= statPts) *outIntent = POKE_AI_TERA_INTENT_DEFENSIVE;
		else if (offPts >= statPts) *outIntent = POKE_AI_TERA_INTENT_OFFENSIVE;
		else *outIntent = POKE_AI_TERA_INTENT_STATUS;
	}
	return total;
}

static struct MatchupBreakdown EvaluateMatchup(
	const struct RosterContext* ctx,
	const struct SelectionPlan* selfPlan,
	const struct PoketopiaAiOppPlanSummary* oppPlan) {
	const struct PoketopiaAiWeights* w = &ctx->db->weights;
	struct MatchupBreakdown out;
	memset(&out, 0, sizeof(out));

	bool selfUseForm[POKE_AI_MAX_PARTY];
	uint8_t bestMegaPos = POKE_AI_SLOT_NONE;
	uint8_t bestDmaxPos = POKE_AI_SLOT_NONE;
	ResolveSelfPlanForms(ctx, selfPlan, selfUseForm, &bestMegaPos, &bestDmaxPos, NULL);

	struct FieldState field = ComputePlanFieldState(ctx, selfPlan, selfUseForm, oppPlan);

	uint8_t selfLeadN = ctx->isDoubles ? (selfPlan->count >= 2u ? 2u : selfPlan->count) : 1u;
	uint8_t oppLeadN = ctx->isDoubles ? (oppPlan->count >= 2u ? 2u : oppPlan->count) : 1u;

	/* Identify top-1 (Singles) or top-2 (Doubles) opponent Tera candidates in oppPlan
	 * and pre-cache blended attack matrices so Lead/Survival/Offense share 1 computation. */
	uint8_t teraCand1 = POKE_AI_SLOT_NONE;
	uint8_t teraCand2 = POKE_AI_SLOT_NONE;
	if (AllowTera(ctx)) {
		uint8_t maxCand = ctx->isDoubles ? 2u : 1u;
		for (uint8_t b = 0; b < oppPlan->count; ++b) {
			const struct OppMonProfile* om = &ctx->opp[oppPlan->indices[b]];
			if (om->typeHidden || om->predTera[0] == T_NONE) continue;
			int32_t prio = om->contextThreat + om->predTeraScore[0] / 2;
			if (teraCand1 == POKE_AI_SLOT_NONE
				|| prio > (ctx->opp[oppPlan->indices[teraCand1]].contextThreat + ctx->opp[oppPlan->indices[teraCand1]].predTeraScore[0] / 2)) {
				if (maxCand >= 2u) teraCand2 = teraCand1;
				teraCand1 = b;
			} else if (maxCand >= 2u && (teraCand2 == POKE_AI_SLOT_NONE
				|| prio > (ctx->opp[oppPlan->indices[teraCand2]].contextThreat + ctx->opp[oppPlan->indices[teraCand2]].predTeraScore[0] / 2))) {
				teraCand2 = b;
			}
		}
	}

	int32_t selfAtkCache[POKE_AI_MAX_PARTY][POKE_AI_MAX_PARTY];
	int32_t oppAtkCache[POKE_AI_MAX_PARTY][POKE_AI_MAX_PARTY];
	for (uint8_t a = 0; a < selfPlan->count; ++a) {
		uint8_t si = selfPlan->indices[a];
		bool uf = selfUseForm[a];
		for (uint8_t b = 0; b < oppPlan->count; ++b) {
			uint8_t oi = oppPlan->indices[b];
			int32_t basePct = BestSelfAttackPct(ctx, si, uf, oi, T_NONE, &field);
			if (b == teraCand1 || b == teraCand2) {
				const struct OppMonProfile* om = &ctx->opp[oi];
				int32_t t1Pct = BestSelfAttackPct(ctx, si, uf, oi, om->predTera[0], &field);
				int32_t t2Pct = (om->predTera[1] != T_NONE)
					? BestSelfAttackPct(ctx, si, uf, oi, om->predTera[1], &field)
					: basePct;
				basePct = (basePct * 65 + t1Pct * 25 + t2Pct * 10) / 100;
			}
			selfAtkCache[a][b] = basePct;
			oppAtkCache[b][a] = BestOppPublicAttackPct(ctx, oi, si, uf, &field);
		}
	}

	/* --- A. Lead Pressure (Turn 1-2 damage race + speed edge + lead disruption) --- */
	int32_t leadDmgAccum = 0;
	int32_t leadSpeedAccum = 0;
	int32_t leadDisruptAccum = 0;
	uint32_t leadPairs = 0;

	bool selfLeadAntiFlinch = false;
	bool selfLeadAntiTaunt = false;
	bool selfLeadPrioBlock = false;
	bool selfLeadRedirect = false;
	bool selfLeadFakeOut = false;
	bool selfLeadTR = false;
	bool selfLeadTW = false;
	bool selfLeadWideGuard = false;
	bool selfLeadIntimidate = false;

	for (uint8_t a = 0; a < selfLeadN; ++a) {
		const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
		uint64_t sAb = selfUseForm[a] ? sm->formAbilityFlags : sm->abilityFlags;
		uint8_t sT1 = selfUseForm[a] ? sm->formType1 : sm->type1;
		uint8_t sT2 = selfUseForm[a] ? sm->formType2 : sm->type2;
		if ((sAb & POKE_AI_AFLAG_ANTI_FLINCH) || (sm->itemFlags & POKE_AI_IFLAG_COVERT_CLOAK)
			|| sT1 == T_GHOST || sT2 == T_GHOST) {
			selfLeadAntiFlinch = true;
		}
		if ((sAb & POKE_AI_AFLAG_ANTI_TAUNT) || (sm->itemFlags & POKE_AI_IFLAG_MENTAL_HERB)) {
			selfLeadAntiTaunt = true;
		}
		if (sAb & (POKE_AI_AFLAG_PRIORITY_BLOCK | POKE_AI_AFLAG_PTERR_SETTER)) {
			selfLeadPrioBlock = true;
		}
		if (sm->moveFlags & POKE_AI_MFLAG_QUICK_GUARD) selfLeadPrioBlock = true;
		if (sm->moveFlags & POKE_AI_MFLAG_REDIRECT) selfLeadRedirect = true;
		if (sm->moveFlags & POKE_AI_MFLAG_FAKE_OUT) selfLeadFakeOut = true;
		if (sm->moveFlags & POKE_AI_MFLAG_TRICK_ROOM) selfLeadTR = true;
		if (sm->moveFlags & POKE_AI_MFLAG_TAILWIND) selfLeadTW = true;
		if (sm->moveFlags & POKE_AI_MFLAG_WIDE_GUARD) selfLeadWideGuard = true;
		if (sAb & POKE_AI_AFLAG_INTIMIDATE) selfLeadIntimidate = true;
	}

	bool oppLeadFakeOut = false;
	bool oppLeadRedirect = false;
	bool oppLeadTaunt = false;
	bool oppLeadPrioBlock = false;
	bool oppLeadSpread = false;
	bool oppLeadIntimidate = false;
	bool oppLeadDefiant = false;
	bool oppLeadPhysHeavy = false;
	bool oppLeadTR = false;
	uint16_t oppLeadMaxSpeFast = 0;

	for (uint8_t b = 0; b < oppLeadN; ++b) {
		const struct OppMonProfile* om = &ctx->opp[oppPlan->indices[b]];
		if (om->roleFlags & POKE_AI_RFLAG_FAKE_OUT_USER) oppLeadFakeOut = true;
		if (om->roleFlags & POKE_AI_RFLAG_REDIRECTOR) oppLeadRedirect = true;
		if (om->roleFlags & POKE_AI_RFLAG_TAUNT_USER) oppLeadTaunt = true;
		if (om->roleFlags & POKE_AI_RFLAG_PRIORITY_BLOCKER) oppLeadPrioBlock = true;
		if (om->roleFlags & POKE_AI_RFLAG_SPREAD_SWEEPER) oppLeadSpread = true;
		if (om->roleFlags & POKE_AI_RFLAG_INTIMIDATE) oppLeadIntimidate = true;
		if (om->roleFlags & POKE_AI_RFLAG_DEFIANT_COMPETITIVE) oppLeadDefiant = true;
		if (om->roleFlags & POKE_AI_RFLAG_TR_SETTER) oppLeadTR = true;
		if (om->estAtk >= om->estSpA + 15u) oppLeadPhysHeavy = true;
		if (om->estSpeFast > oppLeadMaxSpeFast) oppLeadMaxSpeFast = om->estSpeFast;
	}

	bool dualCarryTempo = (ctx->isDoubles && selfLeadN == 2u && oppLeadN >= 1u && !oppLeadTR);
	bool selfLeadGmaxVeil = (AllowDmax(ctx) && bestDmaxPos != POKE_AI_SLOT_NONE && bestDmaxPos < selfLeadN
		&& ctx->self[selfPlan->indices[bestDmaxPos]].gmaxEffectClass == POKE_AI_GMAX_AURORA_VEIL);
	int32_t gmaxVeilMaxTaken = 0;

	for (uint8_t a = 0; a < selfLeadN; ++a) {
		uint8_t si = selfPlan->indices[a];
		const struct SelfMonProfile* sm = &ctx->self[si];
		uint16_t baseSpe = selfUseForm[a] ? sm->formStats[5] : sm->stats[5];
		uint64_t sAb = selfUseForm[a] ? sm->formAbilityFlags : sm->abilityFlags;
		uint16_t effSelfSpe = (sm->itemFlags & POKE_AI_IFLAG_CHOICE_SCARF)
			? (uint16_t) ((baseSpe * 3u) / 2u)
			: baseSpe;
		bool isGmaxVeilLeadMon = (selfLeadGmaxVeil && a == bestDmaxPos);
		/* Grant dual-carry tempo only when both carries cleanly outspeed even max-Spe opp leads. */
		if (sm->isPassiveSupport || effSelfSpe <= (uint16_t) (oppLeadMaxSpeFast + 15u)) {
			dualCarryTempo = false;
		}
		/* Leading a Tailwind setter alongside an attacker boosts that partner's Turn-1/2 effective speed. */
		if (ctx->isDoubles && selfLeadTW && !oppLeadTR && !(sm->moveFlags & POKE_AI_MFLAG_TAILWIND)) {
			effSelfSpe = (uint16_t) ((effSelfSpe * 165u) / 100u);
		}
		int32_t maxDealtLead = 0;
		for (uint8_t b = 0; b < oppLeadN; ++b) {
			uint8_t oi = oppPlan->indices[b];
			const struct OppMonProfile* om = &ctx->opp[oi];
			int32_t dealt = selfAtkCache[a][b];
			int32_t taken = oppAtkCache[b][a];
			if (dealt > maxDealtLead) maxDealtLead = dealt;
			if (isGmaxVeilLeadMon) {
				if (taken > gmaxVeilMaxTaken) gmaxVeilMaxTaken = taken;
				/* Turn-1 Dynamax doubles HP (effective incoming dmg ~0.55x); only ~2x-HP OHKO threatens. */
				int32_t dmaxTaken = (taken * 55) / 100;
				leadDmgAccum += (dealt - dmaxTaken);
				if (taken >= 185 && !(sm->itemFlags & POKE_AI_IFLAG_FOCUS_SASH) && !(sAb & POKE_AI_AFLAG_SURVIVE_OHKO)) {
					leadDmgAccum -= 22;
				}
			} else {
				leadDmgAccum += (dealt - taken);
				if (taken >= 100 && !(sm->itemFlags & POKE_AI_IFLAG_FOCUS_SASH) && !(sAb & POKE_AI_AFLAG_SURVIVE_OHKO)) {
					leadDmgAccum -= 22;
				}
			}
			if (dealt >= 95 && effSelfSpe > om->estSpeMid) {
				leadDmgAccum += 25; /* Fast OHKO pressure */
			}
			if (effSelfSpe > om->estSpeFast) {
				leadSpeedAccum += 18;
			} else if (effSelfSpe > om->estSpeMid) {
				leadSpeedAccum += 8;
			} else if (sm->moveFlags & POKE_AI_MFLAG_PRIORITY_ATK) {
				leadSpeedAccum += 6;
			} else if (selfLeadTR && baseSpe < om->estSpeSlow) {
				leadSpeedAccum += 12;
			} else {
				leadSpeedAccum -= 10;
			}
			leadPairs++;
		}
		if (maxDealtLead < 65) {
			dualCarryTempo = false;
		}
	}

	/* Attenuate Tailwind lead disruption bonus when the non-TW partner already clearly outspeeds opp leads. */
	bool twRedundant = false;
	if (ctx->isDoubles && selfLeadTW && !oppLeadTR && selfLeadN == 2u) {
		for (uint8_t a = 0; a < selfLeadN; ++a) {
			const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
			if (sm->moveFlags & POKE_AI_MFLAG_TAILWIND) continue;
			uint16_t baseSpe = selfUseForm[a] ? sm->formStats[5] : sm->stats[5];
			uint16_t effSpe = (sm->itemFlags & POKE_AI_IFLAG_CHOICE_SCARF)
				? (uint16_t) ((baseSpe * 3u) / 2u) : baseSpe;
			if (!sm->isPassiveSupport && effSpe > (uint16_t) (oppLeadMaxSpeFast + 15u)) {
				twRedundant = true;
			}
		}
	}

	if (leadPairs > 0) {
		int32_t dmgW = ctx->isDoubles ? w->leadDamageWeight : w->singlesLeadMatchupWeight;
		out.leadScore += ((leadDmgAccum / (int32_t) leadPairs) * dmgW) / 100;
		out.leadScore += ((leadSpeedAccum / (int32_t) leadPairs) * w->leadSpeedWeight) / 40;
	}
	if (dualCarryTempo) {
		out.leadScore += 22; /* High-tempo dual-carry lead bonus */
	}
	if (selfLeadGmaxVeil && gmaxVeilMaxTaken < 185) {
		/* Turn-1 G-Max Aurora Veil (e.g. G-Max Resonance) maximizes team-wide damage reduction
		 * when the G-Max user opens the battle and survives Turn 1 under 2x Dynamax HP. */
		const struct SelfMonProfile* vsm = &ctx->self[selfPlan->indices[bestDmaxPos]];
		int32_t veilLeadBonus = 55;
		if (vsm->itemFlags & POKE_AI_IFLAG_LIGHT_CLAY) {
			veilLeadBonus += 25;
		}
		bool hasCarryTeammate = false;
		for (uint8_t a = 0; a < selfPlan->count; ++a) {
			if (a != bestDmaxPos && !ctx->self[selfPlan->indices[a]].isPassiveSupport) {
				hasCarryTeammate = true;
				break;
			}
		}
		if (hasCarryTeammate) {
			veilLeadBonus += 15;
		}
		out.leadScore += veilLeadBonus;
	}

	if (ctx->isDoubles) {
		if (selfLeadFakeOut && !oppLeadPrioBlock) leadDisruptAccum += 22;
		if (selfLeadIntimidate && oppLeadPhysHeavy && !oppLeadDefiant) leadDisruptAccum += 26;
		if (selfLeadIntimidate && oppLeadDefiant) leadDisruptAccum -= 35;
		if (selfLeadWideGuard && oppLeadSpread) leadDisruptAccum += 24;
		if (selfLeadTW && !oppLeadTR) leadDisruptAccum += (twRedundant ? 14 : 28);
		if (oppLeadTR && (selfLeadTR || (selfPlan->count > 0 && (ctx->self[selfPlan->indices[0]].moveFlags & POKE_AI_MFLAG_TAUNT_DISRUPT)))) {
			leadDisruptAccum += 22; /* Trick Room counterplay on lead */
		}
		if (oppLeadIntimidate) {
			/* Reward Clear Amulet / Clear Body / Defiant / Special leads against Intimidate. */
			for (uint8_t a = 0; a < selfLeadN; ++a) {
				const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
				uint64_t sAb = selfUseForm[a] ? sm->formAbilityFlags : sm->abilityFlags;
				if (sAb & POKE_AI_AFLAG_DEFIANT_COMPETITIVE) leadDisruptAccum += 26;
				else if ((sAb & POKE_AI_AFLAG_CLEAR_BODY_LIKE) || (sm->itemFlags & POKE_AI_IFLAG_CLEAR_AMULET)) leadDisruptAccum += 12;
				else if (sm->physMoveCount > sm->specMoveCount) leadDisruptAccum -= 10;
			}
		}
		out.leadScore += (leadDisruptAccum * w->leadDisruptWeight) / 30;
	}

	/* --- B. Team-Level Type Complement (Defensive Coverage across the chosen set) --- */
	uint8_t oppAttackTypeSeen[POKE_AI_NUM_TYPES];
	memset(oppAttackTypeSeen, 0, sizeof(oppAttackTypeSeen));
	for (uint8_t b = 0; b < oppPlan->count; ++b) {
		const struct OppMonProfile* om = &ctx->opp[oppPlan->indices[b]];
		if (!om->typeHidden) {
			if (om->type1 < POKE_AI_NUM_TYPES) oppAttackTypeSeen[om->type1] = 1u;
			if (om->type2 < POKE_AI_NUM_TYPES) oppAttackTypeSeen[om->type2] = 1u;
		}
		for (uint8_t m = 0; m < om->projMoveCount; ++m) {
			const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(ctx->db, ctx->balanceModeMask, om->projMoves[m]);
			if (mm && mm->category != POKE_AI_CAT_NONE && mm->category != POKE_AI_CAT_STATUS && mm->type < POKE_AI_NUM_TYPES) {
				oppAttackTypeSeen[mm->type] = 1u;
			}
		}
	}

	for (uint8_t atkT = 1u; atkT < POKE_AI_NUM_TYPES; ++atkT) {
		if (!oppAttackTypeSeen[atkT] || atkT == T_MYSTERY || atkT == T_STELLAR) {
			continue;
		}
		uint8_t weakCount = 0;
		uint8_t resistCount = 0;
		for (uint8_t a = 0; a < selfPlan->count; ++a) {
			const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
			uint8_t sT1 = selfUseForm[a] ? sm->formType1 : sm->type1;
			uint8_t sT2 = selfUseForm[a] ? sm->formType2 : sm->type2;
			uint32_t sImmMask = selfUseForm[a] ? sm->formImmuneTypeMask : sm->immuneTypeMask;
			if (HasImmuneType(sImmMask, atkT)) {
				resistCount++;
				continue;
			}
			uint8_t eff = PoketopiaAiTypeEffX4(atkT, sT1, sT2);
			if (eff >= 8u) weakCount++;
			else if (eff <= 2u) resistCount++;
		}
		if (weakCount == selfPlan->count && selfPlan->count >= 2u) {
			out.defenseScore -= w->sharedWeaknessAllPenalty;
		} else if (resistCount == 0u && weakCount * 2u >= selfPlan->count) {
			out.defenseScore -= w->sharedWeaknessMostPenalty;
		}
		if (resistCount >= 1u) {
			out.defenseScore += w->defensiveResistBonus;
		}
	}

	/* Per-member survival check across the whole selected set (including bench slots):
	 * discourages dragging 4x-weak / one-shot liabilities into threatening opponent cores,
	 * while respecting Focus Sash / OHKO-survival traits and fast glass cannons that OHKO first. */
	for (uint8_t a = 0; a < selfPlan->count; ++a) {
		uint8_t si = selfPlan->indices[a];
		const struct SelfMonProfile* sm = &ctx->self[si];
		uint8_t sT1 = selfUseForm[a] ? sm->formType1 : sm->type1;
		uint8_t sT2 = selfUseForm[a] ? sm->formType2 : sm->type2;
		uint32_t sImmMask = selfUseForm[a] ? sm->formImmuneTypeMask : sm->immuneTypeMask;
		uint64_t sAb = selfUseForm[a] ? sm->formAbilityFlags : sm->abilityFlags;
		uint16_t baseSpe = selfUseForm[a] ? sm->formStats[5] : sm->stats[5];
		uint16_t effSelfSpe = (sm->itemFlags & POKE_AI_IFLAG_CHOICE_SCARF)
			? (uint16_t) ((baseSpe * 3u) / 2u)
			: baseSpe;
		bool survivesOhko = ((sm->itemFlags & POKE_AI_IFLAG_FOCUS_SASH) != 0u)
			|| ((sAb & POKE_AI_AFLAG_SURVIVE_OHKO) != 0u);
		int32_t badMatchups = 0;
		for (uint8_t b = 0; b < oppPlan->count; ++b) {
			uint8_t oi = oppPlan->indices[b];
			const struct OppMonProfile* om = &ctx->opp[oi];
			int32_t taken = oppAtkCache[b][a];
			int32_t dealt = selfAtkCache[a][b];
			bool fastThreat = (effSelfSpe > om->estSpeMid) && (dealt >= 85);
			bool quadWeak = false;
			if (!om->typeHidden) {
				if ((om->type1 != T_NONE && !HasImmuneType(sImmMask, om->type1)
						&& PoketopiaAiTypeEffX4(om->type1, sT1, sT2) >= 16u)
					|| (om->type2 != T_NONE && om->type2 != om->type1 && !HasImmuneType(sImmMask, om->type2)
						&& PoketopiaAiTypeEffX4(om->type2, sT1, sT2) >= 16u)) {
					quadWeak = true;
				}
			}
			if (quadWeak) {
				int32_t pen = 22;
				if (survivesOhko) pen = 8;
				if (fastThreat) pen /= 2;
				badMatchups += pen;
			} else if (taken >= 105 && !survivesOhko) {
				badMatchups += fastThreat ? 5 : 12;
			} else if (taken <= 40) {
				badMatchups -= 5;
			}
		}
		out.defenseScore -= badMatchups;
	}

	/* --- C. Offensive Coverage, Wall-Stuck Avoidance & Physical/Special Balance --- */
	uint8_t physOnlyCount = 0;
	uint8_t specOnlyCount = 0;
	for (uint8_t a = 0; a < selfPlan->count; ++a) {
		const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
		if (sm->physMoveCount > 0 && sm->specMoveCount == 0) physOnlyCount++;
		else if (sm->specMoveCount > 0 && sm->physMoveCount == 0) specOnlyCount++;
	}

	bool oppHasPhysWallOrIntim = false;
	bool oppHasSpecWall = false;
	uint16_t oppMaxSpeed = 0;

	for (uint8_t b = 0; b < oppPlan->count; ++b) {
		uint8_t oi = oppPlan->indices[b];
		const struct OppMonProfile* om = &ctx->opp[oi];
		if ((om->roleFlags & POKE_AI_RFLAG_INTIMIDATE) || om->roleScores[POKE_AI_RS_PHYS_BULK] >= 75u) {
			oppHasPhysWallOrIntim = true;
		}
		if (om->roleScores[POKE_AI_RS_SPEC_BULK] >= 75u) {
			oppHasSpecWall = true;
		}
		if (om->estSpeFast > oppMaxSpeed) {
			oppMaxSpeed = om->estSpeFast;
		}

		int32_t bestVsOpp = 0;
		uint8_t strongAnswers = 0;
		for (uint8_t a = 0; a < selfPlan->count; ++a) {
			int32_t pct = selfAtkCache[a][b];
			if (pct > bestVsOpp) bestVsOpp = pct;
			if (pct >= 65) strongAnswers++;
		}
		/* Weight coverage against high-context-threat opponent cores even more strongly. */
		int32_t threatScale = (om->contextThreat >= 75) ? 130 : 100;
		if (bestVsOpp < 35) {
			out.offenseScore -= (w->offenseWallStuckPenalty * threatScale) / 100;
		} else if (strongAnswers >= 1u) {
			out.offenseScore += (w->offenseCoverageBonus * threatScale) / 100;
			if (strongAnswers >= 2u) {
				out.offenseScore += (w->offenseCoverageBonus / 2);
			}
		}
	}

	if (selfPlan->count >= 3u) {
		if (physOnlyCount == selfPlan->count && oppHasPhysWallOrIntim) {
			out.offenseScore -= w->physSpecSkewPenalty;
		} else if (specOnlyCount == selfPlan->count && oppHasSpecWall) {
			out.offenseScore -= w->physSpecSkewPenalty;
		}
	}

	/* --- D. Combo Viability, Disruption Counterplay & Orphan Prevention --- */
	uint32_t memberComboMask[POKE_AI_MAX_PARTY];
	memset(memberComboMask, 0, sizeof(memberComboMask));

	/* Count how heavily opponent's lead disrupts fragile 2-mon active combos. */
	int32_t disruptPressure = 0;
	if (oppLeadFakeOut) disruptPressure += 35;
	if (oppLeadRedirect) disruptPressure += 35;
	if (oppLeadTaunt) disruptPressure += 30;
	if (oppLeadPrioBlock) disruptPressure += 20;

	int32_t antiDisruptRelief = 0;
	if (selfLeadPrioBlock) antiDisruptRelief += 40;
	if (selfLeadAntiFlinch) antiDisruptRelief += 25;
	if (selfLeadAntiTaunt) antiDisruptRelief += 25;
	if (selfLeadRedirect) antiDisruptRelief += 20;

	/* Collect all active pair edges and apply diminishing returns when the same
	 * broad utility/support combo repeats across multiple teammates (prevents
	 * O(12) generic utility stacks from drowning out opponent matchup adaptation). */
	struct ScoredPlanEdge {
		int32_t pts;
		int32_t leadExtra;
		uint32_t comboMask;
	};
	struct ScoredPlanEdge scoredEdges[POKE_AI_MAX_PARTY * POKE_AI_MAX_PARTY];
	uint8_t edgeCount = 0;

	for (uint8_t a = 0; a < selfPlan->count; ++a) {
		for (uint8_t b = 0; b < selfPlan->count; ++b) {
			if (a == b) continue;
			uint8_t sa = selfPlan->indices[a];
			uint8_t sb = selfPlan->indices[b];
			const struct PairEdge* e = &ctx->selfEdge[sa][sb];
			if (e->score <= 0) continue;

			memberComboMask[a] |= e->comboMask;
			memberComboMask[b] |= e->comboMask;
			out.activeComboMask |= e->comboMask;

			int32_t pts = (e->score * w->selfComboFullWeight) / 100;
			int32_t leadExtra = 0;
			bool bothLead = (a < selfLeadN && b < selfLeadN);
			bool immediateDuo = (e->comboMask & (
				POKE_AI_COMBO_BEAT_UP | POKE_AI_COMBO_CRIT_ANGER | POKE_AI_COMBO_SELF_WP
				| POKE_AI_COMBO_SIMPLE_BEAM | POKE_AI_COMBO_ABILITY_SWAP
				| POKE_AI_COMBO_COMMANDER)) != 0u;

			if (ctx->isDoubles && immediateDuo && !bothLead) {
				/* Immediate 2-mon turn-1 combos lose tempo when split between lead and bench. */
				pts = (pts * 45) / 100;
			}

			/* Dampen fragile active combos when opponent's projected lead strongly disrupts them. */
			bool fragileCombo = (e->comboMask & (
				POKE_AI_COMBO_BEAT_UP | POKE_AI_COMBO_CRIT_ANGER | POKE_AI_COMBO_SELF_WP
				| POKE_AI_COMBO_SIMPLE_BEAM | POKE_AI_COMBO_TRICK_ROOM | POKE_AI_COMBO_PERISH_TRAP)) != 0u;
			if (ctx->isDoubles && fragileCombo && disruptPressure > 0) {
				int32_t effDisrupt = disruptPressure;
				/* Beat Up / WP specifically suffer heavily from Follow Me + Fake Out + Psychic Terrain blocking Prankster/prio. */
				if (e->comboMask & (POKE_AI_COMBO_BEAT_UP | POKE_AI_COMBO_SELF_WP)) {
					if (oppLeadRedirect) effDisrupt += 25;
					if (oppLeadFakeOut && !selfLeadAntiFlinch && !selfLeadPrioBlock) effDisrupt += 20;
					if (oppLeadPrioBlock && (ctx->self[sa].abilityFlags & POKE_AI_AFLAG_PRANKSTER)) effDisrupt += 20;
				}
				int32_t relief = (antiDisruptRelief * w->comboAntiDisruptRestorePct) / 100;
				int32_t netDisrupt = ClampI32(effDisrupt - relief, 0, 100);
				int32_t dampenPct = (netDisrupt * w->comboDisruptDampenPct) / 100;
				pts = (pts * (100 - dampenPct)) / 100;
			}

			if (bothLead && e->leadPreferred) {
				int32_t leadBoost = immediateDuo ? (w->selfComboLeadBonusPct + 35) : w->selfComboLeadBonusPct;
				leadExtra = (pts * leadBoost) / 100;
			}

			scoredEdges[edgeCount].pts = pts;
			scoredEdges[edgeCount].leadExtra = leadExtra;
			scoredEdges[edgeCount].comboMask = e->comboMask;
			edgeCount++;
		}
	}

	/* Sort edges descending so the strongest representative of each combo category
	 * receives 100%, a second receives 40%, and further repeats receive 15%. */
	for (uint8_t i = 1; i < edgeCount; ++i) {
		struct ScoredPlanEdge key = scoredEdges[i];
		uint8_t j = i;
		while (j > 0 && (scoredEdges[j - 1].pts + scoredEdges[j - 1].leadExtra) < (key.pts + key.leadExtra)) {
			scoredEdges[j] = scoredEdges[j - 1];
			j--;
		}
		scoredEdges[j] = key;
	}

	uint8_t catSeen[18];
	memset(catSeen, 0, sizeof(catSeen));
	int32_t sigComboSum = 0;
	int32_t utilComboSum = 0;
	int32_t bestUtilLeadExtra = 0;
	for (uint8_t i = 0; i < edgeCount; ++i) {
		uint32_t mask = scoredEdges[i].comboMask;
		uint8_t maxRepeats = 0;
		/* Signature 2-mon win-condition combos never get attenuated by generic utility repeats. */
		bool isSignature = (mask & (
			POKE_AI_COMBO_BEAT_UP | POKE_AI_COMBO_CRIT_ANGER | POKE_AI_COMBO_SELF_WP
			| POKE_AI_COMBO_SIMPLE_BEAM | POKE_AI_COMBO_ABILITY_SWAP | POKE_AI_COMBO_COMMANDER
			| POKE_AI_COMBO_PERISH_TRAP)) != 0u;
		if (!isSignature) {
			for (uint8_t bit = 6u; bit < 18u; ++bit) {
				if (mask & (1u << bit)) {
					if (catSeen[bit] > maxRepeats) {
						maxRepeats = catSeen[bit];
					}
					catSeen[bit]++;
				}
			}
		}
		int32_t scalePct = (maxRepeats == 0u) ? 100 : (maxRepeats == 1u ? 40 : 15);
		int32_t add = (scoredEdges[i].pts * scalePct) / 100;
		if (isSignature) {
			sigComboSum += add + scoredEdges[i].leadExtra;
		} else {
			utilComboSum += add;
			if (scoredEdges[i].leadExtra > bestUtilLeadExtra) {
				bestUtilLeadExtra = scoredEdges[i].leadExtra;
			}
		}
	}
	/* Soft-cap stacked roster utility edges while keeping the single best lead-core ordering bonus intact. */
	if (utilComboSum > 165) {
		utilComboSum = 165 + (utilComboSum - 165) / 3;
	}
	out.comboScore += sigComboSum + utilComboSum + bestUtilLeadExtra;

	/* Contradictory speed control (active Trick Room + Tailwind in the same 4-mon plan). */
	if (ctx->isDoubles
		&& (out.activeComboMask & POKE_AI_COMBO_TRICK_ROOM)
		&& (out.activeComboMask & POKE_AI_COMBO_TAILWIND)) {
		out.comboScore -= 55;
	}

	/* Active Perish Trap + Protect/Fake Out/Pivot stalls out defensive walls without direct damage. */
	if (ctx->isDoubles && (out.activeComboMask & POKE_AI_COMBO_PERISH_TRAP)) {
		uint8_t stallSupport = 0;
		for (uint8_t a = 0; a < selfPlan->count; ++a) {
			const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
			if (sm->moveFlags & (POKE_AI_MFLAG_FAKE_OUT | POKE_AI_MFLAG_PIVOT | POKE_AI_MFLAG_PROTECT)) {
				stallSupport++;
			}
		}
		out.comboScore += (int32_t) stallSupport * 18;
	}

	/* Penalize orphaned combo pieces, reward intrinsic combat power, and guard against
	 * overloading passive supports (especially double-support leads or 1-attack mons in Singles). */
	uint8_t passiveTotal = 0;
	uint8_t passiveLeads = 0;
	bool hasSignatureWinCon = (out.activeComboMask & (
		POKE_AI_COMBO_BEAT_UP | POKE_AI_COMBO_CRIT_ANGER | POKE_AI_COMBO_SELF_WP
		| POKE_AI_COMBO_SIMPLE_BEAM | POKE_AI_COMBO_ABILITY_SWAP | POKE_AI_COMBO_COMMANDER
		| POKE_AI_COMBO_PERISH_TRAP)) != 0u;
	int32_t powerScalePct = ctx->isDoubles ? 80 : 105;

	for (uint8_t a = 0; a < selfPlan->count; ++a) {
		const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
		bool isOrphan = false;
		if (sm->abilityFlags & POKE_AI_AFLAG_COMMANDER) {
			isOrphan = (memberComboMask[a] & POKE_AI_COMBO_COMMANDER) == 0u;
		} else if (sm->abilityFlags & POKE_AI_AFLAG_NEGATIVE_ABILITY) {
			isOrphan = (memberComboMask[a] & POKE_AI_COMBO_ABILITY_SWAP) == 0u;
		} else if (sm->orphanPenalty == 35) {
			isOrphan = (memberComboMask[a] & POKE_AI_COMBO_TRICK_ROOM) == 0u;
		} else if (sm->orphanPenalty > 0) {
			isOrphan = (memberComboMask[a] == 0u);
		}
		if (isOrphan) {
			out.comboScore -= (sm->orphanPenalty * w->selfComboOrphanPenalty) / 100;
		}
		/* Intrinsic unit combat power + active gimmick deltas (1 Mega/DMax per battle) + soft hint. */
		out.comboScore += (sm->baseQuality * powerScalePct) / 100;
		if (selfUseForm[a] && sm->formKind != 0u) {
			int32_t formDelta = (sm->formKind == POKE_AI_FORM_ULTRA_BURST) ? sm->deltaZ : sm->deltaMega;
			out.comboScore += (formDelta * powerScalePct) / 100;
		}
		if (a == bestDmaxPos) {
			/* G-Max Aurora Veil loses much of its team-wide screen tempo if left in the back. */
			if (sm->gmaxEffectClass == POKE_AI_GMAX_AURORA_VEIL && a >= selfLeadN) {
				out.comboScore += (sm->deltaDmax * 55) / 100;
			} else {
				out.comboScore += sm->deltaDmax;
			}
		}
		if (ctx->req->hintCoreMask & (1u << selfPlan->indices[a])) {
			out.comboScore += w->rosterHintBonus;
		}
		/* Soft penalty for explicit bluff/decoy slots: bench neutrally, still pick on extreme counters. */
		if ((ctx->req->selfDecoyMask & POKE_AI_DECOY_MASK_EXPLICIT) != 0u
		 && (ctx->req->selfDecoyMask & (1u << selfPlan->indices[a])) != 0u) {
			out.comboScore -= 65;
			if (a < selfLeadN) {
				out.leadScore -= 25;
			}
		}
		if (sm->isPassiveSupport) {
			passiveTotal++;
			if (a < selfLeadN) passiveLeads++;
		}
		if (!ctx->isDoubles) {
			out.comboScore -= (int32_t) sm->deadDoublesMoveCount * w->singlesDeadDoublesMovePenalty;
			if (sm->abilityFlags & POKE_AI_AFLAG_COMMANDER) {
				out.comboScore -= 140;
			}
		}
	}

	if (!(out.activeComboMask & POKE_AI_COMBO_PERISH_TRAP)) {
		if (ctx->isDoubles) {
			if (passiveLeads >= 2u && !hasSignatureWinCon) {
				out.leadScore -= 70;
			}
			if (passiveTotal >= 3u) {
				out.comboScore -= 110;
			} else if (passiveTotal == 2u && selfPlan->count >= 4u) {
				out.comboScore -= 30;
			}
		} else {
			if (passiveTotal >= 1u) {
				out.comboScore -= (int32_t) passiveTotal * 35;
			}
			if (passiveTotal >= 2u) {
				out.comboScore -= 65;
			}
		}
	}

	/* --- E. Speed Control & Anti-Sweep Safety --- */
	bool hasSpeedAnswer = false;
	bool hasSpeedControl = false;
	for (uint8_t a = 0; a < selfPlan->count; ++a) {
		const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
		uint16_t rawSpe = selfUseForm[a] ? sm->formStats[5] : sm->stats[5];
		uint16_t effSpe = (sm->itemFlags & POKE_AI_IFLAG_CHOICE_SCARF)
			? (uint16_t) ((rawSpe * 3u) / 2u)
			: rawSpe;
		if (effSpe >= oppMaxSpeed) hasSpeedAnswer = true;
		if (sm->moveFlags & (POKE_AI_MFLAG_PRIORITY_ATK | POKE_AI_MFLAG_TAILWIND | POKE_AI_MFLAG_TRICK_ROOM | POKE_AI_MFLAG_SPEED_DROP)) {
			hasSpeedAnswer = true;
		}
		if (sm->moveFlags & (POKE_AI_MFLAG_TAILWIND | POKE_AI_MFLAG_TRICK_ROOM | POKE_AI_MFLAG_SPEED_DROP)) {
			hasSpeedControl = true;
		}
	}
	if (!hasSpeedAnswer && oppMaxSpeed >= 130u) {
		out.leadScore -= w->noSpeedAnswerPenalty;
	}
	if (ctx->isDoubles && hasSpeedControl) {
		out.leadScore += w->speedControlMatchBonus;
	}

	/* Weather counterplay bonus when opponent projects a weather combo. */
	if (oppPlan->comboMask & POKE_AI_COMBO_WEATHER) {
		for (uint8_t a = 0; a < selfPlan->count; ++a) {
			const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
			uint64_t effAb = selfUseForm[a] ? sm->formAbilityFlags : sm->abilityFlags;
			if (effAb & (POKE_AI_AFLAG_SUN_SETTER | POKE_AI_AFLAG_RAIN_SETTER | POKE_AI_AFLAG_SAND_SETTER | POKE_AI_AFLAG_SNOW_SETTER)) {
				out.defenseScore += 28;
				break;
			}
		}
	}

	/* --- F. Type-Intrinsic Mechanics & Threat Immunity Bonuses --- */
	bool oppHasPranksterDisrupt = false;
	bool oppHasPowderUser = false;
	bool oppHasBurnUser = false;
	bool oppHasParaUser = false;
	bool oppHasTrapper = false;

	for (uint8_t b = 0; b < oppPlan->count; ++b) {
		const struct OppMonProfile* om = &ctx->opp[oppPlan->indices[b]];
		if ((om->effAbilityFlags & POKE_AI_AFLAG_PRANKSTER)
			&& (om->roleScores[POKE_AI_RS_SUPPORT] >= 30u || om->roleScores[POKE_AI_RS_DISRUPT] >= 25u
				|| (om->roleFlags & (POKE_AI_RFLAG_TAUNT_USER | POKE_AI_RFLAG_TW_SETTER
					| POKE_AI_RFLAG_SCREENS_USER | POKE_AI_RFLAG_SLEEP_USER)))) {
			oppHasPranksterDisrupt = true;
		}
		if ((om->roleFlags & POKE_AI_RFLAG_SLEEP_USER)
			|| (!om->typeHidden && (om->type1 == T_GRASS || om->type2 == T_GRASS)
				&& (om->roleFlags & POKE_AI_RFLAG_REDIRECTOR))) {
			oppHasPowderUser = true;
		}
		if (!om->typeHidden
			&& (((om->type1 == T_FIRE || om->type2 == T_FIRE)
					&& (om->roleScores[POKE_AI_RS_SUPPORT] >= 35u || om->roleScores[POKE_AI_RS_DISRUPT] >= 35u
						|| (om->roleFlags & POKE_AI_RFLAG_WALL_BULKY)))
				|| ((om->type1 == T_GHOST || om->type2 == T_GHOST)
					&& (om->roleFlags & POKE_AI_RFLAG_WALL_BULKY)))) {
			oppHasBurnUser = true;
		}
		if (((om->effAbilityFlags & POKE_AI_AFLAG_PRANKSTER) && (om->roleFlags & POKE_AI_RFLAG_TAUNT_USER))
			|| (!om->typeHidden && (om->type1 == T_ELECTRIC || om->type2 == T_ELECTRIC)
				&& om->roleScores[POKE_AI_RS_SUPPORT] >= 35u)) {
			oppHasParaUser = true;
		}
		for (uint8_t m = 0; m < om->projMoveCount; ++m) {
			const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(ctx->db, ctx->balanceModeMask, om->projMoves[m]);
			if (!mm) continue;
			if (mm->flags & POKE_AI_MFLAG_BURN) oppHasBurnUser = true;
			if (mm->category == POKE_AI_CAT_STATUS && mm->type == T_ELECTRIC) oppHasParaUser = true;
		}
		if ((om->roleFlags & POKE_AI_RFLAG_PERISH_TRAPPER) || (om->effAbilityFlags & POKE_AI_AFLAG_SHADOW_TRAP)) {
			oppHasTrapper = true;
		}
	}

	int32_t darkBonus = 0;
	int32_t powderBonus = 0;
	int32_t fireBurnBonus = 0;
	int32_t paraBonus = 0;
	bool selfLeadGhost = false;

	for (uint8_t a = 0; a < selfPlan->count; ++a) {
		const struct SelfMonProfile* sm = &ctx->self[selfPlan->indices[a]];
		bool onLead = (a < selfLeadN);
		uint8_t sT1 = selfUseForm[a] ? sm->formType1 : sm->type1;
		uint8_t sT2 = selfUseForm[a] ? sm->formType2 : sm->type2;
		uint64_t sAb = selfUseForm[a] ? sm->formAbilityFlags : sm->abilityFlags;
		if (oppHasPranksterDisrupt && (sT1 == T_DARK || sT2 == T_DARK)) {
			darkBonus += onLead ? 12 : 6;
		}
		if (oppHasPowderUser
			&& (sT1 == T_GRASS || sT2 == T_GRASS
				|| (sAb & POKE_AI_AFLAG_POWDER_IMMUNE)
				|| (sm->itemFlags & POKE_AI_IFLAG_SAFETY_GOGGLES))) {
			powderBonus += 14;
		}
		if (oppHasBurnUser
			&& (sT1 == T_FIRE || sT2 == T_FIRE)
			&& sm->physMoveCount >= sm->specMoveCount && sm->physMoveCount > 0u) {
			fireBurnBonus += 10;
		}
		if (oppHasParaUser
			&& (sT1 == T_ELECTRIC || sT2 == T_ELECTRIC
				|| sT1 == T_GROUND || sT2 == T_GROUND)) {
			paraBonus += 6;
		}
		if (sT1 == T_GHOST || sT2 == T_GHOST) {
			if (onLead) selfLeadGhost = true;
			if (oppHasTrapper) out.defenseScore += 18;
		}
	}

	if (darkBonus > 24) darkBonus = 24;
	if (powderBonus > 28) powderBonus = 28;
	if (fireBurnBonus > 20) fireBurnBonus = 20;
	if (paraBonus > 12) paraBonus = 12;
	out.defenseScore += darkBonus + powderBonus + fireBurnBonus + paraBonus;
	if (oppLeadFakeOut && selfLeadGhost) {
		out.leadScore += 12;
	}

	/* --- G. Self Terastallization Expected Value (1 Tera per battle, scaled conservatively) --- */
	if (AllowTera(ctx)) {
		int32_t bestTera = 0;
		int32_t secondTera = 0;
		for (uint8_t a = 0; a < selfPlan->count; ++a) {
			int32_t tv = CalcSelfTeraValue(
				ctx, selfPlan->indices[a], selfUseForm[a], oppPlan, &field,
				oppHasBurnUser, oppLeadFakeOut, oppHasTrapper, oppHasPowderUser, oppHasPranksterDisrupt, NULL);
			if (tv > bestTera) {
				secondTera = bestTera;
				bestTera = tv;
			} else if (tv > secondTera) {
				secondTera = tv;
			}
		}
		out.comboScore += ((bestTera + secondTera / 4) * 65) / 100;
	}

	out.total = out.leadScore + out.defenseScore + out.offenseScore + out.comboScore;
	return out;
}

/*
 * Applies SplitMix32 finalizer avalanche to a caller-provided seed so sequential
 * counters or low-entropy GBA RNG states spread uniformly across weight buckets.
 *
 * Params:
 *   seed - Non-zero 32-bit caller seed.
 * Returns:
 *   Well-mixed 32-bit unsigned integer for weighted modulo selection.
 */
static uint32_t MixSelectionSeed(uint32_t seed) {
	uint32_t x = seed + 0x9E3779B9u;
	x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
	x = (x ^ (x >> 13)) * 0xC2B2AE35u;
	x ^= (x >> 16);
	return x;
}

/*
 * Computes the bitmask of lead slot indices (top 1 in Singles, top 2 in Doubles)
 * for plan-diversity deduplication across close-margin variants.
 */
static uint8_t PlanLeadMask(const struct PoketopiaAiPlanSummary* plan, bool isDoubles) {
	uint8_t leadN = (isDoubles && plan->count >= 2u) ? 2u : 1u;
	uint8_t mask = 0u;
	for (uint8_t i = 0; i < leadN && i < plan->count; ++i) {
		if (plan->indices[i] < POKE_AI_MAX_PARTY) {
			mask |= (uint8_t) (1u << plan->indices[i]);
		}
	}
	return mask;
}

/*
 * Computes the bitmask of all selected member slot indices in plan.
 */
static uint8_t PlanMemberMask(const struct PoketopiaAiPlanSummary* plan) {
	uint8_t mask = 0u;
	for (uint8_t i = 0; i < plan->count; ++i) {
		if (plan->indices[i] < POKE_AI_MAX_PARTY) {
			mask |= (uint8_t) (1u << plan->indices[i]);
		}
	}
	return mask;
}

/*
 * Selects the final AI plan index from descending-sorted evaluated[0..nSelfPlans-1].
 * Keeps wide-margin winners strictly locked at rank-1; when close-margin alternatives
 * exist within maxGap = clamp(|bestScore| * 5%, 32, 60) and pass the worst-case safety
 * guard, extracts up to 3 diverse candidates (distinct leads first, then distinct
 * backline rosters), applies quadratic gap-decay weights scaled by selectionContext
 * (FIRST_MEETING=0%, LOSS_RETRY=60%, REMATCH_VARIETY=100%), and draws deterministically
 * from selectionSeed.
 *
 * Preconditions:
 *   evaluated != NULL, nSelfPlans >= 1, sorted descending by ComparePlanSummaryDesc.
 * Postconditions:
 *   Writes selected variant rank (0..2), candidate count (1..3), and effective weights.
 * Returns:
 *   Chosen index into evaluated[] (always 0 when selectionSeed == 0 or deterministic).
 */
static uint16_t SelectPlanWithCloseMarginVariety(
	const struct PoketopiaAiPlanSummary* evaluated,
	uint16_t nSelfPlans,
	bool isDoubles,
	uint8_t selectionContext,
	uint32_t selectionSeed,
	uint8_t* outSelectedRank,
	uint8_t* outVariantCount,
	uint16_t outWeights[POKE_AI_MAX_VARIANTS]) {
	/* Default diagnostic outputs to strict rank-1. */
	outWeights[0] = 1000u;
	outWeights[1] = 0u;
	outWeights[2] = 0u;
	*outSelectedRank = 0u;
	*outVariantCount = 1u;

	/* Single evaluated plan has no alternative to consider. */
	if (nSelfPlans <= 1u) {
		return 0u;
	}

	/* Compute sign-safe tolerance window calibrated to empirical 5% score spread [32..60]. */
	int32_t bestFinal = evaluated[0].finalScore;
	int32_t bestWorst = evaluated[0].worstCaseScore;
	int64_t absTop64 = (bestFinal >= 0) ? (int64_t) bestFinal : -(int64_t) bestFinal;
	int32_t pctGap = (int32_t) ((absTop64 * 5) / 100);
	int32_t maxGap = ClampI32(pctGap, 32, 60);
	int32_t maxWorstDrop = maxGap * 2;

	uint16_t candEvalIdx[POKE_AI_MAX_VARIANTS] = { 0u, 0u, 0u };
	uint8_t candLeadMask[POKE_AI_MAX_VARIANTS] = { 0u, 0u, 0u };
	uint8_t candMemberMask[POKE_AI_MAX_VARIANTS] = { 0u, 0u, 0u };
	uint8_t candCount = 1u;
	candLeadMask[0] = PlanLeadMask(&evaluated[0], isDoubles);
	candMemberMask[0] = PlanMemberMask(&evaluated[0]);

	/* Pass 1: prioritize close-margin plans with distinct leads so Turn 1 actually changes. */
	for (uint16_t i = 1u; i < nSelfPlans && candCount < POKE_AI_MAX_VARIANTS; ++i) {
		int32_t diff = bestFinal - evaluated[i].finalScore;
		if (diff >= maxGap) {
			break;
		}
		if (bestWorst - evaluated[i].worstCaseScore > maxWorstDrop) {
			continue;
		}
		uint8_t lm = PlanLeadMask(&evaluated[i], isDoubles);
		bool dupLead = false;
		for (uint8_t c = 0; c < candCount; ++c) {
			if (candLeadMask[c] == lm) {
				dupLead = true;
				break;
			}
		}
		if (dupLead) {
			continue;
		}
		candEvalIdx[candCount] = i;
		candLeadMask[candCount] = lm;
		candMemberMask[candCount] = PlanMemberMask(&evaluated[i]);
		candCount++;
	}

	/* Pass 2: if combo-locked leads leave slots open, fill with distinct backline rosters. */
	for (uint16_t i = 1u; i < nSelfPlans && candCount < POKE_AI_MAX_VARIANTS; ++i) {
		int32_t diff = bestFinal - evaluated[i].finalScore;
		if (diff >= maxGap) {
			break;
		}
		if (bestWorst - evaluated[i].worstCaseScore > maxWorstDrop) {
			continue;
		}
		uint8_t mm = PlanMemberMask(&evaluated[i]);
		bool dupMember = false;
		for (uint8_t c = 0; c < candCount; ++c) {
			if (candMemberMask[c] == mm) {
				dupMember = true;
				break;
			}
		}
		if (dupMember) {
			continue;
		}
		candEvalIdx[candCount] = i;
		candLeadMask[candCount] = PlanLeadMask(&evaluated[i], isDoubles);
		candMemberMask[candCount] = mm;
		candCount++;
	}

	*outVariantCount = candCount;

	/* Resolve context weight multiplier; seed == 0 or unknown/first-meeting stays rank-1. */
	int32_t ctxFactor = 0;
	if (selectionSeed != 0u) {
		if (selectionContext == POKE_AI_SELECT_CTX_LOSS_RETRY) {
			ctxFactor = 600;
		} else if (selectionContext == POKE_AI_SELECT_CTX_REMATCH_VARIETY) {
			ctxFactor = 1000;
		}
	}
	if (ctxFactor == 0 || candCount <= 1u) {
		return 0u;
	}

	/* Compute quadratic gap-decay weights so larger score drops are rarely selected. */
	uint32_t totalW = outWeights[0];
	int32_t denom = maxGap * maxGap;
	for (uint8_t c = 1u; c < candCount; ++c) {
		int32_t diff = bestFinal - evaluated[candEvalIdx[c]].finalScore;
		int32_t rem = maxGap - diff;
		if (rem <= 0) {
			continue;
		}
		int32_t baseW = (1000 * rem * rem) / denom;
		int32_t effW = (baseW * ctxFactor) / 1000;
		uint16_t w = (uint16_t) ClampI32(effW, 0, 1000);
		outWeights[c] = w;
		totalW += w;
	}

	/* No positive alternative weight remains after quadratic decay and context scaling. */
	if (totalW <= outWeights[0]) {
		return 0u;
	}

	/* Draw deterministically from mixed caller seed across cumulative weight intervals. */
	uint32_t roll = MixSelectionSeed(selectionSeed) % totalW;
	uint32_t accum = 0u;
	uint8_t chosenRank = 0u;
	for (uint8_t c = 0; c < candCount; ++c) {
		accum += outWeights[c];
		if (roll < accum) {
			chosenRank = c;
			break;
		}
	}

	*outSelectedRank = chosenRank;
	/* Returns index into evaluated[] matching the drawn variant rank. */
	return candEvalIdx[chosenRank];
}

static int ComparePlanSummaryDesc(const void* lhs, const void* rhs) {
	const struct PoketopiaAiPlanSummary* a = (const struct PoketopiaAiPlanSummary*) lhs;
	const struct PoketopiaAiPlanSummary* b = (const struct PoketopiaAiPlanSummary*) rhs;
	if (a->finalScore != b->finalScore) {
		return (b->finalScore > a->finalScore) ? 1 : -1;
	}
	if (a->worstCaseScore != b->worstCaseScore) {
		return (b->worstCaseScore > a->worstCaseScore) ? 1 : -1;
	}
	/* Strict deterministic lexicographic tie-break by selected slot indices. */
	uint8_t n = (a->count < b->count) ? a->count : b->count;
	for (uint8_t i = 0; i < n; ++i) {
		if (a->indices[i] != b->indices[i]) {
			return (a->indices[i] < b->indices[i]) ? -1 : 1;
		}
	}
	return 0;
}

bool PoketopiaAiSelectTeam(
	const struct PoketopiaAiDatabase* db,
	const struct PoketopiaAiSelectRequest* req,
	struct PoketopiaAiSelectResult* out) {
	/* Guard: require valid loaded database, request, and output buffer. */
	if (!db || !db->loaded || !req || !out) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	/* Default gimmickPlan slots to POKE_AI_SLOT_NONE (0xFF) so unchosen gimmicks are unambiguous. */
	out->gimmickPlan.recMegaSlot = POKE_AI_SLOT_NONE;
	out->gimmickPlan.recDmaxSlot = POKE_AI_SLOT_NONE;
	out->gimmickPlan.recTeraSlot = POKE_AI_SLOT_NONE;
	out->gimmickPlan.recZSlot = POKE_AI_SLOT_NONE;
	out->gimmickPlan.recTeraIntent = POKE_AI_TERA_INTENT_AUTO;
	out->gimmickPlan.oppPrimaryMegaIdx = POKE_AI_SLOT_NONE;
	out->gimmickPlan.oppPrimaryDmaxIdx = POKE_AI_SLOT_NONE;
	out->gimmickPlan.oppPrimaryTeraIdx = POKE_AI_SLOT_NONE;
	if (req->selfCount == 0 || req->selfCount > POKE_AI_MAX_PARTY
		|| req->oppCount == 0 || req->oppCount > POKE_AI_MAX_PARTY) {
		return false;
	}

	struct RosterContext ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.db = db;
	ctx.req = req;
	ctx.isDoubles = (req->format == POKE_AI_FORMAT_DOUBLES);
	ctx.effGimmickMask = (req->allowedGimmickMask & POKE_AI_GIMMICK_MASK_EXPLICIT)
		? (req->allowedGimmickMask & POKE_AI_GIMMICK_ALL)
		: POKE_AI_GIMMICK_ALL;
	ctx.balanceModeMask = req->balanceModeMask;
	ctx.oppPrimaryMegaIdx = POKE_AI_SLOT_NONE;
	ctx.oppPrimaryDmaxIdx = POKE_AI_SLOT_NONE;
	ctx.oppPrimaryTeraIdx = POKE_AI_SLOT_NONE;

	uint8_t defaultPick = ctx.isDoubles ? 4u : 3u;
	ctx.pickCount = (req->pickCount > 0u) ? req->pickCount : defaultPick;
	if (ctx.pickCount > req->selfCount) {
		ctx.pickCount = req->selfCount;
	}

	/* Stage 1 & 2: Full self analysis + strictly public opponent context inference. */
	AnalyzeSelfParty(&ctx);
	AnalyzeOpponentParty(&ctx);

	/* Stage 3: Project opponent's Top-K likely team-preview plans. */
	GenerateOpponentTopPlans(&ctx);
	if (ctx.oppPlanCount == 0) {
		return false;
	}

	/* Stage 4: Exhaustively evaluate all valid AI selection plans against Top-K opponent plans. */
	struct SelectionPlan selfPlans[POKE_AI_MAX_PLANS];
	uint16_t nSelfPlans = EnumeratePlans(req->selfCount, ctx.pickCount, ctx.isDoubles, selfPlans, POKE_AI_MAX_PLANS);
	if (nSelfPlans == 0) {
		return false;
	}

	struct PoketopiaAiPlanSummary evaluated[POKE_AI_MAX_PLANS];
	const int32_t wExp = db->weights.expectedWeightPct;
	const int32_t wWorst = db->weights.worstCaseWeightPct;
	const int32_t wSum = (wExp + wWorst > 0) ? (wExp + wWorst) : 100;

	for (uint16_t p = 0; p < nSelfPlans; ++p) {
		struct PoketopiaAiPlanSummary* sum = &evaluated[p];
		memset(sum, 0, sizeof(*sum));
		sum->count = selfPlans[p].count;
		memcpy(sum->indices, selfPlans[p].indices, sum->count);

		int64_t expAccum = 0;
		int64_t leadAccum = 0;
		int64_t defAccum = 0;
		int64_t offAccum = 0;
		int64_t comboAccum = 0;
		int32_t worst = INT32_MAX;

		for (uint8_t k = 0; k < ctx.oppPlanCount; ++k) {
			struct MatchupBreakdown mb = EvaluateMatchup(&ctx, &selfPlans[p], &ctx.oppPlans[k]);
			int64_t wk = ctx.oppPlans[k].weightPermille;
			expAccum += (int64_t) mb.total * wk;
			leadAccum += (int64_t) mb.leadScore * wk;
			defAccum += (int64_t) mb.defenseScore * wk;
			offAccum += (int64_t) mb.offenseScore * wk;
			comboAccum += (int64_t) mb.comboScore * wk;
			if (mb.total < worst) worst = mb.total;
			sum->activeComboMask |= mb.activeComboMask;
		}

		sum->expectedScore = (int32_t) (expAccum / 1000);
		sum->worstCaseScore = worst;
		sum->leadAvg = (int32_t) (leadAccum / 1000);
		sum->defenseAvg = (int32_t) (defAccum / 1000);
		sum->offenseAvg = (int32_t) (offAccum / 1000);
		sum->comboAvg = (int32_t) (comboAccum / 1000);
		sum->finalScore = (sum->expectedScore * wExp + sum->worstCaseScore * wWorst) / wSum;
	}

	/* Anti-whiff guarantee: when explicit AI passive eligibility mask is non-zero,
	 * restrict candidate plans to those including at least one passive-eligible slot. */
	if ((req->selfPassiveEligibleMask & POKE_AI_PASSIVE_MASK_EXPLICIT) != 0u
		&& (req->selfPassiveEligibleMask & 0x3Fu) != 0u) {
		uint8_t eligMask = (uint8_t) (req->selfPassiveEligibleMask & 0x3Fu);
		uint16_t kept = 0u;
		for (uint16_t p = 0; p < nSelfPlans; ++p) {
			bool hasElig = false;
			for (uint8_t s = 0; s < evaluated[p].count; ++s) {
				if (evaluated[p].indices[s] < POKE_AI_MAX_PARTY
					&& (eligMask & (1u << evaluated[p].indices[s])) != 0u) {
					hasElig = true;
					break;
				}
			}
			if (hasElig) {
				if (kept != p) {
					evaluated[kept] = evaluated[p];
				}
				kept++;
			}
		}
		if (kept > 0u) {
			nSelfPlans = kept;
		}
	}

	/* Stage 5: Sort deterministically, then apply optional close-margin weighted draw. */
	qsort(evaluated, nSelfPlans, sizeof(evaluated[0]), ComparePlanSummaryDesc);

	uint16_t chosenEvalIdx = SelectPlanWithCloseMarginVariety(
		evaluated,
		nSelfPlans,
		ctx.isDoubles,
		req->selectionContext,
		req->selectionSeed,
		&out->selectedVariantRank,
		&out->variantCandidateCount,
		out->variantWeights);

	out->ok = true;
	out->outCount = evaluated[chosenEvalIdx].count;
	memcpy(out->outIndices, evaluated[chosenEvalIdx].indices, out->outCount);

	/* Singles Ace ordering: move strongest backline closer to last slot when requested. */
	if (!ctx.isDoubles && req->aceReserveLast && out->outCount >= 3u) {
		uint8_t bestBenchPos = 1u;
		int32_t bestBenchQ = ctx.self[out->outIndices[1]].baseQuality;
		for (uint8_t i = 2u; i < out->outCount; ++i) {
			if (ctx.self[out->outIndices[i]].baseQuality > bestBenchQ) {
				bestBenchQ = ctx.self[out->outIndices[i]].baseQuality;
				bestBenchPos = i;
			}
		}
		uint8_t aceSlot = out->outIndices[bestBenchPos];
		for (uint8_t i = bestBenchPos; i + 1u < out->outCount; ++i) {
			out->outIndices[i] = out->outIndices[i + 1u];
		}
		out->outIndices[out->outCount - 1u] = aceSlot;
	}

	/* Populate final gimmickPlan strictly AFTER aceReserveLast reordering so rec*Slot
	 * always indexes the final out->outIndices[0..out->outCount-1] positions. */
	struct SelectionPlan finalPlan;
	memset(&finalPlan, 0, sizeof(finalPlan));
	finalPlan.count = out->outCount;
	memcpy(finalPlan.indices, out->outIndices, out->outCount);

	bool finalUseForm[POKE_AI_MAX_PARTY];
	uint8_t recMegaPos = POKE_AI_SLOT_NONE;
	uint8_t recDmaxPos = POKE_AI_SLOT_NONE;
	uint8_t recZPos = POKE_AI_SLOT_NONE;
	ResolveSelfPlanForms(&ctx, &finalPlan, finalUseForm, &recMegaPos, &recDmaxPos, &recZPos);
	out->gimmickPlan.recMegaSlot = recMegaPos;
	out->gimmickPlan.recDmaxSlot = recDmaxPos;
	out->gimmickPlan.recZSlot = recZPos;
	out->gimmickPlan.oppPrimaryMegaIdx = ctx.oppPrimaryMegaIdx;
	out->gimmickPlan.oppPrimaryDmaxIdx = ctx.oppPrimaryDmaxIdx;
	out->gimmickPlan.oppPrimaryTeraIdx = ctx.oppPrimaryTeraIdx;

	if (AllowTera(&ctx)) {
		int32_t bestWeightedTera = 0;
		uint8_t bestTeraSlot = POKE_AI_SLOT_NONE;
		uint8_t bestTeraIntent = POKE_AI_TERA_INTENT_AUTO;

		for (uint8_t slot = 0; slot < finalPlan.count; ++slot) {
			uint8_t si = finalPlan.indices[slot];
			int64_t weightedSum = 0;
			uint8_t primaryIntent = POKE_AI_TERA_INTENT_AUTO;
			for (uint8_t k = 0; k < ctx.oppPlanCount; ++k) {
				const struct PoketopiaAiOppPlanSummary* op = &ctx.oppPlans[k];
				struct FieldState fs = ComputePlanFieldState(&ctx, &finalPlan, finalUseForm, op);
				bool oBurn = false, oFake = false, oTrap = false, oPowd = false, oPrank = false;
				uint8_t oLeadN = ctx.isDoubles ? (op->count >= 2u ? 2u : op->count) : 1u;
				for (uint8_t b = 0; b < op->count; ++b) {
					const struct OppMonProfile* om = &ctx.opp[op->indices[b]];
					if (b < oLeadN && (om->roleFlags & POKE_AI_RFLAG_FAKE_OUT_USER)) oFake = true;
					if ((om->effAbilityFlags & POKE_AI_AFLAG_PRANKSTER)
						&& (om->roleScores[POKE_AI_RS_SUPPORT] >= 30u || om->roleScores[POKE_AI_RS_DISRUPT] >= 25u
							|| (om->roleFlags & (POKE_AI_RFLAG_TAUNT_USER | POKE_AI_RFLAG_TW_SETTER
								| POKE_AI_RFLAG_SCREENS_USER | POKE_AI_RFLAG_SLEEP_USER)))) oPrank = true;
					if ((om->roleFlags & POKE_AI_RFLAG_SLEEP_USER)
						|| (!om->typeHidden && (om->type1 == T_GRASS || om->type2 == T_GRASS)
							&& (om->roleFlags & POKE_AI_RFLAG_REDIRECTOR))) oPowd = true;
					if (!om->typeHidden
						&& (((om->type1 == T_FIRE || om->type2 == T_FIRE)
								&& (om->roleScores[POKE_AI_RS_SUPPORT] >= 35u || om->roleScores[POKE_AI_RS_DISRUPT] >= 35u
									|| (om->roleFlags & POKE_AI_RFLAG_WALL_BULKY)))
							|| ((om->type1 == T_GHOST || om->type2 == T_GHOST)
								&& (om->roleFlags & POKE_AI_RFLAG_WALL_BULKY)))) oBurn = true;
					if ((om->roleFlags & POKE_AI_RFLAG_PERISH_TRAPPER) || (om->effAbilityFlags & POKE_AI_AFLAG_SHADOW_TRAP)) oTrap = true;
				}
				uint8_t intent = POKE_AI_TERA_INTENT_AUTO;
				int32_t tv = CalcSelfTeraValue(&ctx, si, finalUseForm[slot], op, &fs, oBurn, oFake, oTrap, oPowd, oPrank, &intent);
				weightedSum += (int64_t) tv * op->weightPermille;
				if (k == 0u) primaryIntent = intent;
			}
			int32_t avgTera = (int32_t) (weightedSum / 1000);
			if (avgTera > bestWeightedTera) {
				bestWeightedTera = avgTera;
				bestTeraSlot = slot;
				bestTeraIntent = primaryIntent;
			}
		}
		out->gimmickPlan.recTeraSlot = bestTeraSlot;
		out->gimmickPlan.recTeraIntent = bestTeraIntent;
	}

	/* Populate diagnostic report fields. */
	out->detectedSelfComboMask = ctx.detectedSelfComboMask;
	out->detectedOppComboMask = ctx.detectedOppComboMask;
	for (uint8_t i = 0; i < req->oppCount && i < POKE_AI_MAX_PARTY; ++i) {
		out->oppContextThreat[i] = ctx.opp[i].contextThreat;
		out->oppComplementScore[i] = ctx.opp[i].complementScore;
		out->oppPrimaryAbility[i] = ctx.opp[i].primaryAbility;
		out->oppPredTera[i][0] = ctx.opp[i].predTera[0];
		out->oppPredTera[i][1] = ctx.opp[i].predTera[1];
	}
	out->oppTopPlanCount = ctx.oppPlanCount;
	memcpy(out->oppTopPlans, ctx.oppPlans, ctx.oppPlanCount * sizeof(ctx.oppPlans[0]));
	out->rankedSelfPlanCount = (nSelfPlans < 5u) ? (uint8_t) nSelfPlans : 5u;
	memcpy(out->topSelfPlans, evaluated, out->rankedSelfPlanCount * sizeof(evaluated[0]));
	out->totalSelfPlansEvaluated = nSelfPlans;

	/* Deterministic rank-1 selection succeeded. */
	return true;
}

void PoketopiaAiFormatComboMask(uint32_t comboMask, char* buf, size_t bufSize) {
	if (!buf || bufSize == 0) {
		return;
	}
	static const struct {
		uint32_t bit;
		const char* label;
	} kNames[] = {
		{ POKE_AI_COMBO_BEAT_UP, "BeatUp" },
		{ POKE_AI_COMBO_CRIT_ANGER, "CritAnger" },
		{ POKE_AI_COMBO_SELF_WP, "SelfWP" },
		{ POKE_AI_COMBO_SIMPLE_BEAM, "SimpleBeam" },
		{ POKE_AI_COMBO_ABILITY_SWAP, "AbilitySwap" },
		{ POKE_AI_COMBO_COMMANDER, "Commander" },
		{ POKE_AI_COMBO_TRICK_ROOM, "TrickRoom" },
		{ POKE_AI_COMBO_TAILWIND, "Tailwind" },
		{ POKE_AI_COMBO_WEATHER, "Weather" },
		{ POKE_AI_COMBO_TERRAIN, "Terrain" },
		{ POKE_AI_COMBO_REDIRECT_SETUP, "RedirectSetup" },
		{ POKE_AI_COMBO_FAKE_OUT_SETUP, "FakeOutSetup" },
		{ POKE_AI_COMBO_SCREENS_SETUP, "ScreensSetup" },
		{ POKE_AI_COMBO_PERISH_TRAP, "PerishTrap" },
		{ POKE_AI_COMBO_SPREAD_IMMUNE, "SpreadImmune" },
		{ POKE_AI_COMBO_PIVOT_CYCLE, "PivotCycle" },
		{ POKE_AI_COMBO_ALLY_BOOST, "AllyBoost" },
		{ POKE_AI_COMBO_PAIR_OVERRIDE, "PairOverride" },
	};
	buf[0] = '\0';
	size_t used = 0;
	for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); ++i) {
		if (!(comboMask & kNames[i].bit)) continue;
		int written = snprintf(buf + used, bufSize - used, "%s%s", used > 0 ? "," : "", kNames[i].label);
		if (written < 0) break;
		used += (size_t) written;
		if (used >= bufSize) {
			buf[bufSize - 1] = '\0';
			break;
		}
	}
	if (used == 0) {
		snprintf(buf, bufSize, "None");
	}
}
