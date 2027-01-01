/* Copyright (c) 2026 Poketopia Lab
 *
 * Headless libmgba.so real-ROM validation harness for Poketopia Battle AI.
 *
 * Boots pokeemerald.gba through mCore, navigates real GBA keypad inputs via
 * HPTC -> HPTH (enforcing the requested mode preset vanilla|passive|balance|full
 * + Battle Timer ON + fast headless battle options) -> HPT7 Colosseum Lobby,
 * captures an in-memory savestate, and executes N deterministic Colosseum
 * matches per format with live HPTL NPC execution and HPT8 timer verification.
 *
 * Safety guarantees:
 *   - Never mutates the caller's --save file on disk (always copies to a temp
 *     file loaded with temporary=true and unlinked on exit).
 *   - Emits strictly one JSON summary object on stdout; diagnostics go to stderr.
 *
 * Build:
 *   cc -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -Ibuild/include \
 *       tools/poketopia_assets/poketopia_rom_eval.c \
 *       -Lbuild -lmgba -Wl,-rpath,$PWD/build -o build/poketopia_rom_eval
 */
#define _POSIX_C_SOURCE 200809L
/* Match libmgba.so ABI defines (flags.h plus CMake-only VFS directory defines). */
#include <mgba/flags.h>
#ifndef ENABLE_VFS
#define ENABLE_VFS
#endif
#ifndef ENABLE_VFS_FD
#define ENABLE_VFS_FD
#endif
#ifndef ENABLE_DIRECTORIES
#define ENABLE_DIRECTORIES
#endif

#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/core/serialize.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/input.h>
#include <mgba/internal/gba/poketopia_ai_battle.h>
#include <mgba/internal/gba/poketopia_ext.h>
#include <mgba-util/vfs.h>

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define EVAL_MAX_MATCHES          64u
#define EVAL_BOOT_MAX_FRAMES      12000u
#define EVAL_NAV_MAX_FRAMES       2400u
#define EVAL_DEFAULT_MATCH_FRAMES 180000u

/* Option IDs mirrored from emerald-poketopia enum CustomOptionId. */
#define OPT_ID_TEXT_SPEED           0u
#define OPT_ID_BATTLE_SCENE         1u
#define OPT_ID_CHAMPIONS_MODE       22u
#define OPT_ID_BALANCE_STATS_TYPES  23u
#define OPT_ID_BALANCE_ABILITIES    24u
#define OPT_ID_BALANCE_ITEMS        25u
#define OPT_ID_BALANCE_MOVES        26u
#define OPT_ID_BONUS_MOVES          27u
#define OPT_ID_PASSIVE_ABILITY      28u
#define OPT_ID_PASSIVE_ALL_UNLOCKED 29u
#define OPT_ID_BATTLE_TIMER         30u

/* Colosseum setup rows mirrored from emerald-poketopia colosseum_ui.h. */
#define SETUP_ROW_FORMAT   0u
#define SETUP_ROW_RANK     1u
#define SETUP_ROW_SHEET    2u
#define SETUP_ROW_MATCH    3u
#define SETUP_ROW_PARTY    4u
#define SETUP_ROW_CAULDRON 5u
#define SETUP_ROW_START    6u

#define KEY_MASK(k) (1u << (k))

struct EvalConfig {
	const char* romPath;
	const char* savePath;
	const char* assetsDir;
	const char* weightsSingles;
	const char* weightsDoubles;
	const char* modeName;
	uint8_t profileId;        /* enum PoketopiaAiBattleWeightProfile */
	uint8_t expectedModeMask; /* HPT8.balanceModeMask target for this mode */
	uint8_t format;           /* 0 = singles, 1 = doubles */
	uint32_t matches;
	uint32_t seed;
	uint32_t maxFramesPerMatch;
	bool verifyTimer;
	bool debug;
};

struct MatchResult {
	uint32_t index;
	uint32_t jitterFrames;
	uint8_t cup;
	uint8_t rentalRot;
	bool completed;
	bool npcWon;
	bool crashedOrHung;
	uint16_t turns;
	uint8_t playerTotal;
	uint8_t oppTotal;
	uint8_t playerAliveEnd;
	uint8_t oppAliveEnd;
	int32_t npcKoDiff;
	bool sawBalanceMask;
	uint8_t balanceModeMask;
	bool modeMaskOk;
	bool vanillaMaskOk;
	uint32_t hptlInitCount;
	uint32_t hptlThinkCount;
	uint16_t hptlMaxElapsedMs;
	uint32_t hptlTimeoutCount;
	uint32_t hptlFallbackCount;
	uint32_t hptlErrorCount;
	uint32_t hptlSwitchDecisions;
	uint32_t hptlTotalDecisions;
	bool excessSwitch;
	bool timerEnabled;
	bool timerTickedDown;
	uint16_t timerInitialTenths;
	uint16_t timerAfterWaitTenths;
	uint16_t timerTotalSeconds;
	uint32_t frames;
};

/* Silence mGBA core log messages so stdout stays strictly one JSON object. */
static void NullLog(struct mLogger* logger, int category, enum mLogLevel level, const char* format, va_list args) {
	(void) logger;
	(void) category;
	(void) level;
	(void) format;
	(void) args;
}

static struct mLogger sNullLogger = { .log = NullLog };

/* Return monotonic wall clock in milliseconds for summary telemetry. */
static uint64_t NowMs(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000u + (uint64_t) (ts.tv_nsec / 1000000u);
}

/* Advance the GBA core by n frames with the specified hardware key bitmask held. */
static void StepFrames(struct mCore* core, uint32_t n, uint32_t keys) {
	core->setKeys(core, keys);
	for (uint32_t i = 0; i < n; ++i) {
		core->runFrame(core);
	}
}

/* Pulse one key for 3 frames then release for 4 frames so JOY_NEW triggers reliably. */
static void TapKey(struct mCore* core, uint32_t keyMask) {
	StepFrames(core, 3u, keyMask);
	StepFrames(core, 4u, 0u);
}

/* Copy a caller-supplied .sav file to an isolated temp path so the original is never mutated. */
static bool CopySaveToTemp(const char* srcPath, char outPath[256]) {
	FILE* in = fopen(srcPath, "rb");
	if (!in) {
		fprintf(stderr, "rom_eval: failed to open --save '%s': %s\n", srcPath, strerror(errno));
		return false;
	}
	snprintf(outPath, 256, "/tmp/poketopia_rom_eval_sav_XXXXXX");
	int fd = mkstemp(outPath);
	if (fd < 0) {
		fprintf(stderr, "rom_eval: mkstemp failed: %s\n", strerror(errno));
		fclose(in);
		return false;
	}
	FILE* out = fdopen(fd, "wb");
	if (!out) {
		close(fd);
		unlink(outPath);
		fclose(in);
		return false;
	}
	uint8_t buf[8192];
	size_t n;
	bool ok = true;
	while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
		if (fwrite(buf, 1, n, out) != n) {
			ok = false;
			break;
		}
	}
	if (ferror(in)) {
		ok = false;
	}
	fclose(in);
	if (fclose(out) != 0) {
		ok = false;
	}
	if (!ok) {
		fprintf(stderr, "rom_eval: failed copying --save '%s'\n", srcPath);
		unlink(outPath);
		outPath[0] = '\0';
	}
	return ok;
}

/* Map HPT8 effectiveness enum code to a monotonic offensive multiplier (100 = neutral). */
static uint32_t EffWeight(uint8_t effCode) {
	switch (effCode) {
	case POKE_EFF_IMMUNE:  return 0u;
	case POKE_EFF_EIGHTH:  return 12u;
	case POKE_EFF_QUARTER: return 25u;
	case POKE_EFF_HALF:    return 50u;
	case POKE_EFF_NEUTRAL: return 100u;
	case POKE_EFF_SUPER:   return 200u;
	case POKE_EFF_QUAD:    return 400u;
	case POKE_EFF_OCTUPLE: return 800u;
	default:               return 100u;
	}
}

/* Choose a legal usable move maximizing deterministic offensive score (falls back to first usable or 0). */
static uint8_t ChooseBestPlayerMove(const struct PoketopiaBattleUiPacket* bui) {
	uint8_t count = bui->moveCount;
	if (count == 0u) {
		return 0u;
	}
	if (count > 4u) {
		count = 4u;
	}

	bool opp0Alive = (bui->battlers[2].species != 0u && bui->battlers[2].hp > 0u);
	bool opp1Alive = (bui->isDoubles != 0u && bui->battlers[3].species != 0u && bui->battlers[3].hp > 0u);

	uint8_t bestSlot = 0u;
	uint32_t bestScore = 0u;
	bool foundUsable = false;
	uint8_t firstUsable = 0u;

	for (uint8_t i = 0u; i < count; ++i) {
		const struct PoketopiaBattleUiMove* mv = &bui->moves[i];
		if (mv->move == 0u || mv->pp == 0u) {
			continue;
		}
		if ((mv->moveFlags & (POKE_BATTLE_MOVE_FLAG_NO_PP | POKE_BATTLE_MOVE_FLAG_DISALLOWED_BONUS)) != 0u) {
			continue;
		}
		if (!foundUsable) {
			firstUsable = i;
			foundUsable = true;
		}
		/* Avoid self/ally-only status picks when attacking deterministically. */
		if (mv->power == 0u) {
			continue;
		}
		uint32_t e0 = opp0Alive ? EffWeight(mv->effVsOpp0) : 0u;
		uint32_t e1 = opp1Alive ? EffWeight(mv->effVsOpp1) : 0u;
		uint32_t eff = (e0 >= e1) ? e0 : e1;
		if (!opp0Alive && !opp1Alive) {
			eff = 100u;
		}
		uint32_t stabNum = (mv->moveFlags & POKE_BATTLE_MOVE_FLAG_STAB) ? 3u : 2u;
		uint32_t score = (eff * (uint32_t) mv->power * stabNum) / 2u;
		if (score > bestScore) {
			bestScore = score;
			bestSlot = i;
		}
	}

	if (bestScore > 0u) {
		return bestSlot;
	}
	return foundUsable ? firstUsable : 0u;
}

/* Return true when HPT8 slot index refers to a living opponent battler (indices 2 or 3). */
static bool IsLivingOpponentSlot(const struct PoketopiaBattleUiPacket* bui, uint8_t slot) {
	if (slot != 2u && slot != 3u) {
		return false;
	}
	return bui->battlers[slot].species != 0u && bui->battlers[slot].hp > 0u;
}

/* Navigate the 2x2 move cursor toward targetSlot by at most one step. */
static void StepMoveCursorToward(struct mCore* core, uint8_t cur, uint8_t target) {
	if ((cur & 1u) != (target & 1u)) {
		TapKey(core, (target & 1u) ? KEY_MASK(GBA_KEY_RIGHT) : KEY_MASK(GBA_KEY_LEFT));
	} else if ((cur & 2u) != (target & 2u)) {
		TapKey(core, (target & 2u) ? KEY_MASK(GBA_KEY_DOWN) : KEY_MASK(GBA_KEY_UP));
	} else {
		TapKey(core, KEY_MASK(GBA_KEY_A));
	}
}

/* Drive one HPT1 Team Preview step: select pickCount distinct non-empty slots starting at leadOffset, then confirm. */
static void DriveTeamPreview(struct mCore* core, const struct PoketopiaExtPacket* pkt, uint8_t leadOffset) {
	uint8_t pickCount = pkt->pickCount;
	if (pickCount == 0u) {
		pickCount = 3u;
	}
	if (pickCount > 6u) {
		pickCount = 6u;
	}

	uint8_t picked = 0u;
	for (uint8_t i = 0u; i < 6u; ++i) {
		if (pkt->playerParty[i].species != 0u && POKE_PREVIEW_ORDER(pkt->playerParty[i].selectionOrder) != 0u) {
			picked++;
		}
	}
	if (picked >= pickCount) {
		TapKey(core, KEY_MASK(GBA_KEY_START));
		return;
	}

	if (pkt->focusSide != 0u) {
		TapKey(core, KEY_MASK(GBA_KEY_LEFT));
		return;
	}

	uint8_t targetSlot = 0xFFu;
	for (uint8_t off = 0u; off < 6u; ++off) {
		uint8_t s = (uint8_t) ((leadOffset + off) % 6u);
		if (pkt->playerParty[s].species != 0u && POKE_PREVIEW_ORDER(pkt->playerParty[s].selectionOrder) == 0u) {
			targetSlot = s;
			break;
		}
	}
	if (targetSlot == 0xFFu) {
		TapKey(core, KEY_MASK(GBA_KEY_START));
		return;
	}
	if (pkt->focusSlot != targetSlot) {
		TapKey(core, KEY_MASK(GBA_KEY_DOWN));
	} else {
		TapKey(core, KEY_MASK(GBA_KEY_A));
	}
}

/* Drive HPT9 in-battle switch screen to send out the first healthy bench Pokemon. */
static void DrivePartySwitch(
	struct mCore* core,
	const struct PoketopiaPartyUiPacket* pui,
	uint8_t* skipSlotMask,
	uint8_t* lastTriedSlot) {
	if (pui->mode != POKE_PARTY_MODE_IN_BATTLE) {
		TapKey(core, KEY_MASK(GBA_KEY_B));
		return;
	}
	if (pui->subState == POKE_PARTY_SUB_BANNER) {
		if (*lastTriedSlot < 6u) {
			*skipSlotMask |= (uint8_t) (1u << *lastTriedSlot);
		}
		TapKey(core, KEY_MASK(GBA_KEY_A));
		return;
	}
	if (pui->subState == POKE_PARTY_SUB_YESNO) {
		TapKey(core, KEY_MASK(GBA_KEY_A));
		return;
	}
	if (pui->subState == POKE_PARTY_SUB_ACTION_MENU) {
		uint8_t sendIdx = 0u;
		bool found = false;
		uint8_t ac = (pui->actionCount <= 8u) ? pui->actionCount : 8u;
		for (uint8_t i = 0u; i < ac; ++i) {
			if (pui->actionIds[i] == POKE_PARTY_ACT_SEND_OUT) {
				sendIdx = i;
				found = true;
				break;
			}
		}
		if (!found) {
			if (pui->cursorSlot < 6u) {
				*skipSlotMask |= (uint8_t) (1u << pui->cursorSlot);
			}
			TapKey(core, KEY_MASK(GBA_KEY_B));
			return;
		}
		if (pui->actionCursor != sendIdx) {
			TapKey(core, KEY_MASK(GBA_KEY_DOWN));
		} else {
			*lastTriedSlot = pui->cursorSlot;
			TapKey(core, KEY_MASK(GBA_KEY_A));
		}
		return;
	}

	uint8_t partyCount = (pui->partyCount <= 6u) ? pui->partyCount : 6u;
	uint8_t target = 0xFFu;
	const uint8_t blockedFlags = POKE_PARTY_SLOT_FAINTED
		| POKE_PARTY_SLOT_ON_FIELD_LEFT
		| POKE_PARTY_SLOT_ON_FIELD_RIGHT
		| POKE_PARTY_SLOT_CANNOT_SWITCH
		| POKE_PARTY_SLOT_ALREADY_CHOSEN
		| POKE_PARTY_SLOT_EGG;
	for (uint8_t s = 0u; s < partyCount; ++s) {
		const struct PoketopiaPartySlot* mon = &pui->partySlots[s];
		if ((*skipSlotMask & (1u << s)) != 0u) {
			continue;
		}
		if (mon->species != 0u && mon->hp > 0u && (mon->slotFlags & blockedFlags) == 0u) {
			target = s;
			break;
		}
	}
	if (target == 0xFFu) {
		/* Clear skip mask once if every slot got filtered out before giving up. */
		if (*skipSlotMask != 0u) {
			*skipSlotMask = 0u;
		}
		TapKey(core, KEY_MASK(GBA_KEY_B));
		return;
	}
	if (pui->cursorSlot != target) {
		TapKey(core, KEY_MASK(GBA_KEY_DOWN));
	} else {
		*lastTriedSlot = target;
		TapKey(core, KEY_MASK(GBA_KEY_A));
	}
}

/* Drive real keypad inputs from Title Screen / New Game (incl. Opening Exhibition) until HPTC appears. */
static bool BootToHome(struct mCore* core, struct GBAPoketopiaExt* ext, bool debug) {
	uint32_t frame = 0u;
	uint32_t tapCount = 0u;
	bool openingStarted = false;
	uint16_t prevScreen = 0xFFFFu;
	uint8_t bootPartySkip = 0u;
	uint8_t bootPartyLast = 0xFFu;

	while (frame < EVAL_BOOT_MAX_FRAMES) {
		if (debug && ext->activeScreen != prevScreen) {
			fprintf(stderr, "[boot] frame=%u screen=0x%04X overlay=%d bui=%d mode=%u spec=%u\n",
				frame, (unsigned) ext->activeScreen, (int) ext->overlayActive,
				(int) ext->battleUiActive, (unsigned) ext->colosseumPacket.screenMode,
				(unsigned) ext->colosseumPacket.specialBattleKind);
			prevScreen = ext->activeScreen;
		}
		if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_HOME_V1) {
			StepFrames(core, 10u, 0u);
			if (ext->homePacket.modalKind != POKE_HOME_MODAL_NONE) {
				TapKey(core, KEY_MASK(GBA_KEY_B));
				StepFrames(core, 6u, 0u);
			}
			if (debug) {
				fprintf(stderr, "[boot] reached HPTC at frame %u (openingStarted=%d)\n", frame, (int) openingStarted);
			}
			return true;
		}

		/* Fresh New Game auto-launches the 3v3 Opening Exhibition via HPT7. */
		if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_COLOSSEUM_V1) {
			const struct PoketopiaColosseumPacket* col = &ext->colosseumPacket;
			if (col->specialBattleKind == POKE_COLOSSEUM_SPECIAL_OPENING) {
				openingStarted = true;
				if (col->screenMode == POKE_COLOSSEUM_MODE_RESULT) {
					if (col->resultActionCount == 2u && col->resultActionCursor == 0u) {
						TapKey(core, KEY_MASK(GBA_KEY_RIGHT));
					} else {
						TapKey(core, KEY_MASK(GBA_KEY_A));
					}
					frame += 7u;
					continue;
				}
				if (col->screenMode == POKE_COLOSSEUM_MODE_INTERMISSION) {
					TapKey(core, KEY_MASK(GBA_KEY_A));
					frame += 7u;
					continue;
				}
			} else if (col->screenMode == POKE_COLOSSEUM_MODE_LOBBY) {
				/* Save already inside Colosseum Lobby is accepted as well. */
				if (debug) {
					fprintf(stderr, "[boot] reached HPT7 Lobby directly at frame %u\n", frame);
				}
				TapKey(core, KEY_MASK(GBA_KEY_B));
				frame += 7u;
				continue;
			}
		}

		if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_TEAM_PREVIEW_V4) {
			DriveTeamPreview(core, &ext->packet, 0u);
			frame += 7u;
			continue;
		}

		if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_PARTY_UI_V1) {
			DrivePartySwitch(core, &ext->partyUiPacket, &bootPartySkip, &bootPartyLast);
			frame += 7u;
			continue;
		}
		bootPartySkip = 0u;
		bootPartyLast = 0xFFu;

		if (ext->battleUiActive && ext->battleUiPacket.active) {
			const struct PoketopiaBattleUiPacket* bui = &ext->battleUiPacket;
			if (bui->phase == POKE_BATTLE_UI_PHASE_ACTION) {
				if (bui->actionCursor != 0u) {
					TapKey(core, KEY_MASK(GBA_KEY_RIGHT));
				} else {
					TapKey(core, KEY_MASK(GBA_KEY_A));
				}
				frame += 7u;
				continue;
			}
			if (bui->phase == POKE_BATTLE_UI_PHASE_MOVE) {
				uint8_t best = ChooseBestPlayerMove(bui);
				StepMoveCursorToward(core, bui->moveCursor, best);
				frame += 7u;
				continue;
			}
			if (bui->phase == POKE_BATTLE_UI_PHASE_TARGET_SINGLE) {
				TapKey(core, KEY_MASK(GBA_KEY_A));
				frame += 7u;
				continue;
			}
			TapKey(core, KEY_MASK(GBA_KEY_A));
			frame += 7u;
			continue;
		}

		/* Title Screen / intro / Continue-New Game screen: pulse START/A cleanly. */
		if ((tapCount & 1u) == 0u) {
			TapKey(core, KEY_MASK(GBA_KEY_START));
		} else {
			TapKey(core, KEY_MASK(GBA_KEY_A));
		}
		StepFrames(core, 6u, 0u);
		frame += 13u;
		tapCount++;
	}

	fprintf(stderr, "rom_eval: timed out waiting for HPTC after %u frames (activeScreen=0x%04X)\n",
		frame, (unsigned) ext->activeScreen);
	return false;
}

/* Map --mode string to weight profile ID and expected HPT8 balanceModeMask. */
static bool ResolveModeSpec(const char* modeName, struct EvalConfig* cfg) {
	if (!modeName || !cfg) {
		return false;
	}
	if (strcmp(modeName, "vanilla") == 0) {
		cfg->modeName = "vanilla";
		cfg->profileId = POKE_AIB_PROFILE_VANILLA;
		cfg->expectedModeMask = POKE_BALANCE_MASK_CHAMPIONS;
		return true;
	}
	if (strcmp(modeName, "passive") == 0) {
		cfg->modeName = "passive";
		cfg->profileId = POKE_AIB_PROFILE_PASSIVE;
		cfg->expectedModeMask = (uint8_t) (POKE_BALANCE_MASK_CHAMPIONS | POKE_BALANCE_MASK_PASSIVE);
		return true;
	}
	if (strcmp(modeName, "balance") == 0) {
		cfg->modeName = "balance";
		cfg->profileId = POKE_AIB_PROFILE_BALANCE;
		cfg->expectedModeMask = (uint8_t) (POKE_BALANCE_MASK_CHAMPIONS
			| POKE_BALANCE_MASK_BALANCE_ALL | POKE_BALANCE_MASK_BONUS_MOVES);
		return true;
	}
	if (strcmp(modeName, "full") == 0) {
		cfg->modeName = "full";
		cfg->profileId = POKE_AIB_PROFILE_FULL;
		cfg->expectedModeMask = (uint8_t) (POKE_BALANCE_MASK_CHAMPIONS
			| POKE_BALANCE_MASK_PASSIVE
			| POKE_BALANCE_MASK_BALANCE_ALL | POKE_BALANCE_MASK_BONUS_MOVES);
		return true;
	}
	return false;
}

/* Parse a strictly decimal unsigned 32-bit CLI argument with full error checking. */
static bool ParseUint32Arg(const char* text, uint32_t* out) {
	if (!text || text[0] == '\0' || text[0] == '-' || text[0] == '+' || !out) {
		return false;
	}
	errno = 0;
	char* end = NULL;
	unsigned long v = strtoul(text, &end, 10);
	if (errno != 0 || !end || *end != '\0' || v > (unsigned long) UINT32_MAX) {
		return false;
	}
	*out = (uint32_t) v;
	return true;
}

/* Navigate HPTC -> Other -> Options (HPTH), enforce target mode + Timer ON + fast battle settings, and save back to HPTC. */
static bool EnforceModeOptions(struct mCore* core, struct GBAPoketopiaExt* ext, const struct EvalConfig* cfg) {
	bool debug = cfg->debug;
	uint32_t frames = 0u;
	while (frames < EVAL_NAV_MAX_FRAMES && !(ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_OPTION_MENU_V1)) {
		if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_HOME_V1) {
			const struct PoketopiaHomePacket* h = &ext->homePacket;
			if (h->modalKind != POKE_HOME_MODAL_NONE) {
				TapKey(core, KEY_MASK(GBA_KEY_B));
			} else if (h->pageMode == POKE_HOME_PAGE_TOP) {
				if (h->cursor == POKE_HOME_TOP_COLOSSEUM) {
					TapKey(core, KEY_MASK(GBA_KEY_RIGHT));
				} else if (h->cursor != POKE_HOME_TOP_OTHER) {
					TapKey(core, KEY_MASK(GBA_KEY_DOWN));
				} else {
					TapKey(core, KEY_MASK(GBA_KEY_A));
				}
			} else if (h->pageMode == POKE_HOME_PAGE_PREP) {
				TapKey(core, KEY_MASK(GBA_KEY_B));
			} else if (h->pageMode == POKE_HOME_PAGE_OTHER) {
				if (h->subCursor == POKE_HOME_OTHER_RECORDS) {
					TapKey(core, KEY_MASK(GBA_KEY_RIGHT));
				} else if (h->subCursor == POKE_HOME_OTHER_SAVE) {
					TapKey(core, KEY_MASK(GBA_KEY_UP));
				} else if (h->subCursor == POKE_HOME_OTHER_FIELD) {
					TapKey(core, KEY_MASK(GBA_KEY_LEFT));
				} else {
					TapKey(core, KEY_MASK(GBA_KEY_A));
				}
			}
			frames += 7u;
		} else {
			StepFrames(core, 4u, 0u);
			frames += 4u;
		}
	}

	if (!(ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_OPTION_MENU_V1)) {
		fprintf(stderr, "rom_eval: failed to open HPTH Options (activeScreen=0x%04X)\n", (unsigned) ext->activeScreen);
		return false;
	}

	/* Ensure category == ALL (4) so every required entry ID is visible. */
	for (uint32_t i = 0u; i < 8u && ext->optionPacket.category != 4u; ++i) {
		TapKey(core, KEY_MASK(GBA_KEY_R));
	}

	/* In emerald-poketopia custom_option_menu.c, boolean options encode 0 = ON, 1 = OFF. */
	int championsChoice = (cfg->expectedModeMask & POKE_BALANCE_MASK_CHAMPIONS) ? 0 : 1;
	int balStatsChoice = (cfg->expectedModeMask & POKE_BALANCE_MASK_STATS_TYPES) ? 0 : 1;
	int balAbilChoice = (cfg->expectedModeMask & POKE_BALANCE_MASK_ABILITIES) ? 0 : 1;
	int balItemsChoice = (cfg->expectedModeMask & POKE_BALANCE_MASK_ITEMS) ? 0 : 1;
	int balMovesChoice = (cfg->expectedModeMask & POKE_BALANCE_MASK_MOVES) ? 0 : 1;
	int bonusMovesChoice = (cfg->expectedModeMask & POKE_BALANCE_MASK_BONUS_MOVES) ? 0 : 1;
	int passiveChoice = (cfg->expectedModeMask & POKE_BALANCE_MASK_PASSIVE) ? 0 : 1;

	struct OptTarget {
		uint8_t entryId;
		int wantChoice; /* -1 means highest valid choice (choiceCount - 1) */
	};
	const struct OptTarget targets[] = {
		{ OPT_ID_TEXT_SPEED,           -1 }, /* INSTANT (3) or FAST (2) */
		{ OPT_ID_BATTLE_SCENE,          1 }, /* OFF */
		{ OPT_ID_CHAMPIONS_MODE,        championsChoice },
		{ OPT_ID_BALANCE_STATS_TYPES,   balStatsChoice },
		{ OPT_ID_BALANCE_ABILITIES,     balAbilChoice },
		{ OPT_ID_BALANCE_ITEMS,         balItemsChoice },
		{ OPT_ID_BALANCE_MOVES,         balMovesChoice },
		{ OPT_ID_BONUS_MOVES,           bonusMovesChoice },
		{ OPT_ID_PASSIVE_ABILITY,       passiveChoice },
		{ OPT_ID_PASSIVE_ALL_UNLOCKED,  passiveChoice },
		{ OPT_ID_BATTLE_TIMER,          0 }, /* ON */
	};

	const size_t nTargets = sizeof(targets) / sizeof(targets[0]);
	for (size_t t = 0u; t < nTargets; ++t) {
		const struct PoketopiaOptionPacket* opt = &ext->optionPacket;
		uint8_t count = (opt->itemCount <= POKE_OPTION_MAX_ITEMS) ? opt->itemCount : POKE_OPTION_MAX_ITEMS;
		int foundRow = -1;
		for (uint8_t r = 0u; r < count; ++r) {
			if (opt->entryIds[r] == targets[t].entryId) {
				foundRow = (int) r;
				break;
			}
		}
		if (foundRow < 0) {
			fprintf(stderr, "rom_eval: option entryId %u not found in HPTH\n", (unsigned) targets[t].entryId);
			return false;
		}
		uint8_t want = (targets[t].wantChoice < 0)
			? (uint8_t) (opt->choiceCounts[foundRow] > 0u ? opt->choiceCounts[foundRow] - 1u : 0u)
			: (uint8_t) targets[t].wantChoice;

		uint32_t guard = 0u;
		while (ext->optionPacket.cursor != (uint8_t) foundRow && guard < 80u) {
			if (ext->optionPacket.cursor < (uint8_t) foundRow) {
				TapKey(core, KEY_MASK(GBA_KEY_DOWN));
			} else {
				TapKey(core, KEY_MASK(GBA_KEY_UP));
			}
			guard++;
		}
		guard = 0u;
		while (ext->optionPacket.choices[foundRow] != want && guard < 12u) {
			TapKey(core, KEY_MASK(GBA_KEY_RIGHT));
			guard++;
		}
		if (ext->optionPacket.choices[foundRow] != want) {
			fprintf(stderr, "rom_eval: failed setting option entryId %u to %u (got %u)\n",
				(unsigned) targets[t].entryId, (unsigned) want, (unsigned) ext->optionPacket.choices[foundRow]);
			return false;
		}
		if (debug) {
			fprintf(stderr, "[options] entryId=%u set to %u\n", (unsigned) targets[t].entryId, (unsigned) want);
		}
	}

	/* Commit and exit Options back to HPTC. */
	TapKey(core, KEY_MASK(GBA_KEY_START));
	frames = 0u;
	while (frames < EVAL_NAV_MAX_FRAMES && !(ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_HOME_V1)) {
		StepFrames(core, 4u, 0u);
		frames += 4u;
	}
	if (!(ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_HOME_V1)) {
		fprintf(stderr, "rom_eval: failed returning from HPTH to HPTC\n");
		return false;
	}
	return true;
}

/* Navigate HPTC -> HPT7 Colosseum Lobby. */
static bool EnterColosseumLobby(struct mCore* core, struct GBAPoketopiaExt* ext, bool debug) {
	uint32_t frames = 0u;
	while (frames < EVAL_NAV_MAX_FRAMES) {
		if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_COLOSSEUM_V1
			&& ext->colosseumPacket.screenMode == POKE_COLOSSEUM_MODE_LOBBY) {
			StepFrames(core, 6u, 0u);
			if (debug) {
				fprintf(stderr, "[lobby] entered HPT7 Lobby (cup0_unlocked=%u rentalUnlocked=0x%02X rentalElig=0x%02X)\n",
					(unsigned) ext->colosseumPacket.cups[0].unlocked,
					(unsigned) ext->colosseumPacket.rentalUnlockedMask,
					(unsigned) ext->colosseumPacket.rentalEligibleMask);
			}
			return true;
		}
		if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_HOME_V1) {
			const struct PoketopiaHomePacket* h = &ext->homePacket;
			if (h->modalKind != POKE_HOME_MODAL_NONE) {
				TapKey(core, KEY_MASK(GBA_KEY_B));
			} else if (h->pageMode != POKE_HOME_PAGE_TOP) {
				TapKey(core, KEY_MASK(GBA_KEY_B));
			} else if (h->cursor != POKE_HOME_TOP_COLOSSEUM) {
				TapKey(core, KEY_MASK(GBA_KEY_LEFT));
			} else {
				TapKey(core, KEY_MASK(GBA_KEY_A));
			}
			frames += 7u;
		} else {
			StepFrames(core, 4u, 0u);
			frames += 4u;
		}
	}
	fprintf(stderr, "rom_eval: failed entering HPT7 Colosseum Lobby\n");
	return false;
}

/* Configure HPT7 Setup (cup, format, deterministic rental rotation) and launch battle 1. */
static bool LaunchColosseumMatch(
	struct mCore* core,
	struct GBAPoketopiaExt* ext,
	uint8_t format,
	uint32_t matchIdx,
	uint32_t seed,
	uint8_t* outCup,
	uint8_t* outRentalRot,
	uint16_t* outPrevWins,
	uint16_t* outPrevLosses,
	bool debug) {
	uint32_t frames = 0u;

	/* Dismiss any FAQ popup on lobby entry. */
	while (frames < 120u && (ext->colosseumPacket.phaseCFlags & POKE_COLOSSEUM_PFLAG_FAQ_OPEN) != 0u) {
		TapKey(core, KEY_MASK(GBA_KEY_A));
		frames += 7u;
	}

	/* Ensure we start on CUPS tab so unlocked cups can be enumerated cleanly. */
	for (uint32_t i = 0u; i < 6u && ext->colosseumPacket.activeTab != POKE_COLOSSEUM_TAB_CUPS; ++i) {
		TapKey(core, KEY_MASK(GBA_KEY_L));
	}

	uint8_t unlockedCups[POKE_COLOSSEUM_CUP_COUNT];
	uint8_t unlockedCount = 0u;
	for (uint8_t c = 0u; c < POKE_COLOSSEUM_CUP_COUNT; ++c) {
		if (ext->colosseumPacket.cups[c].unlocked != 0u) {
			unlockedCups[unlockedCount++] = c;
		}
	}
	uint8_t targetCup = (unlockedCount > 0u) ? unlockedCups[(matchIdx + seed) % unlockedCount] : 0u;
	*outCup = targetCup;

	for (uint32_t i = 0u; i < 12u && ext->colosseumPacket.selectedCup != targetCup; ++i) {
		TapKey(core, KEY_MASK(GBA_KEY_DOWN));
	}

	/* Enter SETUP tab via [A] on the unlocked cup. */
	TapKey(core, KEY_MASK(GBA_KEY_A));
	StepFrames(core, 6u, 0u);
	for (uint32_t i = 0u; i < 8u && ext->colosseumPacket.activeTab != POKE_COLOSSEUM_TAB_SETUP; ++i) {
		TapKey(core, KEY_MASK(GBA_KEY_R));
	}
	for (uint32_t i = 0u; i < 8u && (ext->colosseumPacket.phaseCFlags & POKE_COLOSSEUM_PFLAG_FAQ_OPEN) != 0u; ++i) {
		TapKey(core, KEY_MASK(GBA_KEY_A));
	}

	/* Set format (0 = Singles, 1 = Doubles). */
	if (ext->colosseumPacket.selectedFormat != format) {
		uint32_t guard = 0u;
		while (ext->colosseumPacket.setupCursor != SETUP_ROW_FORMAT && guard < 10u) {
			TapKey(core, KEY_MASK(GBA_KEY_DOWN));
			guard++;
		}
		TapKey(core, KEY_MASK(GBA_KEY_RIGHT));
		StepFrames(core, 4u, 0u);
	}
	if (ext->colosseumPacket.selectedFormat != format) {
		fprintf(stderr, "rom_eval: match %u failed selecting format %u (got %u)\n",
			matchIdx, (unsigned) format, (unsigned) ext->colosseumPacket.selectedFormat);
		return false;
	}

	/* Rotate deterministically across eligible unlocked rental/party entries. */
	uint8_t eligMask = (uint8_t) (ext->colosseumPacket.rentalEligibleMask & ext->colosseumPacket.rentalUnlockedMask);
	uint8_t eligCount = 0u;
	for (uint8_t b = 0u; b < 8u; ++b) {
		if ((eligMask & (1u << b)) != 0u) {
			eligCount++;
		}
	}
	uint8_t rot = (eligCount > 1u) ? (uint8_t) ((matchIdx + seed) % eligCount) : 0u;
	*outRentalRot = rot;

	uint32_t guard = 0u;
	while (ext->colosseumPacket.setupCursor != SETUP_ROW_PARTY && guard < 10u) {
		TapKey(core, KEY_MASK(GBA_KEY_DOWN));
		guard++;
	}
	for (uint8_t r = 0u; r < rot; ++r) {
		TapKey(core, KEY_MASK(GBA_KEY_RIGHT));
		StepFrames(core, 3u, 0u);
	}
	/* Ensure final entry is valid before launching. */
	guard = 0u;
	while (ext->colosseumPacket.entryValid == 0u && guard < 12u) {
		TapKey(core, KEY_MASK(GBA_KEY_RIGHT));
		StepFrames(core, 3u, 0u);
		guard++;
	}
	if (ext->colosseumPacket.entryValid == 0u) {
		fprintf(stderr, "rom_eval: match %u has no valid Colosseum entry on cup %u\n",
			matchIdx, (unsigned) targetCup);
		return false;
	}

	*outPrevWins = ext->colosseumPacket.totalWins;
	*outPrevLosses = ext->colosseumPacket.totalLosses;

	if (debug) {
		fprintf(stderr, "[match %u] launching cup=%u fmt=%u entrySrc=%u entryIdx=%u eligMask=0x%02X rot=%u\n",
			matchIdx, (unsigned) targetCup, (unsigned) format,
			(unsigned) ext->colosseumPacket.entrySource,
			(unsigned) ext->colosseumPacket.entryIndex,
			(unsigned) eligMask, (unsigned) rot);
	}

	/* Start the run via START from Setup (acknowledge rank-band confirmation gate when armed). */
	TapKey(core, KEY_MASK(GBA_KEY_START));
	StepFrames(core, 6u, 0u);
	if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_COLOSSEUM_V1
		&& ext->colosseumPacket.screenMode == POKE_COLOSSEUM_MODE_LOBBY
		&& (ext->colosseumPacket.intensityUiFlags & POKE_COLOSSEUM_IFLAG_CONFIRM_PENDING) != 0u) {
		TapKey(core, KEY_MASK(GBA_KEY_START));
	}
	return true;
}

/* Snapshot of host-side GBAPoketopiaExt overlay state paired with the HPT7 Lobby savestate. */
struct LobbyExtSnapshot {
	bool probed;
	bool overlayActive;
	uint16_t activeScreen;
	uint16_t lastCmd;
	uint8_t activeBalanceModeMask;
	struct PoketopiaColosseumPacket colosseumPacket;
};

/* Execute one full real-ROM Colosseum battle starting from the restored HPT7 Lobby savestate. */
static void RunSingleMatch(
	struct mCore* core,
	struct GBAPoketopiaExt* ext,
	struct VFile* stateVf,
	const struct LobbyExtSnapshot* lobbySnap,
	const struct EvalConfig* cfg,
	uint32_t matchIdx,
	struct MatchResult* out) {
	memset(out, 0, sizeof(*out));
	out->index = matchIdx;
	out->modeMaskOk = true;
	out->vanillaMaskOk = true;

	stateVf->seek(stateVf, 0, SEEK_SET);
	if (!mCoreLoadStateNamed(core, stateVf, SAVESTATE_ALL)) {
		fprintf(stderr, "rom_eval: mCoreLoadStateNamed failed on match %u\n", matchIdx);
		out->crashedOrHung = true;
		return;
	}

	/* Restore host-side overlay mirrors that mCoreLoadStateNamed does not serialize. */
	ext->probed = lobbySnap->probed;
	ext->overlayActive = lobbySnap->overlayActive;
	ext->activeScreen = lobbySnap->activeScreen;
	ext->lastCmd = lobbySnap->lastCmd;
	ext->activeBalanceModeMask = lobbySnap->activeBalanceModeMask;
	ext->colosseumPacket = lobbySnap->colosseumPacket;
	ext->battleUiActive = false;
	ext->liveHudActive = false;
	ext->battleMsgActive = false;
	ext->battleMsgInBattle = false;
	memset(&ext->battleUiPacket, 0, sizeof(ext->battleUiPacket));
	memset(&ext->partyUiPacket, 0, sizeof(ext->partyUiPacket));
	memset(&ext->packet, 0, sizeof(ext->packet));
	memset(&ext->battleMsgPacket, 0, sizeof(ext->battleMsgPacket));
	memset(&ext->battleHudPacket, 0, sizeof(ext->battleHudPacket));
	memset(&ext->battleLivePacket, 0, sizeof(ext->battleLivePacket));
	GBAPoketopiaExtResetBattleTelemetry(ext);

	/* Deterministic small frame jitter identical across Baseline vs Candidate for equal (seed, matchIdx). */
	uint32_t jitter = (uint32_t) ((((uint64_t) cfg->seed * 2654435761u + (uint64_t) matchIdx * 17u) % 53u) + 5u);
	out->jitterFrames = jitter;
	StepFrames(core, jitter, 0u);

	uint16_t prevWins = 0u;
	uint16_t prevLosses = 0u;
	if (!LaunchColosseumMatch(core, ext, cfg->format, matchIdx, cfg->seed,
			&out->cup, &out->rentalRot, &prevWins, &prevLosses, cfg->debug)) {
		out->crashedOrHung = true;
		return;
	}

	bool battleStarted = false;
	bool sawBalanceMask = false;
	bool timerChecked = false;
	uint32_t frames = 0u;
	uint8_t targetAttempts = 0u;
	uint16_t moveStallTurn = 0xFFFFu;
	uint8_t moveStallSlot = 0xFFu;
	uint8_t moveStallCount = 0u;
	uint8_t moveSkipMask = 0u;
	uint8_t partySkipMask = 0u;
	uint8_t partyLastTried = 0xFFu;
	uint8_t leadOffset = (uint8_t) ((matchIdx + cfg->seed) % 6u);

	uint32_t lastDbgBucket = 0xFFFFFFFFu;
	while (frames < cfg->maxFramesPerMatch) {
		if (cfg->debug && (frames / 500u != lastDbgBucket || (ext->battleUiActive && ext->battleUiPacket.turnNumber > out->turns))) {
			lastDbgBucket = frames / 500u;
			fprintf(stderr, "[m%u] f=%u scr=0x%04X ov=%d bui=%d mode=%u ph=%u t=%u thinks=%u maxMs=%u mask=0x%02X pt=%u tm=0x%02X o2=%u o3=%u\n",
				matchIdx, frames, (unsigned) ext->activeScreen, (int) ext->overlayActive,
				(int) ext->battleUiActive, (unsigned) ext->colosseumPacket.screenMode,
				(unsigned) ext->battleUiPacket.phase, (unsigned) ext->battleUiPacket.turnNumber,
				(unsigned) ext->aiBattleTelemetry.thinkCount, (unsigned) ext->aiBattleTelemetry.maxElapsedMs,
				(unsigned) ext->battleUiPacket.balanceModeMask,
				(unsigned) ext->battleUiPacket.primaryTargetSlot,
				(unsigned) ext->battleUiPacket.targetMask,
				(unsigned) ext->battleUiPacket.battlers[2].hp,
				(unsigned) ext->battleUiPacket.battlers[3].hp);
		}
		if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_TEAM_PREVIEW_V4) {
			DriveTeamPreview(core, &ext->packet, leadOffset);
			frames += 7u;
			continue;
		}

		if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_PARTY_UI_V1) {
			DrivePartySwitch(core, &ext->partyUiPacket, &partySkipMask, &partyLastTried);
			frames += 7u;
			continue;
		}
		partySkipMask = 0u;
		partyLastTried = 0xFFu;

		if (ext->battleUiActive && ext->battleUiPacket.active) {
			const struct PoketopiaBattleUiPacket* bui = &ext->battleUiPacket;
			battleStarted = true;
			if (bui->phase != POKE_BATTLE_UI_PHASE_TARGET_SINGLE) {
				targetAttempts = 0u;
			}
			/* Keep moveSkipMask/moveStallCount across brief PHASE_LIVE rejection texts
			 * (e.g. "move is disabled!") within the same (turnNumber, actingSlot). */
			if (bui->turnNumber != moveStallTurn || bui->actingSlot != moveStallSlot) {
				if (bui->phase == POKE_BATTLE_UI_PHASE_MOVE) {
					moveStallTurn = bui->turnNumber;
					moveStallSlot = bui->actingSlot;
					moveStallCount = 0u;
					moveSkipMask = 0u;
				}
			}

			if (bui->turnNumber > out->turns) {
				out->turns = bui->turnNumber;
			}
			if (bui->playerTotalCount > 0u) {
				out->playerTotal = bui->playerTotalCount;
				out->playerAliveEnd = bui->playerAliveCount;
			}
			if (bui->oppTotalCount > 0u) {
				out->oppTotal = bui->oppTotalCount;
				out->oppAliveEnd = bui->oppAliveCount;
			}
			if (bui->phase == POKE_BATTLE_UI_PHASE_ACTION || bui->phase == POKE_BATTLE_UI_PHASE_MOVE) {
				sawBalanceMask = true;
				out->sawBalanceMask = true;
				out->balanceModeMask = bui->balanceModeMask;
				if (bui->balanceModeMask != cfg->expectedModeMask) {
					out->modeMaskOk = false;
				}
				if (bui->balanceModeMask != POKE_BALANCE_MASK_CHAMPIONS) {
					out->vanillaMaskOk = false;
				}
			}

			if (bui->phase == POKE_BATTLE_UI_PHASE_ACTION) {
				if (bui->surrenderDialogOpen != 0u) {
					TapKey(core, KEY_MASK(GBA_KEY_B));
					frames += 7u;
					continue;
				}
				if (cfg->verifyTimer && matchIdx == 0u && !timerChecked) {
					out->timerInitialTenths = bui->timerTurnTenths;
					out->timerTotalSeconds = bui->timerTotalSeconds;
					out->timerEnabled = (bui->timerFlags & POKE_BUI_TIMER_FLAG_ENABLED) != 0u;
					StepFrames(core, 75u, 0u);
					frames += 75u;
					out->timerAfterWaitTenths = ext->battleUiPacket.timerTurnTenths;
					out->timerTickedDown = out->timerEnabled
						&& out->timerInitialTenths <= 600u
						&& out->timerTotalSeconds <= 900u
						&& out->timerAfterWaitTenths < out->timerInitialTenths;
					timerChecked = true;
				}
				if (bui->actionCursor != 0u) {
					TapKey(core, KEY_MASK(GBA_KEY_RIGHT));
				} else {
					TapKey(core, KEY_MASK(GBA_KEY_A));
				}
				frames += 7u;
				continue;
			}

			if (bui->phase == POKE_BATTLE_UI_PHASE_MOVE) {
				uint8_t bestMove = ChooseBestPlayerMove(bui);
				if (moveSkipMask != 0u && (moveSkipMask & (1u << bestMove)) != 0u) {
					uint8_t cnt = (bui->moveCount > 0u && bui->moveCount <= 4u) ? bui->moveCount : 4u;
					for (uint8_t k = 0u; k < cnt; ++k) {
						uint8_t cand = (uint8_t) ((bestMove + k) % cnt);
						if ((moveSkipMask & (1u << cand)) == 0u && bui->moves[cand].move != 0u) {
							bestMove = cand;
							break;
						}
					}
				}
				if (bui->moveCursor == bestMove) {
					moveStallCount++;
					/* If a move is blocked by Taunt/Disable/Encore/Choice lock, rotate cleanly. */
					if (moveStallCount >= 3u) {
						moveSkipMask |= (uint8_t) (1u << bestMove);
						moveStallCount = 0u;
					}
				}
				StepMoveCursorToward(core, bui->moveCursor, bestMove);
				frames += 7u;
				continue;
			}

			if (bui->phase == POKE_BATTLE_UI_PHASE_TARGET_SINGLE) {
				if (IsLivingOpponentSlot(bui, bui->primaryTargetSlot) || targetAttempts >= 8u) {
					TapKey(core, KEY_MASK(GBA_KEY_A));
					targetAttempts = 0u;
				} else {
					static const uint32_t kTargetDirs[4] = {
						KEY_MASK(GBA_KEY_RIGHT), KEY_MASK(GBA_KEY_LEFT),
						KEY_MASK(GBA_KEY_UP), KEY_MASK(GBA_KEY_DOWN),
					};
					TapKey(core, kTargetDirs[targetAttempts & 3u]);
					targetAttempts++;
				}
				frames += 7u;
				continue;
			}

			if (bui->phase == POKE_BATTLE_UI_PHASE_TARGET_MULTI
				|| bui->phase == POKE_BATTLE_UI_PHASE_TARGET_ALL_FIELD) {
				TapKey(core, KEY_MASK(GBA_KEY_A));
				frames += 7u;
				continue;
			}

			/* PHASE_LIVE / PHASE_NONE: advance messages promptly. */
			TapKey(core, KEY_MASK(GBA_KEY_A));
			frames += 7u;
			continue;
		}

		if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_COLOSSEUM_V1) {
			const struct PoketopiaColosseumPacket* col = &ext->colosseumPacket;
			if (battleStarted) {
				if (col->screenMode == POKE_COLOSSEUM_MODE_INTERMISSION) {
					out->completed = true;
					out->npcWon = false;
					break;
				}
				if (col->screenMode == POKE_COLOSSEUM_MODE_RESULT) {
					out->completed = true;
					if (col->totalLosses > prevLosses) {
						out->npcWon = true;
					} else if (col->totalWins > prevWins || col->battlesWonInRun > 0u || col->runCleared != 0u) {
						out->npcWon = false;
					} else {
						out->npcWon = (out->playerAliveEnd == 0u);
					}
					break;
				}
			} else if (col->screenMode == POKE_COLOSSEUM_MODE_INTERMISSION) {
				TapKey(core, KEY_MASK(GBA_KEY_A));
				frames += 7u;
				continue;
			}
			StepFrames(core, 4u, 0u);
			frames += 4u;
			continue;
		}

		/* Fade / battle intro / text transition. */
		TapKey(core, KEY_MASK(GBA_KEY_A));
		frames += 7u;
	}

	out->frames = frames;
	if (!sawBalanceMask) {
		out->modeMaskOk = false;
		out->vanillaMaskOk = false;
	}

	/* Snapshot HPTL live telemetry. */
	out->hptlInitCount = ext->aiBattleTelemetry.initCount;
	out->hptlThinkCount = ext->aiBattleTelemetry.thinkCount;
	out->hptlMaxElapsedMs = ext->aiBattleTelemetry.maxElapsedMs;
	out->hptlTimeoutCount = ext->aiBattleTelemetry.timeoutCount;
	out->hptlFallbackCount = ext->aiBattleTelemetry.fallbackCount;
	out->hptlErrorCount = ext->aiBattleTelemetry.errorCount;
	out->hptlSwitchDecisions = ext->aiBattleTelemetry.switchDecisionCount;
	out->hptlTotalDecisions = ext->aiBattleTelemetry.totalDecisionCount;
	out->excessSwitch = (out->hptlSwitchDecisions >= 6u)
		|| (out->hptlTotalDecisions > 0u
			&& out->hptlSwitchDecisions * 2u > out->hptlTotalDecisions
			&& out->hptlSwitchDecisions >= 4u);

	/* Reconcile final surviving side count for accurate KO diff on terminal KOs. */
	if (out->completed) {
		if (out->npcWon) {
			out->playerAliveEnd = 0u;
		} else {
			out->oppAliveEnd = 0u;
		}
	}
	int32_t playerFainted = (int32_t) out->playerTotal - (int32_t) out->playerAliveEnd;
	int32_t oppFainted = (int32_t) out->oppTotal - (int32_t) out->oppAliveEnd;
	out->npcKoDiff = playerFainted - oppFainted;
	out->crashedOrHung = (!out->completed || out->hptlErrorCount > 0u);

	if (cfg->debug) {
		fprintf(stderr, "[match %u] done=%d npcWon=%d turns=%u koDiff=%d pAlive=%u/%u oAlive=%u/%u "
			"thinks=%u maxMs=%u mask=0x%02X frames=%u\n",
			matchIdx, (int) out->completed, (int) out->npcWon, (unsigned) out->turns,
			out->npcKoDiff, (unsigned) out->playerAliveEnd, (unsigned) out->playerTotal,
			(unsigned) out->oppAliveEnd, (unsigned) out->oppTotal,
			(unsigned) out->hptlThinkCount, (unsigned) out->hptlMaxElapsedMs,
			(unsigned) out->balanceModeMask, (unsigned) out->frames);
	}
}

static void PrintUsage(const char* argv0) {
	fprintf(stderr,
		"Usage: %s --rom <pokeemerald.gba> --format <singles|doubles> "
		"[--mode <vanilla|passive|balance|full>] "
		"[--save <path>] [--assets <dir>] [--weights-singles <tsv>] [--weights-doubles <tsv>] "
		"[--matches <N>] [--seed <S>] [--max-frames-per-match <F>] [--verify-timer] [--debug]\n",
		argv0);
}

static bool ParseArgs(int argc, char** argv, struct EvalConfig* cfg) {
	memset(cfg, 0, sizeof(*cfg));
	cfg->assetsDir = "build/poketopia_assets";
	cfg->matches = 4u;
	cfg->seed = 42u;
	cfg->maxFramesPerMatch = EVAL_DEFAULT_MATCH_FRAMES;
	(void) ResolveModeSpec("vanilla", cfg);
	bool hasFormat = false;

	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--rom") == 0 && i + 1 < argc) {
			cfg->romPath = argv[++i];
		} else if (strcmp(argv[i], "--save") == 0 && i + 1 < argc) {
			cfg->savePath = argv[++i];
		} else if (strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
			cfg->assetsDir = argv[++i];
		} else if (strcmp(argv[i], "--weights-singles") == 0 && i + 1 < argc) {
			cfg->weightsSingles = argv[++i];
		} else if (strcmp(argv[i], "--weights-doubles") == 0 && i + 1 < argc) {
			cfg->weightsDoubles = argv[++i];
		} else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
			const char* m = argv[++i];
			if (!ResolveModeSpec(m, cfg)) {
				fprintf(stderr, "rom_eval: invalid --mode '%s' (expected vanilla|passive|balance|full)\n", m);
				return false;
			}
		} else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
			const char* f = argv[++i];
			if (strcmp(f, "singles") == 0) {
				cfg->format = 0u;
				hasFormat = true;
			} else if (strcmp(f, "doubles") == 0) {
				cfg->format = 1u;
				hasFormat = true;
			} else {
				fprintf(stderr, "rom_eval: invalid --format '%s'\n", f);
				return false;
			}
		} else if (strcmp(argv[i], "--matches") == 0 && i + 1 < argc) {
			uint32_t v = 0u;
			if (!ParseUint32Arg(argv[++i], &v) || v < 1u || v > EVAL_MAX_MATCHES) {
				fprintf(stderr, "rom_eval: --matches must be an integer in [1..%u]\n", EVAL_MAX_MATCHES);
				return false;
			}
			cfg->matches = v;
		} else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
			uint32_t v = 0u;
			if (!ParseUint32Arg(argv[++i], &v)) {
				fprintf(stderr, "rom_eval: --seed must be an unsigned 32-bit integer\n");
				return false;
			}
			cfg->seed = v;
		} else if (strcmp(argv[i], "--max-frames-per-match") == 0 && i + 1 < argc) {
			uint32_t v = 0u;
			if (!ParseUint32Arg(argv[++i], &v) || v < 1000u) {
				fprintf(stderr, "rom_eval: --max-frames-per-match must be an integer >= 1000\n");
				return false;
			}
			cfg->maxFramesPerMatch = v;
		} else if (strcmp(argv[i], "--verify-timer") == 0) {
			cfg->verifyTimer = true;
		} else if (strcmp(argv[i], "--debug") == 0) {
			cfg->debug = true;
		} else {
			fprintf(stderr, "rom_eval: unknown or incomplete arg '%s'\n", argv[i]);
			return false;
		}
	}

	if (!cfg->romPath || !hasFormat) {
		PrintUsage(argv[0]);
		return false;
	}
	return true;
}

int main(int argc, char** argv) {
	struct EvalConfig cfg;
	if (!ParseArgs(argc, argv, &cfg)) {
		return 2;
	}

	uint64_t wallStart = NowMs();
	mLogSetDefaultLogger(&sNullLogger);
	if (cfg.assetsDir && cfg.assetsDir[0] != '\0') {
		setenv("POKETOPIA_ASSETS_DIR", cfg.assetsDir, 1);
	}

	struct mCore* core = mCoreFind(cfg.romPath);
	if (!core) {
		fprintf(stderr, "rom_eval: mCoreFind failed for '%s'\n", cfg.romPath);
		return 1;
	}
	if (!core->init(core)) {
		fprintf(stderr, "rom_eval: core->init failed\n");
		core->deinit(core);
		return 1;
	}
	mCoreInitConfig(core, NULL);
	mCoreConfigSetDefaultValue(&core->config, "idleOptimization", "remove");
	/* Pin RTC deterministically from --seed so Baseline vs Candidate runs share identical GBA RNG seeds. */
	core->rtc.override = RTC_FIXED;
	core->rtc.value = 1735516800000LL + (int64_t) cfg.seed * 60000LL;

	/* Headless evaluation skips 1440x960 software compositing for maximum throughput. */
	core->setVideoBuffer(core, NULL, 0u);

	struct GBA* gba = (struct GBA*) core->board;
	if (core->platform(core) != mPLATFORM_GBA || !gba) {
		fprintf(stderr, "rom_eval: ROM is not a GBA core\n");
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		return 1;
	}
	gba->hardCrash = false;

	if (!mCoreLoadFile(core, cfg.romPath)) {
		fprintf(stderr, "rom_eval: mCoreLoadFile failed for '%s'\n", cfg.romPath);
		mCoreConfigDeinit(&core->config);
		core->deinit(core);
		return 1;
	}

	char tmpSavPath[256];
	tmpSavPath[0] = '\0';
	if (cfg.savePath && cfg.savePath[0] != '\0') {
		if (!CopySaveToTemp(cfg.savePath, tmpSavPath)) {
			mCoreConfigDeinit(&core->config);
			core->deinit(core);
			return 1;
		}
		if (!mCoreLoadSaveFile(core, tmpSavPath, true)) {
			fprintf(stderr, "rom_eval: mCoreLoadSaveFile failed for '%s'\n", tmpSavPath);
			unlink(tmpSavPath);
			mCoreConfigDeinit(&core->config);
			core->deinit(core);
			return 1;
		}
	}

	core->reset(core);
	core->rtc.override = RTC_FIXED;
	core->rtc.value = 1735516800000LL + (int64_t) cfg.seed * 60000LL;

	struct GBAPoketopiaExt* ext = &gba->poketopia;
	GBAPoketopiaExtSetHeadlessSyncMode(ext, true);

	if ((cfg.weightsSingles && cfg.weightsSingles[0] != '\0')
		|| (cfg.weightsDoubles && cfg.weightsDoubles[0] != '\0')) {
		const char* ws = (cfg.weightsSingles && cfg.weightsSingles[0] != '\0') ? cfg.weightsSingles : NULL;
		const char* wd = (cfg.weightsDoubles && cfg.weightsDoubles[0] != '\0') ? cfg.weightsDoubles : NULL;
		if (!GBAPoketopiaExtReloadBattleWeightsProfile(ext, cfg.profileId, ws, wd)) {
			fprintf(stderr,
				"rom_eval: GBAPoketopiaExtReloadBattleWeightsProfile failed (mode='%s', profile=%u, singles='%s', doubles='%s')\n",
				cfg.modeName, (unsigned) cfg.profileId, ws ? ws : "", wd ? wd : "");
			if (tmpSavPath[0] != '\0') {
				unlink(tmpSavPath);
			}
			mCoreConfigDeinit(&core->config);
			core->deinit(core);
			return 1;
		}
	}

	int rc = 1;
	struct VFile* stateVf = NULL;
	struct MatchResult* results = calloc(cfg.matches, sizeof(*results));
	if (!results) {
		fprintf(stderr, "rom_eval: out of memory allocating match results\n");
		goto cleanup;
	}

	if (!BootToHome(core, ext, cfg.debug)) {
		goto cleanup;
	}
	if (!EnforceModeOptions(core, ext, &cfg)) {
		goto cleanup;
	}
	if (!EnterColosseumLobby(core, ext, cfg.debug)) {
		goto cleanup;
	}

	stateVf = VFileMemChunk(NULL, 0);
	if (!stateVf || !mCoreSaveStateNamed(core, stateVf, SAVESTATE_ALL)) {
		fprintf(stderr, "rom_eval: failed capturing HPT7 Lobby savestate\n");
		goto cleanup;
	}
	struct LobbyExtSnapshot lobbySnap;
	memset(&lobbySnap, 0, sizeof(lobbySnap));
	lobbySnap.probed = ext->probed;
	lobbySnap.overlayActive = ext->overlayActive;
	lobbySnap.activeScreen = ext->activeScreen;
	lobbySnap.lastCmd = ext->lastCmd;
	lobbySnap.activeBalanceModeMask = ext->activeBalanceModeMask;
	lobbySnap.colosseumPacket = ext->colosseumPacket;

	uint32_t completedMatches = 0u;
	uint32_t npcWins = 0u;
	uint32_t excessSwitchMatches = 0u;
	uint32_t crashesOrHangs = 0u;
	uint32_t totalHptlThinks = 0u;
	uint32_t totalHptlTimeouts = 0u;
	uint32_t totalHptlErrors = 0u;
	uint32_t totalHptlFallbacks = 0u;
	uint16_t maxHptlElapsedMs = 0u;
	int64_t sumKoDiff = 0;
	uint64_t sumTurns = 0u;
	bool modeMaskOk = true;
	bool vanillaMaskOk = true;
	bool sawAnyMask = false;
	bool recordedMismatchMask = false;
	uint8_t observedModeMask = 0u;
	bool timerVerified = false;

	for (uint32_t m = 0u; m < cfg.matches; ++m) {
		RunSingleMatch(core, ext, stateVf, &lobbySnap, &cfg, m, &results[m]);
		if (results[m].completed) {
			completedMatches++;
			if (results[m].npcWon) {
				npcWins++;
			}
			sumKoDiff += results[m].npcKoDiff;
			sumTurns += results[m].turns;
		}
		if (results[m].excessSwitch) {
			excessSwitchMatches++;
		}
		if (results[m].crashedOrHung) {
			crashesOrHangs++;
		}
		if (results[m].sawBalanceMask) {
			if (!sawAnyMask) {
				sawAnyMask = true;
				observedModeMask = results[m].balanceModeMask;
			}
			if (!results[m].modeMaskOk && !recordedMismatchMask) {
				observedModeMask = results[m].balanceModeMask;
				recordedMismatchMask = true;
			}
		}
		if (!results[m].modeMaskOk) {
			modeMaskOk = false;
		}
		if (!results[m].vanillaMaskOk) {
			vanillaMaskOk = false;
		}
		if (m == 0u && results[m].timerTickedDown) {
			timerVerified = true;
		}
		totalHptlThinks += results[m].hptlThinkCount;
		totalHptlTimeouts += results[m].hptlTimeoutCount;
		totalHptlErrors += results[m].hptlErrorCount;
		totalHptlFallbacks += results[m].hptlFallbackCount;
		if (results[m].hptlMaxElapsedMs > maxHptlElapsedMs) {
			maxHptlElapsedMs = results[m].hptlMaxElapsedMs;
		}
	}
	if (!sawAnyMask) {
		modeMaskOk = false;
		vanillaMaskOk = false;
	}

	uint64_t elapsedWallMs = NowMs() - wallStart;
	double denom = (completedMatches > 0u) ? (double) completedMatches : 1.0;
	double matchDenom = (double) cfg.matches;

	printf("{\"format\":\"%s\",\"mode\":\"%s\",\"expectedModeMask\":%u,\"observedModeMask\":%u,"
		"\"matchCount\":%u,\"completedMatches\":%u,"
		"\"npcWins\":%u,\"npcWinRate\":%.6f,\"avgNpcKoDiff\":%.6f,"
		"\"avgTurns\":%.6f,\"excessSwitchRate\":%.6f,"
		"\"maxHptlElapsedMs\":%u,\"totalHptlThinks\":%u,"
		"\"totalHptlTimeouts\":%u,\"totalHptlErrors\":%u,\"totalHptlFallbacks\":%u,"
		"\"crashesOrHangs\":%u,\"modeMaskOk\":%s,\"vanillaMaskOk\":%s,\"timerVerified\":%s,"
		"\"elapsedWallMs\":%llu,\"matches\":[",
		(cfg.format == 0u) ? "singles" : "doubles",
		cfg.modeName,
		(unsigned) cfg.expectedModeMask,
		(unsigned) observedModeMask,
		(unsigned) cfg.matches,
		(unsigned) completedMatches,
		(unsigned) npcWins,
		(double) npcWins / denom,
		(double) sumKoDiff / denom,
		(double) sumTurns / denom,
		(double) excessSwitchMatches / matchDenom,
		(unsigned) maxHptlElapsedMs,
		(unsigned) totalHptlThinks,
		(unsigned) totalHptlTimeouts,
		(unsigned) totalHptlErrors,
		(unsigned) totalHptlFallbacks,
		(unsigned) crashesOrHangs,
		modeMaskOk ? "true" : "false",
		vanillaMaskOk ? "true" : "false",
		timerVerified ? "true" : "false",
		(unsigned long long) elapsedWallMs);

	for (uint32_t m = 0u; m < cfg.matches; ++m) {
		const struct MatchResult* r = &results[m];
		printf("%s{\"index\":%u,\"jitterFrames\":%u,\"cup\":%u,\"rentalRot\":%u,"
			"\"completed\":%s,\"npcWon\":%s,\"crashedOrHung\":%s,"
			"\"turns\":%u,\"playerTotal\":%u,\"oppTotal\":%u,"
			"\"playerAliveEnd\":%u,\"oppAliveEnd\":%u,\"npcKoDiff\":%d,"
			"\"balanceModeMask\":%u,\"modeMaskOk\":%s,\"vanillaMaskOk\":%s,"
			"\"hptlInitCount\":%u,\"hptlThinkCount\":%u,\"hptlMaxElapsedMs\":%u,"
			"\"hptlTimeoutCount\":%u,\"hptlFallbackCount\":%u,\"hptlErrorCount\":%u,"
			"\"hptlSwitchDecisions\":%u,\"hptlTotalDecisions\":%u,\"excessSwitch\":%s,"
			"\"timerEnabled\":%s,\"timerTickedDown\":%s,\"timerInitialTenths\":%u,"
			"\"timerAfterWaitTenths\":%u,\"timerTotalSeconds\":%u,\"frames\":%u}",
			(m == 0u) ? "" : ",",
			(unsigned) r->index,
			(unsigned) r->jitterFrames,
			(unsigned) r->cup,
			(unsigned) r->rentalRot,
			r->completed ? "true" : "false",
			r->npcWon ? "true" : "false",
			r->crashedOrHung ? "true" : "false",
			(unsigned) r->turns,
			(unsigned) r->playerTotal,
			(unsigned) r->oppTotal,
			(unsigned) r->playerAliveEnd,
			(unsigned) r->oppAliveEnd,
			r->npcKoDiff,
			(unsigned) r->balanceModeMask,
			r->modeMaskOk ? "true" : "false",
			r->vanillaMaskOk ? "true" : "false",
			(unsigned) r->hptlInitCount,
			(unsigned) r->hptlThinkCount,
			(unsigned) r->hptlMaxElapsedMs,
			(unsigned) r->hptlTimeoutCount,
			(unsigned) r->hptlFallbackCount,
			(unsigned) r->hptlErrorCount,
			(unsigned) r->hptlSwitchDecisions,
			(unsigned) r->hptlTotalDecisions,
			r->excessSwitch ? "true" : "false",
			r->timerEnabled ? "true" : "false",
			r->timerTickedDown ? "true" : "false",
			(unsigned) r->timerInitialTenths,
			(unsigned) r->timerAfterWaitTenths,
			(unsigned) r->timerTotalSeconds,
			(unsigned) r->frames);
	}
	printf("]}\n");
	fflush(stdout);
	rc = 0;

cleanup:
	if (stateVf) {
		stateVf->close(stateVf);
	}
	free(results);
	if (tmpSavPath[0] != '\0') {
		unlink(tmpSavPath);
	}
	mCoreConfigDeinit(&core->config);
	core->deinit(core);
	return rc;
}
