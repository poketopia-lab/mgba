/* Copyright (c) 2026 Poketopia Lab
 *
 * Standalone CLI harness for offline verification & tuning of poketopia_ai_select.c.
 *
 * Usage:
 *   poketopia_select_cli --assets <dir> [--no-overrides] < scenario.txt
 *
 * Input format (tab-separated lines):
 *   FORMAT <0=singles|1=doubles>
 *   PICK <1..6>
 *   HINT <hex_mask>
 *   GIMMICKS <hex_mask>
 *   ACE <0|1>
 *   BALANCE_MASK <val> (decimal or 0x hex bitmask into req.balanceModeMask)
 *   SELF <species> <item> <ability> <m1> <m2> <m3> <m4> <tera> <lv> <hp> <atk> <def> <spa> <spd> <spe> [gimmick_flags_hex]
 *   OPP  <species> <type1> <type2> <policy:0=pub,1=base,2=hidden> <lv>
 */
#define _POSIX_C_SOURCE 199309L

#include <mgba/internal/gba/poketopia_ai_select.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void PrintCompactBatchJsonLine(const struct PoketopiaAiSelectResult* res, double elapsedUs) {
	char selfCombo[256];
	char oppCombo[256];
	char planCombo[256];
	PoketopiaAiFormatComboMask(res->detectedSelfComboMask, selfCombo, sizeof(selfCombo));
	PoketopiaAiFormatComboMask(res->detectedOppComboMask, oppCombo, sizeof(oppCombo));
	if (res->rankedSelfPlanCount > 0) {
		PoketopiaAiFormatComboMask(res->topSelfPlans[0].activeComboMask, planCombo, sizeof(planCombo));
	} else {
		planCombo[0] = '\0';
	}

	printf("{\"ok\":%s,\"outCount\":%u,\"outIndices\":[", res->ok ? "true" : "false", res->outCount);
	for (uint8_t i = 0; i < res->outCount; ++i) {
		printf("%s%u", i > 0 ? "," : "", res->outIndices[i]);
	}
	printf("],\"plans\":%u,\"us\":%.1f,\"selfCombo\":\"%s\",\"oppCombo\":\"%s\",\"planCombo\":\"%s\"",
		res->totalSelfPlansEvaluated, elapsedUs, selfCombo, oppCombo, planCombo);
	if (res->rankedSelfPlanCount > 0) {
		const struct PoketopiaAiPlanSummary* sp = &res->topSelfPlans[0];
		printf(",\"final\":%d,\"expected\":%d,\"worst\":%d,\"lead\":%d,\"defense\":%d,\"offense\":%d,\"combo\":%d",
			sp->finalScore, sp->expectedScore, sp->worstCaseScore,
			sp->leadAvg, sp->defenseAvg, sp->offenseAvg, sp->comboAvg);
	}
	printf(",\"gimmickPlan\":[%u,%u,%u,%u]",
		res->gimmickPlan.recMegaSlot,
		res->gimmickPlan.recDmaxSlot,
		res->gimmickPlan.recTeraSlot,
		res->gimmickPlan.recZSlot);
	printf("}\n");
}

static void PrintJsonResult(const struct PoketopiaAiSelectResult* res) {
	char selfCombo[256];
	char oppCombo[256];
	PoketopiaAiFormatComboMask(res->detectedSelfComboMask, selfCombo, sizeof(selfCombo));
	PoketopiaAiFormatComboMask(res->detectedOppComboMask, oppCombo, sizeof(oppCombo));

	printf("{\n");
	printf("  \"ok\": %s,\n", res->ok ? "true" : "false");
	printf("  \"outCount\": %u,\n", res->outCount);
	printf("  \"outIndices\": [");
	for (uint8_t i = 0; i < res->outCount; ++i) {
		printf("%s%u", i > 0 ? ", " : "", res->outIndices[i]);
	}
	printf("],\n");
	printf("  \"totalSelfPlansEvaluated\": %u,\n", res->totalSelfPlansEvaluated);
	printf("  \"selectedVariantRank\": %u,\n", res->selectedVariantRank);
	printf("  \"variantCandidateCount\": %u,\n", res->variantCandidateCount);
	printf("  \"variantWeights\": [%u, %u, %u],\n",
		res->variantWeights[0], res->variantWeights[1], res->variantWeights[2]);
	printf("  \"detectedSelfCombo\": \"%s\",\n", selfCombo);
	printf("  \"detectedOppCombo\": \"%s\",\n", oppCombo);
	printf("  \"gimmickPlan\": {\"recMegaSlot\": %u, \"recDmaxSlot\": %u, \"recTeraSlot\": %u, \"recZSlot\": %u, \"recTeraIntent\": %u, \"oppPrimaryMegaIdx\": %u, \"oppPrimaryDmaxIdx\": %u, \"oppPrimaryTeraIdx\": %u},\n",
		res->gimmickPlan.recMegaSlot,
		res->gimmickPlan.recDmaxSlot,
		res->gimmickPlan.recTeraSlot,
		res->gimmickPlan.recZSlot,
		res->gimmickPlan.recTeraIntent,
		res->gimmickPlan.oppPrimaryMegaIdx,
		res->gimmickPlan.oppPrimaryDmaxIdx,
		res->gimmickPlan.oppPrimaryTeraIdx);

	printf("  \"oppContextThreat\": [");
	for (uint8_t i = 0; i < POKE_AI_MAX_PARTY; ++i) {
		printf("%s%d", i > 0 ? ", " : "", res->oppContextThreat[i]);
	}
	printf("],\n");

	printf("  \"oppComplementScore\": [");
	for (uint8_t i = 0; i < POKE_AI_MAX_PARTY; ++i) {
		printf("%s%d", i > 0 ? ", " : "", res->oppComplementScore[i]);
	}
	printf("],\n");

	printf("  \"oppPrimaryAbility\": [");
	for (uint8_t i = 0; i < POKE_AI_MAX_PARTY; ++i) {
		printf("%s%u", i > 0 ? ", " : "", res->oppPrimaryAbility[i]);
	}
	printf("],\n");

	printf("  \"oppPredTera\": [");
	for (uint8_t i = 0; i < POKE_AI_MAX_PARTY; ++i) {
		printf("%s[%u, %u]", i > 0 ? ", " : "", res->oppPredTera[i][0], res->oppPredTera[i][1]);
	}
	printf("],\n");

	printf("  \"oppTopPlans\": [\n");
	for (uint8_t k = 0; k < res->oppTopPlanCount; ++k) {
		const struct PoketopiaAiOppPlanSummary* op = &res->oppTopPlans[k];
		char cbuf[192];
		PoketopiaAiFormatComboMask(op->comboMask, cbuf, sizeof(cbuf));
		printf("    {\"indices\": [");
		for (uint8_t i = 0; i < op->count; ++i) {
			printf("%s%u", i > 0 ? ", " : "", op->indices[i]);
		}
		printf("], \"score\": %d, \"weightPermille\": %d, \"combo\": \"%s\"}%s\n",
			op->planScore, op->weightPermille, cbuf,
			(k + 1u < res->oppTopPlanCount) ? "," : "");
	}
	printf("  ],\n");

	printf("  \"topSelfPlans\": [\n");
	for (uint8_t k = 0; k < res->rankedSelfPlanCount; ++k) {
		const struct PoketopiaAiPlanSummary* sp = &res->topSelfPlans[k];
		char cbuf[192];
		PoketopiaAiFormatComboMask(sp->activeComboMask, cbuf, sizeof(cbuf));
		printf("    {\"indices\": [");
		for (uint8_t i = 0; i < sp->count; ++i) {
			printf("%s%u", i > 0 ? ", " : "", sp->indices[i]);
		}
		printf("], \"final\": %d, \"expected\": %d, \"worst\": %d, \"lead\": %d, \"defense\": %d, \"offense\": %d, \"combo\": %d, \"comboTags\": \"%s\"}%s\n",
			sp->finalScore, sp->expectedScore, sp->worstCaseScore,
			sp->leadAvg, sp->defenseAvg, sp->offenseAvg, sp->comboAvg, cbuf,
			(k + 1u < res->rankedSelfPlanCount) ? "," : "");
	}
	printf("  ]\n");
	printf("}\n");
}

int main(int argc, char** argv) {
	const char* assetsDir = NULL;
	bool loadOverrides = true;
	bool batchMode = false;

	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
			assetsDir = argv[++i];
		} else if (strcmp(argv[i], "--no-overrides") == 0) {
			loadOverrides = false;
		} else if (strcmp(argv[i], "--batch") == 0) {
			batchMode = true;
		}
	}
	if (!assetsDir) {
		fprintf(stderr, "Usage: %s --assets <dir> [--no-overrides] [--batch]\n", argv[0]);
		return 2;
	}

	struct PoketopiaAiDatabase db;
	if (!PoketopiaAiDbInit(&db, assetsDir, loadOverrides)) {
		fprintf(stderr, "Failed to load AI metadata from %s\n", assetsDir);
		return 1;
	}

	struct PoketopiaAiSelectRequest req;
	memset(&req, 0, sizeof(req));
	req.format = POKE_AI_FORMAT_DOUBLES;

	char line[512];
	while (fgets(line, sizeof(line), stdin)) {
		if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') {
			continue;
		}
		if (batchMode && strncmp(line, "RUN", 3) == 0) {
			struct timespec t0, t1;
			clock_gettime(CLOCK_MONOTONIC, &t0);
			struct PoketopiaAiSelectResult res;
			bool ok = PoketopiaAiSelectTeam(&db, &req, &res);
			clock_gettime(CLOCK_MONOTONIC, &t1);
			double us = (double) (t1.tv_sec - t0.tv_sec) * 1e6 + (double) (t1.tv_nsec - t0.tv_nsec) * 1e-3;
			if (!ok) {
				memset(&res, 0, sizeof(res));
			}
			PrintCompactBatchJsonLine(&res, us);
			memset(&req, 0, sizeof(req));
			req.format = POKE_AI_FORMAT_DOUBLES;
			continue;
		}
		unsigned u1 = 0, u2 = 0, u3 = 0, u4 = 0, u5 = 0, u6 = 0, u7 = 0, u8 = 0, u9 = 0;
		unsigned u10 = 0, u11 = 0, u12 = 0, u13 = 0, u14 = 0, u15 = 0, u16_flags = 0;
		if (sscanf(line, "FORMAT %u", &u1) == 1) {
			req.format = (uint8_t) u1;
		} else if (sscanf(line, "PICK %u", &u1) == 1) {
			req.pickCount = (uint8_t) u1;
		} else if (sscanf(line, "HINT %x", &u1) == 1) {
			req.hintCoreMask = (uint8_t) u1;
		} else if (sscanf(line, "GIMMICKS %x", &u1) == 1) {
			req.allowedGimmickMask = (uint8_t) u1;
		} else if (strncmp(line, "BALANCE_MASK", 12) == 0 && (line[12] == ' ' || line[12] == '\t')) {
			/* Parse decimal or 0x-prefixed hex balance mask; reset occurs on RUN memset. */
			char* endp = NULL;
			unsigned long mask = strtoul(line + 12, &endp, 0);
			if (endp != line + 12) {
				req.balanceModeMask = (uint8_t) (mask & 0xFFu);
			}
		} else if (sscanf(line, "ACE %u", &u1) == 1) {
			req.aceReserveLast = (uint8_t) u1;
		} else if (sscanf(line, "SELECTION_CTX %u", &u1) == 1) {
			req.selectionContext = (uint8_t) u1;
		} else if (strncmp(line, "SELECTION_SEED", 14) == 0 && (line[14] == ' ' || line[14] == '\t')) {
			char* endp = NULL;
			unsigned long seed = strtoul(line + 14, &endp, 0);
			if (endp != line + 14) {
				req.selectionSeed = (uint32_t) seed;
			}
		} else if (strncmp(line, "SELF_PASSIVE_MASK", 17) == 0 && (line[17] == ' ' || line[17] == '\t')) {
			char* endp = NULL;
			unsigned long mask = strtoul(line + 17, &endp, 0);
			if (endp != line + 17) {
				req.selfPassiveEligibleMask = (uint8_t) (mask & 0xFFu);
			}
		} else if (strncmp(line, "OPP_PASSIVE_MASK", 16) == 0 && (line[16] == ' ' || line[16] == '\t')) {
			char* endp = NULL;
			unsigned long mask = strtoul(line + 16, &endp, 0);
			if (endp != line + 16) {
				req.oppPassiveEligibleMask = (uint8_t) (mask & 0xFFu);
			}
		} else if (strncmp(line, "SELF_DECOY_MASK", 15) == 0 && (line[15] == ' ' || line[15] == '\t')) {
			char* endp = NULL;
			unsigned long mask = strtoul(line + 15, &endp, 0);
			if (endp != line + 15) {
				req.selfDecoyMask = (uint8_t) (mask & 0xFFu);
			}
		} else if (strncmp(line, "SHEET_FLAGS", 11) == 0 && (line[11] == ' ' || line[11] == '\t')) {
			char* endp = NULL;
			unsigned long mask = strtoul(line + 11, &endp, 0);
			if (endp != line + 11) {
				req.sheetFlags = (uint8_t) (mask & 0xFFu);
			}
		} else if (strncmp(line, "BO3_PREV_PICKED", 15) == 0 && (line[15] == ' ' || line[15] == '\t')) {
			char* endp = NULL;
			unsigned long mask = strtoul(line + 15, &endp, 0);
			if (endp != line + 15) {
				req.bo3PrevOppPickedMask = (uint8_t) (mask & 0xFFu);
			}
		} else if (strncmp(line, "BO3_PREV_LEAD", 13) == 0 && (line[13] == ' ' || line[13] == '\t')) {
			char* endp = NULL;
			unsigned long mask = strtoul(line + 13, &endp, 0);
			if (endp != line + 13) {
				req.bo3PrevOppLeadMask = (uint8_t) (mask & 0xFFu);
			}
		} else if (strncmp(line, "OPP_OTS ", 8) == 0) {
			int n = sscanf(line + 8, "%u %u %u %u %u %u %u %u %u %x %x",
				&u1, &u2, &u3, &u4, &u5, &u6, &u7, &u8, &u9, &u10, &u11);
			if (n >= 7 && u1 < POKE_AI_MAX_PARTY) {
				struct PoketopiaAiMonOts* ot = &req.oppOts[u1];
				ot->item = (uint16_t) u2;
				ot->ability = (uint16_t) u3;
				ot->moves[0] = (uint16_t) u4;
				ot->moves[1] = (uint16_t) u5;
				ot->moves[2] = (uint16_t) u6;
				ot->moves[3] = (uint16_t) u7;
				ot->teraType = (uint8_t) (n >= 8 ? u8 : 0u);
				ot->nature = (uint8_t) (n >= 9 ? u9 : 0u);
				ot->gimmickFlags = (uint8_t) (n >= 10 ? u10 : 0u);
				ot->flags = (uint8_t) (n >= 11 ? u11 : POKE_AI_SELECT_OTS_FLAG_VALID);
			}
		} else if (strncmp(line, "SELF ", 5) == 0 && req.selfCount < POKE_AI_MAX_PARTY) {
			int n = sscanf(line + 5, "%u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %x",
				&u1, &u2, &u3, &u4, &u5, &u6, &u7, &u8, &u9, &u10, &u11, &u12, &u13, &u14, &u15, &u16_flags);
			if (n >= 7) {
				struct PoketopiaAiMonFull* m = &req.selfParty[req.selfCount++];
				m->species = (uint16_t) u1;
				m->item = (uint16_t) u2;
				m->ability = (uint16_t) u3;
				m->moves[0] = (uint16_t) u4;
				m->moves[1] = (uint16_t) u5;
				m->moves[2] = (uint16_t) u6;
				m->moves[3] = (uint16_t) u7;
				m->teraType = (uint8_t) (n >= 8 ? u8 : 0u);
				m->level = (uint8_t) (n >= 9 ? u9 : 50u);
				if (n >= 15) {
					m->stats[0] = (uint16_t) u10;
					m->stats[1] = (uint16_t) u11;
					m->stats[2] = (uint16_t) u12;
					m->stats[3] = (uint16_t) u13;
					m->stats[4] = (uint16_t) u14;
					m->stats[5] = (uint16_t) u15;
				}
				m->gimmickFlags = (uint8_t) (n >= 16 ? u16_flags : 0u);
			}
		} else if (strncmp(line, "OPP ", 4) == 0 && req.oppCount < POKE_AI_MAX_PARTY) {
			int n = sscanf(line + 4, "%u %u %u %u %u", &u1, &u2, &u3, &u4, &u5);
			if (n >= 1) {
				struct PoketopiaAiMonPublic* o = &req.oppParty[req.oppCount++];
				o->species = (uint16_t) u1;
				o->type1 = (uint8_t) (n >= 2 ? u2 : 0u);
				o->type2 = (uint8_t) (n >= 3 ? u3 : 0u);
				o->typeDisplayPolicy = (uint8_t) (n >= 4 ? u4 : 0u);
				o->level = (uint8_t) (n >= 5 ? u5 : 50u);
			}
		}
	}

	if (!batchMode) {
		struct PoketopiaAiSelectResult res;
		if (!PoketopiaAiSelectTeam(&db, &req, &res)) {
			fprintf(stderr, "PoketopiaAiSelectTeam failed\n");
			PoketopiaAiDbDeinit(&db);
			return 1;
		}
		PrintJsonResult(&res);
	}

	PoketopiaAiDbDeinit(&db);
	return 0;
}
