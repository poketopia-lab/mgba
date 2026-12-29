/* Copyright (c) 2026 Poketopia Lab
 *
 * Standalone ISO C11 CLI harness for offline verification of poketopia_ai_battle.c.
 *
 * Usage:
 *   poketopia_battle_cli --assets <dir> --belief-dump < scenario.txt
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

int main(int argc, char** argv) {
	const char* assetsDir = NULL;
	const char* weightsDump = NULL;
	bool beliefDump = false;

	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
			assetsDir = argv[++i];
		} else if (strcmp(argv[i], "--belief-dump") == 0) {
			beliefDump = true;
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

	if (!assetsDir || !beliefDump) {
		fprintf(stderr, "Usage: %s --assets <dir> --belief-dump | --weights-dump <arg>\n", argv[0]);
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
