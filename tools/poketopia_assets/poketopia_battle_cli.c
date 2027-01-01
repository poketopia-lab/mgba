/* Copyright (c) 2026 Poketopia Lab
 *
 * Standalone ISO C11 CLI harness for offline verification of poketopia_ai_battle.c.
 *
 * Usage:
 *   poketopia_battle_cli --assets <dir> --belief-dump < scenario.txt
 *   poketopia_battle_cli --assets <dir> --sim-step < scenario.txt
 *   poketopia_battle_cli --assets <dir> --think [--weights <tsv>] < scenario.txt
 *   poketopia_battle_cli --assets <dir> --weights-dump <default-singles|default-doubles|path>
 *
 * Stdin scenario commands (--belief-dump):
 *   FORMAT <0=singles|1=doubles>
 *   POOL_ID <uint16 or 65535>
 *   ACTING_SIDE <0|1>                     (optional, default 1 = enemy AI side)
 *   OPP <slot> <species> <lv> <t1> <t2> <policy>
 *   SELF_SYNC <slotOffset> <monCount>     (precedes SELF lines for a chunk)
 *   SELF <sp> <item> <ab> <m1> <m2> <m3> <m4> <lv> <tera> <nature> <gflags> <evp>
 *   OBS <seq> <type> <battler> <slot> <arg0> <arg1> <arg2> [flags]
 *   SAMPLE <seed>
 */
#if !defined(_WIN32) && (!defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 199309L)
#define _POSIX_C_SOURCE 200809L
#endif
#include <mgba/internal/gba/poketopia_ai_battle.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

#if defined(POKE_BATTLE_CLI_UNIT_TEST) && (defined(__GNUC__) || defined(__clang__))
#define CLI_UNIT_STATIC static __attribute__((unused))
#else
#define CLI_UNIT_STATIC static
#endif

#ifndef POKE_BATTLE_CLI_UNIT_TEST
static void PrintWeightsJson(const struct PoketopiaAiBattleWeights* w) {
	printf("{\n");
	printf("  \"ko_value\": %d,\n", w->koValue);
	printf("  \"hp_pct_diff\": %d,\n", w->hpPctDiff);
	printf("  \"expected_damage_weight\": %d,\n", w->expectedDamageWeight);
	printf("  \"kill_threat_bonus\": %d,\n", w->killThreatBonus);
	printf("  \"faint_risk_penalty\": %d,\n", w->faintRiskPenalty);
	printf("  \"speed_advantage_bonus\": %d,\n", w->speedAdvantageBonus);
	printf("  \"type_matchup_weight\": %d,\n", w->typeMatchupWeight);
	printf("  \"switch_base_cost\": %d,\n", w->switchBaseCost);
	printf("  \"switch_streak_penalty\": %d,\n", w->switchStreakPenalty);
	printf("  \"switch_safe_resist_bonus\": %d,\n", w->switchSafeResistBonus);
	printf("  \"hazard_switch_penalty\": %d,\n", w->hazardSwitchPenalty);
	printf("  \"turn_decay_penalty\": %d,\n", w->turnDecayPenalty);
	printf("  \"draw_avoid_penalty\": %d,\n", w->drawAvoidPenalty);
	printf("  \"boost_offense_weight\": %d,\n", w->boostOffenseWeight);
	printf("  \"boost_defense_weight\": %d,\n", w->boostDefenseWeight);
	printf("  \"boost_speed_weight\": %d,\n", w->boostSpeedWeight);
	printf("  \"burn_physical_bonus\": %d,\n", w->burnPhysicalBonus);
	printf("  \"para_speed_bonus\": %d,\n", w->paraSpeedBonus);
	printf("  \"sleep_freeze_bonus\": %d,\n", w->sleepFreezeBonus);
	printf("  \"toxic_stall_bonus\": %d,\n", w->toxicStallBonus);
	printf("  \"weather_synergy_bonus\": %d,\n", w->weatherSynergyBonus);
	printf("  \"terrain_synergy_bonus\": %d,\n", w->terrainSynergyBonus);
	printf("  \"trick_room_synergy_bonus\": %d,\n", w->trickRoomSynergyBonus);
	printf("  \"tailwind_synergy_bonus\": %d,\n", w->tailwindSynergyBonus);
	printf("  \"screen_active_bonus\": %d,\n", w->screenActiveBonus);
	printf("  \"hazard_set_bonus\": %d,\n", w->hazardSetBonus);
	printf("  \"gimmick_save_bonus\": %d,\n", w->gimmickSaveBonus);
	printf("  \"mega_tempo_bonus\": %d,\n", w->megaTempoBonus);
	printf("  \"zmove_ko_bonus\": %d,\n", w->zmoveKoBonus);
	printf("  \"dynamax_hp_tempo_bonus\": %d,\n", w->dynamaxHpTempoBonus);
	printf("  \"tera_defensive_flip_bonus\": %d,\n", w->teraDefensiveFlipBonus);
	printf("  \"tera_stab_burst_bonus\": %d,\n", w->teraStabBurstBonus);
	printf("  \"protect_read_bonus\": %d,\n", w->protectReadBonus);
	printf("  \"protect_waste_penalty\": %d,\n", w->protectWastePenalty);
	printf("  \"fakeout_respect_weight\": %d,\n", w->fakeoutRespectWeight);
	printf("  \"spread_pressure_weight\": %d,\n", w->spreadPressureWeight);
	printf("  \"redirect_support_bonus\": %d,\n", w->redirectSupportBonus);
	printf("  \"partner_combo_bonus\": %d\n", w->partnerComboBonus);
	printf("}\n");
}

static uint8_t CliPopcountU8(uint8_t x) {
	uint8_t count = 0u;
	while (x != 0u) {
		count = (uint8_t) (count + (x & 1u));
		x >>= 1;
	}
	return count;
}

struct CliNpcOverlaySortItem {
	uint32_t origPos;
	uint32_t npcIdx;
	uint16_t poolId;
	uint8_t slotId;
	uint8_t prio;
	uint8_t pop;
};

static int CliCompareNpcOverlayItem(const void* a, const void* b) {
	const struct CliNpcOverlaySortItem* ia = (const struct CliNpcOverlaySortItem*) a;
	const struct CliNpcOverlaySortItem* ib = (const struct CliNpcOverlaySortItem*) b;
	if (ia->poolId != ib->poolId) return (ia->poolId < ib->poolId) ? -1 : 1;
	if (ia->slotId != ib->slotId) return (ia->slotId < ib->slotId) ? -1 : 1;
	if (ia->prio != ib->prio) return (ia->prio > ib->prio) ? -1 : 1;
	if (ia->pop != ib->pop) return (ia->pop > ib->pop) ? -1 : 1;
	return (ia->origPos < ib->origPos) ? -1 : ((ia->origPos > ib->origPos) ? 1 : 0);
}

/*
 * Keeps only the highest-ranked matching overlay row(s) per (poolId, slotId)
 * by (overlayPriority, popcount(reqModeMask)), preserving original index order.
 */
static uint32_t CliFilterNpcOverlayWinners(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint32_t* npcIdx,
	uint32_t npcCount) {
	if (!bdb || !npcIdx || npcCount <= 1u) {
		return npcCount;
	}
	struct CliNpcOverlaySortItem* items = (struct CliNpcOverlaySortItem*)
		malloc((size_t) npcCount * sizeof(*items));
	uint8_t* keep = (uint8_t*) calloc((size_t) npcCount, sizeof(uint8_t));
	if (!items || !keep) {
		free(items);
		free(keep);
		return npcCount;
	}
	for (uint32_t i = 0; i < npcCount; ++i) {
		const struct PoketopiaAiNpcSetEntry* ns = &bdb->npcSets[npcIdx[i]];
		items[i].origPos = i;
		items[i].npcIdx = npcIdx[i];
		items[i].poolId = ns->poolId;
		items[i].slotId = ns->slotId;
		items[i].prio = ns->overlayPriority;
		items[i].pop = CliPopcountU8(ns->reqModeMask);
	}
	qsort(items, (size_t) npcCount, sizeof(*items), CliCompareNpcOverlayItem);
	uint32_t r = 0u;
	while (r < npcCount) {
		uint16_t curPool = items[r].poolId;
		uint8_t curSlot = items[r].slotId;
		uint8_t bestPrio = items[r].prio;
		uint8_t bestPop = items[r].pop;
		while (r < npcCount && items[r].poolId == curPool && items[r].slotId == curSlot) {
			if (items[r].prio == bestPrio && items[r].pop == bestPop) {
				keep[items[r].origPos] = 1u;
			}
			r++;
		}
	}
	uint32_t w = 0u;
	for (uint32_t i = 0; i < npcCount; ++i) {
		if (keep[i]) {
			npcIdx[w++] = npcIdx[i];
		}
	}
	free(items);
	free(keep);
	return w;
}

static void PrintBeliefDumpJson(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const uint32_t* sampleSeeds,
	const struct PoketopiaSimOppMon sampleResults[][POKE_AIB_MAX_PARTY],
	size_t sampleCount) {
	const struct PoketopiaAiDatabase* baseDb = bdb ? bdb->baseDb : NULL;
	printf("{\n");
	printf("  \"ok\": true,\n");
	printf("  \"balanceModeMask\": %u,\n", sess->balanceModeMask);
	printf("  \"openSheet\": %s,\n", sess->openSheet ? "true" : "false");
	printf("  \"bo3VoluntarySwitches\": %u,\n", sess->oppBehavior.voluntarySwitchCount);
	printf("  \"lastEventSeq\": %u,\n", sess->lastEventSeq);
	printf("  \"oppGimmickUsedMask\": %u,\n", sess->oppGimmickUsedMask);
	printf("  \"selfGimmickUsedMask\": %u,\n", sess->selfGimmickUsedMask);

	printf("  \"selfSlots\": [\n");
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaAiBattleSelfSlot* s = &sess->self[i];
		printf("    {\"slot\": %u, \"species\": %u, \"item\": %u, \"ability\": %u, \"level\": %u, \"moves\": [%u, %u, %u, %u]}%s\n",
			i, s->species, s->item, s->ability, s->level,
			s->moves[0], s->moves[1], s->moves[2], s->moves[3],
			(i + 1u < POKE_AIB_MAX_PARTY) ? "," : "");
	}
	printf("  ],\n");

	printf("  \"oppSlots\": [\n");
	bool firstSlot = true;
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaAiOppBeliefSlot* s = &sess->opp[i];
		if (s->species == 0u) {
			continue;
		}
		if (!firstSlot) {
			printf(",\n");
		}
		firstSlot = false;
		uint32_t postSum = 0u;
		for (uint8_t h = 0; h < s->hypCount; ++h) {
			postSum += s->hyps[h].posteriorPermille;
		}
		const struct PoketopiaAiSpeciesMeta* effSp = PoketopiaAiGetSpeciesMetaForMask(
			baseDb, sess->balanceModeMask, s->species);
		uint8_t effT1 = effSp ? effSp->type1 : 0u;
		uint8_t effT2 = effSp ? effSp->type2 : 0u;
		uint8_t effBs[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
		if (effSp) {
			memcpy(effBs, effSp->baseStats, sizeof(effBs));
		}
		printf("    {\n");
		printf("      \"slot\": %u, \"species\": %u, \"level\": %u, \"seen\": %s, \"fainted\": %s,\n",
			i, s->species, s->level, s->seen ? "true" : "false", s->fainted ? "true" : "false");
		printf("      \"effTypes\": [%u, %u], \"effStats\": [%u, %u, %u, %u, %u, %u],\n",
			effT1, effT2, effBs[0], effBs[1], effBs[2], effBs[3], effBs[4], effBs[5]);
		printf("      \"illusionBroken\": %s, \"itemKnockedOrLost\": %s, \"fallbackTriggered\": %s,\n",
			s->illusionBroken ? "true" : "false",
			s->itemKnockedOrLost ? "true" : "false",
			s->fallbackTriggered ? "true" : "false");
		printf("      \"revealedAbility\": %u, \"revealedPassiveAbility\": %u, \"passivePriorPermille\": %u, \"revealedItem\": %u,\n",
			s->revealedAbility, s->revealedPassiveAbility, s->passivePriorPermille, s->revealedItem);
		printf("      \"revealedTeraType\": %u, \"revealedGimmickMask\": %u, \"posteriorSum\": %u,\n",
			s->revealedTeraType, s->revealedGimmickMask, postSum);
		printf("      \"revealedMoves\": [");
		for (uint8_t m = 0; m < s->revealedMoveCount; ++m) {
			printf("%s%u", m > 0u ? ", " : "", s->revealedMoves[m]);
		}
		printf("],\n");
		printf("      \"hypotheses\": [\n");
		for (uint8_t h = 0; h < s->hypCount; ++h) {
			const struct PoketopiaAiSetHypothesis* hp = &s->hyps[h];
			printf("        {\"ability\": %u, \"item\": %u, \"teraType\": %u, \"nature\": %u, \"evPreset\": %u, \"gimmickFlags\": %u, \"moves\": [%u, %u, %u, %u], \"knownMoveMask\": %u, \"priorScore\": %u, \"posteriorPermille\": %u}%s\n",
				hp->ability, hp->item, hp->teraType, hp->nature, hp->evPreset, hp->gimmickFlags,
				hp->moves[0], hp->moves[1], hp->moves[2], hp->moves[3],
				hp->knownMoveMask, hp->priorScore, hp->posteriorPermille,
				(h + 1u < s->hypCount) ? "," : "");
		}
		printf("      ]\n");
		printf("    }");
	}
	printf("\n  ],\n");

	printf("  \"samples\": [\n");
	for (size_t k = 0; k < sampleCount; ++k) {
		printf("    {\"seed\": %u, \"opp\": [\n", sampleSeeds[k]);
		for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
			const struct PoketopiaSimOppMon* m = &sampleResults[k][i];
			printf("      {\"slot\": %u, \"species\": %u, \"level\": %u, \"type1\": %u, \"type2\": %u, \"ability\": %u, \"sampledPassive\": %u, \"item\": %u, \"teraType\": %u, \"nature\": %u, \"evPreset\": %u, \"gimmickFlags\": %u, \"fainted\": %s, \"moves\": [%u, %u, %u, %u], \"stats\": [%u, %u, %u, %u, %u, %u]}%s\n",
				i, m->species, m->level, m->type1, m->type2, m->ability, m->passiveAbility, m->item,
				m->teraType, m->nature, m->evPreset, m->gimmickFlags,
				m->fainted ? "true" : "false",
				m->moves[0], m->moves[1], m->moves[2], m->moves[3],
				m->stats[0], m->stats[1], m->stats[2], m->stats[3], m->stats[4], m->stats[5],
				(i + 1u < POKE_AIB_MAX_PARTY) ? "," : "");
		}
		printf("    ]}%s\n", (k + 1u < sampleCount) ? "," : "");
	}
	printf("  ]\n");
	printf("}\n");
}

#define CLI_MAX_SIM_STEPS 8u
#define CLI_MAX_CALC_DMG  16u

struct CliCalcDmgReq {
	uint8_t atkSide;
	uint8_t atkFlank;
	uint8_t defSide;
	uint8_t defFlank;
	uint16_t moveId;
	uint8_t gimmickReq;
};

static void PrintStepTraceJson(const struct PoketopiaSimStepTrace* tr) {
	printf("\"turnOrder\": [");
	for (uint8_t i = 0; i < tr->turnOrderCount; ++i) {
		const struct PoketopiaSimTurnOrderEntry* e = &tr->turnOrder[i];
		printf("%s{\"side\": %u, \"flank\": %u, \"species\": %u, \"speed\": %u, \"priority\": %d, \"actionType\": %u, \"moveId\": %u, \"executed\": %s}",
			i > 0u ? ", " : "",
			e->side, e->flank, e->species, e->speed, (int) e->priority, e->actionType, e->moveId,
			e->executed ? "true" : "false");
	}
	printf("], \"damageLog\": [");
	for (uint8_t i = 0; i < tr->damageLogCount; ++i) {
		const struct PoketopiaSimDamageLogEntry* d = &tr->damageLog[i];
		printf("%s{\"atkSide\": %u, \"atkFlank\": %u, \"defSide\": %u, \"defFlank\": %u, \"moveId\": %u, \"damage\": %u, \"typeEffX4\": %u, \"protectScale256\": %u, \"effectivePower\": %u, \"blocked\": %s}",
			i > 0u ? ", " : "",
			d->atkSide, d->atkFlank, d->defSide, d->defFlank, d->moveId,
			d->damage, d->typeEffX4, d->protectScale256, d->effectivePower,
			d->blocked ? "true" : "false");
	}
	printf("]");
}

static int RunSimStepCli(const struct PoketopiaAiBattleDatabase* bdb) {
	struct PoketopiaSimState st;
	memset(&st, 0, sizeof(st));
	st.activeIdx[0][0] = POKE_SIM_SLOT_NONE;
	st.activeIdx[0][1] = POKE_SIM_SLOT_NONE;
	st.activeIdx[1][0] = POKE_SIM_SLOT_NONE;
	st.activeIdx[1][1] = POKE_SIM_SLOT_NONE;

	struct PoketopiaSimJointAction stepActs[CLI_MAX_SIM_STEPS];
	for (size_t k = 0; k < CLI_MAX_SIM_STEPS; ++k) {
		memset(&stepActs[k], 0, sizeof(stepActs[k]));
		for (uint8_t s = 0; s < 2u; ++s) {
			for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
				stepActs[k].actions[s][f].actionType = POKE_SIM_ACT_NONE;
			}
		}
	}

	struct CliCalcDmgReq calcReqs[CLI_MAX_CALC_DMG];
	size_t calcCount = 0u;
	struct { uint8_t atkSide, atkFlank, defSide, defFlank; uint16_t moveId; } accReqs[CLI_MAX_CALC_DMG];
	size_t accCount = 0u;
	struct { uint8_t side, flank; bool applyHazards; } switchInReqs[8];
	size_t switchInCount = 0u;
	size_t curActStep = 0u;
	uint32_t stepsToRun = 1u;
	uint32_t rng = 1u;

	char line[512];
	while (fgets(line, sizeof(line), stdin)) {
		if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') {
			continue;
		}
		unsigned u[22];
		int i[8];
		memset(u, 0, sizeof(u));
		memset(i, 0, sizeof(i));

		if (sscanf(line, "FORMAT %u", &u[0]) == 1) {
			st.format = (uint8_t) u[0];
		} else if (sscanf(line, "BALANCE_MASK %u", &u[0]) == 1) {
			st.balanceModeMask = (uint8_t) (u[0] & 0xFFu);
		} else if (sscanf(line, "MAGIC_ROOM %u", &u[0]) == 1) {
			st.magicRoomTurns = (uint8_t) u[0];
		} else if (sscanf(line, "SEED %u", &u[0]) == 1) {
			rng = (uint32_t) u[0];
		} else if (sscanf(line, "STEPS %u", &u[0]) == 1) {
			stepsToRun = (u[0] <= CLI_MAX_SIM_STEPS) ? u[0] : CLI_MAX_SIM_STEPS;
		} else if (strncmp(line, "NEXT_STEP", 9) == 0) {
			if (curActStep + 1u < CLI_MAX_SIM_STEPS) {
				curActStep++;
			}
		} else if (sscanf(line, "WEATHER %u %u", &u[0], &u[1]) == 2) {
			st.weather = (uint8_t) u[0];
			st.weatherTurns = (uint8_t) u[1];
		} else if (sscanf(line, "TERRAIN %u %u", &u[0], &u[1]) == 2) {
			st.terrain = (uint8_t) u[0];
			st.terrainTurns = (uint8_t) u[1];
		} else if (sscanf(line, "TR %u", &u[0]) == 1) {
			st.trickRoomTurns = (uint8_t) u[0];
		} else if (sscanf(line, "GRAVITY %u", &u[0]) == 1) {
			st.gravityTurns = (uint8_t) u[0];
		} else if (sscanf(line, "SIDE_SCREEN %u %u %u %u %u", &u[0], &u[1], &u[2], &u[3], &u[4]) == 5) {
			if (u[0] < 2u) {
				st.sideReflect[u[0]] = (uint8_t) u[1];
				st.sideLightScreen[u[0]] = (uint8_t) u[2];
				st.sideAuroraVeil[u[0]] = (uint8_t) u[3];
				st.sideTailwind[u[0]] = (uint8_t) u[4];
			}
		} else if (sscanf(line, "SIDE_HAZARD %u %u %u %u %u", &u[0], &u[1], &u[2], &u[3], &u[4]) == 5) {
			if (u[0] < 2u) {
				st.sideStealthRock[u[0]] = (uint8_t) u[1];
				st.sideSpikes[u[0]] = (uint8_t) u[2];
				st.sideToxicSpikes[u[0]] = (uint8_t) u[3];
				st.sideStickyWeb[u[0]] = (uint8_t) u[4];
			}
		} else if (sscanf(line, "GIMMICK_USED %u %u", &u[0], &u[1]) == 2) {
			if (u[0] < 2u) st.gimmickUsedMask[u[0]] = (uint8_t) u[1];
		} else if (sscanf(line, "STELLAR_USED %u %u", &u[0], &u[1]) == 2) {
			if (u[0] < 2u) st.stellarUsedTypeMask[u[0]] = (uint32_t) u[1];
		} else if (strncmp(line, "MON_STATUS ", 11) == 0
				&& sscanf(line + 11, "%u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				st.party[u[0]][u[1]].status1 = (uint32_t) u[2];
				if (u[2] & POKE_SIM_STATUS1_TOXIC_POISON) st.party[u[0]][u[1]].toxicCounter = 1u;
			}
		} else if (strncmp(line, "MON_STAGES ", 11) == 0
				&& sscanf(line + 11, "%u %u %d %d %d %d %d %d %d",
					&u[0], &u[1], &i[0], &i[1], &i[2], &i[3], &i[4], &i[5], &i[6]) == 9) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				for (uint8_t s = 0; s < 7u; ++s) {
					st.party[u[0]][u[1]].statStages[s] = (int8_t) i[s];
				}
			}
		} else if (strncmp(line, "MON_VOLATILE ", 13) == 0) {
			int nv = sscanf(line + 13, "%u %u %u %u %u %u %u %u %u %u %u %u",
				&u[0], &u[1], &u[2], &u[3], &u[4], &u[5], &u[6], &u[7], &u[8], &u[9], &u[10], &u[11]);
			if (nv >= 11 && u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				struct PoketopiaSimMon* m = &st.party[u[0]][u[1]];
				m->turnsOnField = (uint8_t) u[2];
				m->tauntTurns = (uint8_t) u[3];
				m->encoreTurns = (uint8_t) u[4];
				m->encoredMove = (uint16_t) u[5];
				m->disableTurns = (uint8_t) u[6];
				m->disabledMove = (uint16_t) u[7];
				m->choicedMove = (uint16_t) u[8];
				m->substituteHp = (uint16_t) u[9];
				m->protectStreak = (uint8_t) u[10];
				m->throatChopTurns = (nv >= 12) ? (uint8_t) u[11] : 0u;
			}
		} else if (strncmp(line, "MON_GIMMICK ", 12) == 0
				&& sscanf(line + 12, "%u %u %u %u %u %u",
					&u[0], &u[1], &u[2], &u[3], &u[4], &u[5]) == 6) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				struct PoketopiaSimMon* m = &st.party[u[0]][u[1]];
				m->activeGimmick = (uint8_t) u[2];
				m->dynamaxTurns = (uint8_t) u[3];
				m->baseMaxHp = (uint16_t) u[4];
				m->hasUsedGimmick = (uint8_t) u[5];
			}
		} else if (strncmp(line, "MON_SWAPPED ", 12) == 0
				&& sscanf(line + 12, "%u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				st.party[u[0]][u[1]].speedSwapped = (uint8_t) u[2];
			}
		} else if (strncmp(line, "MON_PASSIVE ", 12) == 0
				&& sscanf(line + 12, "%u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				st.party[u[0]][u[1]].passiveAbility = (uint16_t) u[2];
			}
		} else if (strncmp(line, "MON_SLOW_START ", 15) == 0
				&& sscanf(line + 15, "%u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				st.party[u[0]][u[1]].slowStartTurns = (uint8_t) u[2];
			}
		} else if (strncmp(line, "MON_GASTRO_ACID ", 16) == 0
				&& sscanf(line + 16, "%u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				st.party[u[0]][u[1]].gastroAcid = (uint8_t) (u[2] ? 1u : 0u);
			}
		} else if (strncmp(line, "MON_CUSTAP ", 11) == 0
				&& sscanf(line + 11, "%u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				st.party[u[0]][u[1]].fastEaterCustap = (uint8_t) (u[2] ? 1u : 0u);
			}
		} else if (strncmp(line, "SWITCH_IN ", 10) == 0
				&& sscanf(line + 10, "%u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (switchInCount < 8u) {
				switchInReqs[switchInCount].side = (uint8_t) u[0];
				switchInReqs[switchInCount].flank = (uint8_t) u[1];
				switchInReqs[switchInCount].applyHazards = (u[2] != 0u);
				switchInCount++;
			}
		} else if (strncmp(line, "CALC_ACC ", 9) == 0
				&& sscanf(line + 9, "%u %u %u %u %u", &u[0], &u[1], &u[2], &u[3], &u[4]) == 5) {
			if (accCount < CLI_MAX_CALC_DMG) {
				accReqs[accCount].atkSide = (uint8_t) u[0];
				accReqs[accCount].atkFlank = (uint8_t) u[1];
				accReqs[accCount].defSide = (uint8_t) u[2];
				accReqs[accCount].defFlank = (uint8_t) u[3];
				accReqs[accCount].moveId = (uint16_t) u[4];
				accCount++;
			}
		} else if (strncmp(line, "MON ", 4) == 0) {
			int n = sscanf(line + 4,
				"%u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u",
				&u[0], &u[1], &u[2], &u[3], &u[4], &u[5], &u[6], &u[7], &u[8], &u[9], &u[10],
				&u[11], &u[12], &u[13], &u[14], &u[15], &u[16], &u[17], &u[18], &u[19], &u[20], &u[21]);
			if (n >= 22 && u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				struct PoketopiaSimMon* m = &st.party[u[0]][u[1]];
				memset(m, 0, sizeof(*m));
				m->species = (uint16_t) u[2];
				m->baseSpecies = (uint16_t) u[2];
				m->ability = (uint16_t) u[3];
				m->item = (uint16_t) u[4];
				for (uint8_t k = 0; k < POKE_AIB_MAX_MOVES; ++k) {
					m->moves[k] = (uint16_t) u[5u + k];
					m->pp[k] = m->moves[k] ? 10u : 0u;
				}
				m->level = (uint8_t) u[9];
				m->curHp = (uint16_t) u[10];
				m->maxHp = (uint16_t) u[11];
				m->baseMaxHp = (uint16_t) u[11];
				for (uint8_t k = 0; k < 5u; ++k) {
					m->stats[k] = (uint16_t) u[12u + k];
				}
				m->type1 = (uint8_t) u[17];
				m->type2 = (uint8_t) u[18];
				m->baseType1 = (uint8_t) u[17];
				m->baseType2 = (uint8_t) u[18];
				m->teraType = (uint8_t) u[19];
				m->dynamaxLevel = (uint8_t) u[20];
				m->canGimmickMask = (uint8_t) u[21];
				m->fainted = (m->curHp == 0u) ? 1u : 0u;
				if ((uint8_t) (u[1] + 1u) > st.partyCount[u[0]]) {
					st.partyCount[u[0]] = (uint8_t) (u[1] + 1u);
				}
			}
		} else if (sscanf(line, "ACTIVE %u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (u[0] < 2u && u[1] < POKE_SIM_MAX_FLANKS) {
				st.activeIdx[u[0]][u[1]] = (uint8_t) u[2];
			}
		} else if (strncmp(line, "ACTION ", 7) == 0
				&& sscanf(line + 7, "%u %u %u %u %u %u %u %u",
					&u[0], &u[1], &u[2], &u[3], &u[4], &u[5], &u[6], &u[7]) == 8) {
			if (u[0] < 2u && u[1] < POKE_SIM_MAX_FLANKS) {
				struct PoketopiaSimSlotAction* sa = &stepActs[curActStep].actions[u[0]][u[1]];
				sa->actionType = (uint8_t) u[2];
				sa->moveSlot = (uint8_t) u[3];
				sa->targetSide = (uint8_t) u[4];
				sa->targetFlank = (uint8_t) u[5];
				sa->switchPartySlot = (uint8_t) u[6];
				sa->gimmickReq = (uint8_t) u[7];
			}
		} else if (strncmp(line, "CALC_DMG ", 9) == 0
				&& sscanf(line + 9, "%u %u %u %u %u %u",
					&u[0], &u[1], &u[2], &u[3], &u[4], &u[5]) == 6) {
			if (calcCount < CLI_MAX_CALC_DMG) {
				struct CliCalcDmgReq* r = &calcReqs[calcCount++];
				r->atkSide = (uint8_t) u[0];
				r->atkFlank = (uint8_t) u[1];
				r->defSide = (uint8_t) u[2];
				r->defFlank = (uint8_t) u[3];
				r->moveId = (uint16_t) u[4];
				r->gimmickReq = (uint8_t) u[5];
			}
		}
	}

	/* Apply explicit pre-turn switch-in events before CALC_DMG / CALC_ACC / steps. */
	for (size_t k = 0; k < switchInCount; ++k) {
		PoketopiaSimApplySwitchIn(bdb, &st,
			switchInReqs[k].side, switchInReqs[k].flank, switchInReqs[k].applyHazards);
	}

	/* Evaluate CALC_DMG and CALC_ACC requests on pre-step state so scenarios preview before mutating. */
	struct PoketopiaSimDamageResult calcOut[CLI_MAX_CALC_DMG];
	for (size_t k = 0; k < calcCount; ++k) {
		PoketopiaSimCalcDamage(
			bdb, &st,
			calcReqs[k].atkSide, calcReqs[k].atkFlank,
			calcReqs[k].defSide, calcReqs[k].defFlank,
			calcReqs[k].moveId, calcReqs[k].gimmickReq,
			&calcOut[k]);
	}
	uint16_t accOut[CLI_MAX_CALC_DMG];
	for (size_t k = 0; k < accCount; ++k) {
		accOut[k] = PoketopiaSimCalcAccuracy(
			bdb, &st,
			accReqs[k].atkSide, accReqs[k].atkFlank,
			accReqs[k].defSide, accReqs[k].defFlank,
			accReqs[k].moveId);
	}

	struct PoketopiaSimStepTrace traces[CLI_MAX_SIM_STEPS];
	memset(traces, 0, sizeof(traces));
	bool ok = true;
	for (uint32_t step = 0; step < stepsToRun; ++step) {
		if (!PoketopiaSimStepTurnTrace(bdb, &st, &stepActs[step], &rng, &traces[step])) {
			ok = false;
			break;
		}
	}

	const struct PoketopiaSimStepTrace* lastTrace = (stepsToRun > 0u) ? &traces[stepsToRun - 1u] : &traces[0];
	printf("{\n");
	printf("  \"ok\": %s,\n", ok ? "true" : "false");
	printf("  \"format\": %u, \"balanceModeMask\": %u, \"turnNumber\": %u, \"turnsSimulated\": %u,\n",
		st.format, st.balanceModeMask, st.turnNumber, st.turnsSimulated);
	printf("  \"weather\": %u, \"weatherTurns\": %u, \"terrain\": %u, \"terrainTurns\": %u, \"trickRoomTurns\": %u, \"gravityTurns\": %u,\n",
		st.weather, st.weatherTurns, st.terrain, st.terrainTurns, st.trickRoomTurns, st.gravityTurns);
	printf("  \"sideAuroraVeil\": [%u, %u], \"sideStealthRock\": [%u, %u], \"sideSteelsurge\": [%u, %u], \"sideToxicSpikes\": [%u, %u],\n",
		st.sideAuroraVeil[0], st.sideAuroraVeil[1], st.sideStealthRock[0], st.sideStealthRock[1],
		st.sideSteelsurge[0], st.sideSteelsurge[1], st.sideToxicSpikes[0], st.sideToxicSpikes[1]);
	printf("  \"sideGmaxNonTypeCount\": [%u, %u], \"sideGmaxNonTypeType\": [[%u, %u, %u, %u], [%u, %u, %u, %u]], \"sideGmaxNonTypeTimer\": [[%u, %u, %u, %u], [%u, %u, %u, %u]],\n",
		st.sideGmaxNonTypeCount[0], st.sideGmaxNonTypeCount[1],
		st.sideGmaxNonTypeType[0][0], st.sideGmaxNonTypeType[0][1], st.sideGmaxNonTypeType[0][2], st.sideGmaxNonTypeType[0][3],
		st.sideGmaxNonTypeType[1][0], st.sideGmaxNonTypeType[1][1], st.sideGmaxNonTypeType[1][2], st.sideGmaxNonTypeType[1][3],
		st.sideGmaxNonTypeTimer[0][0], st.sideGmaxNonTypeTimer[0][1], st.sideGmaxNonTypeTimer[0][2], st.sideGmaxNonTypeTimer[0][3],
		st.sideGmaxNonTypeTimer[1][0], st.sideGmaxNonTypeTimer[1][1], st.sideGmaxNonTypeTimer[1][2], st.sideGmaxNonTypeTimer[1][3]);
	printf("  \"gimmickUsedMask\": [%u, %u],\n", st.gimmickUsedMask[0], st.gimmickUsedMask[1]);
	printf("  \"stellarUsedTypeMask\": [%u, %u],\n", st.stellarUsedTypeMask[0], st.stellarUsedTypeMask[1]);
	printf("  \"consecutiveSwitches\": [%u, %u],\n", st.consecutiveSwitches[0], st.consecutiveSwitches[1]);
	printf("  \"totalSwitches\": [%u, %u],\n", st.totalSwitches[0], st.totalSwitches[1]);
	printf("  \"activeIdx\": [[%u, %u], [%u, %u]],\n",
		st.activeIdx[0][0], st.activeIdx[0][1], st.activeIdx[1][0], st.activeIdx[1][1]);

	printf("  \"calcDamage\": [");
	for (size_t k = 0; k < calcCount; ++k) {
		const struct PoketopiaSimDamageResult* c = &calcOut[k];
		printf("%s{\"minDamage\": %u, \"expectedDamage\": %u, \"maxDamage\": %u, \"typeEffX4\": %u, \"protectScale256\": %u, \"effectivePower\": %u, \"isCrit\": %u, \"hits\": %u}",
			k > 0u ? ", " : "",
			c->minDamage, c->expectedDamage, c->maxDamage,
			c->typeEffX4, c->protectScale256, c->effectivePower, c->isCrit, c->hits);
	}
	printf("],\n");

	printf("  \"calcAccuracy\": [");
	for (size_t k = 0; k < accCount; ++k) {
		printf("%s%u", k > 0u ? ", " : "", accOut[k]);
	}
	printf("],\n");

	printf("  ");
	PrintStepTraceJson(lastTrace);
	printf(",\n");

	printf("  \"steps\": [");
	for (uint32_t step = 0; step < stepsToRun; ++step) {
		printf("%s{", step > 0u ? ", " : "");
		PrintStepTraceJson(&traces[step]);
		printf("}");
	}
	printf("],\n");

	printf("  \"party\": [\n");
	for (uint8_t s = 0; s < 2u; ++s) {
		printf("    [");
		bool first = true;
		for (uint8_t idx = 0; idx < POKE_AIB_MAX_PARTY; ++idx) {
			const struct PoketopiaSimMon* m = &st.party[s][idx];
			if (m->species == 0u) continue;
			printf("%s{\"slot\": %u, \"species\": %u, \"baseSpecies\": %u, \"ability\": %u, \"passiveAbility\": %u, \"item\": %u, "
				"\"type1\": %u, \"type2\": %u, \"baseType1\": %u, \"baseType2\": %u, "
				"\"curHp\": %u, \"maxHp\": %u, \"baseMaxHp\": %u, "
				"\"stats\": [%u, %u, %u, %u, %u], "
				"\"statStages\": [%d, %d, %d, %d, %d, %d, %d], "
				"\"status1\": %u, \"teraType\": %u, \"activeGimmick\": %u, "
				"\"dynamaxTurns\": %u, \"dynamaxLevel\": %u, \"turnsOnField\": %u, "
				"\"flinched\": %u, \"protectedMove\": %u, \"fainted\": %s, "
				"\"hasUsedGimmick\": %u, \"choicedMove\": %u, \"substituteHp\": %u, "
				"\"fastEaterCustap\": %u, \"slowStartTurns\": %u, \"gastroAcid\": %u, "
				"\"yawnTurns\": %u, \"leechSeeded\": %u, \"healBlockTurns\": %u, \"saltCured\": %u, "
				"\"paradoxBoostStat\": %u, \"bonusCritStages\": %u, \"trapped\": %u, \"commanderBoosted\": %u}",
				first ? "" : ", ",
				idx, m->species, m->baseSpecies, m->ability, m->passiveAbility, m->item,
				m->type1, m->type2, m->baseType1, m->baseType2,
				m->curHp, m->maxHp, m->baseMaxHp,
				m->stats[0], m->stats[1], m->stats[2], m->stats[3], m->stats[4],
				(int) m->statStages[0], (int) m->statStages[1], (int) m->statStages[2],
				(int) m->statStages[3], (int) m->statStages[4], (int) m->statStages[5], (int) m->statStages[6],
				m->status1, m->teraType, m->activeGimmick,
				m->dynamaxTurns, m->dynamaxLevel, m->turnsOnField,
				m->flinched, m->protectedMove, m->fainted ? "true" : "false",
				m->hasUsedGimmick, m->choicedMove, m->substituteHp,
				m->fastEaterCustap, m->slowStartTurns, m->gastroAcid,
				m->yawnTurns, m->leechSeeded, m->healBlockTurns, m->saltCured,
				m->paradoxBoostStat, m->bonusCritStages, m->trapped, m->commanderBoosted);
			first = false;
		}
		printf("]%s\n", (s == 0u) ? "," : "");
	}
	printf("  ]\n");
	printf("}\n");
	return ok ? 0 : 1;
}

static int RunThinkCli(
	const struct PoketopiaAiBattleDatabase* bdb,
	const char* weightsPath,
	uint8_t balanceModeMask) {
	struct PoketopiaAiBattleWeights customW;
	const struct PoketopiaAiBattleWeights* weightsOverride = NULL;
	if (weightsPath) {
		if (!PoketopiaAiBattleLoadWeightsTsv(&customW, weightsPath)) {
			fprintf(stderr, "Failed to load weights TSV: %s\n", weightsPath);
			return 1;
		}
		weightsOverride = &customW;
	}

	struct PoketopiaAiBattleThinkReq req;
	memset(&req, 0, sizeof(req));
	req.promptType = POKE_AIB_PROMPT_ACTION;
	req.baseState.balanceModeMask = balanceModeMask;
	req.baseState.activeIdx[0][0] = POKE_SIM_SLOT_NONE;
	req.baseState.activeIdx[0][1] = POKE_SIM_SLOT_NONE;
	req.baseState.activeIdx[1][0] = POKE_SIM_SLOT_NONE;
	req.baseState.activeIdx[1][1] = POKE_SIM_SLOT_NONE;

	char line[512];
	while (fgets(line, sizeof(line), stdin)) {
		if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') {
			continue;
		}
		unsigned u[22];
		int i[8];
		memset(u, 0, sizeof(u));
		memset(i, 0, sizeof(i));

		if (sscanf(line, "FORMAT %u", &u[0]) == 1) {
			req.format = (uint8_t) u[0];
			req.baseState.format = (uint8_t) u[0];
		} else if (sscanf(line, "MODE_MASK %u", &u[0]) == 1) {
			req.baseState.balanceModeMask = (uint8_t) (u[0] & 0xFFu);
		} else if (strncmp(line, "MON_PASSIVE ", 12) == 0
				&& sscanf(line + 12, "%u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				req.baseState.party[u[0]][u[1]].passiveAbility = (uint16_t) u[2];
			}
		} else if (sscanf(line, "PROMPT %u", &u[0]) == 1) {
			req.promptType = (uint8_t) u[0];
		} else if (sscanf(line, "BUDGET_MS %u", &u[0]) == 1) {
			req.timeBudgetMs = (uint16_t) u[0];
		} else if (sscanf(line, "POLICY_TIER %u", &u[0]) == 1) {
			req.policyTier = (uint8_t) u[0];
		} else if (sscanf(line, "POLICY_FLAGS %u", &u[0]) == 1) {
			req.policyFlags = (uint8_t) u[0];
		} else if (sscanf(line, "SEED %u", &u[0]) == 1) {
			req.searchSeed = (uint32_t) u[0];
		} else if (sscanf(line, "TURN %u", &u[0]) == 1) {
			req.turnNumber = (uint16_t) u[0];
			req.baseState.turnNumber = (uint16_t) u[0];
		} else if (sscanf(line, "SLOT_NEEDED %u", &u[0]) == 1) {
			req.slotOrderNeeded = (uint8_t) u[0];
		} else if (sscanf(line, "SWITCH_FORBIDDEN %u", &u[0]) == 1) {
			req.selfSwitchForbiddenMask = (uint8_t) u[0];
		} else if (sscanf(line, "FORCED_MASK %u", &u[0]) == 1) {
			req.forcedSwitchSlotMask = (uint16_t) u[0];
		} else if (sscanf(line, "CONSEC_SWITCH %u %u", &u[0], &u[1]) == 2) {
			if (u[0] < 2u) req.baseState.consecutiveSwitches[u[0]] = (uint8_t) u[1];
		} else if (sscanf(line, "TOTAL_SWITCH %u %u", &u[0], &u[1]) == 2) {
			if (u[0] < 2u) req.baseState.totalSwitches[u[0]] = (uint8_t) u[1];
		} else if (sscanf(line, "WEATHER %u %u", &u[0], &u[1]) == 2) {
			req.baseState.weather = (uint8_t) u[0];
			req.baseState.weatherTurns = (uint8_t) u[1];
		} else if (sscanf(line, "TERRAIN %u %u", &u[0], &u[1]) == 2) {
			req.baseState.terrain = (uint8_t) u[0];
			req.baseState.terrainTurns = (uint8_t) u[1];
		} else if (sscanf(line, "TR %u", &u[0]) == 1) {
			req.baseState.trickRoomTurns = (uint8_t) u[0];
		} else if (sscanf(line, "GRAVITY %u", &u[0]) == 1) {
			req.baseState.gravityTurns = (uint8_t) u[0];
		} else if (sscanf(line, "SIDE_SCREEN %u %u %u %u %u", &u[0], &u[1], &u[2], &u[3], &u[4]) == 5) {
			if (u[0] < 2u) {
				req.baseState.sideReflect[u[0]] = (uint8_t) u[1];
				req.baseState.sideLightScreen[u[0]] = (uint8_t) u[2];
				req.baseState.sideAuroraVeil[u[0]] = (uint8_t) u[3];
				req.baseState.sideTailwind[u[0]] = (uint8_t) u[4];
			}
		} else if (sscanf(line, "SIDE_HAZARD %u %u %u %u %u", &u[0], &u[1], &u[2], &u[3], &u[4]) == 5) {
			if (u[0] < 2u) {
				req.baseState.sideStealthRock[u[0]] = (uint8_t) u[1];
				req.baseState.sideSpikes[u[0]] = (uint8_t) u[2];
				req.baseState.sideToxicSpikes[u[0]] = (uint8_t) u[3];
				req.baseState.sideStickyWeb[u[0]] = (uint8_t) u[4];
			}
		} else if (sscanf(line, "GIMMICK_USED %u %u", &u[0], &u[1]) == 2) {
			if (u[0] < 2u) req.baseState.gimmickUsedMask[u[0]] = (uint8_t) u[1];
		} else if (strncmp(line, "MON_STATUS ", 11) == 0
				&& sscanf(line + 11, "%u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				req.baseState.party[u[0]][u[1]].status1 = (uint32_t) u[2];
			}
		} else if (strncmp(line, "MON_STAGES ", 11) == 0
				&& sscanf(line + 11, "%u %u %d %d %d %d %d %d %d",
					&u[0], &u[1], &i[0], &i[1], &i[2], &i[3], &i[4], &i[5], &i[6]) == 9) {
			if (u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				for (uint8_t s = 0; s < 7u; ++s) {
					req.baseState.party[u[0]][u[1]].statStages[s] = (int8_t) i[s];
				}
			}
		} else if (strncmp(line, "MON_VOLATILE ", 13) == 0) {
			int nv = sscanf(line + 13, "%u %u %u %u %u %u %u %u %u %u %u %u",
				&u[0], &u[1], &u[2], &u[3], &u[4], &u[5], &u[6], &u[7], &u[8], &u[9], &u[10], &u[11]);
			if (nv >= 11 && u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				struct PoketopiaSimMon* m = &req.baseState.party[u[0]][u[1]];
				m->turnsOnField = (uint8_t) u[2];
				m->tauntTurns = (uint8_t) u[3];
				m->encoreTurns = (uint8_t) u[4];
				m->encoredMove = (uint16_t) u[5];
				m->disableTurns = (uint8_t) u[6];
				m->disabledMove = (uint16_t) u[7];
				m->choicedMove = (uint16_t) u[8];
				m->substituteHp = (uint16_t) u[9];
				m->protectStreak = (uint8_t) u[10];
				m->throatChopTurns = (nv >= 12) ? (uint8_t) u[11] : 0u;
			}
		} else if (strncmp(line, "MON ", 4) == 0) {
			int n = sscanf(line + 4,
				"%u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u",
				&u[0], &u[1], &u[2], &u[3], &u[4], &u[5], &u[6], &u[7], &u[8], &u[9], &u[10],
				&u[11], &u[12], &u[13], &u[14], &u[15], &u[16], &u[17], &u[18], &u[19], &u[20], &u[21]);
			if (n >= 22 && u[0] < 2u && u[1] < POKE_AIB_MAX_PARTY) {
				struct PoketopiaSimMon* m = &req.baseState.party[u[0]][u[1]];
				memset(m, 0, sizeof(*m));
				m->species = (uint16_t) u[2];
				m->baseSpecies = (uint16_t) u[2];
				m->ability = (uint16_t) u[3];
				m->item = (uint16_t) u[4];
				for (uint8_t k = 0; k < POKE_AIB_MAX_MOVES; ++k) {
					m->moves[k] = (uint16_t) u[5u + k];
					m->pp[k] = m->moves[k] ? 10u : 0u;
				}
				m->level = (uint8_t) u[9];
				m->curHp = (uint16_t) u[10];
				m->maxHp = (uint16_t) u[11];
				m->baseMaxHp = (uint16_t) u[11];
				for (uint8_t k = 0; k < 5u; ++k) {
					m->stats[k] = (uint16_t) u[12u + k];
				}
				m->type1 = (uint8_t) u[17];
				m->type2 = (uint8_t) u[18];
				m->baseType1 = (uint8_t) u[17];
				m->baseType2 = (uint8_t) u[18];
				m->teraType = (uint8_t) u[19];
				m->dynamaxLevel = (uint8_t) u[20];
				m->canGimmickMask = (uint8_t) u[21];
				m->fainted = (m->curHp == 0u) ? 1u : 0u;
				if ((uint8_t) (u[1] + 1u) > req.baseState.partyCount[u[0]]) {
					req.baseState.partyCount[u[0]] = (uint8_t) (u[1] + 1u);
				}
			}
		} else if (sscanf(line, "ACTIVE %u %u %u", &u[0], &u[1], &u[2]) == 3) {
			if (u[0] < 2u && u[1] < POKE_SIM_MAX_FLANKS) {
				req.baseState.activeIdx[u[0]][u[1]] = (uint8_t) u[2];
			}
		}
	}

	req.weightsOverride = weightsOverride;
	struct PoketopiaAiBattleThinkResult res;
	bool ok = PoketopiaAiBattleDecide(bdb, NULL, &req, &res);
	printf("{\n");
	printf("  \"ok\": %s,\n", (ok && res.ok) ? "true" : "false");
	printf("  \"timedOut\": %s,\n", res.timedOut ? "true" : "false");
	printf("  \"fallbackUsed\": %s,\n", res.fallbackUsed ? "true" : "false");
	printf("  \"bestScore\": %d,\n", res.bestScore);
	printf("  \"nodesEvaluated\": %u,\n", res.nodesEvaluated);
	printf("  \"elapsedMs\": %u,\n", res.elapsedMs);
	printf("  \"searchDepth\": %u,\n", res.searchDepth);
	printf("  \"decisions\": [\n");
	for (uint32_t d = 0; d < 2u; ++d) {
		const struct PoketopiaAiBattleThinkDecision* dec = &res.decisions[d];
		printf("    {\"actionType\": %u, \"moveSlot\": %u, \"targetBattler\": %u, \"switchPartySlot\": %u, \"gimmickFlags\": %u, \"reasonCode\": %u, \"confidence\": %u}%s\n",
			dec->actionType, dec->moveSlot, dec->targetBattler,
			dec->switchPartySlot, dec->gimmickFlags, dec->reasonCode, dec->confidence,
			d == 0u ? "," : "");
	}
	printf("  ]\n");
	printf("}\n");
	return (ok && res.ok) ? 0 : 1;
}

static int RunSelfPlayCli(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t format,
	uint8_t modeMask,
	bool greedyOpponent,
	const char* weightsPathA,
	const char* weightsPathB,
	uint32_t matches,
	uint32_t seed,
	uint16_t timeBudgetMs,
	uint16_t maxTurns);
#endif /* POKE_BATTLE_CLI_UNIT_TEST */

static uint64_t CliNowMs(void) {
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

#ifndef POKE_BATTLE_CLI_UNIT_TEST
static uint32_t CliXorshift32(uint32_t* state) {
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
#endif /* POKE_BATTLE_CLI_UNIT_TEST */

static const uint16_t kCliEvPresets[10][6] = {
	{  84,  84,  84,  84,  84,  84 }, /* 0 BALANCED */
	{   4, 252,   0,   0,   0, 252 }, /* 1 FAST_ATK */
	{   4,   0,   0, 252,   0, 252 }, /* 2 FAST_SPA */
	{ 252, 252,   0,   0,   4,   0 }, /* 3 BULKY_ATK */
	{ 252,   0,   0, 252,   4,   0 }, /* 4 BULKY_SPA */
	{ 252,   0, 252,   0,   4,   0 }, /* 5 PHYS_WALL */
	{ 252,   0,   4,   0, 252,   0 }, /* 6 SPEC_WALL */
	{ 252,   0, 124,   0, 132,   0 }, /* 7 MIXED_BULK */
	{ 252, 252,   0,   0,   4,   0 }, /* 8 TR_ATK */
	{ 252,   0,   0, 252,   4,   0 }, /* 9 TR_SPA */
};

/* Computes Gen 3+ stats matching ComputeMonStats() in poketopia_ai_battle.c. */
static void CliComputeMonStats(
	const uint8_t baseStats[6],
	uint8_t level,
	uint8_t nature,
	uint8_t evPreset,
	uint8_t gimmickFlags,
	uint16_t outStats[6]) {
	static const uint8_t kNatureStatIdx[5] = { 1u, 2u, 5u, 3u, 4u };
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
				uint32_t hp = ((2u * base + 31u + kCliEvPresets[preset][0] / 4u) * lv) / 100u + lv + 10u;
				outStats[0] = (uint16_t) (hp > 0xFFFFu ? 0xFFFFu : hp);
			}
		} else {
			uint32_t iv = (s == 5u && speedZero) ? 0u : 31u;
			uint32_t st = ((2u * base + iv + kCliEvPresets[preset][s] / 4u) * lv) / 100u + 5u;
			if (plusStat != minusStat) {
				if (s == plusStat) st = (st * 110u) / 100u;
				else if (s == minusStat) st = (st * 90u) / 100u;
			}
			outStats[s] = (uint16_t) (st == 0u ? 1u : (st > 0xFFFFu ? 0xFFFFu : st));
		}
	}
}

static uint8_t CliRomMaskToInternal(uint8_t romMask) {
	uint8_t out = 0u;
	if (romMask & (1u << POKE_AIB_ROM_GIMMICK_MEGA)) out |= POKE_AIB_GIMMICK_MEGA;
	if (romMask & (1u << POKE_AIB_ROM_GIMMICK_ULTRA_BURST)) out |= POKE_AIB_GIMMICK_ULTRA_BURST;
	if (romMask & (1u << POKE_AIB_ROM_GIMMICK_Z_MOVE)) out |= POKE_AIB_GIMMICK_ZMOVE;
	if (romMask & (1u << POKE_AIB_ROM_GIMMICK_DYNAMAX)) out |= POKE_AIB_GIMMICK_DYNAMAX;
	if (romMask & (1u << POKE_AIB_ROM_GIMMICK_TERA)) out |= POKE_AIB_GIMMICK_TERA;
	return out;
}

#ifndef POKE_BATTLE_CLI_UNIT_TEST
static uint8_t CliInferCanGimmickMask(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimMon* mon,
	uint8_t allowedRomMask) {
	if (!mon || mon->species == 0u || allowedRomMask == 0u || !bdb || !bdb->baseDb) {
		return 0u;
	}
	const struct PoketopiaAiDatabase* baseDb = bdb->baseDb;
	uint32_t itFlags = (baseDb->items && mon->item < POKE_AI_MAX_ITEMS_CAP)
		? baseDb->items[mon->item].flags : 0u;
	uint8_t mask = 0u;

	if (allowedRomMask & (1u << POKE_AIB_ROM_GIMMICK_MEGA)) {
		bool canMega = ((itFlags & POKE_AI_IFLAG_MEGA_STONE) != 0u);
		if (!canMega) {
			for (uint16_t i = 0u; i < baseDb->formCount; ++i) {
				const struct PoketopiaAiFormMeta* fm = &baseDb->forms[i];
				if (fm->baseSpecies == mon->species && fm->kind == POKE_AI_FORM_MEGA_MOVE) {
					for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
						if (mon->moves[m] == fm->triggerId) {
							canMega = true;
							break;
						}
					}
					if (canMega) break;
				}
			}
		}
		if (canMega) mask |= POKE_AIB_GIMMICK_MEGA;
	}
	if (allowedRomMask & (1u << POKE_AIB_ROM_GIMMICK_ULTRA_BURST)) {
		for (uint16_t i = 0u; i < baseDb->formCount; ++i) {
			const struct PoketopiaAiFormMeta* fm = &baseDb->forms[i];
			if (fm->kind == POKE_AI_FORM_ULTRA_BURST
					&& fm->baseSpecies == mon->species
					&& fm->triggerId == mon->item) {
				mask |= POKE_AIB_GIMMICK_ULTRA_BURST;
				break;
			}
		}
	}
	if ((allowedRomMask & (1u << POKE_AIB_ROM_GIMMICK_Z_MOVE))
			&& (itFlags & POKE_AI_IFLAG_Z_CRYSTAL) != 0u) {
		mask |= POKE_AIB_GIMMICK_ZMOVE;
	}
	if (allowedRomMask & (1u << POKE_AIB_ROM_GIMMICK_DYNAMAX)) {
		mask |= POKE_AIB_GIMMICK_DYNAMAX;
	}
	if ((allowedRomMask & (1u << POKE_AIB_ROM_GIMMICK_TERA)) && mon->teraType != 0u) {
		mask |= POKE_AIB_GIMMICK_TERA;
	}
	return mask;
}

struct CliTeamSlotSpec {
	uint16_t species;
	uint16_t ability;
	uint16_t item;
	uint16_t moves[POKE_AIB_MAX_MOVES];
	uint8_t level;
	uint8_t teraType;
	uint8_t nature;
	uint8_t evPreset;
	uint8_t gimmickFlags;
};

struct CliTeam {
	uint8_t count;
	uint16_t poolId;
	struct CliTeamSlotSpec slots[POKE_AIB_MAX_PARTY];
};

static bool CliSpeciesUsable(const struct PoketopiaAiBattleDatabase* bdb, uint16_t species) {
	return bdb && bdb->baseDb && bdb->baseDb->species
		&& species != 0u && species < POKE_AI_MAX_SPECIES_CAP
		&& bdb->baseDb->species[species].valid
		&& bdb->baseDb->species[species].baseStats[0] > 0u;
}

static bool CliTeamHasSpecies(const struct CliTeam* t, uint16_t species) {
	for (uint8_t i = 0; i < t->count; ++i) {
		if (t->slots[i].species == species) return true;
	}
	return false;
}

/* Returns true when the sampled team already carries non-zero held item (Colosseum Item Clause). */
static bool CliTeamHasItem(const struct CliTeam* t, uint16_t item) {
	if (item == 0u) return false;
	for (uint8_t i = 0; i < t->count; ++i) {
		if (t->slots[i].item == item) return true;
	}
	return false;
}

static bool CliMovesHas(const uint16_t moves[POKE_AIB_MAX_MOVES], uint16_t mv) {
	for (uint8_t i = 0; i < POKE_AIB_MAX_MOVES; ++i) {
		if (moves[i] == mv) return true;
	}
	return false;
}

static uint8_t CliInferEvPresetAndNature(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint16_t species,
	uint8_t modeMask,
	uint8_t* outNature) {
	const struct PoketopiaAiSpeciesMeta* sm = PoketopiaAiGetSpeciesMetaForMask(
		bdb->baseDb, modeMask, species);
	const uint8_t* bs = sm ? sm->baseStats : bdb->baseDb->species[species].baseStats;
	bool phys = (bs[1] >= bs[3]);
	if (bs[5] >= 80u) {
		*outNature = phys ? 13u : 10u; /* Jolly / Timid */
		return phys ? POKE_AIB_EV_FAST_ATK : POKE_AIB_EV_FAST_SPA;
	}
	*outNature = phys ? 3u : 15u; /* Adamant / Modest */
	return phys ? POKE_AIB_EV_BULKY_ATK : POKE_AIB_EV_BULKY_SPA;
}

static bool CliMoveValidForMask(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t modeMask,
	uint16_t moveId) {
	if (!bdb || !bdb->baseDb || moveId == 0u || moveId >= POKE_AI_MAX_MOVES_CAP) {
		return false;
	}
	const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(
		bdb->baseDb, modeMask, moveId);
	return mm && mm->valid;
}

static bool CliValidateSpecMoves(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t modeMask,
	struct CliTeamSlotSpec* spec) {
	if (!bdb->baseDb->moves) return false;
	uint16_t clean[POKE_AIB_MAX_MOVES] = { 0, 0, 0, 0 };
	uint8_t n = 0u;
	for (uint8_t i = 0; i < POKE_AIB_MAX_MOVES; ++i) {
		uint16_t mv = spec->moves[i];
		if (CliMoveValidForMask(bdb, modeMask, mv) && !CliMovesHas(clean, mv)) {
			clean[n++] = mv;
		}
	}
	if (n == 0u) return false;
	memcpy(spec->moves, clean, sizeof(clean));
	return true;
}

static bool CliTryAddLayer3Build(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t modeMask,
	uint32_t buildIdx,
	struct CliTeam* team) {
	const struct PoketopiaAiSpeciesBuildEntry* sb = &bdb->speciesBuilds[buildIdx];
	if (!CliSpeciesUsable(bdb, sb->species) || CliTeamHasSpecies(team, sb->species)) {
		return false;
	}
	const struct PoketopiaAiSpeciesMeta* sm = PoketopiaAiGetSpeciesMetaForMask(
		bdb->baseDb, modeMask, sb->species);
	if (!sm) {
		sm = &bdb->baseDb->species[sb->species];
	}
	struct CliTeamSlotSpec spec;
	memset(&spec, 0, sizeof(spec));
	spec.species = sb->species;
	spec.level = 50u;
	spec.ability = sb->ability ? sb->ability : sm->abilities[0];
	spec.item = sb->item;
	spec.teraType = sb->teraType ? sb->teraType : sm->type1;
	if ((modeMask & POKE_AI_BALANCE_MASK_BONUS_MOVES) != 0u
			&& bdb->bonusMoves && sb->species < POKE_AI_MAX_SPECIES_CAP
			&& bdb->bonusMoves[sb->species].count > 0u) {
		const struct PoketopiaAiBattleBonusMoves* bm = &bdb->bonusMoves[sb->species];
		uint8_t mc = 0u;
		/* Include up to 2 curated bonus moves first, then fill from the build moves. */
		for (uint8_t i = 0; i < bm->count && i < POKE_AIB_MAX_MOVES && mc < 2u; ++i) {
			uint16_t mv = bm->moves[i];
			if (CliMoveValidForMask(bdb, modeMask, mv) && !CliMovesHas(spec.moves, mv)) {
				spec.moves[mc++] = mv;
			}
		}
		for (uint8_t i = 0; i < POKE_AIB_MAX_MOVES && mc < POKE_AIB_MAX_MOVES; ++i) {
			uint16_t mv = sb->moves[i];
			if (CliMoveValidForMask(bdb, modeMask, mv) && !CliMovesHas(spec.moves, mv)) {
				spec.moves[mc++] = mv;
			}
		}
		for (uint8_t i = 0; i < bm->count && i < POKE_AIB_MAX_MOVES && mc < POKE_AIB_MAX_MOVES; ++i) {
			uint16_t mv = bm->moves[i];
			if (CliMoveValidForMask(bdb, modeMask, mv) && !CliMovesHas(spec.moves, mv)) {
				spec.moves[mc++] = mv;
			}
		}
	} else {
		memcpy(spec.moves, sb->moves, sizeof(spec.moves));
	}
	spec.evPreset = CliInferEvPresetAndNature(bdb, sb->species, modeMask, &spec.nature);
	spec.gimmickFlags = spec.teraType ? POKE_AIB_GIMMICK_TERA : 0u;
	if (!CliValidateSpecMoves(bdb, modeMask, &spec)) {
		return false;
	}
	team->slots[team->count++] = spec;
	return true;
}

static bool CliFillArchetypeSpec(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t format,
	uint8_t modeMask,
	uint16_t species,
	uint16_t ability,
	uint16_t item,
	uint8_t teraType,
	const uint16_t* reqMoves,
	uint8_t reqCount,
	const uint16_t* flexMoves,
	uint8_t flexCount,
	struct CliTeamSlotSpec* outSpec) {
	if (!CliSpeciesUsable(bdb, species)) return false;
	memset(outSpec, 0, sizeof(*outSpec));
	outSpec->species = species;
	outSpec->level = 50u;

	const struct PoketopiaAiSpeciesMeta* sm = PoketopiaAiGetSpeciesMetaForMask(
		bdb->baseDb, modeMask, species);
	if (!sm) {
		sm = &bdb->baseDb->species[species];
	}

	const struct PoketopiaAiSpeciesBuildEntry* fallback = NULL;
	int32_t bIdx = (format == POKE_AI_FORMAT_DOUBLES)
		? bdb->buildIdxDoubles[species] : bdb->buildIdxSingles[species];
	if (bIdx < 0) {
		bIdx = (format == POKE_AI_FORMAT_DOUBLES)
			? bdb->buildIdxSingles[species] : bdb->buildIdxDoubles[species];
	}
	if (bIdx >= 0 && (uint32_t) bIdx < bdb->speciesBuildCount) {
		fallback = &bdb->speciesBuilds[bIdx];
	}

	outSpec->ability = ability ? ability
		: (fallback && fallback->ability ? fallback->ability : sm->abilities[0]);
	outSpec->item = item ? item : (fallback ? fallback->item : 0u);
	outSpec->teraType = teraType ? teraType
		: (fallback && fallback->teraType ? fallback->teraType : sm->type1);

	uint8_t mc = 0u;
	for (uint8_t i = 0; i < reqCount && mc < POKE_AIB_MAX_MOVES; ++i) {
		uint16_t mv = reqMoves[i];
		if (CliMoveValidForMask(bdb, modeMask, mv) && !CliMovesHas(outSpec->moves, mv)) {
			outSpec->moves[mc++] = mv;
		}
	}
	for (uint8_t i = 0; i < flexCount && mc < POKE_AIB_MAX_MOVES; ++i) {
		uint16_t mv = flexMoves[i];
		if (CliMoveValidForMask(bdb, modeMask, mv) && !CliMovesHas(outSpec->moves, mv)) {
			outSpec->moves[mc++] = mv;
		}
	}
	if ((modeMask & POKE_AI_BALANCE_MASK_BONUS_MOVES) != 0u
			&& bdb->bonusMoves && species < POKE_AI_MAX_SPECIES_CAP) {
		const struct PoketopiaAiBattleBonusMoves* bm = &bdb->bonusMoves[species];
		for (uint8_t i = 0; i < bm->count && i < POKE_AIB_MAX_MOVES && mc < POKE_AIB_MAX_MOVES; ++i) {
			uint16_t mv = bm->moves[i];
			if (CliMoveValidForMask(bdb, modeMask, mv) && !CliMovesHas(outSpec->moves, mv)) {
				outSpec->moves[mc++] = mv;
			}
		}
	}
	if (fallback) {
		for (uint8_t i = 0; i < POKE_AIB_MAX_MOVES && mc < POKE_AIB_MAX_MOVES; ++i) {
			uint16_t mv = fallback->moves[i];
			if (CliMoveValidForMask(bdb, modeMask, mv) && !CliMovesHas(outSpec->moves, mv)) {
				outSpec->moves[mc++] = mv;
			}
		}
	}
	outSpec->evPreset = CliInferEvPresetAndNature(bdb, species, modeMask, &outSpec->nature);
	outSpec->gimmickFlags = outSpec->teraType ? POKE_AIB_GIMMICK_TERA : 0u;
	return CliValidateSpecMoves(bdb, modeMask, outSpec);
}

/*
 * Deterministically samples one Singles (3-mon) or Doubles (4-mon) team from
 * Layer 1 (Colosseum pools), Layer 2 (archetypes / partner combos), or Layer 3
 * (all-species auto builds including minors), honoring modeMask overlays.
 */
static bool CliSampleTeam(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t format,
	uint8_t modeMask,
	uint8_t layerMode,
	const uint32_t* npcIdx,
	uint32_t npcCount,
	const uint32_t* archIdx,
	uint32_t archCount,
	const uint32_t* buildIdx,
	uint32_t buildCount,
	uint32_t* rng,
	struct CliTeam* outTeam) {
	uint8_t targetSize = (format == POKE_AI_FORMAT_DOUBLES) ? 4u : 3u;
	memset(outTeam, 0, sizeof(*outTeam));
	outTeam->poolId = POKE_AIB_POOL_ID_UNKNOWN;

	if (layerMode == 0u && npcCount > 0u) {
		/* Layer 1: pick one Colosseum pool uniformly (unbiased by variant row count),
		 * then draw per-slot variants weighted by ns->weight while honoring Species & Item Clauses. */
		uint16_t uniquePools[2048];
		uint32_t uniquePoolCount = 0u;
		for (uint32_t k = 0; k < npcCount && uniquePoolCount < 2048u; ++k) {
			uint16_t pid = bdb->npcSets[npcIdx[k]].poolId;
			bool seen = false;
			for (uint32_t u = 0; u < uniquePoolCount; ++u) {
				if (uniquePools[u] == pid) {
					seen = true;
					break;
				}
			}
			if (!seen) {
				uniquePools[uniquePoolCount++] = pid;
			}
		}
		uint16_t poolId = uniquePoolCount > 0u
			? uniquePools[CliXorshift32(rng) % uniquePoolCount]
			: bdb->npcSets[npcIdx[CliXorshift32(rng) % npcCount]].poolId;
		outTeam->poolId = poolId;

		/* Gather pool rows and distinct slot IDs for weighted per-slot sampling. */
		uint32_t poolRows[96];
		uint32_t poolRowCount = 0u;
		uint8_t slotIds[16];
		uint8_t slotIdCount = 0u;
		for (uint32_t k = 0; k < npcCount && poolRowCount < 96u; ++k) {
			const struct PoketopiaAiNpcSetEntry* ns = &bdb->npcSets[npcIdx[k]];
			if (ns->poolId != poolId) continue;
			poolRows[poolRowCount++] = npcIdx[k];
			bool seenSlot = false;
			for (uint8_t s = 0; s < slotIdCount; ++s) {
				if (slotIds[s] == ns->slotId) {
					seenSlot = true;
					break;
				}
			}
			if (!seenSlot && slotIdCount < 16u) {
				slotIds[slotIdCount++] = ns->slotId;
			}
		}
		for (uint8_t s = slotIdCount; s > 1u; --s) {
			uint8_t j = (uint8_t) (CliXorshift32(rng) % s);
			uint8_t tmp = slotIds[s - 1u];
			slotIds[s - 1u] = slotIds[j];
			slotIds[j] = tmp;
		}
		for (uint8_t s = 0; s < slotIdCount && outTeam->count < targetSize; ++s) {
			uint8_t targetSlot = slotIds[s];
			uint32_t cands[16];
			uint32_t weights[16];
			uint32_t candCount = 0u;
			uint32_t totalW = 0u;
			for (uint32_t r = 0; r < poolRowCount && candCount < 16u; ++r) {
				const struct PoketopiaAiNpcSetEntry* ns = &bdb->npcSets[poolRows[r]];
				if (ns->slotId != targetSlot) continue;
				if (!CliSpeciesUsable(bdb, ns->species)
						|| CliTeamHasSpecies(outTeam, ns->species)
						|| CliTeamHasItem(outTeam, ns->item)) {
					continue;
				}
				const struct PoketopiaAiSpeciesMeta* sm = PoketopiaAiGetSpeciesMetaForMask(
					bdb->baseDb, modeMask, ns->species);
				if (!sm) sm = &bdb->baseDb->species[ns->species];
				struct CliTeamSlotSpec spec;
				memset(&spec, 0, sizeof(spec));
				spec.species = ns->species;
				spec.level = 50u;
				spec.ability = ns->ability ? ns->ability : sm->abilities[0];
				spec.item = ns->item;
				spec.teraType = ns->teraType ? ns->teraType : sm->type1;
				spec.nature = ns->nature;
				spec.evPreset = ns->evPreset;
				spec.gimmickFlags = ns->gimmickFlags;
				memcpy(spec.moves, ns->moves, sizeof(spec.moves));
				if (!CliValidateSpecMoves(bdb, modeMask, &spec)) continue;
				uint32_t w = ns->weight > 0u ? (uint32_t) ns->weight : 1u;
				cands[candCount] = poolRows[r];
				weights[candCount] = w;
				candCount++;
				totalW += w;
			}
			if (candCount > 0u && totalW > 0u) {
				uint32_t roll = CliXorshift32(rng) % totalW;
				uint32_t acc = 0u;
				uint32_t chosenIdx = cands[0];
				for (uint32_t c = 0; c < candCount; ++c) {
					acc += weights[c];
					if (roll < acc) {
						chosenIdx = cands[c];
						break;
					}
				}
				const struct PoketopiaAiNpcSetEntry* ns = &bdb->npcSets[chosenIdx];
				const struct PoketopiaAiSpeciesMeta* sm = PoketopiaAiGetSpeciesMetaForMask(
					bdb->baseDb, modeMask, ns->species);
				if (!sm) sm = &bdb->baseDb->species[ns->species];
				struct CliTeamSlotSpec spec;
				memset(&spec, 0, sizeof(spec));
				spec.species = ns->species;
				spec.level = 50u;
				spec.ability = ns->ability ? ns->ability : sm->abilities[0];
				spec.item = ns->item;
				spec.teraType = ns->teraType ? ns->teraType : sm->type1;
				spec.nature = ns->nature;
				spec.evPreset = ns->evPreset;
				spec.gimmickFlags = ns->gimmickFlags;
				memcpy(spec.moves, ns->moves, sizeof(spec.moves));
				outTeam->slots[outTeam->count++] = spec;
			}
		}
		if (outTeam->count < targetSize) {
			uint32_t offset = CliXorshift32(rng) % npcCount;
			for (uint32_t k = 0; k < npcCount && outTeam->count < targetSize; ++k) {
				const struct PoketopiaAiNpcSetEntry* ns = &bdb->npcSets[npcIdx[(offset + k) % npcCount]];
				if (!CliSpeciesUsable(bdb, ns->species)
						|| CliTeamHasSpecies(outTeam, ns->species)
						|| CliTeamHasItem(outTeam, ns->item)) {
					continue;
				}
				const struct PoketopiaAiSpeciesMeta* sm = PoketopiaAiGetSpeciesMetaForMask(
					bdb->baseDb, modeMask, ns->species);
				if (!sm) sm = &bdb->baseDb->species[ns->species];
				struct CliTeamSlotSpec spec;
				memset(&spec, 0, sizeof(spec));
				spec.species = ns->species;
				spec.level = 50u;
				spec.ability = ns->ability ? ns->ability : sm->abilities[0];
				spec.item = ns->item;
				spec.teraType = ns->teraType ? ns->teraType : sm->type1;
				spec.nature = ns->nature;
				spec.evPreset = ns->evPreset;
				spec.gimmickFlags = ns->gimmickFlags;
				memcpy(spec.moves, ns->moves, sizeof(spec.moves));
				if (CliValidateSpecMoves(bdb, modeMask, &spec)) {
					outTeam->slots[outTeam->count++] = spec;
				}
			}
		}
	} else if (layerMode == 1u && archCount > 0u) {
		/* Layer 2: Partner combo (in Doubles) + representative archetypes. */
		uint32_t offset = CliXorshift32(rng) % archCount;
		if (format == POKE_AI_FORMAT_DOUBLES) {
			for (uint32_t k = 0; k < archCount && outTeam->count + 2u <= targetSize; ++k) {
				const struct PoketopiaAiArchetypeEntry* ae = &bdb->archetypes[archIdx[(offset + k) % archCount]];
				if (ae->kind != POKE_AIB_ARCH_KIND_PARTNER_COMBO || ae->partnerSpecies == 0u) continue;
				struct CliTeamSlotSpec s0, s1;
				if (CliFillArchetypeSpec(
						bdb, format, modeMask, ae->species, ae->ability, ae->item, ae->teraType,
						ae->reqMoves, ae->reqMoveCount, ae->flexMoves, ae->flexMoveCount, &s0)
						&& !CliTeamHasSpecies(outTeam, s0.species)
						&& CliFillArchetypeSpec(
							bdb, format, modeMask, ae->partnerSpecies, 0u, ae->partnerItem, 0u,
							NULL, 0u, NULL, 0u, &s1)
						&& s1.species != s0.species
						&& !CliTeamHasSpecies(outTeam, s1.species)) {
					outTeam->slots[outTeam->count++] = s0;
					outTeam->slots[outTeam->count++] = s1;
					break;
				}
			}
		}
		for (uint32_t k = 0; k < archCount && outTeam->count < targetSize; ++k) {
			const struct PoketopiaAiArchetypeEntry* ae = &bdb->archetypes[archIdx[(offset + k) % archCount]];
			if (ae->kind != POKE_AIB_ARCH_KIND_ARCHETYPE) continue;
			if (CliTeamHasSpecies(outTeam, ae->species)) continue;
			struct CliTeamSlotSpec spec;
			if (CliFillArchetypeSpec(
					bdb, format, modeMask, ae->species, ae->ability, ae->item, ae->teraType,
					ae->reqMoves, ae->reqMoveCount, ae->flexMoves, ae->flexMoveCount, &spec)) {
				outTeam->slots[outTeam->count++] = spec;
			}
		}
	}

	/* Fill remaining slots (or full Layer 3 minor-species mix) from speciesBuilds. */
	if (buildCount > 0u) {
		for (uint32_t tries = 0; tries < 256u && outTeam->count < targetSize; ++tries) {
			uint32_t pick = CliXorshift32(rng) % buildCount;
			(void) CliTryAddLayer3Build(bdb, modeMask, buildIdx[pick], outTeam);
		}
	}
	return outTeam->count == targetSize;
}

static void CliInitSimMonFromSpec(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct CliTeamSlotSpec* spec,
	uint8_t modeMask,
	uint8_t allowedRomMask,
	struct PoketopiaSimMon* outMon,
	struct PoketopiaAiBattleSelfSlot* outSelf) {
	memset(outMon, 0, sizeof(*outMon));
	memset(outSelf, 0, sizeof(*outSelf));

	const struct PoketopiaAiSpeciesMeta* sm = PoketopiaAiGetSpeciesMetaForMask(
		bdb->baseDb, modeMask, spec->species);
	if (!sm) {
		sm = &bdb->baseDb->species[spec->species];
	}
	uint16_t stats[6];
	CliComputeMonStats(sm->baseStats, spec->level, spec->nature, spec->evPreset, spec->gimmickFlags, stats);

	outMon->species = spec->species;
	outMon->baseSpecies = spec->species;
	outMon->ability = spec->ability;
	outMon->passiveAbility = ((modeMask & POKE_AI_BALANCE_MASK_PASSIVE) != 0u)
		? PoketopiaAiGetPassiveForMask(bdb->baseDb, modeMask, spec->species, spec->ability)
		: 0u;
	outMon->item = spec->item;
	outMon->level = spec->level;
	outMon->type1 = sm->type1;
	outMon->type2 = sm->type2;
	outMon->baseType1 = sm->type1;
	outMon->baseType2 = sm->type2;
	outMon->teraType = spec->teraType ? spec->teraType : sm->type1;
	outMon->dynamaxLevel = 10u;
	outMon->curHp = stats[0];
	outMon->maxHp = stats[0];
	outMon->baseMaxHp = stats[0];
	for (uint8_t i = 0; i < 5u; ++i) {
		outMon->stats[i] = stats[i + 1u];
	}
	for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
		outMon->moves[m] = spec->moves[m];
		outMon->pp[m] = spec->moves[m] ? 10u : 0u;
	}
	outMon->canGimmickMask = CliInferCanGimmickMask(bdb, outMon, allowedRomMask);

	outSelf->species = spec->species;
	outSelf->item = spec->item;
	outSelf->ability = spec->ability;
	outSelf->passiveAbility = outMon->passiveAbility;
	outSelf->level = spec->level;
	outSelf->teraType = outMon->teraType;
	outSelf->nature = spec->nature;
	outSelf->evPreset = spec->evPreset;
	outSelf->gimmickFlags = outMon->canGimmickMask | (spec->gimmickFlags & POKE_AIB_GIMMICK_SPEED_ZERO);
	outSelf->curHp = stats[0];
	outSelf->maxHp = stats[0];
	for (uint8_t i = 0; i < 5u; ++i) {
		outSelf->stats[i] = stats[i + 1u];
	}
	memcpy(outSelf->moves, outMon->moves, sizeof(outSelf->moves));
	memcpy(outSelf->pp, outMon->pp, sizeof(outSelf->pp));
}

static void CliInitPublicSession(
	struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t format,
	uint8_t modeMask,
	uint8_t actingSide,
	uint32_t battleSeed,
	uint8_t allowedRomMask,
	const struct CliTeam* selfTeam,
	const struct PoketopiaAiBattleSelfSlot* selfSlots,
	const struct CliTeam* oppTeam) {
	struct PoketopiaAiBattleInitReq ireq;
	memset(&ireq, 0, sizeof(ireq));
	ireq.battleSeed = battleSeed;
	ireq.format = format;
	ireq.actingSide = actingSide;
	ireq.balanceModeMask = modeMask;
	ireq.oppCount = oppTeam->count;
	ireq.selfCount = selfTeam->count;
	ireq.allowedGimmickMask = allowedRomMask;
	ireq.poolId = oppTeam->poolId;
	for (uint8_t i = 0; i < oppTeam->count; ++i) {
		uint16_t sp = oppTeam->slots[i].species;
		const struct PoketopiaAiSpeciesMeta* sm = PoketopiaAiGetSpeciesMetaForMask(
			bdb->baseDb, modeMask, sp);
		if (!sm) sm = &bdb->baseDb->species[sp];
		ireq.oppSpecies[i] = sp;
		ireq.oppLevel[i] = oppTeam->slots[i].level;
		ireq.oppType1[i] = sm->type1;
		ireq.oppType2[i] = sm->type2;
		ireq.oppRevealPolicy[i] = POKE_AI_POLICY_PUBLIC;
		ireq.oppPublicPassive[i] = 0u; /* Strictly fair-play: revealed only upon trigger. */
	}
	PoketopiaAiBattleSessionInit(sess, bdb, &ireq);
	PoketopiaAiBattleSessionSyncSelf(sess, 0u, selfTeam->count, selfSlots);
}
#endif /* POKE_BATTLE_CLI_UNIT_TEST */

static bool CliIsEntryAbility(const struct PoketopiaAiBattleDatabase* bdb, uint16_t ability) {
	if (!bdb || !bdb->baseDb || !bdb->baseDb->abilities
			|| ability == 0u || ability >= POKE_AI_MAX_ABILITIES_CAP) {
		return false;
	}
	if ((bdb->simAbilities.neutralizingGas != 0u && ability == bdb->simAbilities.neutralizingGas)
			|| (bdb->simAbilities.customFastEater != 0u && ability == bdb->simAbilities.customFastEater)) {
		return true;
	}
	const uint64_t f = bdb->baseDb->abilities[ability].flags;
	const uint64_t entryMask = POKE_AI_AFLAG_INTIMIDATE
		| POKE_AI_AFLAG_SUN_SETTER | POKE_AI_AFLAG_RAIN_SETTER
		| POKE_AI_AFLAG_SAND_SETTER | POKE_AI_AFLAG_SNOW_SETTER
		| POKE_AI_AFLAG_ETERR_SETTER | POKE_AI_AFLAG_GTERR_SETTER
		| POKE_AI_AFLAG_PTERR_SETTER | POKE_AI_AFLAG_MTERR_SETTER
		| POKE_AI_AFLAG_NEUTRALIZING_GAS;
	return (f & entryMask) != 0ULL;
}

static bool CliIsNeutralizingGasAbility(const struct PoketopiaAiBattleDatabase* bdb, uint16_t ability) {
	if (!bdb || ability == 0u) {
		return false;
	}
	if (bdb->simAbilities.neutralizingGas != 0u && ability == bdb->simAbilities.neutralizingGas) {
		return true;
	}
	return bdb->baseDb && bdb->baseDb->abilities && ability < POKE_AI_MAX_ABILITIES_CAP
		&& (bdb->baseDb->abilities[ability].flags & POKE_AI_AFLAG_NEUTRALIZING_GAS) != 0ULL;
}

static bool CliIsNeutralizingGasActive(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* sim) {
	if (!bdb || !sim) {
		return false;
	}
	uint8_t maxFlanks = (sim->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	bool hasPassive = (sim->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) != 0u;
	for (uint8_t s = 0u; s < 2u; ++s) {
		for (uint8_t f = 0u; f < maxFlanks; ++f) {
			uint8_t slot = sim->activeIdx[s][f];
			if (slot == POKE_SIM_SLOT_NONE || slot >= POKE_AIB_MAX_PARTY) continue;
			const struct PoketopiaSimMon* m = &sim->party[s][slot];
			if (m->species == 0u || m->fainted || m->curHp == 0u || m->gastroAcid) continue;
			if (CliIsNeutralizingGasAbility(bdb, m->ability)) return true;
			if (hasPassive && m->passiveAbility != 0u && m->passiveAbility != m->ability
					&& CliIsNeutralizingGasAbility(bdb, m->passiveAbility)) {
				return true;
			}
		}
	}
	return false;
}

static void CliEmitEventBothFlags(
	struct PoketopiaAiBattleSession* sessA,
	struct PoketopiaAiBattleSession* sessB,
	uint32_t* nextSeq,
	uint8_t eventType,
	uint8_t realSide,
	uint8_t realFlank,
	uint8_t partySlot,
	uint16_t arg0,
	uint16_t arg1,
	uint8_t flags) {
	struct PoketopiaAiBattleObsEvent ev;
	memset(&ev, 0, sizeof(ev));
	ev.eventSeq = (*nextSeq)++;
	ev.eventType = eventType;
	ev.battler = (uint8_t) ((realSide & 1u) + ((realFlank & 1u) * 2u));
	ev.partySlot = partySlot;
	ev.arg0 = arg0;
	ev.arg1 = arg1;
	ev.flags = flags;
	PoketopiaAiBattleSessionObserve(sessA, &ev);
	PoketopiaAiBattleSessionObserve(sessB, &ev);
}

static void CliEmitEventBoth(
	struct PoketopiaAiBattleSession* sessA,
	struct PoketopiaAiBattleSession* sessB,
	uint32_t* nextSeq,
	uint8_t eventType,
	uint8_t realSide,
	uint8_t realFlank,
	uint8_t partySlot,
	uint16_t arg0,
	uint16_t arg1) {
	CliEmitEventBothFlags(sessA, sessB, nextSeq, eventType, realSide, realFlank, partySlot, arg0, arg1, 0u);
}

/*
 * Emits switch-in ABILITY_REVEALED for normal and (when PASSIVE is enabled)
 * distinct passive entry abilities, respecting Neutralizing Gas suppression
 * and Fast Eater berry consumption checks.
 */
static void CliEmitSwitchInAbilityEvents(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* sim,
	struct PoketopiaAiBattleSession* sessA,
	struct PoketopiaAiBattleSession* sessB,
	uint32_t* nextSeq,
	uint8_t side,
	uint8_t flank,
	uint8_t slot,
	uint16_t itemBefore,
	bool ngActiveBefore) {
	const struct PoketopiaSimMon* mon = &sim->party[side][slot];
	if (mon->fainted || mon->gastroAcid) {
		return;
	}
	bool ngActiveAfter = CliIsNeutralizingGasActive(bdb, sim);
	uint16_t feId = bdb ? bdb->simAbilities.customFastEater : 0u;
	uint16_t passiveAb = ((sim->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) != 0u
			&& mon->passiveAbility != 0u && mon->passiveAbility != mon->ability)
		? mon->passiveAbility : 0u;
	uint16_t abList[2] = { mon->ability, passiveAb };
	uint8_t flagsList[2] = { 0u, POKE_AIB_EVT_FLAG_PASSIVE };
	for (uint8_t pass = 0u; pass < 2u; ++pass) {
		uint16_t ab = abList[pass];
		if (!CliIsEntryAbility(bdb, ab)) {
			continue;
		}
		bool isNg = CliIsNeutralizingGasAbility(bdb, ab);
		if (!isNg && (ngActiveBefore || ngActiveAfter)) {
			continue;
		}
		if (feId != 0u && ab == feId
				&& !(mon->fastEaterCustap != 0u || (itemBefore != 0u && mon->item == 0u))) {
			continue;
		}
		CliEmitEventBothFlags(sessA, sessB, nextSeq, POKE_AIB_EVT_ABILITY_REVEALED,
			side, flank, slot, ab, 0u, flagsList[pass]);
	}
}

/*
 * Builds a fair-play PoketopiaSimState from realSide's perspective:
 *   - sim side 0 = exact known state of realSide
 *   - sim side 1 = MAP hypothesis from sess->opp[] overlaid ONLY with public
 *     battle state (HP ratio, status, stat stages, active gimmick, turns).
 */
static void CliBuildPerspectiveState(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaSimState* realSim,
	uint8_t realSide,
	uint8_t allowedRomMask,
	struct PoketopiaSimState* outSt) {
	uint8_t oppSide = realSide ^ 1u;
	uint8_t allowedInternal = CliRomMaskToInternal(allowedRomMask);
	memset(outSt, 0, sizeof(*outSt));

	outSt->format = realSim->format;
	outSt->balanceModeMask = realSim->balanceModeMask;
	outSt->turnNumber = realSim->turnNumber;
	outSt->turnsSimulated = realSim->turnsSimulated;
	outSt->weather = realSim->weather;
	outSt->weatherTurns = realSim->weatherTurns;
	outSt->terrain = realSim->terrain;
	outSt->terrainTurns = realSim->terrainTurns;
	outSt->trickRoomTurns = realSim->trickRoomTurns;
	outSt->gravityTurns = realSim->gravityTurns;

	outSt->sideReflect[0] = realSim->sideReflect[realSide];
	outSt->sideReflect[1] = realSim->sideReflect[oppSide];
	outSt->sideLightScreen[0] = realSim->sideLightScreen[realSide];
	outSt->sideLightScreen[1] = realSim->sideLightScreen[oppSide];
	outSt->sideAuroraVeil[0] = realSim->sideAuroraVeil[realSide];
	outSt->sideAuroraVeil[1] = realSim->sideAuroraVeil[oppSide];
	outSt->sideTailwind[0] = realSim->sideTailwind[realSide];
	outSt->sideTailwind[1] = realSim->sideTailwind[oppSide];
	outSt->sideStealthRock[0] = realSim->sideStealthRock[realSide];
	outSt->sideStealthRock[1] = realSim->sideStealthRock[oppSide];
	outSt->sideSpikes[0] = realSim->sideSpikes[realSide];
	outSt->sideSpikes[1] = realSim->sideSpikes[oppSide];
	outSt->sideToxicSpikes[0] = realSim->sideToxicSpikes[realSide];
	outSt->sideToxicSpikes[1] = realSim->sideToxicSpikes[oppSide];
	outSt->sideStickyWeb[0] = realSim->sideStickyWeb[realSide];
	outSt->sideStickyWeb[1] = realSim->sideStickyWeb[oppSide];
	outSt->gimmickUsedMask[0] = realSim->gimmickUsedMask[realSide];
	outSt->gimmickUsedMask[1] = realSim->gimmickUsedMask[oppSide];
	outSt->stellarUsedTypeMask[0] = realSim->stellarUsedTypeMask[realSide];
	outSt->stellarUsedTypeMask[1] = realSim->stellarUsedTypeMask[oppSide];
	outSt->consecutiveSwitches[0] = realSim->consecutiveSwitches[realSide];
	outSt->consecutiveSwitches[1] = realSim->consecutiveSwitches[oppSide];
	outSt->totalSwitches[0] = realSim->totalSwitches[realSide];
	outSt->totalSwitches[1] = realSim->totalSwitches[oppSide];
	outSt->activeIdx[0][0] = realSim->activeIdx[realSide][0];
	outSt->activeIdx[0][1] = realSim->activeIdx[realSide][1];
	outSt->activeIdx[1][0] = realSim->activeIdx[oppSide][0];
	outSt->activeIdx[1][1] = realSim->activeIdx[oppSide][1];
	outSt->partyCount[0] = realSim->partyCount[realSide];
	outSt->partyCount[1] = realSim->partyCount[oppSide];

	memcpy(outSt->party[0], realSim->party[realSide], sizeof(outSt->party[0]));

	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaSimMon* real = &realSim->party[oppSide][i];
		const struct PoketopiaAiOppBeliefSlot* slot = &sess->opp[i];
		struct PoketopiaSimMon* dst = &outSt->party[1][i];
		if (real->species == 0u || slot->species == 0u) {
			continue;
		}

		/* Pick MAP hypothesis (highest posteriorPermille) without touching real hidden attributes. */
		uint8_t bestH = 0u;
		uint16_t bestP = 0u;
		for (uint8_t h = 0; h < slot->hypCount; ++h) {
			if (slot->hyps[h].posteriorPermille > bestP) {
				bestP = slot->hyps[h].posteriorPermille;
				bestH = h;
			}
		}

		uint16_t baseSp = slot->species;
		const struct PoketopiaAiSpeciesMeta* sm = PoketopiaAiGetSpeciesMetaForMask(
			bdb->baseDb, realSim->balanceModeMask, baseSp);
		if (!sm) {
			sm = &bdb->baseDb->species[baseSp];
		}
		dst->species = (real->activeGimmick == POKE_AIB_ROM_GIMMICK_MEGA) ? real->species : baseSp;
		dst->baseSpecies = baseSp;
		dst->level = slot->level ? slot->level : 50u;
		dst->type1 = real->type1;
		dst->type2 = real->type2;
		dst->baseType1 = sm->type1;
		dst->baseType2 = sm->type2;

		if (slot->hypCount > 0u) {
			const struct PoketopiaAiSetHypothesis* hp = &slot->hyps[bestH];
			dst->ability = (slot->revealedAbility != 0u) ? slot->revealedAbility : hp->ability;
			dst->item = slot->itemKnockedOrLost ? 0u
				: ((slot->revealedItem != 0u) ? slot->revealedItem : hp->item);
			dst->teraType = (slot->revealedTeraType != 0u) ? slot->revealedTeraType : hp->teraType;
			memcpy(dst->moves, hp->moves, sizeof(dst->moves));
			dst->canGimmickMask = (uint8_t) ((hp->gimmickFlags & allowedInternal) | slot->revealedGimmickMask);
			uint16_t calcStats[6];
			const struct PoketopiaAiSpeciesMeta* megaSm = (real->activeGimmick == POKE_AIB_ROM_GIMMICK_MEGA)
				? PoketopiaAiGetSpeciesMetaForMask(bdb->baseDb, realSim->balanceModeMask, real->species)
				: NULL;
			const uint8_t* statBase = (megaSm && megaSm->valid) ? megaSm->baseStats : sm->baseStats;
			/* Pass raw hp->gimmickFlags so POKE_AIB_GIMMICK_SPEED_ZERO applies even when gimmicks are disabled. */
			CliComputeMonStats(statBase, dst->level, hp->nature, hp->evPreset, hp->gimmickFlags, calcStats);
			dst->baseMaxHp = calcStats[0];
			for (uint8_t s = 0; s < 5u; ++s) {
				dst->stats[s] = calcStats[s + 1u];
			}
		} else {
			dst->ability = slot->revealedAbility;
			dst->item = slot->itemKnockedOrLost ? 0u : slot->revealedItem;
			dst->teraType = slot->revealedTeraType;
			uint16_t calcStats[6];
			CliComputeMonStats(sm->baseStats, dst->level, 0u, 0u, 0u, calcStats);
			dst->baseMaxHp = calcStats[0];
			for (uint8_t s = 0; s < 5u; ++s) {
				dst->stats[s] = calcStats[s + 1u];
			}
		}
		if (real->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA && slot->revealedTeraType != 0u) {
			dst->teraType = slot->revealedTeraType;
		}
		/* Fair-play passive belief: read strictly from sess->opp[i], never real->passiveAbility. */
		if ((realSim->balanceModeMask & POKE_AI_BALANCE_MASK_PASSIVE) == 0u) {
			dst->passiveAbility = 0u;
		} else if (slot->revealedPassiveAbility != 0u) {
			dst->passiveAbility = (slot->revealedPassiveAbility == dst->ability)
				? 0u : slot->revealedPassiveAbility;
		} else if (slot->passivePriorPermille >= 500u) {
			uint16_t spPassive = PoketopiaAiGetPassiveForMask(
				bdb->baseDb, realSim->balanceModeMask, slot->species, dst->ability);
			dst->passiveAbility = (spPassive == dst->ability) ? 0u : spPassive;
		} else {
			dst->passiveAbility = 0u;
		}
		for (uint8_t m = 0; m < POKE_AIB_MAX_MOVES; ++m) {
			dst->pp[m] = dst->moves[m] ? 10u : 0u;
		}

		/* Preserve observable public battle condition and HP ratio from real field state. */
		uint32_t oldMax = real->maxHp ? real->maxHp : 1u;
		uint32_t newMax = (real->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX)
			? (uint32_t) dst->baseMaxHp * 2u : (uint32_t) dst->baseMaxHp;
		if (newMax == 0u) newMax = 1u;
		uint32_t newCur = (real->curHp == 0u || real->fainted)
			? 0u : (((uint32_t) real->curHp * newMax + oldMax - 1u) / oldMax);
		if (!real->fainted && real->curHp > 0u && newCur == 0u) newCur = 1u;
		if (newCur > newMax) newCur = newMax;
		dst->maxHp = (uint16_t) (newMax > 0xFFFFu ? 0xFFFFu : newMax);
		dst->curHp = (uint16_t) newCur;
		dst->fainted = real->fainted;
		/* Normalize opposing sleep turn counter to 1 so remaining sleep duration never leaks. */
		if ((real->status1 & POKE_SIM_STATUS1_SLEEP_MASK) != 0u) {
			dst->status1 = (real->status1 & ~POKE_SIM_STATUS1_SLEEP_MASK) | 1u;
		} else {
			dst->status1 = real->status1;
		}
		memcpy(dst->statStages, real->statStages, sizeof(dst->statStages));
		dst->activeGimmick = real->activeGimmick;
		dst->dynamaxTurns = real->dynamaxTurns;
		dst->dynamaxLevel = real->dynamaxLevel;
		dst->protectStreak = real->protectStreak;
		dst->tauntTurns = real->tauntTurns;
		dst->encoreTurns = real->encoreTurns;
		dst->disableTurns = real->disableTurns;
		dst->choicedMove = 0u; /* Match live ROM FillActiveSlotSnapshot(): hide opposing Choice lock. */
		dst->substituteHp = real->substituteHp;
		dst->turnsOnField = real->turnsOnField;
		dst->flinched = real->flinched;
		dst->protectedMove = real->protectedMove;
		dst->hasUsedGimmick = real->hasUsedGimmick;
		dst->encoredMove = real->encoredMove;
		dst->disabledMove = real->disabledMove;
		dst->lastMove = real->lastMove;
		dst->toxicCounter = real->toxicCounter;
		dst->throatChopTurns = real->throatChopTurns;
		dst->speedSwapped = real->speedSwapped;
	}
}

static uint8_t CliCountAliveParty(const struct PoketopiaSimState* st, uint8_t side) {
	uint8_t alive = 0u;
	for (uint8_t i = 0; i < POKE_AIB_MAX_PARTY; ++i) {
		const struct PoketopiaSimMon* m = &st->party[side][i];
		if (m->species != 0u && !m->fainted && m->curHp > 0u) {
			alive++;
		}
	}
	return alive;
}

static bool CliGreedyMovesContain(const uint16_t moves[POKE_AIB_MAX_MOVES], uint16_t mv) {
	for (uint8_t i = 0u; i < POKE_AIB_MAX_MOVES; ++i) {
		if (moves[i] == mv) return true;
	}
	return false;
}

static bool CliCanMonActivateGimmickForGreedy(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* st,
	uint8_t side,
	const struct PoketopiaSimMon* mon,
	uint8_t romGimmick,
	uint8_t turnGimmickUsedMask) {
	if (!mon || mon->species == 0u || mon->fainted || mon->curHp == 0u) {
		return false;
	}
	uint32_t itFlags = (bdb && bdb->baseDb && bdb->baseDb->items && mon->item < POKE_AI_MAX_ITEMS_CAP)
		? bdb->baseDb->items[mon->item].flags : 0u;
	uint8_t combinedUsed = (uint8_t) (st->gimmickUsedMask[side] | turnGimmickUsedMask);
	switch (romGimmick) {
	case POKE_AIB_ROM_GIMMICK_NONE:
		return true;
	case POKE_AIB_ROM_GIMMICK_MEGA:
		if ((combinedUsed & POKE_AIB_GIMMICK_MEGA) != 0u || mon->hasUsedGimmick != 0u) return false;
		if ((mon->canGimmickMask & POKE_AIB_GIMMICK_MEGA) == 0u) return false;
		if ((itFlags & POKE_AI_IFLAG_Z_CRYSTAL) != 0u) return false;
		if (!bdb || !bdb->baseDb) return false;
		for (uint16_t i = 0u; i < bdb->baseDb->formCount; ++i) {
			const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
			if (fm->baseSpecies != mon->species) continue;
			if ((fm->kind == POKE_AI_FORM_MEGA_ITEM && fm->triggerId == mon->item)
					|| (fm->kind == POKE_AI_FORM_MEGA_MOVE && CliGreedyMovesContain(mon->moves, fm->triggerId))) {
				return true;
			}
		}
		return false;
	case POKE_AIB_ROM_GIMMICK_ULTRA_BURST:
		if ((combinedUsed & POKE_AIB_GIMMICK_ULTRA_BURST) != 0u) return false;
		if (mon->hasUsedGimmick != 0u && mon->hasUsedGimmick != POKE_AIB_GIMMICK_ZMOVE) return false;
		if ((mon->canGimmickMask & POKE_AIB_GIMMICK_ULTRA_BURST) == 0u) return false;
		if (!bdb || !bdb->baseDb) return false;
		for (uint16_t i = 0u; i < bdb->baseDb->formCount; ++i) {
			const struct PoketopiaAiFormMeta* fm = &bdb->baseDb->forms[i];
			if (fm->kind == POKE_AI_FORM_ULTRA_BURST
					&& fm->baseSpecies == mon->species
					&& fm->triggerId == mon->item) {
				return true;
			}
		}
		return false;
	case POKE_AIB_ROM_GIMMICK_Z_MOVE:
		if ((combinedUsed & POKE_AIB_GIMMICK_ZMOVE) != 0u) return false;
		if ((mon->canGimmickMask & POKE_AIB_GIMMICK_ZMOVE) == 0u) return false;
		if (mon->hasUsedGimmick != 0u && mon->hasUsedGimmick != POKE_AIB_GIMMICK_ULTRA_BURST) return false;
		return (itFlags & POKE_AI_IFLAG_Z_CRYSTAL) != 0u;
	case POKE_AIB_ROM_GIMMICK_DYNAMAX:
		return ((combinedUsed & POKE_AIB_GIMMICK_DYNAMAX) == 0u
			&& mon->hasUsedGimmick == 0u
			&& (mon->canGimmickMask & POKE_AIB_GIMMICK_DYNAMAX) != 0u);
	case POKE_AIB_ROM_GIMMICK_TERA:
		return (mon->teraType != 0u
			&& (combinedUsed & POKE_AIB_GIMMICK_TERA) == 0u
			&& mon->hasUsedGimmick == 0u
			&& (mon->canGimmickMask & POKE_AIB_GIMMICK_TERA) != 0u
			&& (itFlags & (POKE_AI_IFLAG_MEGA_STONE | POKE_AI_IFLAG_Z_CRYSTAL)) == 0u);
	default:
		return false;
	}
}

static uint8_t CliRomGimmickToBit(uint8_t romGimmick) {
	switch (romGimmick) {
	case POKE_AIB_ROM_GIMMICK_MEGA:        return POKE_AIB_GIMMICK_MEGA;
	case POKE_AIB_ROM_GIMMICK_ULTRA_BURST: return POKE_AIB_GIMMICK_ULTRA_BURST;
	case POKE_AIB_ROM_GIMMICK_Z_MOVE:      return POKE_AIB_GIMMICK_ZMOVE;
	case POKE_AIB_ROM_GIMMICK_DYNAMAX:     return POKE_AIB_GIMMICK_DYNAMAX;
	case POKE_AIB_ROM_GIMMICK_TERA:        return POKE_AIB_GIMMICK_TERA;
	default:                               return 0u;
	}
}

static bool CliIsMoveLegalForGreedy(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimMon* mon,
	uint8_t moveSlot,
	uint8_t gReq,
	const struct PoketopiaAiMoveMeta* mm) {
	if (!mon || !mm || !mm->valid || moveSlot >= POKE_AIB_MAX_MOVES) {
		return false;
	}
	uint16_t mvId = mon->moves[moveSlot];
	if (mvId == 0u || mon->pp[moveSlot] == 0u) {
		return false;
	}
	if (mon->disableTurns > 0u && mon->disabledMove == mvId) {
		return false;
	}
	bool isDmax = (gReq == POKE_AIB_ROM_GIMMICK_DYNAMAX
		|| mon->activeGimmick == POKE_AIB_ROM_GIMMICK_DYNAMAX);
	bool bypassLock = (gReq == POKE_AIB_ROM_GIMMICK_Z_MOVE || gReq == POKE_AIB_ROM_GIMMICK_DYNAMAX);
	if (!isDmax && mon->throatChopTurns > 0u && (mm->flags & POKE_AI_MFLAG_SOUND) != 0ULL) {
		return false;
	}
	bool isStatus = (mm->category == POKE_AI_CAT_STATUS);
	uint32_t itFlags = (bdb && bdb->baseDb && bdb->baseDb->items && mon->item < POKE_AI_MAX_ITEMS_CAP)
		? bdb->baseDb->items[mon->item].flags : 0u;
	if (isStatus && (itFlags & POKE_AI_IFLAG_ASSAULT_VEST) != 0u) {
		return false;
	}
	if (isStatus && !bypassLock && mon->tauntTurns > 0u) {
		return false;
	}
	if (!isDmax && mon->choicedMove != 0u && mon->choicedMove != mvId) {
		return false;
	}
	if (!bypassLock && mon->encoreTurns > 0u && mon->encoredMove != 0u && mon->encoredMove != mvId) {
		return false;
	}
	bool isFakeOut = ((mm->flags & POKE_AI_MFLAG_FAKE_OUT) != 0ULL || mvId == 252u);
	if (isFakeOut && !bypassLock && mon->turnsOnField > 0u) {
		return false;
	}
	if (gReq != POKE_AIB_ROM_GIMMICK_NONE && (isStatus || mm->power == 0u)) {
		return false;
	}
	return true;
}

/*
 * Selects a deterministic offensive/defensive healthy bench switch for the
 * greedy opponent on post-KO forced switches (lowest party index tie-break).
 * Reads strictly from the caller's fair-play perspective state.
 */
CLI_UNIT_STATIC uint8_t CliDecideGreedySwitch(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaSimState* realSim,
	uint8_t realSide,
	uint8_t allowedRomMask,
	uint8_t occupiedMask) {
	struct PoketopiaSimState view;
	CliBuildPerspectiveState(bdb, sess, realSim, realSide, allowedRomMask, &view);
	uint8_t maxFlanks = (view.format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;

	uint8_t bestSlot = POKE_SIM_SLOT_NONE;
	int64_t bestScore = -1000000;
	for (uint8_t p = 0u; p < POKE_AIB_MAX_PARTY; ++p) {
		if ((occupiedMask & (1u << p)) != 0u) continue;
		const struct PoketopiaSimMon* cand = &view.party[0][p];
		if (cand->species == 0u || cand->fainted || cand->curHp == 0u) continue;

		int64_t score = (int64_t) (((uint32_t) cand->curHp * 20u) / (cand->maxHp ? cand->maxHp : 1u));
		for (uint8_t of = 0u; of < maxFlanks; ++of) {
			uint8_t oppIdx = view.activeIdx[1][of];
			if (oppIdx == POKE_SIM_SLOT_NONE || oppIdx >= POKE_AIB_MAX_PARTY) continue;
			const struct PoketopiaSimMon* foe = &view.party[1][oppIdx];
			if (foe->species == 0u || foe->fainted || foe->curHp == 0u) continue;

			int64_t bestOff = 0;
			for (uint8_t m = 0u; m < POKE_AIB_MAX_MOVES; ++m) {
				uint16_t mvId = cand->moves[m];
				if (mvId == 0u || cand->pp[m] == 0u) continue;
				const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(
					bdb->baseDb, view.balanceModeMask, mvId);
				if (!mm || !mm->valid || mm->category == POKE_AI_CAT_STATUS || mm->power == 0u) continue;
				uint8_t eff = PoketopiaAiTypeEffX4(mm->type, foe->type1, foe->type2);
				int64_t bp = (mm->power >= 60u) ? 100 : (int64_t) mm->power;
				int64_t stab = (mm->type == cand->type1 || mm->type == cand->type2) ? 3 : 2;
				int64_t offVal = ((int64_t) eff * bp * stab) / 8;
				if (offVal > bestOff) bestOff = offVal;
			}
			uint8_t def1 = PoketopiaAiTypeEffX4(foe->type1, cand->type1, cand->type2);
			uint8_t def2 = (foe->type2 != 0u && foe->type2 != foe->type1)
				? PoketopiaAiTypeEffX4(foe->type2, cand->type1, cand->type2) : def1;
			uint8_t worstDef = (def1 > def2) ? def1 : def2;
			score += bestOff - (int64_t) worstDef * 15;
		}
		if (bestSlot == POKE_SIM_SLOT_NONE || score > bestScore) {
			bestScore = score;
			bestSlot = p;
		}
	}
	return bestSlot;
}

/*
 * Computes the unbonused offensive greedy score for one legal damaging move
 * (accuracy-weighted HP% damage + KO bonus, minus FOES_AND_ALLY ally damage).
 * Shared by both passes of CliDecideGreedySideActions so gimmick gating
 * compares apples-to-apples without Fake Out bonus inflation.
 */
static int64_t CliScoreGreedyDamageMove(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* view,
	uint8_t atkFlank,
	uint16_t mvId,
	const struct PoketopiaAiMoveMeta* mm,
	uint8_t chosenFlank,
	uint8_t gReq,
	bool isSpread,
	bool* outAnyDmg,
	bool* outScoresKo) {
	uint8_t maxFlanks = (view->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	uint8_t tgtStart = isSpread ? 0u : chosenFlank;
	uint8_t tgtEnd = isSpread ? maxFlanks : (uint8_t) (chosenFlank + 1u);
	int64_t score = 0;
	bool anyDmg = false;
	bool scoresKo = false;

	for (uint8_t tf = tgtStart; tf < tgtEnd; ++tf) {
		uint8_t ti = view->activeIdx[1][tf];
		if (ti == POKE_SIM_SLOT_NONE || ti >= POKE_AIB_MAX_PARTY) continue;
		const struct PoketopiaSimMon* foe = &view->party[1][ti];
		if (foe->species == 0u || foe->fainted || foe->curHp == 0u) continue;
		struct PoketopiaSimDamageResult dr;
		PoketopiaSimCalcDamage(bdb, view, 0u, atkFlank, 1u, tf, mvId, gReq, &dr);
		uint16_t acc = PoketopiaSimCalcAccuracy(bdb, view, 0u, atkFlank, 1u, tf, mvId);
		int64_t accPct = (acc == 0u) ? 100 : (int64_t) acc;
		if (dr.expectedDamage > 0u) anyDmg = true;
		if (dr.expectedDamage >= foe->curHp) scoresKo = true;
		int64_t pct = ((int64_t) dr.expectedDamage * 1000) / (foe->maxHp ? foe->maxHp : 1u);
		if (dr.expectedDamage >= foe->curHp) pct += 500;
		score += (pct * accPct) / 100;
	}
	if (isSpread && mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY) {
		uint8_t af = (uint8_t) (atkFlank ^ 1u);
		uint8_t ai = view->activeIdx[0][af];
		if (ai != POKE_SIM_SLOT_NONE && ai < POKE_AIB_MAX_PARTY
				&& !view->party[0][ai].fainted && view->party[0][ai].curHp > 0u) {
			struct PoketopiaSimDamageResult adr;
			PoketopiaSimCalcDamage(bdb, view, 0u, atkFlank, 0u, af, mvId, gReq, &adr);
			int64_t apct = ((int64_t) adr.expectedDamage * 500)
				/ (view->party[0][ai].maxHp ? view->party[0][ai].maxHp : 1u);
			if (adr.expectedDamage >= view->party[0][ai].curHp) apct += 400;
			score -= apct;
		}
	}
	if (outAnyDmg) *outAnyDmg = anyDmg;
	if (outScoresKo) *outScoresKo = scoresKo;
	return score;
}

/*
 * Fast deterministic fair-play offensive greedy controller matching aggressive
 * human/rental play. Reads ONLY public opponent state via CliBuildPerspectiveState.
 */
CLI_UNIT_STATIC void CliDecideGreedySideActions(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaAiBattleSession* sess,
	const struct PoketopiaSimState* realSim,
	uint8_t realSide,
	uint8_t allowedRomMask,
	uint8_t needMask,
	struct PoketopiaSimSlotAction outActs[POKE_SIM_MAX_FLANKS]) {
	static const uint8_t kGimmicks[6] = {
		POKE_AIB_ROM_GIMMICK_NONE,
		POKE_AIB_ROM_GIMMICK_MEGA,
		POKE_AIB_ROM_GIMMICK_ULTRA_BURST,
		POKE_AIB_ROM_GIMMICK_Z_MOVE,
		POKE_AIB_ROM_GIMMICK_DYNAMAX,
		POKE_AIB_ROM_GIMMICK_TERA,
	};
	for (uint8_t f = 0u; f < POKE_SIM_MAX_FLANKS; ++f) {
		memset(&outActs[f], 0, sizeof(outActs[f]));
		outActs[f].actionType = POKE_SIM_ACT_NONE;
	}
	struct PoketopiaSimState view;
	CliBuildPerspectiveState(bdb, sess, realSim, realSide, allowedRomMask, &view);
	uint8_t maxFlanks = (view.format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	uint8_t oppRealSide = (uint8_t) (realSide ^ 1u);
	uint8_t turnGimmickUsedMask = 0u;
	uint8_t switchOccupied = 0u;
	for (uint8_t f = 0u; f < maxFlanks; ++f) {
		uint8_t slot = view.activeIdx[0][f];
		if (slot != POKE_SIM_SLOT_NONE && slot < POKE_AIB_MAX_PARTY) {
			switchOccupied |= (uint8_t) (1u << slot);
		}
	}

	uint8_t defaultOppFlank = 0u;
	for (uint8_t of = 0u; of < maxFlanks; ++of) {
		uint8_t oi = view.activeIdx[1][of];
		if (oi != POKE_SIM_SLOT_NONE && oi < POKE_AIB_MAX_PARTY
				&& view.party[1][oi].species != 0u && !view.party[1][oi].fainted
				&& view.party[1][oi].curHp > 0u) {
			defaultOppFlank = of;
			break;
		}
	}

	for (uint8_t f = 0u; f < maxFlanks; ++f) {
		if ((needMask & (1u << f)) == 0u) continue;
		uint8_t activeSlot = view.activeIdx[0][f];
		if (activeSlot == POKE_SIM_SLOT_NONE || activeSlot >= POKE_AIB_MAX_PARTY) continue;
		const struct PoketopiaSimMon* mon = &view.party[0][activeSlot];
		if (mon->species == 0u || mon->fainted || mon->curHp == 0u) continue;

		bool foundMove = false;
		bool foundDamaging = false;
		int64_t bestScore = -1000000000LL;
		int64_t baseNonGimmickBest = 0;
		struct PoketopiaSimSlotAction bestAct;
		memset(&bestAct, 0, sizeof(bestAct));

		/* First pass computes best non-gimmick damaging score so one-shot gimmicks only fire on real gain. */
		for (uint8_t m = 0u; m < POKE_AIB_MAX_MOVES; ++m) {
			uint16_t mvId = mon->moves[m];
			const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(
				bdb->baseDb, view.balanceModeMask, mvId);
			if (!CliIsMoveLegalForGreedy(bdb, mon, m, POKE_AIB_ROM_GIMMICK_NONE, mm)) continue;
			if (mm->category == POKE_AI_CAT_STATUS) continue;
			bool isSpread = (view.format == POKE_AI_FORMAT_DOUBLES
				&& (mm->targetKind == POKE_AI_MTARGET_ALL_FOES
					|| mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY));
			for (uint8_t of = 0u; of < maxFlanks; ++of) {
				if (isSpread && of > 0u) break;
				uint8_t chosenFlank = isSpread ? defaultOppFlank : of;
				uint8_t oi = view.activeIdx[1][chosenFlank];
				if (!isSpread && (oi == POKE_SIM_SLOT_NONE || oi >= POKE_AIB_MAX_PARTY
						|| view.party[1][oi].fainted || view.party[1][oi].curHp == 0u)) {
					continue;
				}
				int64_t dmgScore = CliScoreGreedyDamageMove(
					bdb, &view, f, mvId, mm, chosenFlank, POKE_AIB_ROM_GIMMICK_NONE,
					isSpread, NULL, NULL);
				if (dmgScore > baseNonGimmickBest) baseNonGimmickBest = dmgScore;
			}
		}

		for (uint8_t m = 0u; m < POKE_AIB_MAX_MOVES; ++m) {
			uint16_t mvId = mon->moves[m];
			const struct PoketopiaAiMoveMeta* mm = PoketopiaAiGetMoveMetaForMask(
				bdb->baseDb, view.balanceModeMask, mvId);
			if (!mm || !mm->valid) continue;
			bool isStatus = (mm->category == POKE_AI_CAT_STATUS);
			bool isSpread = (view.format == POKE_AI_FORMAT_DOUBLES
				&& (mm->targetKind == POKE_AI_MTARGET_ALL_FOES
					|| mm->targetKind == POKE_AI_MTARGET_FOES_AND_ALLY));
			bool isFakeOut = ((mm->flags & POKE_AI_MFLAG_FAKE_OUT) != 0ULL || mvId == 252u);

			for (uint8_t gi = 0u; gi < 6u; ++gi) {
				uint8_t gReq = kGimmicks[gi];
				if (!CliCanMonActivateGimmickForGreedy(bdb, &view, 0u, mon, gReq, turnGimmickUsedMask)) {
					continue;
				}
				if (!CliIsMoveLegalForGreedy(bdb, mon, m, gReq, mm)) {
					continue;
				}
				if (isStatus) {
					if (foundDamaging) continue;
					int64_t sScore = ((mm->flags & POKE_AI_MFLAG_PROTECT) != 0ULL) ? 1 : 2;
					if (!foundMove || sScore > bestScore) {
						foundMove = true;
						bestScore = sScore;
						bestAct.actionType = POKE_SIM_ACT_MOVE;
						bestAct.moveSlot = m;
						bestAct.targetSide = (mm->targetKind == POKE_AI_MTARGET_ALLY_OR_SELF) ? realSide : oppRealSide;
						bestAct.targetFlank = (mm->targetKind == POKE_AI_MTARGET_ALLY_OR_SELF) ? f : defaultOppFlank;
						bestAct.gimmickReq = POKE_AIB_ROM_GIMMICK_NONE;
					}
					continue;
				}

				for (uint8_t of = 0u; of < maxFlanks; ++of) {
					if (isSpread && of > 0u) break;
					uint8_t chosenFlank = isSpread ? defaultOppFlank : of;
					uint8_t oi = view.activeIdx[1][chosenFlank];
					if (!isSpread && (oi == POKE_SIM_SLOT_NONE || oi >= POKE_AIB_MAX_PARTY
							|| view.party[1][oi].fainted || view.party[1][oi].curHp == 0u)) {
						continue;
					}
					bool anyDmg = false;
					bool scoresKo = false;
					int64_t score = CliScoreGreedyDamageMove(
						bdb, &view, f, mvId, mm, chosenFlank, gReq,
						isSpread, &anyDmg, &scoresKo);
					/* Gate one-shot gimmicks on unbonused damage gain BEFORE applying Fake Out priority bonus. */
					if (gReq == POKE_AIB_ROM_GIMMICK_MEGA || gReq == POKE_AIB_ROM_GIMMICK_ULTRA_BURST) {
						if (anyDmg) score += 50;
					} else if (gReq != POKE_AIB_ROM_GIMMICK_NONE) {
						bool bigGain = anyDmg && (
							(score >= (baseNonGimmickBest * 115) / 100)
							|| (scoresKo && baseNonGimmickBest < 1400));
						if (!bigGain) continue;
						score += 20;
					}
					if (isFakeOut && anyDmg) {
						score += 150;
					}
					if (anyDmg) foundDamaging = true;
					if (!foundMove || score > bestScore) {
						foundMove = true;
						bestScore = score;
						bestAct.actionType = POKE_SIM_ACT_MOVE;
						bestAct.moveSlot = m;
						bestAct.targetSide = oppRealSide;
						bestAct.targetFlank = chosenFlank;
						bestAct.gimmickReq = gReq;
					}
				}
			}
		}

		if (foundMove) {
			outActs[f] = bestAct;
			turnGimmickUsedMask |= CliRomGimmickToBit(bestAct.gimmickReq);
		} else {
			uint8_t sw = CliDecideGreedySwitch(bdb, sess, realSim, realSide, allowedRomMask, switchOccupied);
			if (sw != POKE_SIM_SLOT_NONE) {
				outActs[f].actionType = POKE_SIM_ACT_SWITCH;
				outActs[f].switchPartySlot = sw;
				switchOccupied |= (uint8_t) (1u << sw);
			} else {
				outActs[f].actionType = POKE_SIM_ACT_MOVE;
				outActs[f].moveSlot = 0u;
				outActs[f].targetSide = oppRealSide;
				outActs[f].targetFlank = defaultOppFlank;
			}
		}
	}
}

#ifndef POKE_BATTLE_CLI_UNIT_TEST
static uint8_t CliExtractRomGimmickReq(uint8_t gimmickFlags) {
	for (uint8_t g = 1u; g <= POKE_AIB_ROM_GIMMICK_TERA; ++g) {
		if (gimmickFlags & (1u << g)) return g;
	}
	return POKE_AIB_ROM_GIMMICK_NONE;
}

static void CliDecodeDecisionToSimAction(
	const struct PoketopiaSimState* realSim,
	uint8_t realSide,
	uint8_t realFlank,
	const struct PoketopiaAiBattleThinkDecision* dec,
	struct PoketopiaSimSlotAction* outAct) {
	memset(outAct, 0, sizeof(*outAct));
	outAct->actionType = POKE_SIM_ACT_NONE;
	uint8_t activeSlot = realSim->activeIdx[realSide][realFlank];
	if (activeSlot == POKE_SIM_SLOT_NONE || activeSlot >= POKE_AIB_MAX_PARTY) {
		return;
	}
	const struct PoketopiaSimMon* mon = &realSim->party[realSide][activeSlot];
	if (mon->species == 0u || mon->fainted || mon->curHp == 0u) {
		return;
	}

	if (dec->actionType == POKE_SIM_ACT_SWITCH
			&& dec->switchPartySlot < POKE_AIB_MAX_PARTY) {
		uint8_t sw = dec->switchPartySlot;
		const struct PoketopiaSimMon* cand = &realSim->party[realSide][sw];
		bool alreadyActive = (sw == realSim->activeIdx[realSide][0]
			|| (realSim->format == POKE_AI_FORMAT_DOUBLES && sw == realSim->activeIdx[realSide][1]));
		if (cand->species != 0u && !cand->fainted && cand->curHp > 0u && !alreadyActive) {
			outAct->actionType = POKE_SIM_ACT_SWITCH;
			outAct->switchPartySlot = sw;
			outAct->gimmickReq = POKE_AIB_ROM_GIMMICK_NONE;
			return;
		}
	}

	uint8_t mvSlot = (dec->moveSlot < POKE_AIB_MAX_MOVES) ? dec->moveSlot : 0u;
	if (mon->moves[mvSlot] == 0u) {
		for (uint8_t k = 0; k < POKE_AIB_MAX_MOVES; ++k) {
			if (mon->moves[k] != 0u) {
				mvSlot = k;
				break;
			}
		}
	}
	outAct->actionType = POKE_SIM_ACT_MOVE;
	outAct->moveSlot = mvSlot;
	uint8_t romSide = dec->targetBattler & 1u;
	outAct->targetFlank = (realSim->format == POKE_AI_FORMAT_DOUBLES) ? ((dec->targetBattler >> 1) & 1u) : 0u;
	outAct->targetSide = (romSide == (realSide & 1u)) ? realSide : (realSide ^ 1u);
	outAct->gimmickReq = CliExtractRomGimmickReq(dec->gimmickFlags);
}
#endif /* POKE_BATTLE_CLI_UNIT_TEST */

static void CliResetVolatileOnSwitchIn(struct PoketopiaSimMon* m) {
	m->turnsOnField = 0u;
	m->flinched = 0u;
	m->protectStreak = 0u;
	m->protectedMove = 0u;
	m->tauntTurns = 0u;
	m->encoreTurns = 0u;
	m->encoredMove = 0u;
	m->disableTurns = 0u;
	m->disabledMove = 0u;
	m->choicedMove = 0u;
	m->substituteHp = 0u;
	m->throatChopTurns = 0u;
	m->speedSwapped = 0u;
	memset(m->statStages, 0, sizeof(m->statStages));
}

/*
 * Applies Turn-0 lead switch-in effects (Primal Reversion and entry abilities
 * without entry hazards) in descending effective Speed order, emitting
 * SWITCH_IN and ABILITY_REVEALED only for living active leads.
 */
CLI_UNIT_STATIC void CliApplyLeadSwitchIns(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* sim,
	struct PoketopiaAiBattleSession* sessA,
	struct PoketopiaAiBattleSession* sessB,
	uint32_t* nextSeq) {
	uint8_t maxFlanks = (sim->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	struct LeadOrder {
		uint8_t side;
		uint8_t flank;
		uint16_t speed;
	} leads[4];
	uint8_t n = 0u;
	for (uint8_t s = 0; s < 2u; ++s) {
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			uint8_t slot = sim->activeIdx[s][f];
			if (slot == POKE_SIM_SLOT_NONE || slot >= POKE_AIB_MAX_PARTY) continue;
			if (sim->party[s][slot].species == 0u || sim->party[s][slot].fainted) continue;
			leads[n].side = s;
			leads[n].flank = f;
			leads[n].speed = PoketopiaSimCalcEffectiveSpeed(bdb, sim, s, f);
			n++;
		}
	}
	/* Stable descending sort so slower weather/terrain setters override faster ones. */
	for (uint8_t i = 1u; i < n; ++i) {
		struct LeadOrder cur = leads[i];
		uint8_t j = i;
		while (j > 0u && leads[j - 1u].speed < cur.speed) {
			leads[j] = leads[j - 1u];
			j--;
		}
		leads[j] = cur;
	}
	for (uint8_t i = 0u; i < n; ++i) {
		uint8_t s = leads[i].side;
		uint8_t f = leads[i].flank;
		uint8_t slot = sim->activeIdx[s][f];
		uint16_t itemBefore = sim->party[s][slot].item;
		bool ngBefore = CliIsNeutralizingGasActive(bdb, sim);
		CliEmitEventBoth(sessA, sessB, nextSeq, POKE_AIB_EVT_SWITCH_IN, s, f, slot, 0u, 0u);
		bool survived = PoketopiaSimApplySwitchIn(bdb, sim, s, f, false);
		if (survived) {
			CliEmitSwitchInAbilityEvents(bdb, sim, sessA, sessB, nextSeq, s, f, slot, itemBefore, ngBefore);
		}
	}
}

/*
 * Emits strictly public combat events observed by both fair-play sessions after
 * one simulated turn:
 *   - MOVE_USED is gated on trace->turnOrder[i].executed so blocked/KO'd/flinched
 *     intended moves never leak.
 *   - Z-Move detection checks POKE_AIB_GIMMICK_ZMOVE (not ROM gimmick bit shift).
 *   - Tera revelation emits mon->teraType so Stellar Tera reports SIM_T_STELLAR.
 */
CLI_UNIT_STATIC void CliEmitTurnEvents(
	const struct PoketopiaAiBattleDatabase* bdb,
	const struct PoketopiaSimState* sim,
	const struct PoketopiaSimJointAction* ja,
	const struct PoketopiaSimStepTrace* trace,
	const uint8_t preActiveIdx[2][POKE_SIM_MAX_FLANKS],
	const uint16_t prevItem[2][POKE_AIB_MAX_PARTY],
	const uint8_t prevGimmick[2][POKE_AIB_MAX_PARTY],
	const uint8_t prevFainted[2][POKE_AIB_MAX_PARTY],
	const uint8_t prevGimmickUsed[2],
	struct PoketopiaAiBattleSession* sessA,
	struct PoketopiaAiBattleSession* sessB,
	uint32_t* nextSeq) {
	uint8_t maxFlanks = (sim->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	bool ngNow = CliIsNeutralizingGasActive(bdb, sim);
	for (uint8_t s = 0; s < 2u; ++s) {
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			if (sim->activeIdx[s][f] != preActiveIdx[s][f]
					&& sim->activeIdx[s][f] != POKE_SIM_SLOT_NONE
					&& sim->activeIdx[s][f] < POKE_AIB_MAX_PARTY) {
				uint8_t newSlot = sim->activeIdx[s][f];
				CliEmitEventBoth(sessA, sessB, nextSeq, POKE_AIB_EVT_SWITCH_IN, s, f, newSlot, 0u, 0u);
				if (!sim->party[s][newSlot].fainted) {
					CliEmitSwitchInAbilityEvents(
						bdb, sim, sessA, sessB, nextSeq, s, f, newSlot, prevItem[s][newSlot], ngNow);
				}
			}
		}
	}
	for (uint8_t i = 0; i < trace->turnOrderCount; ++i) {
		const struct PoketopiaSimTurnOrderEntry* e = &trace->turnOrder[i];
		if (!e->executed) {
			continue;
		}
		if (e->actionType == POKE_SIM_ACT_MOVE && e->moveId != 0u && e->side < 2u && e->flank < POKE_SIM_MAX_FLANKS) {
			/* Attribute the move to the pre-turn occupant so pivots (e.g. U-turn) do not tag the replacement. */
			uint8_t slot = preActiveIdx[e->side][e->flank];
			if (slot == POKE_SIM_SLOT_NONE) slot = sim->activeIdx[e->side][e->flank];
			if (slot < POKE_AIB_MAX_PARTY) {
				CliEmitEventBoth(sessA, sessB, nextSeq, POKE_AIB_EVT_MOVE_USED,
					e->side, e->flank, slot, e->moveId, 0u);
			}
		}
	}
	for (uint8_t s = 0; s < 2u; ++s) {
		if ((prevGimmickUsed[s] & POKE_AIB_GIMMICK_ZMOVE) == 0u
				&& (sim->gimmickUsedMask[s] & POKE_AIB_GIMMICK_ZMOVE) != 0u) {
			for (uint8_t f = 0; f < maxFlanks; ++f) {
				if (ja->actions[s][f].gimmickReq == POKE_AIB_ROM_GIMMICK_Z_MOVE) {
					uint8_t zSlot = preActiveIdx[s][f];
					if (zSlot < POKE_AIB_MAX_PARTY) {
						CliEmitEventBoth(sessA, sessB, nextSeq, POKE_AIB_EVT_GIMMICK_USED,
							s, f, zSlot, POKE_AIB_ROM_GIMMICK_Z_MOVE, 0u);
					}
				}
			}
		}
		for (uint8_t p = 0; p < POKE_AIB_MAX_PARTY; ++p) {
			const struct PoketopiaSimMon* mon = &sim->party[s][p];
			if (mon->species == 0u) continue;
			if (prevGimmick[s][p] == 0u && mon->activeGimmick != 0u) {
				uint16_t teraArg = (mon->activeGimmick == POKE_AIB_ROM_GIMMICK_TERA) ? mon->teraType : 0u;
				CliEmitEventBoth(sessA, sessB, nextSeq, POKE_AIB_EVT_GIMMICK_USED,
					s, 0u, p, mon->activeGimmick, teraArg);
			}
			if (prevItem[s][p] != 0u && mon->item == 0u) {
				CliEmitEventBoth(sessA, sessB, nextSeq, POKE_AIB_EVT_ITEM_LOST,
					s, 0u, p, prevItem[s][p], 0u);
			} else if (mon->choicedMove != 0u && mon->item != 0u
					&& bdb->baseDb->items && mon->item < POKE_AI_MAX_ITEMS_CAP) {
				uint32_t itf = bdb->baseDb->items[mon->item].flags;
				if (itf & (POKE_AI_IFLAG_CHOICE_SCARF | POKE_AI_IFLAG_CHOICE_BAND | POKE_AI_IFLAG_CHOICE_SPECS)) {
					CliEmitEventBoth(sessA, sessB, nextSeq, POKE_AIB_EVT_ITEM_REVEALED,
						s, 0u, p, mon->item, 0u);
				}
			}
			if (!prevFainted[s][p] && mon->fainted) {
				CliEmitEventBoth(sessA, sessB, nextSeq, POKE_AIB_EVT_FAINTED,
					s, 0u, p, 0u, 0u);
			}
		}
	}
}

static void CliHandlePostKoSwitchesPolicy(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* sim,
	struct PoketopiaAiBattleSession* sessA,
	struct PoketopiaAiBattleSession* sessB,
	const struct PoketopiaAiBattleWeights* wA,
	const struct PoketopiaAiBattleWeights* wB,
	uint8_t candRealSide,
	bool greedyOpponent,
	uint8_t allowedRomMask,
	uint16_t timeBudgetMs,
	uint32_t turnSeed,
	uint32_t* nextSeq,
	uint32_t* maxTurnMsA) {
	uint8_t maxFlanks = (sim->format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	/* Repeat until no side has an empty/fainted flank with a living bench mon (handles hazard KO chains). */
	for (uint8_t pass = 0u; pass < (POKE_AIB_MAX_PARTY * 2u); ++pass) {
		bool filledAny = false;
		for (uint8_t side = 0; side < 2u; ++side) {
			if (CliCountAliveParty(sim, side) == 0u) continue;
			uint8_t needMask = 0u;
			uint8_t occupiedMask = 0u;
			for (uint8_t f = 0; f < maxFlanks; ++f) {
				uint8_t idx = sim->activeIdx[side][f];
				if (idx != POKE_SIM_SLOT_NONE && idx < POKE_AIB_MAX_PARTY
						&& sim->party[side][idx].species != 0u
						&& !sim->party[side][idx].fainted
						&& sim->party[side][idx].curHp > 0u) {
					occupiedMask |= (uint8_t) (1u << idx);
				} else {
					needMask |= (uint8_t) (1u << f);
				}
			}
			if (needMask == 0u) continue;

			bool hasBench = false;
			for (uint8_t p = 0; p < POKE_AIB_MAX_PARTY; ++p) {
				if ((occupiedMask & (1u << p)) == 0u && sim->party[side][p].species != 0u
						&& !sim->party[side][p].fainted && sim->party[side][p].curHp > 0u) {
					hasBench = true;
					break;
				}
			}
			if (!hasBench) {
				for (uint8_t f = 0; f < maxFlanks; ++f) {
					if (needMask & (1u << f)) sim->activeIdx[side][f] = POKE_SIM_SLOT_NONE;
				}
				continue;
			}

			filledAny = true;
			struct PoketopiaAiBattleSession* sess = (side == 0u) ? sessA : sessB;
			bool useGreedy = greedyOpponent && (side != candRealSide);
			bool ok = false;
			struct PoketopiaAiBattleThinkResult res;
			memset(&res, 0, sizeof(res));
			if (!useGreedy) {
				const struct PoketopiaAiBattleWeights* w = (side == candRealSide) ? wA : wB;
				struct PoketopiaAiBattleThinkReq req;
				memset(&req, 0, sizeof(req));
				req.format = sim->format;
				req.promptType = POKE_AIB_PROMPT_POST_KO_SWITCH;
				req.turnNumber = sim->turnNumber;
				req.timeBudgetMs = timeBudgetMs;
				req.slotOrderNeeded = needMask;
				req.forcedSwitchSlotMask = needMask;
				req.searchSeed = turnSeed ^ (0x9E3779B9u + side * 37u + pass * 13u);
				req.weightsOverride = w;
				CliBuildPerspectiveState(bdb, sess, sim, side, allowedRomMask, &req.baseState);

				uint64_t t0 = CliNowMs();
				ok = PoketopiaAiBattleDecide(bdb, sess, &req, &res);
				uint32_t dt = (uint32_t) (CliNowMs() - t0);
				if (side == candRealSide && dt > *maxTurnMsA) {
					*maxTurnMsA = dt;
				}
			}

			for (uint8_t f = 0; f < maxFlanks; ++f) {
				if ((needMask & (1u << f)) == 0u) continue;
				uint8_t chosen = POKE_SIM_SLOT_NONE;
				if (useGreedy) {
					chosen = CliDecideGreedySwitch(bdb, sess, sim, side, allowedRomMask, occupiedMask);
				} else if (ok && res.ok && res.decisions[f].switchPartySlot < POKE_AIB_MAX_PARTY) {
					uint8_t cand = res.decisions[f].switchPartySlot;
					if ((occupiedMask & (1u << cand)) == 0u && sim->party[side][cand].species != 0u
							&& !sim->party[side][cand].fainted && sim->party[side][cand].curHp > 0u) {
						chosen = cand;
					}
				}
				if (chosen == POKE_SIM_SLOT_NONE) {
					for (uint8_t p = 0; p < POKE_AIB_MAX_PARTY; ++p) {
						if ((occupiedMask & (1u << p)) == 0u && sim->party[side][p].species != 0u
								&& !sim->party[side][p].fainted && sim->party[side][p].curHp > 0u) {
							chosen = p;
							break;
						}
					}
				}
				sim->activeIdx[side][f] = chosen;
				if (chosen != POKE_SIM_SLOT_NONE) {
					occupiedMask |= (uint8_t) (1u << chosen);
					CliResetVolatileOnSwitchIn(&sim->party[side][chosen]);
					uint16_t itemBefore = sim->party[side][chosen].item;
					bool ngBefore = CliIsNeutralizingGasActive(bdb, sim);
					CliEmitEventBoth(sessA, sessB, nextSeq, POKE_AIB_EVT_SWITCH_IN, side, f, chosen, 0u, 0u);
					bool survived = PoketopiaSimApplySwitchIn(bdb, sim, side, f, true);
					if (survived) {
						CliEmitSwitchInAbilityEvents(
							bdb, sim, sessA, sessB, nextSeq, side, f, chosen, itemBefore, ngBefore);
					} else {
						CliEmitEventBoth(sessA, sessB, nextSeq, POKE_AIB_EVT_FAINTED,
							side, f, chosen, 0u, 0u);
						sim->activeIdx[side][f] = POKE_SIM_SLOT_NONE;
					}
				}
			}
		}
		if (!filledAny) {
			break;
		}
	}
}

#ifdef POKE_BATTLE_CLI_UNIT_TEST
CLI_UNIT_STATIC void CliHandlePostKoSwitches(
	const struct PoketopiaAiBattleDatabase* bdb,
	struct PoketopiaSimState* sim,
	struct PoketopiaAiBattleSession* sessA,
	struct PoketopiaAiBattleSession* sessB,
	const struct PoketopiaAiBattleWeights* wA,
	const struct PoketopiaAiBattleWeights* wB,
	uint8_t allowedRomMask,
	uint16_t timeBudgetMs,
	uint32_t turnSeed,
	uint32_t* nextSeq,
	uint32_t* maxTurnMsA) {
	CliHandlePostKoSwitchesPolicy(
		bdb, sim, sessA, sessB, wA, wB, 0u, false,
		allowedRomMask, timeBudgetMs, turnSeed, nextSeq, maxTurnMsA);
}
#endif /* POKE_BATTLE_CLI_UNIT_TEST */

#ifndef POKE_BATTLE_CLI_UNIT_TEST
static int RunSelfPlayCli(
	const struct PoketopiaAiBattleDatabase* bdb,
	uint8_t format,
	uint8_t modeMask,
	bool greedyOpponent,
	const char* weightsPathA,
	const char* weightsPathB,
	uint32_t matches,
	uint32_t seed,
	uint16_t timeBudgetMs,
	uint16_t maxTurns) {
	if (format != POKE_AI_FORMAT_SINGLES && format != POKE_AI_FORMAT_DOUBLES) {
		fprintf(stderr, "Invalid --format (expected 0 or 1)\n");
		return 2;
	}
	if (modeMask > 0x7Fu) {
		fprintf(stderr, "Invalid --mode-mask (expected 0..0x7F)\n");
		return 2;
	}
	if (matches == 0u) {
		fprintf(stderr, "Invalid --matches (expected >= 1)\n");
		return 2;
	}
	if (timeBudgetMs == 0u) timeBudgetMs = 25u;
	if (maxTurns == 0u) maxTurns = 60u;

	struct PoketopiaAiBattleWeights wA, wB;
	if (weightsPathA) {
		if (!PoketopiaAiBattleLoadWeightsTsv(&wA, weightsPathA)) {
			fprintf(stderr, "Failed to load --weights-a TSV: %s\n", weightsPathA);
			return 1;
		}
	} else {
		PoketopiaAiBattleSetDefaultWeights(&wA, format);
	}
	if (weightsPathB) {
		if (!PoketopiaAiBattleLoadWeightsTsv(&wB, weightsPathB)) {
			fprintf(stderr, "Failed to load --weights-b TSV: %s\n", weightsPathB);
			return 1;
		}
	} else {
		PoketopiaAiBattleSetDefaultWeights(&wB, format);
	}

	uint8_t fmtBit = (format == POKE_AI_FORMAT_DOUBLES) ? POKE_AIB_FMT_MASK_DOUBLES : POKE_AIB_FMT_MASK_SINGLES;
	uint32_t* npcIdx = bdb->npcSetCount ? (uint32_t*) malloc(bdb->npcSetCount * sizeof(uint32_t)) : NULL;
	uint32_t npcCount = 0u;
	for (uint32_t i = 0; i < bdb->npcSetCount; ++i) {
		if ((bdb->npcSets[i].formatMask & fmtBit) != 0u
				&& (bdb->npcSets[i].reqModeMask & ~modeMask) == 0u
				&& CliSpeciesUsable(bdb, bdb->npcSets[i].species)) {
			npcIdx[npcCount++] = i;
		}
	}
	npcCount = CliFilterNpcOverlayWinners(bdb, npcIdx, npcCount);
	uint32_t* archIdx = bdb->archetypeCount ? (uint32_t*) malloc(bdb->archetypeCount * sizeof(uint32_t)) : NULL;
	uint32_t archCount = 0u;
	for (uint32_t i = 0; i < bdb->archetypeCount; ++i) {
		if ((bdb->archetypes[i].formatMask & fmtBit) != 0u
				&& (bdb->archetypes[i].reqModeMask & ~modeMask) == 0u
				&& CliSpeciesUsable(bdb, bdb->archetypes[i].species)) {
			archIdx[archCount++] = i;
		}
	}
	uint32_t* buildIdx = bdb->speciesBuildCount ? (uint32_t*) malloc(bdb->speciesBuildCount * sizeof(uint32_t)) : NULL;
	uint32_t buildCount = 0u;
	for (uint32_t i = 0; i < bdb->speciesBuildCount; ++i) {
		if ((bdb->speciesBuilds[i].formatMask & fmtBit) != 0u
				&& CliSpeciesUsable(bdb, bdb->speciesBuilds[i].species)
				&& bdb->speciesBuilds[i].moves[0] != 0u) {
			buildIdx[buildCount++] = i;
		}
	}
	if (buildCount == 0u) {
		free(npcIdx);
		free(archIdx);
		free(buildIdx);
		fprintf(stderr, "No usable species builds found for format %u\n", format);
		return 1;
	}

	uint64_t totalStartMs = CliNowMs();
	uint32_t rng = seed ? seed : 0xC0FFEE42u;
	uint32_t winsA = 0u, winsB = 0u, draws = 0u;
	int64_t sumKoDiffA = 0;
	uint64_t sumTurns = 0u;
	uint64_t sumSwitchesA = 0u;
	uint32_t excessSwitchMatches = 0u;
	uint32_t timeoutOrLoopMatches = 0u;
	uint32_t maxTurnMsA = 0u;
	uint32_t passiveMonAssignments = 0u;
	uint8_t maxFlanks = (format == POKE_AI_FORMAT_DOUBLES) ? POKE_SIM_MAX_FLANKS : 1u;
	const uint8_t allowedRomMask = POKE_AI_GIMMICK_ALL;

	struct CliTeam pairTeam0, pairTeam1;
	memset(&pairTeam0, 0, sizeof(pairTeam0));
	memset(&pairTeam1, 0, sizeof(pairTeam1));

	for (uint32_t m = 0; m < matches; ++m) {
		/* Generate a new deterministic pair on even matches; swap sides/teams on odd matches. */
		if ((m & 1u) == 0u) {
			uint8_t layerA = (uint8_t) ((m / 2u) % 3u);
			uint8_t layerB = (uint8_t) (((m / 2u) + 1u) % 3u);
			if (!CliSampleTeam(bdb, format, modeMask, layerA, npcIdx, npcCount, archIdx, archCount, buildIdx, buildCount, &rng, &pairTeam0)
					|| !CliSampleTeam(bdb, format, modeMask, layerB, npcIdx, npcCount, archIdx, archCount, buildIdx, buildCount, &rng, &pairTeam1)) {
				free(npcIdx);
				free(archIdx);
				free(buildIdx);
				fprintf(stderr, "Failed to sample self-play teams for match %u\n", m);
				return 1;
			}
		}
		uint32_t swapBit = m & 1u;
		/* Under greedy, swap Candidate between real side 0 (even) and side 1 (odd) with identical teams. */
		uint8_t candSide = greedyOpponent ? (uint8_t) swapBit : 0u;
		uint8_t oppSide = (uint8_t) (candSide ^ 1u);
		const struct CliTeam* team0 = (swapBit == 0u) ? &pairTeam0 : &pairTeam1;
		const struct CliTeam* team1 = (swapBit == 0u) ? &pairTeam1 : &pairTeam0;

		struct PoketopiaSimState sim;
		memset(&sim, 0, sizeof(sim));
		sim.format = format;
		sim.balanceModeMask = modeMask;
		sim.activeIdx[0][0] = POKE_SIM_SLOT_NONE;
		sim.activeIdx[0][1] = POKE_SIM_SLOT_NONE;
		sim.activeIdx[1][0] = POKE_SIM_SLOT_NONE;
		sim.activeIdx[1][1] = POKE_SIM_SLOT_NONE;
		sim.partyCount[0] = team0->count;
		sim.partyCount[1] = team1->count;

		struct PoketopiaAiBattleSelfSlot self0[POKE_AIB_MAX_PARTY];
		struct PoketopiaAiBattleSelfSlot self1[POKE_AIB_MAX_PARTY];
		for (uint8_t i = 0; i < team0->count; ++i) {
			CliInitSimMonFromSpec(bdb, &team0->slots[i], modeMask, allowedRomMask, &sim.party[0][i], &self0[i]);
			if (sim.party[0][i].passiveAbility != 0u) passiveMonAssignments++;
		}
		for (uint8_t i = 0; i < team1->count; ++i) {
			CliInitSimMonFromSpec(bdb, &team1->slots[i], modeMask, allowedRomMask, &sim.party[1][i], &self1[i]);
			if (sim.party[1][i].passiveAbility != 0u) passiveMonAssignments++;
		}
		for (uint8_t f = 0; f < maxFlanks; ++f) {
			sim.activeIdx[0][f] = f;
			sim.activeIdx[1][f] = f;
		}

		uint32_t pairSeed = seed ^ ((m / 2u) * 2654435761u + 1013904223u);
		uint32_t seed0 = pairSeed ^ (swapBit ? 0x2222u : 0x1111u);
		uint32_t seed1 = pairSeed ^ (swapBit ? 0x1111u : 0x2222u);
		struct PoketopiaAiBattleSession sess0, sess1;
		CliInitPublicSession(&sess0, bdb, format, modeMask, 0u, seed0, allowedRomMask, team0, self0, team1);
		CliInitPublicSession(&sess1, bdb, format, modeMask, 1u, seed1, allowedRomMask, team1, self1, team0);

		uint32_t nextSeq = 1u;
		CliApplyLeadSwitchIns(bdb, &sim, &sess0, &sess1, &nextSeq);

		uint32_t stepRng = pairSeed ^ 0x7F4A7C15u;
		uint16_t turns = 0u;
		uint8_t maxConsecSwitchesA = 0u;
		bool matchTimeoutOrLoop = false;

		while (turns < maxTurns && CliCountAliveParty(&sim, 0u) > 0u && CliCountAliveParty(&sim, 1u) > 0u) {
			uint8_t preActiveIdx[2][POKE_SIM_MAX_FLANKS];
			uint16_t prevItem[2][POKE_AIB_MAX_PARTY];
			uint8_t prevGimmick[2][POKE_AIB_MAX_PARTY];
			uint8_t prevFainted[2][POKE_AIB_MAX_PARTY];
			uint8_t prevGimmickUsed[2] = { sim.gimmickUsedMask[0], sim.gimmickUsedMask[1] };
			memcpy(preActiveIdx, sim.activeIdx, sizeof(preActiveIdx));
			for (uint8_t s = 0; s < 2u; ++s) {
				for (uint8_t p = 0; p < POKE_AIB_MAX_PARTY; ++p) {
					prevItem[s][p] = sim.party[s][p].item;
					prevGimmick[s][p] = sim.party[s][p].activeGimmick;
					prevFainted[s][p] = sim.party[s][p].fainted;
				}
			}

			struct PoketopiaSimJointAction ja;
			memset(&ja, 0, sizeof(ja));
			for (uint8_t s = 0; s < 2u; ++s) {
				for (uint8_t f = 0; f < POKE_SIM_MAX_FLANKS; ++f) {
					ja.actions[s][f].actionType = POKE_SIM_ACT_NONE;
				}
			}

			bool thinkFailed = false;
			for (uint8_t s = 0; s < 2u; ++s) {
				uint8_t needMask = 0u;
				for (uint8_t f = 0; f < maxFlanks; ++f) {
					uint8_t idx = sim.activeIdx[s][f];
					if (idx != POKE_SIM_SLOT_NONE && idx < POKE_AIB_MAX_PARTY
							&& sim.party[s][idx].species != 0u
							&& !sim.party[s][idx].fainted && sim.party[s][idx].curHp > 0u) {
						needMask |= (uint8_t) (1u << f);
					}
				}
				if (needMask == 0u) continue;

				struct PoketopiaAiBattleSession* sess = (s == 0u) ? &sess0 : &sess1;
				if (greedyOpponent && s == oppSide) {
					CliDecideGreedySideActions(bdb, sess, &sim, s, allowedRomMask, needMask, ja.actions[s]);
					continue;
				}

				const struct PoketopiaAiBattleWeights* w = (s == candSide) ? &wA : &wB;
				struct PoketopiaAiBattleThinkReq req;
				memset(&req, 0, sizeof(req));
				req.format = format;
				req.promptType = POKE_AIB_PROMPT_ACTION;
				req.turnNumber = (uint16_t) (turns + 1u);
				req.timeBudgetMs = timeBudgetMs;
				req.activeMask = needMask;
				req.slotOrderNeeded = needMask;
				uint32_t logicalSide = (uint32_t) (s ^ swapBit);
				req.searchSeed = pairSeed ^ (uint32_t) ((turns + 1u) * 131u + logicalSide * 17u);
				req.weightsOverride = w;
				CliBuildPerspectiveState(bdb, sess, &sim, s, allowedRomMask, &req.baseState);

				struct PoketopiaAiBattleThinkResult res;
				uint64_t t0 = CliNowMs();
				bool ok = PoketopiaAiBattleDecide(bdb, sess, &req, &res);
				uint32_t dt = (uint32_t) (CliNowMs() - t0);
				if (s == candSide) {
					if (dt > maxTurnMsA) maxTurnMsA = dt;
					if (dt >= POKE_AIB_TIME_HARD_MAX_MS) matchTimeoutOrLoop = true;
				}
				if (!ok || !res.ok) {
					matchTimeoutOrLoop = true;
					thinkFailed = true;
					break;
				}
				for (uint8_t f = 0; f < maxFlanks; ++f) {
					if (needMask & (1u << f)) {
						CliDecodeDecisionToSimAction(&sim, s, f, &res.decisions[f], &ja.actions[s][f]);
					}
				}
			}
			if (thinkFailed) {
				break;
			}

			/* Prevent duplicate switches to the same bench slot on one Doubles turn. */
			if (format == POKE_AI_FORMAT_DOUBLES) {
				for (uint8_t s = 0; s < 2u; ++s) {
					if (ja.actions[s][0].actionType == POKE_SIM_ACT_SWITCH
							&& ja.actions[s][1].actionType == POKE_SIM_ACT_SWITCH
							&& ja.actions[s][0].switchPartySlot == ja.actions[s][1].switchPartySlot) {
						ja.actions[s][1].actionType = POKE_SIM_ACT_MOVE;
						ja.actions[s][1].moveSlot = 0u;
						ja.actions[s][1].targetSide = s ^ 1u;
						ja.actions[s][1].targetFlank = 0u;
						ja.actions[s][1].gimmickReq = POKE_AIB_ROM_GIMMICK_NONE;
					}
				}
			}

			struct PoketopiaSimStepTrace trace;
			memset(&trace, 0, sizeof(trace));
			if (!PoketopiaSimStepTurnTrace(bdb, &sim, &ja, &stepRng, &trace)) {
				matchTimeoutOrLoop = true;
				break;
			}
			turns++;
			if (sim.consecutiveSwitches[candSide] > maxConsecSwitchesA) {
				maxConsecSwitchesA = sim.consecutiveSwitches[candSide];
			}

			CliEmitTurnEvents(
				bdb, &sim, &ja, &trace, preActiveIdx, prevItem, prevGimmick,
				prevFainted, prevGimmickUsed, &sess0, &sess1, &nextSeq);

			CliHandlePostKoSwitchesPolicy(
				bdb, &sim, &sess0, &sess1, &wA, &wB, candSide, greedyOpponent,
				allowedRomMask, timeBudgetMs,
				pairSeed ^ (uint32_t) ((turns + 1u) * 977u),
				&nextSeq, &maxTurnMsA);
		}

		uint8_t aliveA = CliCountAliveParty(&sim, candSide);
		uint8_t aliveB = CliCountAliveParty(&sim, oppSide);
		uint8_t countA = (candSide == 0u) ? team0->count : team1->count;
		uint8_t countB = (oppSide == 0u) ? team0->count : team1->count;
		if (aliveA > 0u && aliveB == 0u) {
			winsA++;
		} else if (aliveB > 0u && aliveA == 0u) {
			winsB++;
		} else {
			draws++;
			if (aliveA > 0u && aliveB > 0u && turns >= maxTurns) {
				matchTimeoutOrLoop = true;
			}
		}

		int32_t koDiff = (int32_t) ((int) countB - (int) aliveB)
			- (int32_t) ((int) countA - (int) aliveA);
		sumKoDiffA += koDiff;
		sumTurns += turns;
		sumSwitchesA += sim.totalSwitches[candSide];
		if (sim.totalSwitches[candSide] >= 10u || maxConsecSwitchesA >= 3u) {
			excessSwitchMatches++;
		}
		if (matchTimeoutOrLoop) {
			timeoutOrLoopMatches++;
		}
	}

	uint64_t elapsedTotalMs = CliNowMs() - totalStartMs;
	double denom = (double) matches;
	printf("{\"ok\":true,\"format\":%u,\"modeMask\":%u,\"opponentPolicy\":\"%s\","
		"\"passiveMonAssignments\":%u,\"matches\":%u,\"winsA\":%u,\"winsB\":%u,\"draws\":%u,"
		"\"winRateA\":%.4f,\"avgKoDiffA\":%.4f,\"avgTurns\":%.4f,\"avgSwitchesA\":%.4f,"
		"\"excessSwitchRateA\":%.4f,\"timeoutOrLoopRateA\":%.4f,\"maxTurnMsA\":%u,\"elapsedTotalMs\":%llu}\n",
		format, modeMask, greedyOpponent ? "greedy" : "search",
		passiveMonAssignments, matches, winsA, winsB, draws,
		(double) winsA / denom,
		(double) sumKoDiffA / denom,
		(double) sumTurns / denom,
		(double) sumSwitchesA / denom,
		(double) excessSwitchMatches / denom,
		(double) timeoutOrLoopMatches / denom,
		maxTurnMsA,
		(unsigned long long) elapsedTotalMs);

	free(npcIdx);
	free(archIdx);
	free(buildIdx);
	return 0;
}

int main(int argc, char** argv) {
	const char* assetsDir = NULL;
	const char* weightsDump = NULL;
	const char* weightsPath = NULL;
	const char* weightsPathA = NULL;
	const char* weightsPathB = NULL;
	bool beliefDump = false;
	bool simStep = false;
	bool thinkMode = false;
	bool selfPlayMode = false;
	uint8_t spFormat = POKE_AI_FORMAT_SINGLES;
	uint8_t balanceModeMask = 0u;
	unsigned long rawModeMask = 0ul;
	bool hasModeMask = false;
	bool greedyOpponent = false;
	uint32_t spMatches = 12u;
	uint32_t spSeed = 42u;
	uint16_t spTimeBudgetMs = 25u;
	uint16_t spMaxTurns = 60u;

	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
			assetsDir = argv[++i];
		} else if (strcmp(argv[i], "--belief-dump") == 0) {
			beliefDump = true;
		} else if (strcmp(argv[i], "--sim-step") == 0) {
			simStep = true;
		} else if (strcmp(argv[i], "--think") == 0) {
			thinkMode = true;
		} else if (strcmp(argv[i], "--self-play") == 0) {
			selfPlayMode = true;
		} else if (strcmp(argv[i], "--weights") == 0 && i + 1 < argc) {
			weightsPath = argv[++i];
		} else if (strcmp(argv[i], "--weights-a") == 0 && i + 1 < argc) {
			weightsPathA = argv[++i];
		} else if (strcmp(argv[i], "--weights-b") == 0 && i + 1 < argc) {
			weightsPathB = argv[++i];
		} else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
			spFormat = (uint8_t) strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--mode-mask") == 0 && i + 1 < argc) {
			rawModeMask = strtoul(argv[++i], NULL, 0);
			balanceModeMask = (uint8_t) (rawModeMask & 0xFFu);
			hasModeMask = true;
		} else if (strcmp(argv[i], "--opponent-policy") == 0 && i + 1 < argc) {
			const char* pol = argv[++i];
			if (strcmp(pol, "search") == 0) {
				greedyOpponent = false;
			} else if (strcmp(pol, "greedy") == 0) {
				greedyOpponent = true;
			} else {
				fprintf(stderr, "Invalid --opponent-policy '%s' (expected search or greedy)\n", pol);
				return 2;
			}
		} else if (strcmp(argv[i], "--matches") == 0 && i + 1 < argc) {
			spMatches = (uint32_t) strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
			spSeed = (uint32_t) strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--time-budget-ms") == 0 && i + 1 < argc) {
			spTimeBudgetMs = (uint16_t) strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--max-turns") == 0 && i + 1 < argc) {
			spMaxTurns = (uint16_t) strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--weights-dump") == 0 && i + 1 < argc) {
			weightsDump = argv[++i];
		}
	}

	if (weightsDump) {
		struct PoketopiaAiBattleWeights w;
		bool isDefS = (strcmp(weightsDump, "default-singles") == 0);
		bool isDefD = (strcmp(weightsDump, "default-doubles") == 0);
		bool isProfS = (strcmp(weightsDump, "profile-singles") == 0);
		bool isProfD = (strcmp(weightsDump, "profile-doubles") == 0);
		if (isProfS || isProfD || ((isDefS || isDefD) && assetsDir && hasModeMask)) {
			if (!assetsDir) {
				fprintf(stderr, "--assets <dir> is required for --weights-dump %s\n", weightsDump);
				return 2;
			}
			struct PoketopiaAiDatabase baseDb;
			struct PoketopiaAiBattleDatabase bdb;
			memset(&baseDb, 0, sizeof(baseDb));
			memset(&bdb, 0, sizeof(bdb));
			if (!PoketopiaAiDbInit(&baseDb, assetsDir, true)
					|| !PoketopiaAiBattleDbInit(&bdb, &baseDb, assetsDir)) {
				fprintf(stderr, "Failed to load battle AI database from %s\n", assetsDir);
				PoketopiaAiDbDeinit(&baseDb);
				return 1;
			}
			uint8_t fmt = (isProfD || isDefD) ? POKE_AI_FORMAT_DOUBLES : POKE_AI_FORMAT_SINGLES;
			const struct PoketopiaAiBattleWeights* resolved =
				PoketopiaAiBattleGetWeightsForMode(&bdb, fmt, balanceModeMask);
			if (resolved) {
				w = *resolved;
			} else {
				PoketopiaAiBattleSetDefaultWeights(&w, fmt);
			}
			PoketopiaAiBattleDbDeinit(&bdb);
			PoketopiaAiDbDeinit(&baseDb);
		} else if (isDefS) {
			PoketopiaAiBattleSetDefaultWeights(&w, POKE_AI_FORMAT_SINGLES);
		} else if (isDefD) {
			PoketopiaAiBattleSetDefaultWeights(&w, POKE_AI_FORMAT_DOUBLES);
		} else if (!PoketopiaAiBattleLoadWeightsTsv(&w, weightsDump)) {
			fprintf(stderr, "Failed to load weights TSV: %s\n", weightsDump);
			return 1;
		}
		PrintWeightsJson(&w);
		return 0;
	}

	if (!assetsDir || (!beliefDump && !simStep && !thinkMode && !selfPlayMode)) {
		fprintf(stderr, "Usage: %s --assets <dir> --belief-dump | --sim-step | --think [--weights <tsv>] [--mode-mask <int|hex>] | --self-play [--format <0|1>] [--mode-mask <int|hex>] [--opponent-policy <search|greedy>] [--weights-a <tsv>] [--weights-b <tsv>] [--matches <m>] [--seed <n>] | --weights-dump <default-singles|default-doubles|profile-singles|profile-doubles|path> [--mode-mask <int|hex>]\n", argv[0]);
		return 2;
	}

	struct PoketopiaAiDatabase baseDb;
	if (!PoketopiaAiDbInit(&baseDb, assetsDir, true)) {
		fprintf(stderr, "Failed to load base AI database from %s\n", assetsDir);
		return 1;
	}
	struct PoketopiaAiBattleDatabase bdb;
	if (!PoketopiaAiBattleDbInit(&bdb, &baseDb, assetsDir)) {
		fprintf(stderr, "Failed to load 3-layer battle AI database from %s\n", assetsDir);
		PoketopiaAiDbDeinit(&baseDb);
		return 1;
	}

	if (simStep) {
		int rc = RunSimStepCli(&bdb);
		PoketopiaAiBattleDbDeinit(&bdb);
		PoketopiaAiDbDeinit(&baseDb);
		return rc;
	}
	if (thinkMode) {
		int rc = RunThinkCli(&bdb, weightsPath, balanceModeMask);
		PoketopiaAiBattleDbDeinit(&bdb);
		PoketopiaAiDbDeinit(&baseDb);
		return rc;
	}
	if (selfPlayMode) {
		if (hasModeMask && rawModeMask > 0x7Ful) {
			fprintf(stderr, "Invalid --mode-mask 0x%lx (expected 0..0x7F)\n", rawModeMask);
			PoketopiaAiBattleDbDeinit(&bdb);
			PoketopiaAiDbDeinit(&baseDb);
			return 2;
		}
		uint8_t spModeMask = hasModeMask ? (uint8_t) rawModeMask : POKE_AI_BALANCE_MASK_CHAMPIONS;
		int rc = RunSelfPlayCli(
			&bdb, spFormat, spModeMask, greedyOpponent,
			weightsPathA, weightsPathB, spMatches, spSeed, spTimeBudgetMs, spMaxTurns);
		PoketopiaAiBattleDbDeinit(&bdb);
		PoketopiaAiDbDeinit(&baseDb);
		return rc;
	}

	struct PoketopiaAiBattleInitReq req;
	memset(&req, 0, sizeof(req));
	req.format = POKE_AI_FORMAT_DOUBLES;
	req.actingSide = 1u;
	req.balanceModeMask = balanceModeMask;
	req.poolId = POKE_AIB_POOL_ID_UNKNOWN;

	struct PoketopiaAiBattleSession sess;
	memset(&sess, 0, sizeof(sess));
	bool initialized = false;

	uint8_t pendingSelfOffset = 0u;
	uint8_t pendingSelfExpected = 0u;
	uint8_t pendingSelfFilled = 0u;
	struct PoketopiaAiBattleSelfSlot pendingSelf[POKE_AIB_MAX_PARTY];
	memset(pendingSelf, 0, sizeof(pendingSelf));

	uint32_t* sampleSeeds = NULL;
	struct PoketopiaSimOppMon (*sampleResults)[POKE_AIB_MAX_PARTY] = NULL;
	size_t sampleCount = 0u;
	size_t sampleCap = 0u;

	char line[512];
	while (fgets(line, sizeof(line), stdin)) {
		if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') {
			continue;
		}
		unsigned u0 = 0, u1 = 0, u2 = 0, u3 = 0, u4 = 0, u5 = 0;
		unsigned u6 = 0, u7 = 0, u8 = 0, u9 = 0, u10 = 0, u11 = 0;

		if (sscanf(line, "FORMAT %u", &u0) == 1) {
			req.format = (uint8_t) u0;
		} else if (sscanf(line, "POOL_ID %u", &u0) == 1) {
			req.poolId = (uint16_t) u0;
		} else if (sscanf(line, "ALLOWED_GIMMICK_MASK %u", &u0) == 1) {
			req.allowedGimmickMask = (uint8_t) (u0 & 0xFFu);
		} else if (sscanf(line, "INIT_FLAGS %u", &u0) == 1) {
			req.initFlags = (uint8_t) (u0 & 0xFFu);
		} else if (sscanf(line, "ACTING_SIDE %u", &u0) == 1) {
			req.actingSide = (uint8_t) u0;
		} else if (sscanf(line, "OPP %u %u %u %u %u %u", &u0, &u1, &u2, &u3, &u4, &u5) == 6) {
			if (u0 < POKE_AIB_MAX_PARTY) {
				req.oppSpecies[u0] = (uint16_t) u1;
				req.oppLevel[u0] = (uint8_t) u2;
				req.oppType1[u0] = (uint8_t) u3;
				req.oppType2[u0] = (uint8_t) u4;
				req.oppRevealPolicy[u0] = (uint8_t) u5;
				if ((uint8_t) (u0 + 1u) > req.oppCount) {
					req.oppCount = (uint8_t) (u0 + 1u);
				}
			}
		} else if (strncmp(line, "OPP_OTS ", 8) == 0) {
			int n = sscanf(line + 8, "%u %u %u %u %u %u %u %u %u %u %u",
				&u0, &u1, &u2, &u3, &u4, &u5, &u6, &u7, &u8, &u9, &u10);
			if (n >= 7 && u0 < POKE_AIB_MAX_PARTY) {
				struct PoketopiaAiBattleOtsSlot* ot = &req.oppOts[u0];
				ot->item = (uint16_t) u1;
				ot->ability = (uint16_t) u2;
				ot->moves[0] = (uint16_t) u3;
				ot->moves[1] = (uint16_t) u4;
				ot->moves[2] = (uint16_t) u5;
				ot->moves[3] = (uint16_t) u6;
				ot->teraType = (uint8_t) (n >= 8 ? u7 : 0u);
				ot->nature = (uint8_t) (n >= 9 ? u8 : 0u);
				ot->gimmickFlags = (uint8_t) (n >= 10 ? u9 : 0u);
				ot->flags = (uint8_t) (n >= 11 ? u10 : POKE_AI_SELECT_OTS_FLAG_VALID);
			}
		} else if (sscanf(line, "SEED_BEHAVIOR %u %u %u", &u0, &u1, &u2) == 3) {
			if (!initialized) {
				PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
				initialized = true;
			}
			sess.oppBehavior.threatProtectOps = (uint8_t) u0;
			sess.oppBehavior.threatProtectUses = (uint8_t) u1;
			sess.oppBehavior.voluntarySwitchCount = (uint8_t) u2;
		} else if (strncmp(line, "REINIT_FRESH", 12) == 0) {
			if (!initialized) {
				PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
			}
			req.initFlags &= (uint8_t) (~POKE_AIB_INIT_FLAG_BO3_CARRYOVER);
			PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
			initialized = true;
		} else if (strncmp(line, "REINIT_BO3", 10) == 0) {
			if (!initialized) {
				PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
			}
			req.initFlags |= POKE_AIB_INIT_FLAG_BO3_CARRYOVER;
			PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
			initialized = true;
		} else if (sscanf(line, "SELF_SYNC %u %u", &u0, &u1) == 2) {
			if (!initialized) {
				PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
				initialized = true;
			}
			pendingSelfOffset = (uint8_t) u0;
			pendingSelfExpected = (uint8_t) (u1 <= POKE_AIB_MAX_PARTY ? u1 : POKE_AIB_MAX_PARTY);
			pendingSelfFilled = 0u;
			memset(pendingSelf, 0, sizeof(pendingSelf));
		} else if (strncmp(line, "SELF ", 5) == 0) {
			int n = sscanf(line + 5, "%u %u %u %u %u %u %u %u %u %u %u %u",
				&u0, &u1, &u2, &u3, &u4, &u5, &u6, &u7, &u8, &u9, &u10, &u11);
			if (n >= 12) {
				if (!initialized) {
					PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
					initialized = true;
				}
				if (pendingSelfFilled < POKE_AIB_MAX_PARTY) {
					struct PoketopiaAiBattleSelfSlot* s = &pendingSelf[pendingSelfFilled++];
					memset(s, 0, sizeof(*s));
					s->species = (uint16_t) u0;
					s->item = (uint16_t) u1;
					s->ability = (uint16_t) u2;
					s->moves[0] = (uint16_t) u3;
					s->moves[1] = (uint16_t) u4;
					s->moves[2] = (uint16_t) u5;
					s->moves[3] = (uint16_t) u6;
					s->level = (uint8_t) u7;
					s->teraType = (uint8_t) u8;
					s->nature = (uint8_t) u9;
					s->gimmickFlags = (uint8_t) u10;
					s->evPreset = (uint8_t) u11;
					if (pendingSelfExpected > 0u && pendingSelfFilled >= pendingSelfExpected) {
						PoketopiaAiBattleSessionSyncSelf(&sess, pendingSelfOffset, pendingSelfFilled, pendingSelf);
						pendingSelfExpected = 0u;
						pendingSelfFilled = 0u;
					}
				}
			}
		} else if (strncmp(line, "OBS ", 4) == 0) {
			int n = sscanf(line + 4, "%u %u %u %u %u %u %u %u",
				&u0, &u1, &u2, &u3, &u4, &u5, &u6, &u7);
			if (n >= 7) {
				if (!initialized) {
					PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
					initialized = true;
				}
				struct PoketopiaAiBattleObsEvent ev;
				memset(&ev, 0, sizeof(ev));
				ev.eventSeq = (uint32_t) u0;
				ev.eventType = (uint8_t) u1;
				ev.battler = (uint8_t) u2;
				ev.partySlot = (uint8_t) u3;
				ev.arg0 = (uint16_t) u4;
				ev.arg1 = (uint16_t) u5;
				ev.arg2 = (uint16_t) u6;
				ev.flags = (uint8_t) (n >= 8 ? u7 : 0u);
				PoketopiaAiBattleSessionObserve(&sess, &ev);
			}
		} else if (sscanf(line, "SAMPLE %u", &u0) == 1) {
			if (!initialized) {
				PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
				initialized = true;
			}
			if (sampleCount == sampleCap) {
				size_t newCap = (sampleCap == 0u) ? 16u : (sampleCap * 2u);
				uint32_t* ns = (uint32_t*) realloc(sampleSeeds, newCap * sizeof(*ns));
				struct PoketopiaSimOppMon (*nr)[POKE_AIB_MAX_PARTY] =
					(struct PoketopiaSimOppMon (*)[POKE_AIB_MAX_PARTY])
						realloc(sampleResults, newCap * sizeof(*nr));
				if (!ns || !nr) {
					free(ns ? ns : sampleSeeds);
					free(nr ? nr : sampleResults);
					PoketopiaAiBattleDbDeinit(&bdb);
					PoketopiaAiDbDeinit(&baseDb);
					return 1;
				}
				sampleSeeds = ns;
				sampleResults = nr;
				sampleCap = newCap;
			}
			uint32_t rng = (uint32_t) u0;
			sampleSeeds[sampleCount] = rng;
			PoketopiaAiBattleBuildDeterminizedSample(&sess, &bdb, &rng, sampleResults[sampleCount]);
			sampleCount++;
		}
	}

	if (!initialized) {
		PoketopiaAiBattleSessionInit(&sess, &bdb, &req);
	}
	if (pendingSelfFilled > 0u) {
		PoketopiaAiBattleSessionSyncSelf(&sess, pendingSelfOffset, pendingSelfFilled, pendingSelf);
	}

	PrintBeliefDumpJson(&bdb, &sess, sampleSeeds, sampleResults, sampleCount);

	free(sampleSeeds);
	free(sampleResults);
	PoketopiaAiBattleDbDeinit(&bdb);
	PoketopiaAiDbDeinit(&baseDb);
	return 0;
}
#endif /* POKE_BATTLE_CLI_UNIT_TEST */
