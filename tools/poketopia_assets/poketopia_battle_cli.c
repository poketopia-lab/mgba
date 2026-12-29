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
#include <mgba/internal/gba/poketopia_ai_battle.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static void PrintBeliefDumpJson(
	const struct PoketopiaAiBattleSession* sess,
	const uint32_t* sampleSeeds,
	const struct PoketopiaSimOppMon sampleResults[][POKE_AIB_MAX_PARTY],
	size_t sampleCount) {
	printf("{\n");
	printf("  \"ok\": true,\n");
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
		printf("    {\n");
		printf("      \"slot\": %u, \"species\": %u, \"level\": %u, \"seen\": %s, \"fainted\": %s,\n",
			i, s->species, s->level, s->seen ? "true" : "false", s->fainted ? "true" : "false");
		printf("      \"illusionBroken\": %s, \"itemKnockedOrLost\": %s, \"fallbackTriggered\": %s,\n",
			s->illusionBroken ? "true" : "false",
			s->itemKnockedOrLost ? "true" : "false",
			s->fallbackTriggered ? "true" : "false");
		printf("      \"revealedAbility\": %u, \"revealedPassiveAbility\": %u, \"revealedItem\": %u,\n",
			s->revealedAbility, s->revealedPassiveAbility, s->revealedItem);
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
			printf("      {\"slot\": %u, \"species\": %u, \"level\": %u, \"type1\": %u, \"type2\": %u, \"ability\": %u, \"item\": %u, \"teraType\": %u, \"nature\": %u, \"evPreset\": %u, \"gimmickFlags\": %u, \"fainted\": %s, \"moves\": [%u, %u, %u, %u], \"stats\": [%u, %u, %u, %u, %u, %u]}%s\n",
				i, m->species, m->level, m->type1, m->type2, m->ability, m->item,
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
		printf("%s{\"side\": %u, \"flank\": %u, \"species\": %u, \"speed\": %u, \"priority\": %d, \"actionType\": %u, \"moveId\": %u}",
			i > 0u ? ", " : "",
			e->side, e->flank, e->species, e->speed, (int) e->priority, e->actionType, e->moveId);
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

	/* Evaluate CALC_DMG requests on pre-step state so scenarios preview before mutating. */
	struct PoketopiaSimDamageResult calcOut[CLI_MAX_CALC_DMG];
	for (size_t k = 0; k < calcCount; ++k) {
		PoketopiaSimCalcDamage(
			bdb, &st,
			calcReqs[k].atkSide, calcReqs[k].atkFlank,
			calcReqs[k].defSide, calcReqs[k].defFlank,
			calcReqs[k].moveId, calcReqs[k].gimmickReq,
			&calcOut[k]);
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
	printf("  \"format\": %u, \"turnNumber\": %u, \"turnsSimulated\": %u,\n",
		st.format, st.turnNumber, st.turnsSimulated);
	printf("  \"weather\": %u, \"weatherTurns\": %u, \"terrain\": %u, \"terrainTurns\": %u, \"trickRoomTurns\": %u,\n",
		st.weather, st.weatherTurns, st.terrain, st.terrainTurns, st.trickRoomTurns);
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
			printf("%s{\"slot\": %u, \"species\": %u, \"baseSpecies\": %u, \"ability\": %u, \"item\": %u, "
				"\"type1\": %u, \"type2\": %u, \"baseType1\": %u, \"baseType2\": %u, "
				"\"curHp\": %u, \"maxHp\": %u, \"baseMaxHp\": %u, "
				"\"stats\": [%u, %u, %u, %u, %u], "
				"\"statStages\": [%d, %d, %d, %d, %d, %d, %d], "
				"\"status1\": %u, \"teraType\": %u, \"activeGimmick\": %u, "
				"\"dynamaxTurns\": %u, \"dynamaxLevel\": %u, \"turnsOnField\": %u, "
				"\"flinched\": %u, \"protectedMove\": %u, \"fainted\": %s, "
				"\"hasUsedGimmick\": %u, \"choicedMove\": %u, \"substituteHp\": %u}",
				first ? "" : ", ",
				idx, m->species, m->baseSpecies, m->ability, m->item,
				m->type1, m->type2, m->baseType1, m->baseType2,
				m->curHp, m->maxHp, m->baseMaxHp,
				m->stats[0], m->stats[1], m->stats[2], m->stats[3], m->stats[4],
				(int) m->statStages[0], (int) m->statStages[1], (int) m->statStages[2],
				(int) m->statStages[3], (int) m->statStages[4], (int) m->statStages[5], (int) m->statStages[6],
				m->status1, m->teraType, m->activeGimmick,
				m->dynamaxTurns, m->dynamaxLevel, m->turnsOnField,
				m->flinched, m->protectedMove, m->fainted ? "true" : "false",
				m->hasUsedGimmick, m->choicedMove, m->substituteHp);
			first = false;
		}
		printf("]%s\n", (s == 0u) ? "," : "");
	}
	printf("  ]\n");
	printf("}\n");
	return ok ? 0 : 1;
}

static int RunThinkCli(const struct PoketopiaAiBattleDatabase* bdb, const char* weightsPath) {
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
		} else if (sscanf(line, "PROMPT %u", &u[0]) == 1) {
			req.promptType = (uint8_t) u[0];
		} else if (sscanf(line, "BUDGET_MS %u", &u[0]) == 1) {
			req.timeBudgetMs = (uint16_t) u[0];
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

int main(int argc, char** argv) {
	const char* assetsDir = NULL;
	const char* weightsDump = NULL;
	const char* weightsPath = NULL;
	bool beliefDump = false;
	bool simStep = false;
	bool thinkMode = false;

	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
			assetsDir = argv[++i];
		} else if (strcmp(argv[i], "--belief-dump") == 0) {
			beliefDump = true;
		} else if (strcmp(argv[i], "--sim-step") == 0) {
			simStep = true;
		} else if (strcmp(argv[i], "--think") == 0) {
			thinkMode = true;
		} else if (strcmp(argv[i], "--weights") == 0 && i + 1 < argc) {
			weightsPath = argv[++i];
		} else if (strcmp(argv[i], "--weights-dump") == 0 && i + 1 < argc) {
			weightsDump = argv[++i];
		}
	}

	if (weightsDump) {
		struct PoketopiaAiBattleWeights w;
		if (strcmp(weightsDump, "default-singles") == 0) {
			PoketopiaAiBattleSetDefaultWeights(&w, POKE_AI_FORMAT_SINGLES);
		} else if (strcmp(weightsDump, "default-doubles") == 0) {
			PoketopiaAiBattleSetDefaultWeights(&w, POKE_AI_FORMAT_DOUBLES);
		} else if (!PoketopiaAiBattleLoadWeightsTsv(&w, weightsDump)) {
			fprintf(stderr, "Failed to load weights TSV: %s\n", weightsDump);
			return 1;
		}
		PrintWeightsJson(&w);
		return 0;
	}

	if (!assetsDir || (!beliefDump && !simStep && !thinkMode)) {
		fprintf(stderr, "Usage: %s --assets <dir> --belief-dump | --sim-step | --think [--weights <tsv>] | --weights-dump <arg>\n", argv[0]);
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
		int rc = RunThinkCli(&bdb, weightsPath);
		PoketopiaAiBattleDbDeinit(&bdb);
		PoketopiaAiDbDeinit(&baseDb);
		return rc;
	}

	struct PoketopiaAiBattleInitReq req;
	memset(&req, 0, sizeof(req));
	req.format = POKE_AI_FORMAT_DOUBLES;
	req.actingSide = 1u;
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

	PrintBeliefDumpJson(&sess, sampleSeeds, sampleResults, sampleCount);

	free(sampleSeeds);
	free(sampleResults);
	PoketopiaAiBattleDbDeinit(&bdb);
	PoketopiaAiDbDeinit(&baseDb);
	return 0;
}
