/* Copyright (c) 2026 Poketopia Lab
 *
 * Poketopia 720x480 HD UI & Virtual Input extension for mGBA (GBA core).
 * ABI matches emerald-poketopia include/custom/mgba_ext.h (HPT1 v1).
 */
#ifndef GBA_POKETOPIA_EXT_H
#define GBA_POKETOPIA_EXT_H

#include <mgba-util/common.h>
#include <mgba-util/image.h>
#include <mgba/internal/gba/poketopia_ai_select.h>

CXX_GUARD_START

struct GBA;
struct PoketopiaAssetStore;
struct PoketopiaAiDatabase;
struct PoketopiaAiBattleDatabase;
struct PoketopiaAiBattleSession;
struct PoketopiaAiBattleWorker;

/* Unused GBA I/O register offsets (0x04FFF800..0x04FFF80F), right after mGBA debug regs. */
#define POKE_EXT_REG_BASE            0xFFF800u
#define POKE_EXT_REG_CTRL            0xFFF800u
#define POKE_EXT_REG_SEQ             0xFFF802u
#define POKE_EXT_REG_PTR_LO          0xFFF804u
#define POKE_EXT_REG_PTR_HI          0xFFF806u
#define POKE_EXT_REG_VKEYS           0xFFF808u
#define POKE_EXT_REG_MODE            0xFFF80Au
#define POKE_EXT_REG_DIAG0           0xFFF80Cu
#define POKE_EXT_REG_DIAG1           0xFFF80Eu
#define POKE_EXT_REG_CAPS            POKE_EXT_REG_DIAG1 /* Read-only capability bits sharing 0xFFF80E */
#define POKE_EXT_REG_END             0xFFF80Fu
#define POKE_EXT_CAP_HEADLESS_SYNC   (1u << 0)

#define POKE_EXT_PROBE_MAGIC         0x5054u     /* 'P','T' written by ROM */
#define POKE_EXT_ACK_MAGIC           0x4844u     /* 'H','D' echoed by modified mGBA */
#define POKE_EXT_PKT_MAGIC           0x31545048u /* "HPT1" */
#define POKE_EXT_EDITOR_PKT_MAGIC    0x32545048u /* "HPT2" */
#define POKE_EXT_STATUS_PKT_MAGIC    0x33545048u /* "HPT3" */
#define POKE_EXT_MOVE_PKT_MAGIC      0x34545048u /* "HPT4" */
#define POKE_EXT_BATTLE_HUD_MAGIC    0x35545048u /* "HPT5" */
#define POKE_EXT_BATTLE_LIVE_MAGIC   0x36545048u /* "HPT6" */
#define POKE_EXT_COLOSSEUM_MAGIC     0x37545048u /* "HPT7" */
#define POKE_EXT_BATTLE_UI_MAGIC     0x38545048u /* "HPT8" */
#define POKE_EXT_PARTY_UI_MAGIC      0x39545048u /* "HPT9" */
#define POKE_EXT_SCOUT_MAGIC         0x41545048u /* "HPTA" */
#define POKE_EXT_AI_SELECT_MAGIC     0x42545048u /* "HPTB" */
#define POKE_EXT_HOME_MAGIC          0x43545048u /* "HPTC" */
#define POKE_EXT_BOX_UI_MAGIC        0x44545048u /* "HPTD" */
#define POKE_EXT_QUEST_UI_MAGIC      0x45545048u /* "HPTE" */
#define POKE_EXT_QUEST_TOAST_MAGIC   0x46545048u /* "HPTF" */
#define POKE_EXT_BATTLE_MSG_MAGIC    0x47545048u /* "HPTG" */
#define POKE_EXT_OPTION_MAGIC        0x48545048u /* "HPTH" */
#define POKE_EXT_SUMMARY_MAGIC       0x49545048u /* "HPTI" */
#define POKE_EXT_PARTY_PICKER_MAGIC  0x4A545048u /* "HPTJ" */
#define POKE_EXT_POKEDEX_MAGIC       0x4B545048u /* "HPTK" */
#define POKE_EXT_AI_BATTLE_MAGIC     0x4C545048u /* "HPTL" */
#define POKE_EXT_ITEM_UI_MAGIC       0x4D545048u /* "HPTM" */
#define POKE_EXT_ABI_VERSION         1u

#define POKE_EXT_CMD_HIDE             0x0000u
#define POKE_EXT_CMD_TEAM_PREVIEW_V4  0x0001u
#define POKE_EXT_CMD_TEAM_EDITOR_V1   0x0002u
#define POKE_EXT_CMD_STATUS_EDITOR_V1 0x0003u
#define POKE_EXT_CMD_MOVE_EDITOR_V1   0x0004u
#define POKE_EXT_CMD_BATTLE_HUD_V1    0x0005u
#define POKE_EXT_CMD_BATTLE_LIVE_V1   0x0006u
#define POKE_EXT_CMD_COLOSSEUM_V1     0x0007u
#define POKE_EXT_CMD_BATTLE_UI_V1     0x0008u
#define POKE_EXT_CMD_PARTY_UI_V1      0x0009u
#define POKE_EXT_CMD_SCOUT_V1         0x000Au
#define POKE_EXT_CMD_AI_SELECT_V1     0x000Bu
#define POKE_EXT_CMD_HOME_V1          0x000Cu
#define POKE_EXT_CMD_BOX_UI_V1        0x000Du
#define POKE_EXT_CMD_QUEST_UI_V1      0x000Eu
#define POKE_EXT_CMD_QUEST_TOAST_V1   0x000Fu
#define POKE_EXT_CMD_BATTLE_MSG_V1    0x0010u
#define POKE_EXT_CMD_OPTION_MENU_V1   0x0011u
#define POKE_EXT_CMD_SUMMARY_UI_V1    0x0012u
#define POKE_EXT_CMD_PARTY_PICKER_V1  0x0013u
#define POKE_EXT_CMD_DIAG_EVENT_V1    0x0014u
#define POKE_EXT_CMD_POKEDEX_V1       0x0015u
#define POKE_EXT_CMD_AI_BATTLE_V1     0x0016u
#define POKE_EXT_CMD_ITEM_UI_V1       0x0017u

/* Diagnostic event IDs mirrored from emerald-poketopia enum CustomMgbaDiagEvent. */
#define POKE_DIAG_EVENT_NONE                       0u
#define POKE_DIAG_EVENT_PREVIEW_START_REJECTED     1u
#define POKE_DIAG_EVENT_PREVIEW_CONFIRMED          2u
#define POKE_DIAG_EVENT_COLOSSEUM_START_REJECTED   3u
#define POKE_DIAG_EVENT_COLOSSEUM_RUN_START        4u
#define POKE_DIAG_EVENT_COLOSSEUM_BATTLE_RESULT    5u
#define POKE_DIAG_EVENT_PARTY_PICKER_REJECTED      6u
#define POKE_DIAG_EVENT_COLOSSEUM_PREVIEW_INIT_FAIL 7u
#define POKE_DIAG_EVENT_SAVE_STATE                 8u
#define POKE_DIAG_EVENT_BATTLE_CONFUSION_ROLL      9u
#define POKE_DIAG_EVENT_BATTLE_CONFUSION_SET       10u
#define POKE_DIAG_EVENT_BATTLE_PARALYSIS_ROLL      11u
#define POKE_DIAG_EVENT_BATTLE_FREEZE_ROLL         12u
#define POKE_DIAG_EVENT_BATTLE_SLEEP_SET           13u
#define POKE_DIAG_EVENT_BATTLE_START_RULES         14u

/* Detail payloads for POKE_DIAG_EVENT_SAVE_STATE (top-right Report icon indicator). */
#define POKE_SAVE_IND_MANUAL_WRITING 0u
#define POKE_SAVE_IND_MANUAL_DONE    1u
#define POKE_SAVE_IND_MANUAL_ERROR   2u
#define POKE_SAVE_IND_AUTO_WRITING   3u
#define POKE_SAVE_IND_AUTO_DONE      4u
#define POKE_SAVE_IND_AUTO_ERROR     5u

#define POKE_AI_SELECT_STATUS_PENDING     0u
#define POKE_AI_SELECT_STATUS_OK          1u
#define POKE_AI_SELECT_STATUS_ERR_INVALID 2u
#define POKE_AI_SELECT_STATUS_ERR_NO_DB   3u
#define POKE_EXT_AI_EXT_FLAG_GIMMICK_PLAN (1u << 0)

/* Balance mode mask bits mirrored from emerald-poketopia CustomBalance_GetActiveModeMask(). */
#define POKE_BALANCE_MASK_STATS_TYPES  (1u << 0)
#define POKE_BALANCE_MASK_ABILITIES    (1u << 1)
#define POKE_BALANCE_MASK_ITEMS        (1u << 2)
#define POKE_BALANCE_MASK_MOVES        (1u << 3)
#define POKE_BALANCE_MASK_BONUS_MOVES  (1u << 4)
#define POKE_BALANCE_MASK_PASSIVE      (1u << 5)
#define POKE_BALANCE_MASK_CHAMPIONS    (1u << 6)
#define POKE_BALANCE_MASK_BALANCE_ALL  0x0Fu
#define POKE_BALANCE_MASK_VISIBLE_PILLS \
	(POKE_BALANCE_MASK_BALANCE_ALL | POKE_BALANCE_MASK_BONUS_MOVES | POKE_BALANCE_MASK_PASSIVE)

#define POKE_EDITOR_BOX_SLOTS        30u
#define POKE_EDITOR_ITEM_VISIBLE     10u
#define POKE_MOVE_VISIBLE            10u
#define POKE_COLOSSEUM_CUP_COUNT       5u
#define POKE_COLOSSEUM_EXTRA_CUP_COUNT 4u
#define POKE_COLOSSEUM_TOTAL_CUP_COUNT (POKE_COLOSSEUM_CUP_COUNT + POKE_COLOSSEUM_EXTRA_CUP_COUNT)
#define POKE_COLOSSEUM_SHOP_COUNT      4u
#define POKE_COLOSSEUM_SHOP_VISIBLE    9u
#define POKE_ITEM_UI_VISIBLE_ROWS      9u
#define POKE_SCOUT_CANDIDATE_COUNT   9u
#define POKE_SCOUT_DIRECT_VISIBLE    8u

/* Virtual button bitmask exposed at 0x04FFF808 (mapped via mCore keys bits 16..31). */
#define POKE_EXT_VKEY_X              (1u << 0)
#define POKE_EXT_VKEY_Y              (1u << 1)
#define POKE_EXT_VKEY_ZL             (1u << 2)
#define POKE_EXT_VKEY_ZR             (1u << 3)
#define POKE_EXT_VKEY_SURRENDER      (1u << 4)
#define POKE_EXT_VKEY_POKEDEX        (1u << 5)
#define POKE_EXT_VKEYS_CORE_SHIFT    16u

/* Fixed 3:2 output canvas (exact 3x integer multiple of GBA 240x160). */
#define POKE_EXT_WIDTH               720u
#define POKE_EXT_HEIGHT              480u
#define POKE_EXT_UI_SCALE            2u
#define POKE_EXT_OUT_WIDTH           (POKE_EXT_WIDTH * POKE_EXT_UI_SCALE)
#define POKE_EXT_OUT_HEIGHT          (POKE_EXT_HEIGHT * POKE_EXT_UI_SCALE)

enum PoketopiaTypeDisplayPolicy {
	POKE_TYPE_DISPLAY_PUBLIC = 0,
	POKE_TYPE_DISPLAY_BASE_ONLY = 1,
	POKE_TYPE_DISPLAY_HIDDEN = 2,
};

enum PoketopiaDetailTab {
	POKE_DETAIL_TAB_MOVES = 0,
	POKE_DETAIL_TAB_STATS = 1,
};

struct PoketopiaPreviewMon {
	uint16_t species;
	uint16_t item;
	uint16_t ability;
	uint16_t moves[4];
	uint8_t level;
	uint8_t teraType;
	uint8_t type1;
	uint8_t type2;
	uint8_t typeDisplayPolicy; /* bits 0-1: policy; bits 2-4 / 5-7: nature up / down stat (UI order, 0 = neutral) */
	uint8_t selectionOrder;
	uint16_t stats[6];
};

/* Accessors for PoketopiaPreviewMon.typeDisplayPolicy & selectionOrder (mirrors ROM CUSTOM_MGBA_PREVIEW_*). */
#define POKE_PREVIEW_POLICY(packed)      ((uint8_t) ((packed) & 0x03u))
#define POKE_PREVIEW_NATURE_UP(packed)   ((uint8_t) (((packed) >> 2) & 0x07u))
#define POKE_PREVIEW_NATURE_DOWN(packed) ((uint8_t) (((packed) >> 5) & 0x07u))
#define POKE_PREVIEW_ORDER(packed)       ((uint8_t) ((packed) & 0x0Fu))
#define POKE_PREVIEW_PASSIVE_FLAG        0x80u

/* Common passive unlock display flags packed in HPT3 / HPT9 / HPTI packets. */
#define POKE_PASSIVE_FLAG_UNLOCKED       (1u << 0)
#define POKE_PASSIVE_FLAG_ALL_UNLOCKED   (1u << 1)
#define POKE_PASSIVE_FLAG_HAS_EXP_META   (1u << 2)

/* Battle-screen passive eligibility flags packed in HPT5 / HPT8 (bits 0..3 = battler 0..3). */
#define POKE_PASSIVE_ELIG_VALID          0x80u

/* Player battle timer snapshot flags mirrored from ROM CUSTOM_BTIMER_HUD_* (HPT8 0x17C / HPT9 0x16E). */
#define POKE_BUI_TIMER_FLAG_ENABLED       (1u << 0)
#define POKE_BUI_TIMER_FLAG_ACTIVE        (1u << 1)
#define POKE_BUI_TIMER_FLAG_TURN_WARN     (1u << 2)
#define POKE_BUI_TIMER_FLAG_TOTAL_WARN    (1u << 3)
#define POKE_BUI_TIMER_FLAG_EXPIRED_TURN  (1u << 4)
#define POKE_BUI_TIMER_FLAG_EXPIRED_TOTAL (1u << 5)

/* HPT7 setup passive preview byte (offset 0x037). */
#define POKE_COLOSSEUM_PAS_ENABLED       (1u << 0)
#define POKE_COLOSSEUM_PAS_EXP_ELIGIBLE  (1u << 1)
#define POKE_COLOSSEUM_PAS_OPP_ACTIVE    (1u << 2)
#define POKE_COLOSSEUM_PAS_ALL_UNLOCKED  (1u << 3)
#define POKE_COLOSSEUM_PAS_TIER_SHIFT    4u
#define POKE_COLOSSEUM_PAS_TIER_MASK     0x70u
#define POKE_COLOSSEUM_PAS_TIER_NONE     0u
#define POKE_COLOSSEUM_PAS_TIER_LEADER1  1u
#define POKE_COLOSSEUM_PAS_TIER_LV1      2u
#define POKE_COLOSSEUM_PAS_TIER_LV2      3u
#define POKE_COLOSSEUM_PAS_TIER_LV3      4u
#define POKE_COLOSSEUM_PAS_TIER_ALL      5u

/* Special HPTF toast category indicating a newly unlocked species passive ability. */
#define POKE_TOAST_CAT_PASSIVE_UNLOCK    0xFEu

/* HPT1 preview metadata flags mirrored from ROM CUSTOM_MGBA_PREVIEW_*. */
#define POKE_PREVIEW_GIMMICK_EXPLICIT      0x80u
#define POKE_PREVIEW_TIMER_ENABLED         (1u << 0)
#define POKE_PREVIEW_TIMER_PAUSED          (1u << 1)
#define POKE_PREVIEW_TIMER_WARN            (1u << 2)
#define POKE_PREVIEW_TIMER_PAUSE_ALLOWED   (1u << 3)

/* HPT1 preview round context flags mirrored from ROM CUSTOM_MGBA_PREVIEW_ROUND_*. */
#define POKE_PREVIEW_ROUND_ACTIVE          (1u << 0)
#define POKE_PREVIEW_ROUND_LEADER          (1u << 1)
#define POKE_PREVIEW_ROUND_RETRY           (1u << 2)
#define POKE_PREVIEW_ROUND_SPECIAL         (1u << 3)
#define POKE_PREVIEW_ROUND_OPEN_SHEET      (1u << 4)
#define POKE_PREVIEW_ROUND_BO3             (1u << 5)

#define POKE_PREVIEW_BO3_PWINS(r)          ((uint8_t) ((r) & 0x03u))
#define POKE_PREVIEW_BO3_OWINS(r)          ((uint8_t) (((r) >> 2) & 0x03u))
#define POKE_PREVIEW_BO3_GAME(r)           ((uint8_t) (((r) >> 4) & 0x03u))
#define POKE_PREVIEW_SHEET_MODE(r)         ((uint8_t) (((r) >> 6) & 0x03u))

struct PoketopiaExtPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;
	uint8_t focusSide;
	uint8_t focusSlot;
	uint8_t detailTab;
	uint8_t pickCount;
	uint8_t titleUtf8[56];
	uint8_t allowedGimmickMask;
	uint8_t previewTimerFlags;
	uint16_t previewTimerTenths;
	uint8_t roundFlags;
	uint8_t roundNumber;
	uint8_t roundTotal;
	uint8_t roundReserved;
	struct PoketopiaPreviewMon playerParty[6];
	struct PoketopiaPreviewMon opponentParty[6];
};

static_assert(sizeof(struct PoketopiaPreviewMon) == 32, "PoketopiaPreviewMon ABI size must be 32 B");
static_assert(sizeof(struct PoketopiaExtPacket) == 464, "PoketopiaExtPacket ABI size must be 464 B");

enum PoketopiaEditorPane {
	POKE_EDITOR_PANE_TEAM = 0,
	POKE_EDITOR_PANE_BOX = 1,
	POKE_EDITOR_PANE_ITEM_PICKER = 2,
};

enum PoketopiaItemCategory {
	POKE_ITEM_CAT_ALL = 0,
	POKE_ITEM_CAT_BATTLE = 1,
	POKE_ITEM_CAT_BERRIES = 2,
	POKE_ITEM_CAT_COUNT = 3,
};

struct PoketopiaEditorTeamSlot {
	uint16_t species;
	uint16_t effectiveItem;
	uint16_t overrideItem;
	uint8_t level;
	uint8_t boxId;
	uint8_t boxPos;
	uint8_t teraType;
	uint8_t type1;
	uint8_t type2;
};

struct PoketopiaEditorBoxCell {
	uint16_t species;
	uint16_t heldItem;
	uint8_t teamMask;
	uint8_t flags; /* bit 0 = isEgg, bit 1 = in activeTeam */
	uint16_t reserved; /* explicit 8-byte stride matching ARM7TDMI struct alignment */
};

struct PoketopiaTeamEditorPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;
	uint8_t activeTeam;
	uint8_t pane;
	uint8_t teamCursor;
	uint8_t boxId;
	uint8_t boxCursor;
	uint8_t swapSourceSlot;
	uint8_t ruleCode;
	uint8_t ruleSlotA;
	uint8_t ruleSlotB;
	uint8_t boxOccupiedCount;
	uint8_t teamCounts[6];
	uint16_t itemTotalCount;
	uint16_t itemCursor;
	uint16_t itemScrollOffset;
	uint8_t itemVisibleCount;
	uint8_t boxCount;
	uint16_t visibleItems[POKE_EDITOR_ITEM_VISIBLE];
	uint8_t boxNameUtf8[15];
	uint8_t itemCategory;
	uint8_t statusUtf8[48];
	struct PoketopiaEditorTeamSlot teamSlots[6];
	struct PoketopiaEditorBoxCell boxCells[POKE_EDITOR_BOX_SLOTS];
	struct PoketopiaPreviewMon focusedMon;
};

static_assert(sizeof(struct PoketopiaEditorTeamSlot) == 12, "PoketopiaEditorTeamSlot ABI size must be 12 B");
static_assert(sizeof(struct PoketopiaEditorBoxCell) == 8, "PoketopiaEditorBoxCell ABI size must be 8 B");
static_assert(sizeof(struct PoketopiaTeamEditorPacket) == 464, "PoketopiaTeamEditorPacket ABI size must be 464 B");

enum PoketopiaStatusTab {
	POKE_STATUS_TAB_EV = 0,
	POKE_STATUS_TAB_IV_LV = 1,
	POKE_STATUS_TAB_TRAITS = 2,
	POKE_STATUS_TAB_GIMMICK = 3,
	POKE_STATUS_TAB_COUNT = 4,
};

enum PoketopiaStatusSourceKind {
	POKE_STATUS_SOURCE_PARTY = 0,
	POKE_STATUS_SOURCE_BOX = 1,
};

#define POKE_EDITOR_DIRTY_STATE (1u << 0)
#define POKE_EDITOR_DIRTY_MOVE  (1u << 1)
#define POKE_EDITOR_FREE_STATE  (1u << 2)
#define POKE_EDITOR_FREE_MOVE   (1u << 3)

/*
 * 464-byte HPT3 v1 Status Editor packet mirrored symmetrically with
 * emerald-poketopia include/custom/mgba_ext.h.
 * Stat array order: [0] HP, [1] Atk, [2] Def, [3] SpA, [4] SpD, [5] Spe.
 */
struct PoketopiaStatusEditorPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint16_t species;
	uint16_t heldItem;
	uint16_t ability;
	uint16_t speciesAbilities[3];

	uint16_t stats[6];
	uint16_t evTotal;
	uint16_t evMaxPerStat;
	uint16_t evMaxTotal;
	uint16_t moves[4];

	uint8_t baseStats[6];
	uint8_t evs[6];
	uint8_t ivs[6];

	uint8_t abilitySlot;
	uint8_t nature;
	uint8_t originalNature;
	uint8_t ball;
	uint8_t gender;
	uint8_t genderLocked;
	uint8_t level;
	uint8_t maxEditableLevel;
	uint8_t teraType;
	uint8_t teraLocked;
	uint8_t dynamaxLevel;
	uint8_t gmaxFactor;
	uint8_t friendship;
	uint8_t isShiny;
	uint8_t type1;
	uint8_t type2;

	uint8_t evMode;
	uint8_t ivFixed;
	uint8_t levelFixed;
	uint8_t activeTab;
	uint8_t cursorRow;
	uint8_t presetIndex;
	uint8_t sourceKind;
	uint8_t sourceSlot;
	uint8_t sourceBoxId;
	uint8_t targetOrdinal;
	uint8_t targetTotal;
	uint8_t statusCode;

	uint8_t statusUtf8[48];
	uint8_t itemPickerActive;
	uint8_t itemCategory;
	uint8_t itemVisibleCount;
	uint8_t itemReserved;
	uint16_t itemTotalCount;
	uint16_t itemCursor;
	uint16_t itemScrollOffset;
	uint16_t visibleItems[POKE_EDITOR_ITEM_VISIBLE];
	uint16_t itemReserved2;
	uint16_t pendingBpCost;
	uint16_t playerBp;
	uint16_t rawBpCost;
	uint8_t draftDirty;
	uint8_t billingDialog;
	uint8_t billingCursor;
	uint8_t editFreeFlag;
	uint8_t statePendingBp;
	uint8_t movePendingBp;
	uint8_t dirtyScopeMask;
	uint8_t billingReserved[3];
	uint8_t balanceModeMask; /* 0x0C0: CustomBalance_GetActiveModeMask() (bits 0..5) */
	uint8_t passiveFlags;    /* 0x0C1: POKE_PASSIVE_FLAG_* */
	uint16_t passiveAbility; /* 0x0C2: Effective species passive (0 when OFF/duplicate) */
	uint8_t passiveExp;      /* 0x0C4: Current 6-bit passive unlock EXP [0..63] */
	uint8_t passiveExpReq;   /* 0x0C5: Required passive unlock EXP [4..60] */
	uint8_t reserved[266];   /* 0x0C6: Explicit zero-filled padding to exact 464 B */
};

static_assert(sizeof(struct PoketopiaStatusEditorPacket) == 464, "PoketopiaStatusEditorPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaStatusEditorPacket, balanceModeMask) == 0x0C0, "HPT3 balanceModeMask offset must match ROM (0x0C0)");
static_assert(offsetof(struct PoketopiaStatusEditorPacket, passiveAbility) == 0x0C2, "HPT3 passiveAbility offset must match ROM (0x0C2)");
static_assert(offsetof(struct PoketopiaStatusEditorPacket, passiveExp) == 0x0C4, "HPT3 passiveExp offset must match ROM (0x0C4)");

enum PoketopiaMovePane {
	POKE_MOVE_PANE_SLOTS = 0,
	POKE_MOVE_PANE_CANDIDATES = 1,
};

enum PoketopiaMoveFilter {
	POKE_MOVE_FILTER_ALL = 0,
	POKE_MOVE_FILTER_LEVEL = 1,
	POKE_MOVE_FILTER_TM_TUTOR = 2,
	POKE_MOVE_FILTER_EGG = 3,
	POKE_MOVE_FILTER_COUNT = 4,
};

enum PoketopiaMoveSort {
	POKE_MOVE_SORT_DEFAULT = 0,
	POKE_MOVE_SORT_POWER = 1,
	POKE_MOVE_SORT_TYPE = 2,
	POKE_MOVE_SORT_CATEGORY = 3,
	POKE_MOVE_SORT_COUNT = 4,
};

enum PoketopiaMoveCatFilter {
	POKE_MOVE_CAT_ALL = 0,
	POKE_MOVE_CAT_PHYSICAL = 1,
	POKE_MOVE_CAT_SPECIAL = 2,
	POKE_MOVE_CAT_STATUS = 3,
	POKE_MOVE_CAT_COUNT = 4,
};

/* HPT4 per-slot display flags (PoketopiaMoveSlotView.flags). */
#define POKE_MOVE_SLOT_FLAG_DISALLOWED_BONUS (1u << 0)

/* HPT4 candidate learn-source mask bit for custom bonus moves (sourceMask). */
#define POKE_MOVE_SRC_BONUS                  (1u << 7)

struct PoketopiaMoveSlotView {
	uint16_t move;
	uint16_t power;
	uint8_t type;
	uint8_t category;
	uint8_t accuracy;
	uint8_t pp;
	uint8_t maxPp;
	uint8_t ppBonus;
	int8_t priority;
	uint8_t flags;
};

struct PoketopiaMoveCandidateView {
	uint16_t move;
	uint16_t power;
	uint8_t type;
	uint8_t category;
	uint8_t accuracy;
	uint8_t basePp;
	uint8_t sourceMask;
	uint8_t knownSlot;
	int8_t priority;
	uint8_t reserved;
};

/*
 * 464-byte HPT4 v1 Move Editor packet mirrored symmetrically with
 * emerald-poketopia include/custom/mgba_ext.h.
 */
struct PoketopiaMoveEditorPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint16_t species;
	uint16_t heldItem;
	uint16_t ability;
	uint8_t level;
	uint8_t gender;
	uint8_t isShiny;
	uint8_t type1;
	uint8_t type2;
	uint8_t teraType;

	uint16_t candidateTotal;
	uint16_t candidateCursor;
	uint16_t candidateScroll;
	uint16_t allCandidateTotal;

	uint8_t candidateVisibleCount;
	uint8_t pane;
	uint8_t slotCursor;
	uint8_t swapSourceSlot;
	uint8_t activeFilter;
	uint8_t moveCount;
	uint8_t sourceKind;
	uint8_t sourceSlot;
	uint8_t sourceBoxId;
	uint8_t targetOrdinal;
	uint8_t targetTotal;
	uint8_t statusCode;
	uint8_t nature;
	uint8_t abilitySlot;
	uint16_t headerReserved;

	uint16_t stats[6];
	uint8_t statusUtf8[48];
	struct PoketopiaMoveSlotView moveSlots[4];
	struct PoketopiaMoveCandidateView visibleCandidates[POKE_MOVE_VISIBLE];
	uint8_t sortMode;
	uint8_t categoryFilter;
	uint8_t stabOnly;
	uint8_t hasForgetEntry;
	uint8_t detailOpen;
	uint8_t detailPage;
	uint16_t pendingBpCost;
	uint16_t playerBp;
	uint16_t rawBpCost;
	uint8_t draftDirty;
	uint8_t billingDialog;
	uint8_t billingCursor;
	uint8_t editFreeFlag;
	uint8_t statePendingBp;
	uint8_t movePendingBp;
	uint8_t dirtyScopeMask;
	uint8_t billingReserved;
	uint8_t balanceModeMask;     /* 0x128: CustomBalance_GetActiveModeMask() (bits 0..5) */
	uint8_t disallowedBonusMask; /* 0x129: Bit i == 1 if moveSlots[i] is a disallowed bonus move */
	uint8_t reserved[166];
};

static_assert(sizeof(struct PoketopiaMoveSlotView) == 12, "PoketopiaMoveSlotView ABI size must be 12 B");
static_assert(sizeof(struct PoketopiaMoveCandidateView) == 12, "PoketopiaMoveCandidateView ABI size must be 12 B");
static_assert(sizeof(struct PoketopiaMoveEditorPacket) == 464, "PoketopiaMoveEditorPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaMoveEditorPacket, balanceModeMask) == 0x128, "HPT4 balanceModeMask offset must match ROM (0x128)");
static_assert(offsetof(struct PoketopiaMoveEditorPacket, disallowedBonusMask) == 0x129, "HPT4 disallowedBonusMask offset must match ROM (0x129)");

enum PoketopiaBattleStatus1 {
	POKE_BATTLE_STATUS_NONE = 0,
	POKE_BATTLE_STATUS_SLP  = 1,
	POKE_BATTLE_STATUS_PSN  = 2,
	POKE_BATTLE_STATUS_TOX  = 3,
	POKE_BATTLE_STATUS_BRN  = 4,
	POKE_BATTLE_STATUS_PAR  = 5,
	POKE_BATTLE_STATUS_FRZ  = 6,
	POKE_BATTLE_STATUS_FRB  = 7,
};

#define POKE_BATTLE_FIELD_ION_DELUGE       (1u << 0)
#define POKE_BATTLE_FIELD_NEUTRALIZING_GAS (1u << 1)
#define POKE_BATTLE_FIELD_WEATHER_PERM     (1u << 2)
#define POKE_BATTLE_FIELD_TERRAIN_PERM     (1u << 3)
#define POKE_BATTLE_FIELD_TRICK_ROOM_PERM  (1u << 4)
#define POKE_BATTLE_FIELD_GRAVITY_PERM     (1u << 5)
#define POKE_BATTLE_FIELD_MAGIC_ROOM_PERM  (1u << 6)
#define POKE_BATTLE_FIELD_WONDER_ROOM_PERM (1u << 7)

#define POKE_BATTLE_HAZARD_STEALTH_ROCK    (1u << 0)
#define POKE_BATTLE_HAZARD_STICKY_WEB      (1u << 1)
#define POKE_BATTLE_HAZARD_STEELSURGE      (1u << 2)

#define POKE_BATTLE_VOL_SUBSTITUTE         (1u << 0)
#define POKE_BATTLE_VOL_CONFUSED           (1u << 1)
#define POKE_BATTLE_VOL_LEECH_SEED         (1u << 2)
#define POKE_BATTLE_VOL_TAUNT              (1u << 3)
#define POKE_BATTLE_VOL_ENCORE             (1u << 4)
#define POKE_BATTLE_VOL_TORMENT            (1u << 5)
#define POKE_BATTLE_VOL_DISABLED           (1u << 6)
#define POKE_BATTLE_VOL_YAWN               (1u << 7)
#define POKE_BATTLE_VOL_PERISH_SONG        (1u << 8)
#define POKE_BATTLE_VOL_CURSED             (1u << 9)
#define POKE_BATTLE_VOL_INFATUATED         (1u << 10)
#define POKE_BATTLE_VOL_TRAPPED            (1u << 11)
#define POKE_BATTLE_VOL_HEAL_BLOCK         (1u << 12)
#define POKE_BATTLE_VOL_THROAT_CHOP        (1u << 13)
#define POKE_BATTLE_VOL_AQUA_RING          (1u << 14)
#define POKE_BATTLE_VOL_INGRAIN            (1u << 15)
#define POKE_BATTLE_VOL_MAGNET_RISE        (1u << 16)
#define POKE_BATTLE_VOL_GASTRO_ACID        (1u << 17)
#define POKE_BATTLE_VOL_SALT_CURE          (1u << 18)
#define POKE_BATTLE_VOL_FOCUS_ENERGY       (1u << 19)
#define POKE_BATTLE_VOL_DESTINY_BOND       (1u << 20)
#define POKE_BATTLE_VOL_CHARGE             (1u << 21)
#define POKE_BATTLE_VOL_FLASH_FIRE         (1u << 22)
#define POKE_BATTLE_VOL_UNBURDEN           (1u << 23)
#define POKE_BATTLE_VOL_BOOSTER_ENERGY     (1u << 24)
#define POKE_BATTLE_VOL_SMACK_DOWN         (1u << 25)
#define POKE_BATTLE_VOL_EMBARGO            (1u << 26)
#define POKE_BATTLE_VOL_TELEKINESIS        (1u << 27)
#define POKE_BATTLE_VOL_IMPRISON           (1u << 28)
#define POKE_BATTLE_VOL_RUIN_AURA          (1u << 29)
#define POKE_BATTLE_VOL_GLAIVE_RUSH        (1u << 30)
#define POKE_BATTLE_VOL_SYRUP_BOMB         (1u << 31)

#define POKE_BATTLE_MON_FLAG_PRESENT       (1u << 0)
#define POKE_BATTLE_MON_FLAG_ALIVE         (1u << 1)
#define POKE_BATTLE_MON_FLAG_OPPONENT      (1u << 2)
#define POKE_BATTLE_MON_FLAG_SHINY         (1u << 3)
#define POKE_BATTLE_MON_FLAG_ACTING        (1u << 4)
#define POKE_BATTLE_MON_FLAG_TRANSFORMED   (1u << 5)
#define POKE_BATTLE_MON_FLAG_SEMI_INVULN   (1u << 6)

struct PoketopiaBattleSideState {
	uint16_t sideStatusMask;
	uint8_t reflectTurns;
	uint8_t reflectTotal;
	uint8_t lightScreenTurns;
	uint8_t lightScreenTotal;
	uint8_t auroraVeilTurns;
	uint8_t auroraVeilTotal;
	uint8_t tailwindTurns;
	uint8_t safeguardTurns;
	uint8_t mistTurns;
	uint8_t pledgeTurns;
	uint8_t spikesLayers;
	uint8_t toxicSpikesLayers;
	uint8_t hazardFlags;
	uint8_t alivePartyCount;
};

struct PoketopiaBattleMonView {
	uint32_t volatileFlags;
	uint16_t species;
	uint16_t hp;
	uint16_t maxHp;
	uint16_t ability;
	uint16_t heldItem;
	uint16_t moves[4];
	uint8_t movePp[4];
	uint8_t hpPercent;
	uint8_t level;
	uint8_t status1Code;
	uint8_t type1;
	uint8_t type2;
	uint8_t type3;
	uint8_t teraType;
	uint8_t activeGimmick;
	uint8_t typeDisplayPolicy;
	uint8_t flags;
	int8_t statStages[7];
	uint8_t perishTurns;
	uint8_t tauntTurns;
	uint8_t encoreTurns;
	uint8_t wishTurns;
	uint8_t futureSightTurns;
};

enum PoketopiaBattleHudPage {
	POKE_BATTLE_HUD_PAGE_FIELD = 0,
	POKE_BATTLE_HUD_PAGE_DETAIL = 1,
	POKE_BATTLE_HUD_PAGE_COUNT = 2,
};

/*
 * 464-byte HPT5 v1 In-Battle Field State HUD packet mirrored symmetrically
 * with emerald-poketopia include/custom/mgba_ext.h.
 */
struct PoketopiaBattleHudPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint16_t turnNumber;
	uint8_t isDoubles;
	uint8_t focusSlot;
	uint8_t actingSlot;
	uint8_t weather;
	uint8_t weatherTurns;
	uint8_t weatherTotal;
	uint8_t terrain;
	uint8_t terrainTurns;
	uint8_t terrainTotal;
	uint8_t trickRoomTurns;
	uint8_t gravityTurns;
	uint8_t magicRoomTurns;
	uint8_t wonderRoomTurns;
	uint8_t mudSportTurns;
	uint8_t waterSportTurns;
	uint8_t fairyLockTurns;
	uint8_t fieldFlags;
	uint8_t activePage;

	struct PoketopiaBattleSideState sides[2];
	struct PoketopiaBattleMonView battlers[4];
	uint8_t playerMoveMaxPp[2][4];
	uint8_t playerMoveTypes[2][4];
	uint16_t playerMovePower[2][4];
	uint8_t playerMoveCategory[2][4];
	uint8_t playerMoveEffVsOpp[2][4];
	uint16_t oppKnownAbility[2];
	uint16_t oppKnownMoves[2][4];
	uint8_t oppKnownMoveTypes[2][4];
	uint8_t balanceModeMask;              /* 0x14C: CustomBalance_GetActiveModeMask() (bits 0..5) */
	uint8_t passiveEligibleMask;          /* 0x14D: bits 0..3 = battler 0..3 passive-eligible; bit 7 = valid */
	uint16_t battlerPassiveAbilities[4];  /* 0x14E: [0..1] Player, [2..3] Opponent (public/redacted) */
	uint8_t reserved[122];                /* 0x156: Explicit zero-filled padding to exact 464 B */
};

enum PoketopiaTypeEffCode {
	POKE_EFF_NONE = 0,
	POKE_EFF_IMMUNE = 1,
	POKE_EFF_QUARTER = 2,
	POKE_EFF_HALF = 3,
	POKE_EFF_NEUTRAL = 4,
	POKE_EFF_SUPER = 5,
	POKE_EFF_QUAD = 6,
	POKE_EFF_OCTUPLE = 7,
	POKE_EFF_EIGHTH = 8,
};

struct PoketopiaBattleLiveBadge {
	uint8_t visible;
	uint8_t hpPercent;
	int16_t gbaX;
	int16_t gbaY;
	uint16_t reserved;
};

struct PoketopiaBattleLivePacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;
	uint8_t active;
	uint8_t isDoubles;
	uint16_t reserved;
	struct PoketopiaBattleLiveBadge oppBadges[2];
};

static_assert(sizeof(struct PoketopiaBattleSideState) == 16, "PoketopiaBattleSideState ABI size must be 16 B");
static_assert(sizeof(struct PoketopiaBattleMonView) == 48, "PoketopiaBattleMonView ABI size must be 48 B");
static_assert(sizeof(struct PoketopiaBattleHudPacket) == 464, "PoketopiaBattleHudPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaBattleHudPacket, balanceModeMask) == 0x14C, "HPT5 balanceModeMask offset must match ROM (0x14C)");
static_assert(offsetof(struct PoketopiaBattleHudPacket, battlerPassiveAbilities) == 0x14E, "HPT5 battlerPassiveAbilities offset must match ROM (0x14E)");
static_assert(sizeof(struct PoketopiaBattleLiveBadge) == 8, "PoketopiaBattleLiveBadge ABI size must be 8 B");
static_assert(sizeof(struct PoketopiaBattleLivePacket) == 32, "PoketopiaBattleLivePacket ABI size must be 32 B");

enum PoketopiaColosseumMode {
	POKE_COLOSSEUM_MODE_LOBBY = 0,
	POKE_COLOSSEUM_MODE_INTERMISSION = 1,
	POKE_COLOSSEUM_MODE_RESULT = 2,
};

enum PoketopiaColosseumTab {
	POKE_COLOSSEUM_TAB_CUPS = 0,
	POKE_COLOSSEUM_TAB_SETUP = 1,
	POKE_COLOSSEUM_TAB_SHOP = 2,
	POKE_COLOSSEUM_TAB_RECORDS = 3,
	POKE_COLOSSEUM_TAB_COUNT = 4,
};

#define POKE_COLOSSEUM_NEW_MASTER   (1u << 0)
#define POKE_COLOSSEUM_NEW_CASTLE   (1u << 1)
#define POKE_COLOSSEUM_NEW_STARVIEW (1u << 2)
#define POKE_COLOSSEUM_NEW_REVERSE  (1u << 3)
#define POKE_COLOSSEUM_NEW_SURVIVAL (1u << 4)
#define POKE_COLOSSEUM_NEW_NEON     (1u << 5)
#define POKE_COLOSSEUM_NEW_PRISM    (1u << 6)

enum PoketopiaColosseumSpecialRule {
	POKE_COLOSSEUM_RULE_NORMAL     = 0,
	POKE_COLOSSEUM_RULE_REVERSE    = 1,
	POKE_COLOSSEUM_RULE_SURVIVAL   = 2,
	POKE_COLOSSEUM_RULE_NEON_TRADE = 3,
};

enum PoketopiaColosseumIntermissionSubMode {
	POKE_COLOSSEUM_SUB_READY           = 0,
	POKE_COLOSSEUM_SUB_SURVIVAL_SUPPLY = 1,
	POKE_COLOSSEUM_SUB_NEON_PICK_OPP   = 2,
	POKE_COLOSSEUM_SUB_NEON_PICK_SELF  = 3,
};

#define POKE_COLOSSEUM_PFLAG_TRADE_AVAILABLE   (1u << 0)
#define POKE_COLOSSEUM_PFLAG_TRADE_DONE        (1u << 1)
#define POKE_COLOSSEUM_PFLAG_INVERSE_ACTIVE    (1u << 2)
#define POKE_COLOSSEUM_PFLAG_CAULDRON_CLAWBACK (1u << 3)
#define POKE_COLOSSEUM_PFLAG_FAQ_OPEN          (1u << 4)
#define POKE_COLOSSEUM_PFLAG_FAQ_FIRST_TIME    (1u << 5)
#define POKE_COLOSSEUM_PFLAG_STANDALONE_TAB    (1u << 6)
#define POKE_COLOSSEUM_PFLAG_RETURN_TO_PICKER  (1u << 7)

enum PoketopiaColosseumSpecialKind {
	POKE_COLOSSEUM_SPECIAL_NONE     = 0,
	POKE_COLOSSEUM_SPECIAL_OPENING  = 1,
	POKE_COLOSSEUM_SPECIAL_SPARRING = 2,
};

#define POKE_COLOSSEUM_RESFLAG_SKIPPABLE     (1u << 0)
#define POKE_COLOSSEUM_RESFLAG_AUTO_TEAM     (1u << 1)
#define POKE_COLOSSEUM_RESFLAG_BOX_JUMP      (1u << 2)
#define POKE_COLOSSEUM_RESFLAG_PARTICIPATED  (1u << 3)
#define POKE_COLOSSEUM_RESFLAG_AUTOSAVING    (1u << 4)
#define POKE_COLOSSEUM_RESFLAG_AUTOSAVED     (1u << 5)
#define POKE_COLOSSEUM_RESFLAG_AUTOSAVE_ERR  (1u << 6)
#define POKE_COLOSSEUM_RESFLAG_MIDRUN_RETRY  (1u << 7)

/* Per-slot multi-violation bitmask (mirrors ROM CUSTOM_SLOT_NG_*). */
#define POKE_SLOT_NG_NONE               0u
#define POKE_SLOT_NG_EGG_OR_EMPTY       (1u << 0)
#define POKE_SLOT_NG_DUPLICATE_ITEM     (1u << 1)
#define POKE_SLOT_NG_DUPLICATE_SPECIES  (1u << 2)
#define POKE_SLOT_NG_RESTRICTED_LIMIT   (1u << 3)
#define POKE_SLOT_NG_MYTHICAL           (1u << 4)
#define POKE_SLOT_NG_SPECIES_COST       (1u << 5)
#define POKE_SLOT_NG_BONUS_MOVE         (1u << 6)

/* Party-wide multi-violation bitmask (mirrors ROM CUSTOM_PARTY_NG_*). */
#define POKE_PARTY_NG_NONE              0u
#define POKE_PARTY_NG_TOO_FEW_MONS      (1u << 0)
#define POKE_PARTY_NG_TOO_MANY_MONS     (1u << 1)
#define POKE_PARTY_NG_COST_LIMIT        (1u << 2)
#define POKE_PARTY_NG_LOCKED_CUP        (1u << 3)
#define POKE_PARTY_NG_LOCKED_RENTAL     (1u << 4)
#define POKE_PARTY_NG_SOURCE_LOCKED     (1u << 5)

/* Lobby modal kinds (mirrors ROM enum CustomMgbaColosseumLobbyModal). */
enum PoketopiaColosseumLobbyModal {
	POKE_COLOSSEUM_MODAL_NONE               = 0,
	POKE_COLOSSEUM_MODAL_SAVE_CONFIRM       = 1,
	POKE_COLOSSEUM_MODAL_SAVE_WRITING       = 2,
	POKE_COLOSSEUM_MODAL_SAVE_DONE          = 3,
	POKE_COLOSSEUM_MODAL_SAVE_ERROR         = 4,
	POKE_COLOSSEUM_MODAL_AUTOSAVE_WRITING   = 5,
	POKE_COLOSSEUM_MODAL_NG_RETURN_TRAINING = 6,
	POKE_COLOSSEUM_MODAL_ZERO_INTENSITY     = 7,
};

/* Lobby audit capability/meta bits (mirrors ROM CUSTOM_MGBA_COLOSSEUM_LFLAG_*). */
#define POKE_COLOSSEUM_LFLAG_AUTOSAVE_ON       (1u << 0)
#define POKE_COLOSSEUM_LFLAG_CAN_JUMP_TRAINING (1u << 1)
#define POKE_COLOSSEUM_LFLAG_FIRST_NG_SHIFT    2u
#define POKE_COLOSSEUM_LFLAG_FIRST_NG_MASK     (0x07u << 2)
#define POKE_COLOSSEUM_LFLAG_BT_ITEM_OVERRIDE  (1u << 5)

/* Decoded Lobby-mode audit & modal metadata unpacked from HPT7 wire offsets 0x188..0x197 & 0x1CA..0x1CE. */
struct PoketopiaColosseumLobbyMeta {
	uint8_t slotNgMask[6];
	uint8_t slotDupGroup[6];
	uint8_t partyNgMask;
	uint8_t ngIssueCount;
	uint8_t auditFlags;
	uint8_t modalKind;
	uint8_t modalCursor;
	uint16_t offendingMove;
	uint8_t restrictedCount;
	uint8_t restrictedCap;
};

struct PoketopiaColosseumCupView {
	uint8_t unlocked;
	uint8_t masterUnlocked;
	uint8_t restrictedPolicy;
	uint8_t gimmickMask;
	uint8_t rentalOnly;
	uint8_t singlesClearRank;
	uint8_t doublesClearRank;
	uint8_t singlesBestWins;
	uint8_t doublesBestWins;
	uint8_t bpClearStd;
	uint16_t totalClears;
};

struct PoketopiaColosseumMonSlot {
	uint16_t species;
	uint16_t heldItem;
};

#define POKE_COLOSSEUM_IFLAG_CONFIRM_PENDING (1u << 0)
#define POKE_COLOSSEUM_IFLAG_SPILLED         (1u << 1)
#define POKE_COLOSSEUM_IFLAG_LOCKED          (1u << 2)
#define POKE_COLOSSEUM_IFLAG_SHEET_SHIFT     3u
#define POKE_COLOSSEUM_IFLAG_SHEET_MASK      (0x03u << 3)
#define POKE_COLOSSEUM_IFLAG_MATCH_SHIFT     5u
#define POKE_COLOSSEUM_IFLAG_MATCH_MASK      (0x03u << 5)
#define POKE_COLOSSEUM_IFLAG_ROUND_OPEN      (1u << 7)

#define POKE_COLOSSEUM_ECON_BO3_PWINS_SHIFT  2u
#define POKE_COLOSSEUM_ECON_BO3_OWINS_SHIFT  4u
#define POKE_COLOSSEUM_ECON_ROUND_BO3        (1u << 6)
#define POKE_COLOSSEUM_ECON_REC_COMBO_SHIFT  2u
#define POKE_COLOSSEUM_ECON_REC_COMBO_MASK   (0x0Fu << 2)
#define POKE_COLOSSEUM_ECON_REC_ALL          (1u << 6)

struct PoketopiaColosseumPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint8_t screenMode;
	uint8_t activeTab;
	uint8_t selectedCup;
	uint8_t selectedFormat;
	uint8_t selectedRank;
	uint8_t entrySource;
	uint8_t entryIndex;
	uint8_t setupCursor;
	uint8_t shopCursor;
	uint8_t sandboxUnlocked;
	uint8_t entryValid;
	uint8_t entryViolation;

	uint16_t battlePoints;
	uint16_t totalWins;
	uint16_t totalLosses;
	uint16_t currentStreak;
	uint32_t lifetimeBp;
	uint32_t shopPurchasedMask;
	uint8_t rentalUnlockedMask;
	uint8_t rentalEligibleMask;
	uint8_t battleIndex;
	uint8_t battlesWonInRun;
	uint16_t bpEarnedInRun;
	uint16_t lastBattleBpAwarded;
	uint8_t runCleared;
	uint8_t opponentIsLeader;
	uint8_t previewCount;
	uint8_t oppPreviewCount;
	uint8_t newlyUnlockedMask;
	uint8_t retireConfirm;
	uint8_t economyFlags;
	uint8_t passivePreviewFlags; /* 0x037: POKE_COLOSSEUM_PAS_* setup passive/EXP preview flags */

	struct PoketopiaColosseumCupView cups[POKE_COLOSSEUM_CUP_COUNT];
	struct PoketopiaColosseumMonSlot previewTeam[6];
	struct PoketopiaColosseumMonSlot oppPreview[6];
	uint8_t opponentNameUtf8[20];
	uint8_t opponentThemeUtf8[64];
	uint8_t teamLabelUtf8[48];
	uint8_t statusUtf8[92];
	uint8_t cauldronMaxUnlocked;
	uint8_t cauldronDefaultStep;
	uint8_t cauldronSpilledFrom;
	uint8_t intensityUiFlags;
	uint32_t moneyEarnedInRun;
	uint32_t lastBattleMoneyAwarded;
	uint16_t bonusMoneyAwarded;
	uint16_t bonusBpAwarded;
	uint8_t specialBattleKind;
	uint8_t resultActionCursor;
	uint8_t resultActionCount;
	uint8_t resultFlags;
	struct PoketopiaColosseumCupView extraCups[POKE_COLOSSEUM_EXTRA_CUP_COUNT];
	uint8_t specialRuleMode;
	uint8_t cauldronLevel;
	uint8_t survivalHealsLeft;
	uint8_t intermissionSubMode;
	uint8_t intermissionSubCursor;
	uint8_t tradeOppPickedSlot;
	uint8_t survivalAliveMask;
	uint8_t phaseCFlags;
};

static_assert(sizeof(struct PoketopiaColosseumCupView) == 12, "PoketopiaColosseumCupView ABI size must be 12 B");
static_assert(sizeof(struct PoketopiaColosseumMonSlot) == 4, "PoketopiaColosseumMonSlot ABI size must be 4 B");
static_assert(sizeof(struct PoketopiaColosseumPacket) == 464, "PoketopiaColosseumPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaColosseumPacket, opponentThemeUtf8) == 0x0B8, "HPT7 opponentThemeUtf8 offset must match ROM (0x0B8)");
static_assert(offsetof(struct PoketopiaColosseumPacket, moneyEarnedInRun) == 0x188, "HPT7 moneyEarnedInRun offset must match ROM (0x188)");
static_assert(offsetof(struct PoketopiaColosseumPacket, extraCups) == 0x198, "HPT7 extraCups offset must match ROM (0x198)");
static_assert(offsetof(struct PoketopiaColosseumPacket, specialRuleMode) == 0x1C8, "HPT7 specialRuleMode offset must match ROM (0x1C8)");

enum PoketopiaBattleUiPhase {
	POKE_BATTLE_UI_PHASE_NONE = 0,
	POKE_BATTLE_UI_PHASE_ACTION = 1,
	POKE_BATTLE_UI_PHASE_MOVE = 2,
	POKE_BATTLE_UI_PHASE_TARGET_SINGLE = 3,
	POKE_BATTLE_UI_PHASE_TARGET_MULTI = 4,
	POKE_BATTLE_UI_PHASE_TARGET_ALL_FIELD = 5,
	POKE_BATTLE_UI_PHASE_LIVE = 6,
};

enum PoketopiaBattleUiTargetClass {
	POKE_TARGET_SELECTED = 0,
	POKE_TARGET_ALL_FOES = 1,
	POKE_TARGET_ALL_OTHERS = 2,
	POKE_TARGET_SELF = 3,
	POKE_TARGET_ALLY_OR_USER = 4,
	POKE_TARGET_FIELD = 5,
};

enum PoketopiaPartyBallState {
	POKE_BALL_EMPTY = 0,
	POKE_BALL_ALIVE = 1,
	POKE_BALL_STATUS = 2,
	POKE_BALL_FAINTED = 3,
};

#define POKE_BATTLE_UI_FLAG_CAN_FORFEIT    (1u << 0)
#define POKE_BATTLE_UI_FLAG_IS_COLOSSEUM   (1u << 1)
#define POKE_BATTLE_UI_FLAG_IS_FRONTIER    (1u << 2)
#define POKE_BATTLE_UI_FLAG_LAST_BALL_OK   (1u << 3)
#define POKE_BATTLE_UI_FLAG_DOING_ANIM     (1u << 4)
#define POKE_BATTLE_UI_FLAG_FADING         (1u << 5)

#define POKE_BATTLE_SIDE_EXTRA_SAFEGUARD   (1u << 0)
#define POKE_BATTLE_SIDE_EXTRA_MIST        (1u << 1)

#define POKE_BATTLE_MOVE_FLAG_NO_PP            (1u << 0)
#define POKE_BATTLE_MOVE_FLAG_ZMOVE_OK         (1u << 1)
#define POKE_BATTLE_MOVE_FLAG_STAB             (1u << 2)
#define POKE_BATTLE_MOVE_FLAG_DISALLOWED_BONUS (1u << 3)

#define POKE_BATTLE_BANNER_OPENING         (1u << 0)
#define POKE_BATTLE_BANNER_SPARRING        (1u << 1)
#define POKE_BATTLE_BANNER_REVERSE         (1u << 2)
#define POKE_BATTLE_BANNER_SURVIVAL        (1u << 3)
#define POKE_BATTLE_BANNER_NEON            (1u << 4)
#define POKE_BATTLE_BANNER_CAULDRON        (1u << 5)

#define POKE_BATTLE_POPUP_NONE             0u
#define POKE_BATTLE_POPUP_ABILITY          1u
#define POKE_BATTLE_POPUP_ITEM             2u

#define POKE_BATTLE_POPUP_STATE_HIDDEN     0u
#define POKE_BATTLE_POPUP_STATE_SLIDE_IN   1u
#define POKE_BATTLE_POPUP_STATE_IDLE       2u
#define POKE_BATTLE_POPUP_STATE_SLIDE_OUT  3u

#define POKE_BATTLE_POPUP_FLAG_UPDATED     (1u << 0)

struct PoketopiaBattlePopupSlot {
	uint16_t entryId;
	uint8_t kind;
	uint8_t state;
	uint8_t progress;
	uint8_t flags;
	uint8_t reserved[2];
};

struct PoketopiaBattleUiSlot {
	uint16_t species;
	uint16_t hp;
	uint16_t maxHp;
	uint16_t heldItem;
	uint8_t hpPercent;
	uint8_t level;
	uint8_t status1Code;
	uint8_t type1;
	uint8_t type2;
	uint8_t typeDisplayPolicy;
	uint8_t activeGimmick;
	uint8_t teraType;
	uint8_t flags;
	uint8_t reserved[3];
};

struct PoketopiaBattleUiMove {
	uint16_t move;
	uint16_t baseMove;
	uint16_t power;
	uint8_t type;
	uint8_t category;
	uint8_t accuracy;
	uint8_t pp;
	uint8_t maxPp;
	uint8_t targetClass;
	uint8_t effVsOpp0;
	uint8_t effVsOpp1;
	uint8_t moveFlags;
	uint8_t effVsAlly;
};

/*
 * 464-byte HPT8 v1 720x480 HD Battle Command UI & Surrender Dialog packet
 * mirrored symmetrically with emerald-poketopia include/custom/mgba_ext.h.
 */
struct PoketopiaBattleUiPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint8_t active;
	uint8_t phase;
	uint8_t isDoubles;
	uint8_t isWild;
	uint8_t bagEnabled;
	uint8_t canCancelPartner;
	uint8_t actionCursor;
	uint8_t moveCursor;
	uint8_t moveCount;
	uint8_t actingSlot;
	uint8_t targetMask;
	uint8_t primaryTargetSlot;
	uint8_t surrenderMode;
	uint8_t surrenderDialogOpen;
	uint8_t surrenderCursor;
	uint8_t surrenderHoldPct;

	uint16_t turnNumber;
	uint8_t playerAliveCount;
	uint8_t playerTotalCount;
	uint8_t oppAliveCount;
	uint8_t oppTotalCount;
	uint8_t weather;
	uint8_t terrain;
	uint8_t usableGimmickMask;
	uint8_t selectedGimmick;
	uint8_t gimmickArmed;
	uint8_t zmoveViable;
	uint8_t zmoveViewing;
	uint8_t actingTeraType;
	uint8_t uiFlags;
	uint8_t headerReserved;
	uint16_t lastUsedBallItem;
	uint16_t headerReserved2;

	struct PoketopiaBattleUiSlot battlers[4];
	struct PoketopiaBattleUiMove moves[4];
	uint8_t promptUtf8[64];
	uint16_t actingAbility;
	uint8_t slotHudVisibleMask;
	uint8_t slotActionDoneMask;
	uint8_t weatherTurns;
	uint8_t terrainTurns;
	uint8_t trickRoomTurns;
	uint8_t gravityTurns;
	uint8_t sideReflectTurns[2];
	uint8_t sideLightScreenTurns[2];
	uint8_t sideAuroraVeilTurns[2];
	uint8_t sideTailwindTurns[2];
	uint8_t sideHazardFlags[2];
	uint8_t sideSpikes[2];
	uint8_t sideToxicSpikes[2];
	uint8_t sideExtraFlags[2];
	uint8_t slotGender[4];
	uint8_t slotHpFrac[4];
	int8_t statStages[4][7];
	uint8_t playerBallState[6];
	uint8_t oppBallState[6];
	uint8_t onboardingTipId;
	uint8_t battleBannerFlags;
	uint8_t cauldronLevel;
	uint8_t moveDetailOpen;
	struct PoketopiaBattlePopupSlot popups[4];
	uint8_t balanceModeMask;             /* 0x16C: CustomBalance_GetActiveModeMask() (bits 0..5) */
	uint8_t passiveEligibleMask;         /* 0x16D: bits 0..3 = battler 0..3 passive-eligible; bit 7 = valid */
	uint16_t actingPassiveAbility;       /* 0x16E: Acting player public passive (0 in LIVE / OFF) */
	uint16_t battlerPassiveAbilities[4]; /* 0x170: [0..1] Player, [2..3] Opponent (public/redacted) */
	uint16_t timerTurnTenths;            /* 0x178: Remaining turn clock in tenths [0..600] */
	uint16_t timerTotalSeconds;          /* 0x17A: Remaining match clock in seconds [0..900] */
	uint8_t timerFlags;                  /* 0x17C: POKE_BUI_TIMER_FLAG_* bitmask */
	uint8_t timerReserved[3];            /* 0x17D: Explicit padding to 0x180 */
	uint8_t reserved[80];                /* 0x180: Explicit zero-filled padding to exact 464 B */
};

static_assert(sizeof(struct PoketopiaBattleUiSlot) == 20, "PoketopiaBattleUiSlot ABI size must be 20 B");
static_assert(sizeof(struct PoketopiaBattleUiMove) == 16, "PoketopiaBattleUiMove ABI size must be 16 B");
static_assert(sizeof(struct PoketopiaBattlePopupSlot) == 8, "PoketopiaBattlePopupSlot ABI size must be 8 B");
static_assert(sizeof(struct PoketopiaBattleUiPacket) == 464, "PoketopiaBattleUiPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaBattleUiPacket, balanceModeMask) == 0x16C, "HPT8 balanceModeMask offset must match ROM (0x16C)");
static_assert(offsetof(struct PoketopiaBattleUiPacket, actingPassiveAbility) == 0x16E, "HPT8 actingPassiveAbility offset must match ROM (0x16E)");
static_assert(offsetof(struct PoketopiaBattleUiPacket, battlerPassiveAbilities) == 0x170, "HPT8 battlerPassiveAbilities offset must match ROM (0x170)");
static_assert(offsetof(struct PoketopiaBattleUiPacket, timerTurnTenths) == 0x178, "HPT8 timerTurnTenths offset must match ROM (0x178)");
static_assert(offsetof(struct PoketopiaBattleUiPacket, timerTotalSeconds) == 0x17A, "HPT8 timerTotalSeconds offset must match ROM (0x17A)");
static_assert(offsetof(struct PoketopiaBattleUiPacket, timerFlags) == 0x17C, "HPT8 timerFlags offset must match ROM (0x17C)");
static_assert(offsetof(struct PoketopiaBattleUiPacket, reserved) == 0x180, "HPT8 reserved offset must match ROM (0x180)");

/* -------------------------------------------------------------------------
 * HPT9 v1: 720x480 HD Party Screen (Field Emerald + In-Battle Switch Stadium)
 * ------------------------------------------------------------------------- */

enum PoketopiaPartyMode {
	POKE_PARTY_MODE_FIELD = 0,
	POKE_PARTY_MODE_IN_BATTLE = 1,
};

enum PoketopiaPartySubState {
	POKE_PARTY_SUB_BROWSE = 0,
	POKE_PARTY_SUB_ACTION_MENU = 1,
	POKE_PARTY_SUB_REORDER = 2,
	POKE_PARTY_SUB_ITEM_MENU = 3,
	POKE_PARTY_SUB_BANNER = 4,
	POKE_PARTY_SUB_YESNO = 5,
};

enum PoketopiaPartyOppTrackerMode {
	POKE_PARTY_OPP_NONE = 0,
	POKE_PARTY_OPP_PREVIEW_6 = 1,
	POKE_PARTY_OPP_TRAINER_BLIND = 2,
	POKE_PARTY_OPP_WILD_1 = 3,
};

enum PoketopiaPartyOppState {
	POKE_PARTY_OPP_STATE_EMPTY = 0,
	POKE_PARTY_OPP_STATE_UNSEEN_PREVIEW = 1,
	POKE_PARTY_OPP_STATE_UNSEEN_BLIND = 2,
	POKE_PARTY_OPP_STATE_SEEN_BENCH = 3,
	POKE_PARTY_OPP_STATE_ACTIVE_LEFT = 4,
	POKE_PARTY_OPP_STATE_ACTIVE_RIGHT = 5,
	POKE_PARTY_OPP_STATE_FAINTED = 6,
};

enum PoketopiaPartyActionCode {
	POKE_PARTY_ACT_NONE = 0,
	POKE_PARTY_ACT_SUMMARY = 1,
	POKE_PARTY_ACT_SWITCH_ORDER = 2,
	POKE_PARTY_ACT_SHIFT_IN = 3,
	POKE_PARTY_ACT_SEND_OUT = 4,
	POKE_PARTY_ACT_ITEM = 5,
	POKE_PARTY_ACT_GIVE_ITEM = 6,
	POKE_PARTY_ACT_TAKE_ITEM = 7,
	POKE_PARTY_ACT_MOVE_ITEM = 8,
	POKE_PARTY_ACT_MAIL = 9,
	POKE_PARTY_ACT_READ_MAIL = 10,
	POKE_PARTY_ACT_TAKE_MAIL = 11,
	POKE_PARTY_ACT_CUSTOM_STATUS = 12,
	POKE_PARTY_ACT_CUSTOM_MOVES = 13,
	POKE_PARTY_ACT_FIELD_MOVE = 14,
	POKE_PARTY_ACT_CANCEL = 15,
};

enum PoketopiaPartyMsgCode {
	POKE_PARTY_MSG_NONE = 0,
	POKE_PARTY_MSG_ALREADY_IN_BATTLE = 1,
	POKE_PARTY_MSG_NO_ENERGY = 2,
	POKE_PARTY_MSG_EGG_CANT_BATTLE = 3,
	POKE_PARTY_MSG_CANT_SWITCH_OUT = 4,
	POKE_PARTY_MSG_ALREADY_SELECTED = 5,
	POKE_PARTY_MSG_MOVE_TO_WHERE = 6,
	POKE_PARTY_MSG_TOOK_ITEM = 7,
	POKE_PARTY_MSG_NO_HELD_ITEM = 8,
	POKE_PARTY_MSG_BAG_FULL = 9,
	POKE_PARTY_MSG_ALREADY_HOLDING = 10,
	POKE_PARTY_MSG_GENERIC_BUSY = 11,
};

#define POKE_PARTY_FLAG_FORCED_SWITCH    (1u << 0)
#define POKE_PARTY_FLAG_CAN_STATUS_HPT3  (1u << 1)
#define POKE_PARTY_FLAG_CAN_MOVES_HPT4   (1u << 2)
#define POKE_PARTY_FLAG_CAN_HUD_HPT5     (1u << 3)
#define POKE_PARTY_FLAG_YESNO_CURSOR_NO  (1u << 4)
#define POKE_PARTY_FLAG_SWITCH_BLOCKED   (1u << 5)
#define POKE_PARTY_FLAG_CAN_REORDER      (1u << 6)

#define POKE_PARTY_SLOT_EGG              (1u << 0)
#define POKE_PARTY_SLOT_SHINY            (1u << 1)
#define POKE_PARTY_SLOT_MAIL             (1u << 2)
#define POKE_PARTY_SLOT_ON_FIELD_LEFT    (1u << 3)
#define POKE_PARTY_SLOT_ON_FIELD_RIGHT   (1u << 4)
#define POKE_PARTY_SLOT_CANNOT_SWITCH    (1u << 5)
#define POKE_PARTY_SLOT_FAINTED          (1u << 6)
#define POKE_PARTY_SLOT_ALREADY_CHOSEN   (1u << 7)

#define POKE_PARTY_OPP_MEGA_REVEALED      (1u << 0)
#define POKE_PARTY_OPP_TYPE_FORM_REVEALED (1u << 1)
#define POKE_PARTY_OPP_TERA_REVEALED      (1u << 2)
#define POKE_PARTY_OPP_DYNAMAX_REVEALED   (1u << 3)

struct PoketopiaPartySlot {
	uint16_t species;
	uint16_t heldItem;
	uint16_t hp;
	uint16_t maxHp;
	uint8_t level;
	uint8_t gender;
	uint8_t type1;
	uint8_t type2;
	uint8_t statusAilment;
	uint8_t pokeball;
	uint8_t slotFlags;
	uint8_t teraType;
	uint8_t hpPercent;
	uint8_t reserved[3];
};

struct PoketopiaPartyFocusDetail {
	uint16_t species;
	uint16_t ability;
	uint16_t heldItem;
	uint16_t moves[4];
	uint8_t movePp[4];
	uint8_t moveMaxPp[4];
	uint8_t moveTypes[4];
	uint8_t moveCategories[4];
	uint8_t moveEffVsOpp[4];
	uint16_t stats[6];
	uint8_t evs[6];
	uint8_t nature;
	uint8_t originalNature;
	uint8_t teraType;
	uint8_t isEgg;
	uint8_t isShiny;
	uint8_t gender;
	uint8_t pokeball;
	uint8_t friendship;
	uint16_t movePower[4];
	uint32_t personality;    /* 0x44 */
	uint16_t passiveAbility; /* 0x48: Focused mon effective/public passive (0 when Egg/OFF/dup) */
	uint8_t passiveExp;      /* 0x4A: Current 6-bit passive unlock EXP [0..63] */
	uint8_t passiveExpReq;   /* 0x4B: Required passive unlock EXP [4..60] */
	uint8_t passiveFlags;    /* 0x4C: POKE_PASSIVE_FLAG_* */
	uint8_t reserved[19];    /* 0x4D: Explicit zero padding to exact 96 B */
};

struct PoketopiaPartyOppSlot {
	uint16_t species;
	uint8_t state;
	uint8_t type1;
	uint8_t type2;
	uint8_t typeDisplayPolicy;
	uint8_t revealFlags;
	uint8_t teraType;
	uint8_t hpFrac;
	uint8_t statusAilment;
	uint16_t passiveAbility; /* 0x0A: Strictly revealed opponent passive (0 when concealed/Illusion) */
};

struct PoketopiaPartyUiPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;
	uint8_t active;
	uint8_t mode;
	uint8_t subState;
	uint8_t partyCount;
	uint8_t cursorSlot;
	uint8_t reorderSrcSlot;
	uint8_t activeFieldMask;
	uint8_t activeFieldSlotLeft;
	uint8_t activeFieldSlotRight;
	uint8_t isDoubles;
	uint8_t isWild;
	uint8_t oppTrackerMode;
	uint8_t oppTrackerCount;
	uint8_t activeOppSlots[2];
	uint8_t actionCount;
	uint8_t actionCursor;
	uint8_t flags;
	uint8_t messageId;
	uint8_t headerReserved;

	struct PoketopiaPartySlot partySlots[6];
	struct PoketopiaPartyFocusDetail focus;
	struct PoketopiaPartyOppSlot oppTracker[6];
	uint8_t actionIds[8];
	uint16_t actionMoveIds[8];
	uint16_t bannerItemId;
	uint16_t bannerSpeciesId;
	uint8_t balanceModeMask;           /* 0x15C: CustomBalance_GetActiveModeMask() (bits 0..5) */
	uint8_t partyPassiveUnlockedMask;  /* 0x15D: bits 0..5 = player slot unlocked; bit 7 = valid */
	uint16_t partyPassiveAbilities[6]; /* 0x15E: Player party slots [0..5] effective/public passive */
	uint16_t timerTurnTenths;          /* 0x16A: In-battle turn clock in tenths [0..600]; 0 in field */
	uint16_t timerTotalSeconds;        /* 0x16C: In-battle match clock in seconds [0..900]; 0 in field */
	uint8_t timerFlags;                /* 0x16E: POKE_BUI_TIMER_FLAG_* bitmask; 0 in field */
	uint8_t timerReserved[3];          /* 0x16F: Explicit padding to 0x172 */
	uint8_t reserved[94];              /* 0x172: Explicit zero padding to exact 464 B */
};

static_assert(sizeof(struct PoketopiaPartySlot) == 20, "PoketopiaPartySlot ABI size must be 20 B");
static_assert(sizeof(struct PoketopiaPartyFocusDetail) == 96, "PoketopiaPartyFocusDetail ABI size must be 96 B");
static_assert(offsetof(struct PoketopiaPartyFocusDetail, passiveAbility) == 0x48, "HPT9 focus passiveAbility offset must match ROM (0x48)");
static_assert(sizeof(struct PoketopiaPartyOppSlot) == 12, "PoketopiaPartyOppSlot ABI size must be 12 B");
static_assert(offsetof(struct PoketopiaPartyOppSlot, passiveAbility) == 0x0A, "HPT9 oppTracker passiveAbility offset must match ROM (0x0A)");
static_assert(sizeof(struct PoketopiaPartyUiPacket) == 464, "PoketopiaPartyUiPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaPartyUiPacket, balanceModeMask) == 0x15C, "HPT9 balanceModeMask offset must match ROM (0x15C)");
static_assert(offsetof(struct PoketopiaPartyUiPacket, partyPassiveAbilities) == 0x15E, "HPT9 partyPassiveAbilities offset must match ROM (0x15E)");
static_assert(offsetof(struct PoketopiaPartyUiPacket, timerTurnTenths) == 0x16A, "HPT9 timerTurnTenths offset must match ROM (0x16A)");
static_assert(offsetof(struct PoketopiaPartyUiPacket, timerTotalSeconds) == 0x16C, "HPT9 timerTotalSeconds offset must match ROM (0x16C)");
static_assert(offsetof(struct PoketopiaPartyUiPacket, timerFlags) == 0x16E, "HPT9 timerFlags offset must match ROM (0x16E)");
static_assert(offsetof(struct PoketopiaPartyUiPacket, reserved) == 0x172, "HPT9 reserved offset must match ROM (0x172)");

enum PoketopiaScoutMode {
	POKE_SCOUT_MODE_GACHA = 0,
	POKE_SCOUT_MODE_DIRECT = 1,
	POKE_SCOUT_MODE_COUNT = 2,
};

enum PoketopiaScoutPhase {
	POKE_SCOUT_PHASE_SETUP = 0,
	POKE_SCOUT_PHASE_PICK9 = 1,
	POKE_SCOUT_PHASE_CONFIRM = 2,
	POKE_SCOUT_PHASE_RESULT = 3,
	POKE_SCOUT_PHASE_EXIT_CONFIRM = 4,
};

enum PoketopiaScoutDirectSort {
	POKE_SCOUT_SORT_TIER = 0,
	POKE_SCOUT_SORT_TYPE = 1,
	POKE_SCOUT_SORT_PRICE_ASC = 2,
	POKE_SCOUT_SORT_PRICE_DESC = 3,
	POKE_SCOUT_SORT_COST_DESC = 4,
	POKE_SCOUT_SORT_COST_ASC = 5,
	POKE_SCOUT_SORT_COUNT = 6,
};

enum PoketopiaScoutOwnedFilter {
	POKE_SCOUT_OWNED_ALL = 0,
	POKE_SCOUT_OWNED_UNOWNED = 1,
	POKE_SCOUT_OWNED_ONLY = 2,
	POKE_SCOUT_OWNED_COUNT = 3,
};

enum PoketopiaScoutEvoFilter {
	POKE_SCOUT_EVO_FINAL_OR_EXC = 0,
	POKE_SCOUT_EVO_ALL = 1,
	POKE_SCOUT_EVO_PRE_EVO_ONLY = 2,
	POKE_SCOUT_EVO_COUNT = 3,
};

#define POKE_SCOUT_ROW_GET_RARITY(packed) ((uint8_t) ((packed) & 0x0Fu))
#define POKE_SCOUT_ROW_GET_TIER(packed)   ((uint8_t) (((packed) >> 4) & 0x0Fu))
#define POKE_SCOUT_FREE_FLAG_PRE_EVO_POOL (1u << 7)
#define POKE_SCOUT_DFILT_OWNED_MASK       0x03u
#define POKE_SCOUT_DFILT_MODAL_OPEN       (1u << 2)
#define POKE_SCOUT_DFILT_CURSOR_SHIFT     3u
#define POKE_SCOUT_DFILT_CURSOR_MASK      (0x07u << POKE_SCOUT_DFILT_CURSOR_SHIFT)
#define POKE_SCOUT_DFILT_EVO_SHIFT        6u
#define POKE_SCOUT_DFILT_EVO_MASK         (0x03u << POKE_SCOUT_DFILT_EVO_SHIFT)

struct PoketopiaScoutCard {
	uint16_t species;
	uint16_t ability;
	uint16_t ownedCount;
	uint16_t move0;
	uint8_t level;
	uint8_t rarity;
	uint8_t type1;
	uint8_t type2;
	uint8_t teraType;
	uint8_t nature;
	uint8_t isShiny;
	uint8_t flags;
};

struct PoketopiaScoutCatalogRow {
	uint32_t price;
	uint16_t species;
	uint16_t ability;
	uint16_t catalogIndex;
	uint8_t rarityAndTier;
	uint8_t ownedCount;
	uint8_t type1;
	uint8_t type2;
	uint8_t unlocked;
	uint8_t nature;
};

/*
 * 464-byte HPTA v1 720x480 HD Poketopia Scout packet mirrored symmetrically
 * with emerald-poketopia include/custom/mgba_ext.h.
 */
struct PoketopiaScoutPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint32_t playerMoney;
	uint32_t activeCost;
	uint32_t baseCost;
	uint16_t playerBp;
	uint16_t freeSlots;
	uint16_t directTotal;
	uint16_t directCursor;
	uint16_t directScroll;
	uint16_t resultSpecies;

	uint8_t mode;
	uint8_t phase;
	uint8_t unlockedTier;
	uint8_t selectedTier;
	uint8_t masterBonusMask;
	uint8_t freeFlags;
	uint8_t sandboxUnlocked;
	uint8_t gachaCursor;
	uint8_t confirmCursor;
	uint8_t directSortMode;
	uint8_t directVisibleCount;
	uint8_t resultRarity;
	uint8_t resultDest;
	uint8_t resultBoxId;
	uint8_t resultBoxPos;
	uint8_t statusCode;
	uint8_t activeWeights[4];

	struct PoketopiaScoutCard candidates[POKE_SCOUT_CANDIDATE_COUNT];
	struct PoketopiaScoutCatalogRow directRows[POKE_SCOUT_DIRECT_VISIBLE];
	uint8_t statusUtf8[64];
	uint8_t directRankFilter; /* 0 = ALL, 1..9 = macro F..EX */
	uint8_t balanceModeMask;  /* 0x189: CustomBalance_GetActiveModeMask() (bits 0..6; bit 6 = Champions) */
	uint16_t candidatePassiveAbilities[POKE_SCOUT_CANDIDATE_COUNT]; /* 0x18A: Effective Gacha passives (0 when OFF) */
	uint16_t directPassiveAbilities[POKE_SCOUT_DIRECT_VISIBLE];     /* 0x19C: Effective Direct passives (0 when OFF) */
	uint16_t candidatePassiveUnlockedMask; /* 0x1AC: Bit i == 1 if candidates[i] passive unlocked */
	uint8_t candidateModMasks[POKE_SCOUT_CANDIDATE_COUNT];          /* 0x1AE: POKE_DEX_MOD_* per Gacha card */
	uint8_t directModMasks[POKE_SCOUT_DIRECT_VISIBLE];              /* 0x1B7: POKE_DEX_MOD_* per Direct row */
	uint8_t directPassiveUnlockedMask;     /* 0x1BF: Bit i == 1 if directRows[i] passive unlocked */
	uint8_t focusedEffStats[6];            /* 0x1C0: Focused effective base stats [HP,Atk,Def,SpA,SpD,Spe] */
	uint8_t focusedVanillaStats[6];        /* 0x1C6: Focused vanilla base stats [HP,Atk,Def,SpA,SpD,Spe] */
	uint8_t focusedTeraType;               /* 0x1CC: Focused Gacha/Direct entry Tera type */
	uint8_t focusedAbilitySpecModMask;     /* 0x1CD: POKE_DEX_ABSPEC_SLOT0 | _PASSIVE */
	uint8_t focusedPassiveFlags;           /* 0x1CE: POKE_PASSIVE_FLAG_* for focused species */
	uint8_t directFilterPacked;            /* 0x1CF: bits 0..1 ownedFilter, bit 2 [Y] modal open, bits 3..5 cursor, bits 6..7 evoFilter */
};

static_assert(sizeof(struct PoketopiaScoutCard) == 16, "PoketopiaScoutCard ABI size must be 16 B");
static_assert(sizeof(struct PoketopiaScoutCatalogRow) == 16, "PoketopiaScoutCatalogRow ABI size must be 16 B");
static_assert(sizeof(struct PoketopiaScoutPacket) == 464, "PoketopiaScoutPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaScoutPacket, balanceModeMask) == 0x189, "HPTA balanceModeMask offset must match ROM (0x189)");
static_assert(offsetof(struct PoketopiaScoutPacket, candidatePassiveAbilities) == 0x18A, "HPTA candidatePassiveAbilities offset must match ROM (0x18A)");
static_assert(offsetof(struct PoketopiaScoutPacket, directPassiveAbilities) == 0x19C, "HPTA directPassiveAbilities offset must match ROM (0x19C)");
static_assert(offsetof(struct PoketopiaScoutPacket, candidatePassiveUnlockedMask) == 0x1AC, "HPTA candidatePassiveUnlockedMask offset must match ROM (0x1AC)");
static_assert(offsetof(struct PoketopiaScoutPacket, candidateModMasks) == 0x1AE, "HPTA candidateModMasks offset must match ROM (0x1AE)");
static_assert(offsetof(struct PoketopiaScoutPacket, directModMasks) == 0x1B7, "HPTA directModMasks offset must match ROM (0x1B7)");
static_assert(offsetof(struct PoketopiaScoutPacket, directPassiveUnlockedMask) == 0x1BF, "HPTA directPassiveUnlockedMask offset must match ROM (0x1BF)");
static_assert(offsetof(struct PoketopiaScoutPacket, focusedEffStats) == 0x1C0, "HPTA focusedEffStats offset must match ROM (0x1C0)");
static_assert(offsetof(struct PoketopiaScoutPacket, focusedVanillaStats) == 0x1C6, "HPTA focusedVanillaStats offset must match ROM (0x1C6)");
static_assert(offsetof(struct PoketopiaScoutPacket, focusedTeraType) == 0x1CC, "HPTA focusedTeraType offset must match ROM (0x1CC)");
static_assert(offsetof(struct PoketopiaScoutPacket, focusedAbilitySpecModMask) == 0x1CD, "HPTA focusedAbilitySpecModMask offset must match ROM (0x1CD)");
static_assert(offsetof(struct PoketopiaScoutPacket, focusedPassiveFlags) == 0x1CE, "HPTA focusedPassiveFlags offset must match ROM (0x1CE)");
static_assert(offsetof(struct PoketopiaScoutPacket, directFilterPacked) == 0x1CF, "HPTA directFilterPacked offset must match ROM (0x1CF)");

struct PoketopiaAiSelectSelfMon {
	uint16_t species;
	uint16_t item;
	uint16_t ability;
	uint16_t moves[4];
	uint8_t teraType;
	uint8_t level;
	uint8_t type1;
	uint8_t type2;
	uint16_t stats[6];
	uint8_t gimmickFlags;
	uint8_t pad;
};

struct PoketopiaAiSelectOppMon {
	uint16_t species;
	uint8_t type1;
	uint8_t type2;
	uint8_t typeDisplayPolicy;
	uint8_t level;
	uint8_t pad[2];
};

/*
 * 464-byte HPTB v1.1 synchronous host RPC packet for AI Team Selection.
 * Mirrors emerald-poketopia include/custom/mgba_ext.h byte-for-byte.
 * Host reads inputs and writes outStatus..outPlansEvaluated and
 * outExtFlags/outGimmickPlan back into EWRAM without modifying overlay
 * visibility or activeScreen.
 */
struct PoketopiaAiOppOtsMon {
	uint16_t item;
	uint16_t ability;
	uint16_t moves[4];
	uint8_t teraType;
	uint8_t nature;
	uint8_t gimmickFlags;
	uint8_t flags;
};

struct PoketopiaAiSelectPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t commandId;
	uint32_t sequence;
	uint8_t format;
	uint8_t selfCount;
	uint8_t oppCount;
	uint8_t pickCount;

	uint8_t hintCoreMask;
	uint8_t aceReserveLast;
	uint8_t outStatus;
	uint8_t outCount;
	uint8_t outIndices[6];
	uint8_t allowedGimmickMask;
	uint8_t balanceModeMask; /* 0x01B: CustomBalance_GetActiveModeMask() (bits 0..5) */
	uint32_t outDetectedSelfCombo;
	uint32_t outDetectedOppCombo;
	int32_t outBestScore;
	int32_t outWorstScore;
	uint16_t outPlansEvaluated;
	uint8_t outExtFlags;
	uint8_t selectionContext; /* 0x02F: POKE_AI_SELECT_CTX_* (0 = deterministic rank-1) */

	struct PoketopiaAiSelectSelfMon selfParty[6];
	struct PoketopiaAiSelectOppMon oppParty[6];
	struct PoketopiaAiGimmickPlan outGimmickPlan;
	uint32_t selectionSeed;          /* 0x128: Non-zero seed for close-margin weighted selection */
	uint8_t outSelectedRank;         /* 0x12C: Host write-back selected variant rank (0..2) */
	uint8_t outVariantCount;         /* 0x12D: Host write-back eligible close-margin count (1..3) */
	uint8_t selfPassiveEligibleMask; /* 0x12E: AI-side 6-mon passive mask (bit 7 = explicit valid) */
	uint8_t oppPassiveEligibleMask;  /* 0x12F: Player-side 6-mon passive mask (bit 7 = explicit valid) */
	uint8_t selfDecoyMask;           /* 0x130: AI-side 6-mon bluff/decoy mask (bit 7 = explicit valid) */
	uint8_t sheetFlags;              /* 0x131: bit 0=OPEN_SHEET, bit 1=BO3, bits 2..3=gameIndex */
	uint8_t bo3PrevOppPickedMask;    /* 0x132: Publicly observed opp slots brought in prior BO3 game(s) */
	uint8_t bo3PrevOppLeadMask;      /* 0x133: Publicly observed opp slots led in prior BO3 game */
	struct PoketopiaAiOppOtsMon oppOts[6]; /* 0x134..0x193: Exact OTS slots (no EV/IV stats) */
	uint8_t reservedTail[60];
};

static_assert(sizeof(struct PoketopiaAiOppOtsMon) == 16, "PoketopiaAiOppOtsMon ABI size must be 16 B");
static_assert(sizeof(struct PoketopiaAiGimmickPlan) == 8, "PoketopiaAiGimmickPlan ABI size must be 8 B");
static_assert(sizeof(struct PoketopiaAiSelectSelfMon) == 32, "PoketopiaAiSelectSelfMon ABI size must be 32 B");
static_assert(sizeof(struct PoketopiaAiSelectOppMon) == 8, "PoketopiaAiSelectOppMon ABI size must be 8 B");
static_assert(sizeof(struct PoketopiaAiSelectPacket) == 464, "PoketopiaAiSelectPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaAiSelectPacket, balanceModeMask) == 0x01B, "HPTB balanceModeMask offset must match ROM (0x01B)");
static_assert(offsetof(struct PoketopiaAiSelectPacket, selectionContext) == 0x02F, "HPTB selectionContext offset must match ROM (0x02F)");
static_assert(offsetof(struct PoketopiaAiSelectPacket, selectionSeed) == 0x128, "HPTB selectionSeed offset must match ROM (0x128)");
static_assert(offsetof(struct PoketopiaAiSelectPacket, outSelectedRank) == 0x12C, "HPTB outSelectedRank offset must match ROM (0x12C)");
static_assert(offsetof(struct PoketopiaAiSelectPacket, outVariantCount) == 0x12D, "HPTB outVariantCount offset must match ROM (0x12D)");
static_assert(offsetof(struct PoketopiaAiSelectPacket, selfPassiveEligibleMask) == 0x12E, "HPTB selfPassiveEligibleMask offset must match ROM (0x12E)");
static_assert(offsetof(struct PoketopiaAiSelectPacket, selfDecoyMask) == 0x130, "HPTB selfDecoyMask offset must match ROM (0x130)");
static_assert(offsetof(struct PoketopiaAiSelectPacket, sheetFlags) == 0x131, "HPTB sheetFlags offset must match ROM (0x131)");
static_assert(offsetof(struct PoketopiaAiSelectPacket, oppOts) == 0x134, "HPTB oppOts offset must match ROM (0x134)");

enum PoketopiaHomeItem {
	POKE_HOME_ITEM_COLOSSEUM = 0,
	POKE_HOME_ITEM_SCOUT     = 1,
	POKE_HOME_ITEM_TRAINING  = 2,
	POKE_HOME_ITEM_TEAMS     = 3,
	POKE_HOME_ITEM_ORGANIZE  = 4,
	POKE_HOME_ITEM_SHOP      = 5,
	POKE_HOME_ITEM_RECORDS   = 6,
	POKE_HOME_ITEM_OPTIONS   = 7,
	POKE_HOME_ITEM_SAVE      = 8,
	POKE_HOME_ITEM_FIELD     = 9,
	POKE_HOME_ITEM_POKEDEX   = 10,
	POKE_HOME_ITEM_COUNT     = 11,
};

enum PoketopiaHomePageMode {
	POKE_HOME_PAGE_TOP   = 0,
	POKE_HOME_PAGE_PREP  = 1,
	POKE_HOME_PAGE_OTHER = 2,
	POKE_HOME_PAGE_COUNT = 3,
};

enum PoketopiaHomeTopSlot {
	POKE_HOME_TOP_COLOSSEUM = 0,
	POKE_HOME_TOP_PREP      = 1,
	POKE_HOME_TOP_QUEST     = 2,
	POKE_HOME_TOP_OTHER     = 3,
	POKE_HOME_TOP_COUNT     = 4,
};

enum PoketopiaHomePrepSlot {
	POKE_HOME_PREP_SCOUT    = 0,
	POKE_HOME_PREP_TRAINING = 1,
	POKE_HOME_PREP_TEAMS    = 2,
	POKE_HOME_PREP_ORGANIZE = 3,
	POKE_HOME_PREP_SHOP     = 4,
	POKE_HOME_PREP_POKEDEX  = 5,
	POKE_HOME_PREP_COUNT    = 6,
};

enum PoketopiaHomeOtherSlot {
	POKE_HOME_OTHER_RECORDS = 0,
	POKE_HOME_OTHER_OPTIONS = 1,
	POKE_HOME_OTHER_SAVE    = 2,
	POKE_HOME_OTHER_FIELD   = 3,
	POKE_HOME_OTHER_COUNT   = 4,
};

enum PoketopiaHomeModal {
	POKE_HOME_MODAL_NONE          = 0,
	POKE_HOME_MODAL_SAVE_CONFIRM  = 1,
	POKE_HOME_MODAL_ORGANIZE_PICK = 2,
	POKE_HOME_MODAL_FIELD_CONFIRM = 3,
	POKE_HOME_MODAL_SAVE_WRITING  = 4,
	POKE_HOME_MODAL_SAVE_DONE     = 5,
	POKE_HOME_MODAL_SAVE_ERROR    = 6,
};

enum PoketopiaHomeStatusCode {
	POKE_HOME_STATUS_NONE = 0,
	POKE_HOME_STATUS_OK   = 1,
	POKE_HOME_STATUS_ERR  = 2,
};

struct PoketopiaHomeMonSlot {
	uint16_t species;
	uint16_t heldItem;
	uint8_t level;
	uint8_t type1;
	uint8_t type2;
	uint8_t teraType;
	uint8_t hpPercent;
	uint8_t status1Code;
	uint8_t isShiny;
	uint8_t reserved;
};

#define POKE_HOME_ANIM_GOAL_POP       (1u << 0)
#define POKE_HOME_ANIM_OPENING_REWARD (1u << 1)
#define POKE_HOME_ANIM_STAGE_UNLOCK   (1u << 2)
#define POKE_HOME_GOAL_COUNT          6u

/*
 * 464-byte HPTC v1 720x480 Poketopia Home Hub dashboard packet mirrored
 * symmetrically with emerald-poketopia include/custom/mgba_ext.h.
 */
struct PoketopiaHomePacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint8_t cursor;
	uint8_t modalKind;
	uint8_t modalCursor;
	uint8_t previewSource;
	uint8_t previewCount;
	uint8_t trainerGender;
	uint8_t omniRingOwned;
	uint8_t sandboxUnlocked;
	uint8_t freeFlagsMask;
	uint8_t cupsUnlockedMask;
	uint8_t cupsClearedStdMask;
	uint8_t cupsClearedMasterMask;
	uint8_t scoutUnlockedTier;
	uint8_t teamCountConfigured;
	uint8_t playTimeMinutes;
	uint8_t statusCode;

	uint32_t playerMoney;
	uint16_t playerBp;
	uint16_t totalWins;
	uint16_t currentStreak;
	uint16_t totalClears;
	uint16_t pcMonCount;
	uint16_t playTimeHours;

	uint8_t trainerNameUtf8[16];
	uint8_t statusUtf8[64];
	struct PoketopiaHomeMonSlot previewMons[6];
	uint16_t unlockedItemsMask;
	uint16_t poketopiaRating;
	uint8_t homeStage;
	uint8_t goalCompletedMask;
	uint8_t nextGoalId;
	uint8_t poketopiaRankTier;
	uint8_t animHintFlags;
	uint8_t questCompletedCount;
	uint8_t questActiveTotal;
	uint8_t questClaimableCount;
	uint8_t questCompletionPercent;
	uint8_t questFeaturedId;
	uint8_t questFeaturedState;
	uint8_t pageMode;
	uint8_t subCursor;
	uint8_t trainingPickActive;
	uint8_t trainingPickCursor;
	uint8_t cupsUnlockedMaskHi;      /* 0x0D7: cups[8..15] unlocked mask (bit 0 = Prism) */
	uint8_t cupsClearedStdMaskHi;    /* 0x0D8: cups[8..15] Standard+ cleared mask */
	uint8_t cupsClearedMasterMaskHi; /* 0x0D9: cups[8..15] Master cleared mask */
	uint8_t reserved[246];
};

static_assert(sizeof(struct PoketopiaHomeMonSlot) == 12, "PoketopiaHomeMonSlot ABI size must be 12 B");
static_assert(sizeof(struct PoketopiaHomePacket) == 464, "PoketopiaHomePacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaHomePacket, pageMode) == 0x0D3, "HPTC pageMode offset must match ROM (0x0D3)");
static_assert(offsetof(struct PoketopiaHomePacket, subCursor) == 0x0D4, "HPTC subCursor offset must match ROM (0x0D4)");
static_assert(offsetof(struct PoketopiaHomePacket, trainingPickActive) == 0x0D5, "HPTC trainingPickActive offset must match ROM (0x0D5)");
static_assert(offsetof(struct PoketopiaHomePacket, cupsUnlockedMaskHi) == 0x0D7, "HPTC cupsUnlockedMaskHi offset must match ROM (0x0D7)");

enum PoketopiaBoxPane {
	POKE_BOX_PANE_BOX   = 0,
	POKE_BOX_PANE_PARTY = 1,
};

enum PoketopiaBoxModal {
	POKE_BOX_MODAL_NONE            = 0,
	POKE_BOX_MODAL_ACTION_MENU     = 1,
	POKE_BOX_MODAL_SORT_FILTER     = 2,
	POKE_BOX_MODAL_RELEASE_CONFIRM = 3,
	POKE_BOX_MODAL_ASSIST          = 4,
};

enum PoketopiaBoxAssistItem {
	POKE_BOX_ASSIST_AUTO_BALANCED = 0,
	POKE_BOX_ASSIST_AUTO_BST      = 1,
	POKE_BOX_ASSIST_KANTO_RECALL  = 2,
	POKE_BOX_ASSIST_SPARRING      = 3,
	POKE_BOX_ASSIST_COUNT         = 4,
};

#define POKE_BOX_ASSIST_FLAG_KANTO_OK    (1u << 0)
#define POKE_BOX_ASSIST_FLAG_SPARRING_OK (1u << 1)

enum PoketopiaBoxActionItem {
	POKE_BOX_ACT_MOVE        = 0,
	POKE_BOX_ACT_TRANSFER    = 1,
	POKE_BOX_ACT_STATUS_HPT3 = 2,
	POKE_BOX_ACT_MOVES_HPT4  = 3,
	POKE_BOX_ACT_ITEMS_HPTM  = 4,
	POKE_BOX_ACT_SORT_FILTER = 5,
	POKE_BOX_ACT_ASSIST      = 6,
	POKE_BOX_ACT_RELEASE     = 7,
	POKE_BOX_ACT_COUNT       = 8,
};

enum PoketopiaBoxFilterAttr {
	POKE_BOX_FILTER_ALL         = 0,
	POKE_BOX_FILTER_TEAM        = 1,
	POKE_BOX_FILTER_ITEM        = 2,
	POKE_BOX_FILTER_SHINY       = 3,
	POKE_BOX_FILTER_TERA_CUSTOM = 4,
	POKE_BOX_FILTER_SPECIAL     = 5,
	POKE_BOX_FILTER_ATTR_COUNT  = 6,
};

enum PoketopiaBoxSortMode {
	POKE_BOX_SORT_DEX_ASC    = 0,
	POKE_BOX_SORT_LEVEL_DESC = 1,
	POKE_BOX_SORT_TYPE       = 2,
	POKE_BOX_SORT_BST_DESC   = 3,
	POKE_BOX_SORT_SHINY_TEAM = 4,
	POKE_BOX_SORT_COST_DESC  = 5,
	POKE_BOX_SORT_COST_ASC   = 6,
	POKE_BOX_SORT_COUNT      = 7,
};

enum PoketopiaBoxStatusCode {
	POKE_BOX_STATUS_NONE = 0,
	POKE_BOX_STATUS_OK   = 1,
	POKE_BOX_STATUS_ERR  = 2,
};

#define POKE_BOX_CELL_FLAG_EGG          (1u << 0)
#define POKE_BOX_CELL_FLAG_SHINY        (1u << 1)
#define POKE_BOX_CELL_FLAG_FILTER_MATCH (1u << 2)
#define POKE_BOX_CELL_FLAG_HOLDING_SRC  (1u << 3)
#define POKE_BOX_CELL_FLAG_FAINTED      (1u << 4)

#define POKE_BOX_FOCUS_FLAG_EGG         (1u << 0)
#define POKE_BOX_FOCUS_FLAG_SHINY       (1u << 1)
#define POKE_BOX_FOCUS_FLAG_FROM_PARTY  (1u << 2)
#define POKE_BOX_FOCUS_FLAG_CAN_RELEASE (1u << 3)

struct PoketopiaBoxCell {
	uint16_t species;
	uint16_t heldItem;
	uint8_t level;
	uint8_t teamMask;
	uint8_t flags;
	uint8_t teraType;
};

/*
 * 464-byte HPTD v1 720x480 HD Pokemon Box & Party Organizer packet mirrored
 * symmetrically with emerald-poketopia include/custom/mgba_ext.h.
 */
struct PoketopiaBoxUiPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint8_t pane;
	uint8_t boxId;
	uint8_t boxCursor;
	uint8_t partyCursor;
	uint8_t partyCount;
	uint8_t boxCount;
	uint8_t boxOccupiedCount;
	uint8_t boxMatchCount;
	uint8_t modalKind;
	uint8_t modalCursor;
	uint8_t holdingActive;
	uint8_t holdingPane;
	uint8_t holdingBoxId;
	uint8_t holdingSlot;
	uint16_t holdingSpecies;
	uint8_t filterType;
	uint8_t filterAttr;
	uint8_t sortMode;
	uint8_t statusCode;
	uint16_t totalPcMons;
	uint16_t totalMatchedMons;

	uint16_t boxMatchMask;
	uint16_t holdingHeldItem;
	uint8_t boxNameUtf8[16];
	uint8_t statusUtf8[60];

	struct PoketopiaBoxCell partyCells[6];
	struct PoketopiaBoxCell boxCells[POKE_EDITOR_BOX_SLOTS];
	struct PoketopiaPreviewMon focusedMon;

	uint8_t focusedNature;
	uint8_t focusedGender;
	uint8_t focusedBall;
	uint8_t focusedTeamMask;
	uint16_t focusedEvTotal;
	uint8_t focusedFlags;
	uint8_t focusedEvMode;
	uint8_t assistCursor;
	uint8_t sparringFormat;
	uint8_t assistFlags;
	uint8_t filterRank;      /* 0 = ALL, 1..9 = macro F..EX */
	uint8_t balanceModeMask; /* 0x1C0: CustomBalance_GetActiveModeMask() (bits 0..5) */
	uint8_t reserved[15];
};

static_assert(sizeof(struct PoketopiaBoxCell) == 8, "PoketopiaBoxCell ABI size must be 8 B");
static_assert(sizeof(struct PoketopiaBoxUiPacket) == 464, "PoketopiaBoxUiPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaBoxUiPacket, balanceModeMask) == 0x1C0, "HPTD balanceModeMask offset must match ROM (0x1C0)");

/* -------------------------------------------------------------------------
 * HPTE v1 (0x000E, 464 B): 720x480 HD Quest Board & Reward Claim UI
 * HPTF v1 (0x000F, 64 B): Non-blocking top-right cascade quest toast overlay
 * ------------------------------------------------------------------------- */

#define POKE_QUEST_UI_VISIBLE_ROWS  7u
#define POKE_QUEST_UI_TAB_COUNT     7u
#define POKE_QUEST_TOAST_MAX        8u
#define POKE_QUEST_TOAST_QUEUE_CAP  16u

enum PoketopiaQuestUiTab {
	POKE_QUEST_TAB_CLAIMABLE = 0,
	POKE_QUEST_TAB_ALL       = 1,
	POKE_QUEST_TAB_MAIN      = 2,
	POKE_QUEST_TAB_FACILITY  = 3,
	POKE_QUEST_TAB_TRAINING  = 4,
	POKE_QUEST_TAB_CHALLENGE = 5,
	POKE_QUEST_TAB_MILESTONE = 6,
};

enum PoketopiaQuestState {
	POKE_QUEST_STATE_LOCKED    = 0,
	POKE_QUEST_STATE_ACTIVE    = 1,
	POKE_QUEST_STATE_CLAIMABLE = 2,
	POKE_QUEST_STATE_COMPLETED = 3,
};

enum PoketopiaQuestUiStatusCode {
	POKE_QUEST_UI_STATUS_NONE  = 0,
	POKE_QUEST_UI_STATUS_OK    = 1,
	POKE_QUEST_UI_STATUS_ERR   = 2,
	POKE_QUEST_UI_STATUS_CLAIM = 3,
};

struct PoketopiaQuestRow {
	uint8_t questId;
	uint8_t category;
	uint8_t state;
	uint8_t percent;
	uint16_t currentValue;
	uint16_t targetValue;
	uint16_t rewardBp;
	uint8_t isPinned;
	uint8_t hasUnlock;
};

struct PoketopiaQuestDetail {
	uint8_t questId;
	uint8_t category;
	uint8_t state;
	uint8_t percent;
	uint8_t prereqQuestId;
	uint8_t prereqCompleted;
	uint8_t isPinned;
	uint8_t hasUnlockReward;
	uint16_t currentValue;
	uint16_t targetValue;
	uint16_t rewardBp;
	uint16_t rewardMoneyHundred;
	uint32_t rewardUnlockBit;
};

struct PoketopiaQuestUiPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint32_t playerMoney;
	uint32_t lifetimeQuestBp;
	uint32_t lifetimeQuestMoney;
	uint16_t playerBp;
	uint16_t lastClaimedBp;
	uint32_t lastClaimedMoney;

	uint8_t tab;
	uint8_t cursor;
	uint8_t scrollOffset;
	uint8_t visibleCount;
	uint8_t filteredTotal;
	uint8_t totalActiveQuests;
	uint8_t totalCompleted;
	uint8_t totalClaimable;
	uint8_t completionPercent;
	uint8_t pinnedQuestId;
	uint8_t statusCode;
	uint8_t lastClaimedCount;
	uint8_t tabCounts[POKE_QUEST_UI_TAB_COUNT];
	uint8_t pad0;

	struct PoketopiaQuestDetail focused;
	struct PoketopiaQuestRow rows[POKE_QUEST_UI_VISIBLE_ROWS];
	uint8_t statusUtf8[64];
	uint8_t reserved[244];
};

static_assert(sizeof(struct PoketopiaQuestRow) == 12, "PoketopiaQuestRow ABI size must be 12 B");
static_assert(sizeof(struct PoketopiaQuestDetail) == 20, "PoketopiaQuestDetail ABI size must be 20 B");
static_assert(sizeof(struct PoketopiaQuestUiPacket) == 464, "PoketopiaQuestUiPacket ABI size must be 464 B");

struct PoketopiaQuestToastPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint16_t batchSeq;
	uint8_t count;
	uint8_t totalClaimable;
	uint16_t completedCount;
	uint16_t totalActiveQuests;
	uint8_t questIds[POKE_QUEST_TOAST_MAX];
	uint8_t categories[POKE_QUEST_TOAST_MAX];
	uint16_t rewardBp[POKE_QUEST_TOAST_MAX];
	uint16_t rewardMoneyHundred[POKE_QUEST_TOAST_MAX];
};

static_assert(sizeof(struct PoketopiaQuestToastPacket) == 64, "PoketopiaQuestToastPacket ABI size must be 64 B");

struct PoketopiaQuestToastItem {
	uint8_t questId;
	uint8_t category;
	uint16_t rewardBp;
	uint16_t rewardMoneyHundred;
	uint8_t chainIndex;
	uint8_t chainTotal;
	uint8_t totalClaimable;
	uint16_t completedCount;
	uint16_t totalActiveQuests;
};

/* -------------------------------------------------------------------------
 * HPTG v1 (0x0010, 464 B): Non-modal 720x480 HD Japanese Battle Message Box
 * ------------------------------------------------------------------------- */

#define POKE_BMSG_FLAG_IS_DOUBLES     (1u << 0)
#define POKE_BMSG_FLAG_IS_WILD        (1u << 1)
#define POKE_BMSG_FLAG_IS_COLOSSEUM   (1u << 2)
#define POKE_BMSG_FLAG_WAITING_KEY    (1u << 3)
#define POKE_BMSG_FLAG_INSTANT_SPEED  (1u << 4)
#define POKE_BMSG_FLAG_IS_LINK        (1u << 5)
#define POKE_BMSG_FLAG_FALLBACK_ONLY  (1u << 6)
#define POKE_BMSG_FLAG_IN_BATTLE      (1u << 7)

#define POKE_BMSG_MON_PRESENT         (1u << 0)
#define POKE_BMSG_MON_IS_OPPONENT     (1u << 1)
#define POKE_BMSG_MON_IS_WILD         (1u << 2)
#define POKE_BMSG_MON_HAS_CUSTOM_NICK (1u << 3)

#define POKE_BMSG_EFF_NONE            0u
#define POKE_BMSG_EFF_SUPER_2X        1u
#define POKE_BMSG_EFF_SUPER_4X        2u
#define POKE_BMSG_EFF_NVE_HALF        3u
#define POKE_BMSG_EFF_NVE_QUARTER     4u

#define POKE_BMSG_BUFF_NONE           0u
#define POKE_BMSG_BUFF_STRING         1u
#define POKE_BMSG_BUFF_NUMBER         2u
#define POKE_BMSG_BUFF_MOVE           3u
#define POKE_BMSG_BUFF_TYPE           4u
#define POKE_BMSG_BUFF_MON_PREFIX     5u
#define POKE_BMSG_BUFF_MON_PLAIN      6u
#define POKE_BMSG_BUFF_STAT           7u
#define POKE_BMSG_BUFF_SPECIES        8u
#define POKE_BMSG_BUFF_FLAVOR         9u
#define POKE_BMSG_BUFF_ABILITY        10u
#define POKE_BMSG_BUFF_ITEM           11u
#define POKE_BMSG_BUFF_STATUS         12u
#define POKE_BMSG_BUFF_RAW_TEXT       13u

#define POKE_BATTLE_LOG_CAP           32u

struct PoketopiaBattleMsgMon {
	uint16_t species;
	uint8_t sideFlags;
	uint8_t reserved;
	uint8_t nickUtf8[20];
};

struct PoketopiaBattleMsgBuff {
	uint8_t kind;
	uint8_t flags;
	uint16_t val0;
	int32_t numVal;
	uint8_t textUtf8[24];
};

struct PoketopiaBattleMsgPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint8_t visible;
	uint8_t flags;
	uint8_t textSpeed;
	uint8_t effTier;
	uint16_t stringId;
	uint16_t subVariant;
	uint8_t atkSlot;
	uint8_t defSlot;
	uint8_t effSlot;
	uint8_t scrSlot;
	uint8_t msgSlot;
	uint8_t moveType;
	uint16_t currentMove;
	uint16_t lastMove;
	uint16_t lastItem;

	uint16_t lastAbility;
	uint16_t battlerAbilities[4];
	uint16_t trainer1Class;
	uint16_t trainer2Class;
	uint16_t partnerClass;

	struct PoketopiaBattleMsgMon battlers[4];
	struct PoketopiaBattleMsgBuff buffs[3];

	uint8_t trainer1Utf8[32];
	uint8_t trainer2Utf8[24];
	uint8_t playerUtf8[20];
	uint8_t fallbackAscii[136];
	uint8_t pageIndex;
	uint8_t totalPages;
	uint8_t reserved[10];
};

static_assert(sizeof(struct PoketopiaBattleMsgMon) == 24, "PoketopiaBattleMsgMon ABI size must be 24 B");
static_assert(sizeof(struct PoketopiaBattleMsgBuff) == 32, "PoketopiaBattleMsgBuff ABI size must be 32 B");
static_assert(sizeof(struct PoketopiaBattleMsgPacket) == 464, "PoketopiaBattleMsgPacket ABI size must be 464 B");

#define POKE_OPTION_MAX_ITEMS        48u
#define POKE_OPTION_HD_VISIBLE_ROWS  8u
#define POKE_OPTION_FLAG_DIRTY       (1u << 0)

struct PoketopiaOptionPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint8_t category;
	uint8_t cursor;
	uint8_t scrollOffset;
	uint8_t itemCount;
	uint8_t visibleRows;
	uint8_t windowFrameType;
	uint8_t flags;
	uint8_t pad0;

	uint8_t entryIds[POKE_OPTION_MAX_ITEMS];
	uint8_t choices[POKE_OPTION_MAX_ITEMS];
	uint8_t choiceCounts[POKE_OPTION_MAX_ITEMS];
	uint8_t categories[POKE_OPTION_MAX_ITEMS];

	uint8_t reserved[252];
};

static_assert(sizeof(struct PoketopiaOptionPacket) == 464, "PoketopiaOptionPacket ABI size must be 464 B");

#define POKE_SUMMARY_PAGE_INFO        0u
#define POKE_SUMMARY_PAGE_MOVES       1u
#define POKE_SUMMARY_FLAG_IS_BOX_MON   (1u << 0)
#define POKE_SUMMARY_FLAG_IS_EGG       (1u << 1)
#define POKE_SUMMARY_FLAG_IS_SHINY     (1u << 2)
#define POKE_SUMMARY_FLAG_CAN_REORDER  (1u << 3)
#define POKE_SUMMARY_FLAG_CHAMPIONS_EV (1u << 4)
#define POKE_SUMMARY_FLAG_IV_LOCKED    (1u << 5)
#define POKE_SUMMARY_FLAG_LV_LOCKED    (1u << 6)
#define POKE_SUMMARY_FLAG_GMAX_FACTOR  (1u << 7)

struct PoketopiaSummaryMove {
	uint16_t moveId;
	uint8_t pp;
	uint8_t maxPp;
	uint8_t moveType;
	uint8_t category;
	uint8_t power;
	uint8_t accuracy;
};

struct PoketopiaSummaryPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint8_t mode;
	uint8_t page;
	uint8_t monIndex;
	uint8_t monCount;
	uint8_t monOrdinal;
	uint8_t moveCursor;
	uint8_t swapSrcSlot;
	uint8_t flags;

	uint16_t species;
	uint16_t heldItem;
	uint16_t abilityId;
	uint16_t hp;
	uint16_t maxHp;
	uint16_t dexNum;

	uint32_t personality;
	uint32_t otId;
	uint32_t experience;
	uint32_t expToNextLevel;

	uint8_t level;
	uint8_t gender;
	uint8_t pokeball;
	uint8_t type1;
	uint8_t type2;
	uint8_t teraType;
	uint8_t effectiveNature;
	uint8_t birthNature;
	uint8_t abilitySlot;
	uint8_t friendship;
	uint8_t dynamaxLevel;
	uint8_t statusAilment;
	uint8_t metLevel;
	uint8_t metLocation;
	uint8_t moveCount;
	uint8_t speciesRankTier; /* Fine 16-level tier index 0..15 (F..EX) */

	uint16_t stats[6];
	uint8_t evs[6];
	uint8_t ivs[6];
	uint8_t baseStats[6];
	uint16_t evTotal;

	struct PoketopiaSummaryMove moves[4];
	uint8_t nicknameUtf8[24];
	uint8_t otNameUtf8[16];
	uint8_t statusUtf8[64];
	uint8_t speciesCostQuarter; /* Context-aware cup species cost in 0.25 units */ /* 0x0E8: Relative species cost in 0.25 units */
	uint8_t balanceModeMask;    /* 0x0E9: CustomBalance_GetActiveModeMask() (bits 0..5) */
	uint16_t passiveAbility;    /* 0x0EA: Effective species passive (0 when Egg/OFF/duplicate) */
	uint8_t passiveExp;         /* 0x0EC: Current 6-bit passive unlock EXP [0..63] */
	uint8_t passiveExpReq;      /* 0x0ED: Required passive unlock EXP [4..60] */
	uint8_t passiveFlags;       /* 0x0EE: POKE_PASSIVE_FLAG_* */
	uint8_t reserved[225];      /* 0x0EF: Explicit zero padding to exact 464 B */
};

static_assert(sizeof(struct PoketopiaSummaryMove) == 8, "PoketopiaSummaryMove ABI size must be 8 B");
static_assert(sizeof(struct PoketopiaSummaryPacket) == 464, "PoketopiaSummaryPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaSummaryPacket, balanceModeMask) == 0x0E9, "HPTI balanceModeMask offset must match ROM (0x0E9)");
static_assert(offsetof(struct PoketopiaSummaryPacket, passiveAbility) == 0x0EA, "HPTI passiveAbility offset must match ROM (0x0EA)");
static_assert(offsetof(struct PoketopiaSummaryPacket, passiveExp) == 0x0EC, "HPTI passiveExp offset must match ROM (0x0EC)");

/* =========================================================================
 * HPTJ v1 (0x0013) — 720x480 HD Colosseum Party Picker Packet (464 B)
 * ========================================================================= */

#define POKE_PICKER_MAX_ROWS            8u

#define POKE_PICKER_FLAG_RENTAL_ONLY    (1u << 0)
#define POKE_PICKER_FLAG_CAN_EDIT       (1u << 1)
#define POKE_PICKER_FLAG_CAN_SHOP       (1u << 2)
#define POKE_PICKER_FLAG_CAN_INSPECT    (1u << 3)
#define POKE_PICKER_FLAG_ACTIVE_EQ      (1u << 4)
#define POKE_PICKER_FLAG_OWN_ONLY       (1u << 5)
#define POKE_PICKER_FLAG_FAQ_OPEN       (1u << 6)
#define POKE_PICKER_FLAG_FAQ_FIRST      (1u << 7)

#define POKE_PICKER_ROW_FLAG_VALID      (1u << 0)
#define POKE_PICKER_ROW_FLAG_LOCKED     (1u << 1)
#define POKE_PICKER_ROW_FLAG_INELIGIBLE (1u << 2)
#define POKE_PICKER_ROW_FLAG_EQUIPPED   (1u << 3)
#define POKE_PICKER_ROW_FLAG_EMPTY      (1u << 4)

#define POKE_PICKER_GIMMICK_MEGA        (1u << 0)
#define POKE_PICKER_GIMMICK_Z_MOVE      (1u << 1)
#define POKE_PICKER_GIMMICK_DYNAMAX     (1u << 2)
#define POKE_PICKER_GIMMICK_TERA        (1u << 3)

struct PoketopiaPartyPickerRow {
	uint16_t species[6];
	uint8_t monCount;
	uint8_t rowFlags;
	uint8_t ruleTierOrViolation;
	uint8_t bpCostOrItemCount;
};

struct PoketopiaPartyPickerMon {
	uint16_t species;
	uint16_t heldItem;
	uint8_t type1;
	uint8_t type2;
	uint8_t teraType;
	uint8_t level;
	uint8_t gimmickFlags;
	uint8_t speciesCostQuarter; /* Context-aware cup species cost in 0.25 units */
	uint16_t abilityId;
};

struct PoketopiaPartyPickerPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;

	uint8_t cupId;
	uint8_t format;
	uint8_t category;
	uint8_t listCursor;
	uint8_t rowCount;
	uint8_t activeSource;
	uint8_t activeIndex;
	uint8_t flags;

	uint8_t focusedValid;
	uint8_t focusedViolation;
	uint8_t focusedMonCount;
	uint8_t focusedItemCount;
	uint8_t teamConfiguredCount;
	uint8_t rentalUsableCount;
	uint8_t partyMonCount;
	uint8_t teamsUnlocked;

	uint16_t battlePoints;
	uint16_t totalCostQuarter;

	struct PoketopiaPartyPickerRow rows[POKE_PICKER_MAX_ROWS];
	struct PoketopiaPartyPickerMon focusedMons[6];
	uint8_t focusedTitleUtf8[48];
	uint8_t conceptUtf8[96];
	uint8_t statusUtf8[64];
	uint8_t focusedSlotNgMask[6];
	uint8_t focusedSlotDupGroup[6];
	uint8_t focusedPartyNgMask;
	uint8_t focusedNgIssueCount;
	uint16_t focusedOffendingMove;
	uint8_t reserved[8];
};

static_assert(sizeof(struct PoketopiaPartyPickerRow) == 16, "PoketopiaPartyPickerRow ABI size must be 16 B");
static_assert(sizeof(struct PoketopiaPartyPickerMon) == 12, "PoketopiaPartyPickerMon ABI size must be 12 B");
static_assert(sizeof(struct PoketopiaPartyPickerPacket) == 464, "PoketopiaPartyPickerPacket ABI size must be 464 B");

/* =========================================================================
 * HPTK v1 (0x0015) — 720x480 Unified HD Poketopia Pokedex Packet (464 B)
 * ========================================================================= */

#define POKE_DEX_LIST_VISIBLE   10u
#define POKE_DEX_MOVES_VISIBLE  8u
#define POKE_DEX_EVOS_MAX       8u
#define POKE_DEX_FORMS_MAX      12u
#define POKE_DEX_RULE_AXES      5u
#define POKE_DEX_GIMMICK_AXES   6u
#define POKE_DEX_TYPE_CHART_LEN 20u

enum PoketopiaPokedexMode {
	POKE_DEX_MODE_FULL              = 0,
	POKE_DEX_MODE_TRAINING_JUMP     = 1,
	POKE_DEX_MODE_BATTLE_RESTRICTED = 2,
};

enum PoketopiaPokedexFocusPane {
	POKE_DEX_FOCUS_LIST   = 0,
	POKE_DEX_FOCUS_DETAIL = 1,
};

enum PoketopiaPokedexTab {
	POKE_DEX_TAB_STATS_ABILITIES = 0,
	POKE_DEX_TAB_MOVES           = 1,
	POKE_DEX_TAB_EVO_FORMS       = 2,
	POKE_DEX_TAB_COUNT           = 3,
};

enum PoketopiaPokedexSortMode {
	POKE_DEX_SORT_NATDEX    = 0,
	POKE_DEX_SORT_RANK_DESC = 1,
	POKE_DEX_SORT_BST_DESC  = 2,
};

enum PoketopiaPokedexRuleAxis {
	POKE_DEX_RULE_ANCHOR     = 0,
	POKE_DEX_RULE_SINGLES    = 1,
	POKE_DEX_RULE_DOUBLES    = 2,
	POKE_DEX_RULE_S_INVERSE  = 3,
	POKE_DEX_RULE_D_INVERSE  = 4,
};

enum PoketopiaPokedexGimmickAxis {
	POKE_DEX_GIMMICK_ALL     = 0,
	POKE_DEX_GIMMICK_MEGA    = 1,
	POKE_DEX_GIMMICK_ZMOVE   = 2,
	POKE_DEX_GIMMICK_DYNAMAX = 3,
	POKE_DEX_GIMMICK_TERA    = 4,
	POKE_DEX_GIMMICK_NONE    = 5,
};

#define POKE_DEX_FLAG_DRAFT_DIRTY        (1u << 0)
#define POKE_DEX_FLAG_CONFIRM_HOME_OPEN  (1u << 1)
#define POKE_DEX_FLAG_CONFIRM_HOME_YES   (1u << 2)
#define POKE_DEX_FLAG_MOVE_DETAIL_OPEN   (1u << 3)
#define POKE_DEX_FLAG_PASSIVE_TOGGLE_ON  (1u << 4)
#define POKE_DEX_FLAG_PASSIVE_UNLOCKED   (1u << 5)
#define POKE_DEX_FLAG_CAN_RETURN_HOME    (1u << 6)
#define POKE_DEX_FLAG_HAS_EVO_HISTORY    (1u << 7)

/* Per-species active Balance modification breakdown bitmask (modMask in listRows, evos, forms, currentModMask). */
#define POKE_DEX_MOD_STATS               (1u << 0)
#define POKE_DEX_MOD_TYPES               (1u << 1)
#define POKE_DEX_MOD_ABILITIES           (1u << 2)
#define POKE_DEX_MOD_BONUS_MOVES         (1u << 3)
#define POKE_DEX_MOD_FORM_CHANGE         (1u << 4)

/* Active vanilla-ability spec modification bitmask for Tab 0 slots (PoketopiaPokedexPacket.abilitySpecModMask). */
#define POKE_DEX_ABSPEC_SLOT0            (1u << 0)
#define POKE_DEX_ABSPEC_SLOT1            (1u << 1)
#define POKE_DEX_ABSPEC_HIDDEN           (1u << 2)
#define POKE_DEX_ABSPEC_PASSIVE          (1u << 3)

#define POKE_DEX_ROW_ORIGIN_MON          (1u << 0)
#define POKE_DEX_ROW_BALANCE_MOD         (1u << 1)
#define POKE_DEX_ROW_OPPONENT_SIDE       (1u << 2)
#define POKE_DEX_ROW_SCOUT_ELIGIBLE      (1u << 3)
#define POKE_DEX_ROW_PRE_EVO_ALLOW       (1u << 4)
#define POKE_DEX_ROW_HAS_FORMS           (1u << 5)

#define POKE_DEX_MMOD_BALANCE            (1u << 0)
#define POKE_DEX_MMOD_CHAMPIONS          (1u << 1)
#define POKE_DEX_MMOD_HAS_TRANSFORM      (1u << 2)
#define POKE_DEX_MMOD_HAS_SIG_ZMOVE      (1u << 3)
#define POKE_DEX_MMOD_HAS_GMAX           (1u << 4)

#define POKE_DEX_EVO_FLAG_JUMPABLE       (1u << 0)
#define POKE_DEX_EVO_FLAG_BALANCE_MOD    (1u << 1)
#define POKE_DEX_EVO_FLAG_SCOUT_ELIGIBLE (1u << 2)

#define POKE_DEX_FORM_FLAG_ACTIVE        (1u << 0)
#define POKE_DEX_FORM_FLAG_BALANCE_MOD   (1u << 1)
#define POKE_DEX_FORM_FLAG_SELECTABLE    (1u << 2)
#define POKE_DEX_FORM_MOD_SHIFT          3u

struct PoketopiaPokedexListRow {
	uint16_t species;
	uint16_t natDexNum;
	uint8_t costQuarter;
	uint8_t tier;
	uint8_t rowFlags;
	uint8_t modMask;
};

struct PoketopiaPokedexMoveRow {
	uint16_t move;
	uint8_t type;
	uint8_t category;
	uint8_t power;
	uint8_t accuracy;
	uint8_t basePp;
	int8_t priority;
	uint8_t sourceMask;
	uint8_t level;
	uint8_t modFlags;
	uint8_t zPower;
	uint16_t maxMoveId;
	uint8_t maxPower;
	uint8_t zEffect;
};

struct PoketopiaPokedexEvoEntry {
	uint16_t species;
	uint16_t natDexNum;
	uint8_t relation;
	uint8_t costQuarter;
	uint8_t tier;
	uint8_t evoFlags;
	uint8_t type1;
	uint8_t type2;
	uint8_t modMask;
	uint8_t reserved;
};

struct PoketopiaPokedexFormEntry {
	uint16_t species;
	uint16_t triggerItem;
	uint8_t formKind;
	uint8_t type1;
	uint8_t type2;
	uint8_t tier;
	uint8_t costQuarter;
	uint8_t formFlags;
	uint16_t gmaxMoveId;
};

union PoketopiaPokedexTabPayload {
	struct {
		uint8_t defEffNormal[POKE_DEX_TYPE_CHART_LEN];
		uint8_t defEffInverse[POKE_DEX_TYPE_CHART_LEN];
		uint8_t pad[208];
	} stats;

	struct {
		uint16_t totalMoves;
		uint16_t moveCursor;
		uint16_t moveScroll;
		uint8_t moveVisibleCount;
		uint8_t moveFilter;
		struct PoketopiaPokedexMoveRow visibleMoves[POKE_DEX_MOVES_VISIBLE];
		uint16_t detailSigZMove;
		uint16_t detailSigZItem;
		uint16_t detailTransformMove;
		uint16_t detailTransformItem;
		uint16_t detailTransformSpecies;
		uint8_t detailSigZPower;
		uint8_t detailVanillaPower;
		uint8_t detailVanillaAcc;
		uint8_t detailVanillaPp;
		uint8_t detailVanillaType;
		int8_t detailVanillaPriority;
		uint8_t detailZEffect;
		uint8_t detailTransformFlags;
		uint16_t detailZTypeMove;
		uint8_t pad[92];
	} moves;

	struct {
		uint8_t evoCount;
		uint8_t detailCursor;
		uint8_t formListCount;
		uint8_t formListScroll;
		struct PoketopiaPokedexEvoEntry evos[POKE_DEX_EVOS_MAX];
		struct PoketopiaPokedexFormEntry forms[POKE_DEX_FORMS_MAX];
		uint8_t formListTotal;
		uint8_t pad[3];
	} evoForms;
};

struct PoketopiaPokedexPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;
	uint8_t mode;
	uint8_t focusPane;
	uint8_t activeTab;
	uint8_t sortMode;
	uint8_t rankRuleAxis;
	uint8_t flags;
	uint8_t balanceModeMask;
	uint8_t formIndex;
	uint16_t totalListCount;
	uint16_t listCursor;
	uint16_t listScroll;
	uint16_t originSpecies;
	uint16_t currentSpecies;
	uint16_t natDexNum;

	struct PoketopiaPokedexListRow listRows[POKE_DEX_LIST_VISIBLE];

	uint8_t effStats[6];
	int8_t statDeltas[6];
	uint8_t effTypes[2];
	uint8_t vanillaTypes[2];
	uint16_t effAbilities[3];
	uint16_t vanillaAbilities[3];
	uint16_t passiveAbility;
	uint16_t height;
	uint16_t weight;
	uint16_t gmaxMoveId;
	uint16_t formTriggerItem;
	uint8_t costQuarter;
	uint8_t tier;
	uint8_t rankFlags;
	uint8_t formCount;
	uint8_t formKind;
	uint8_t gmaxMoveType;
	uint16_t baseSpecies;
	uint8_t passiveUnlockCur;
	uint8_t passiveUnlockReq;
	uint8_t ruleCosts[POKE_DEX_GIMMICK_AXES];
	uint8_t listVisibleCount;
	uint8_t rankGimmickAxis;

	union PoketopiaPokedexTabPayload tab;
	uint8_t currentModMask;
	uint8_t abilityCursor;
	uint8_t abilityDetailOpen;
	uint8_t abilitySpecModMask;
	uint8_t statusUtf8[44];
};

static_assert(sizeof(struct PoketopiaPokedexListRow) == 8, "PoketopiaPokedexListRow ABI size must be 8 B");
static_assert(sizeof(struct PoketopiaPokedexMoveRow) == 16, "PoketopiaPokedexMoveRow ABI size must be 16 B");
static_assert(sizeof(struct PoketopiaPokedexEvoEntry) == 12, "PoketopiaPokedexEvoEntry ABI size must be 12 B");
static_assert(sizeof(struct PoketopiaPokedexFormEntry) == 12, "PoketopiaPokedexFormEntry ABI size must be 12 B");
static_assert(sizeof(union PoketopiaPokedexTabPayload) == 248, "PoketopiaPokedexTabPayload ABI size must be 248 B");
static_assert(sizeof(struct PoketopiaPokedexPacket) == 464, "PoketopiaPokedexPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaPokedexPacket, currentModMask) == 0x1A0, "HPTK currentModMask offset must match ROM (0x1A0)");
static_assert(offsetof(struct PoketopiaPartyPickerPacket, rows) == 0x020, "HPTJ rows offset must match ROM (0x020)");
static_assert(offsetof(struct PoketopiaPartyPickerPacket, focusedMons) == 0x0A0, "HPTJ focusedMons offset must match ROM (0x0A0)");
static_assert(offsetof(struct PoketopiaPartyPickerPacket, focusedTitleUtf8) == 0x0E8, "HPTJ focusedTitleUtf8 offset must match ROM (0x0E8)");
static_assert(offsetof(struct PoketopiaPartyPickerPacket, conceptUtf8) == 0x118, "HPTJ conceptUtf8 offset must match ROM (0x118)");
static_assert(offsetof(struct PoketopiaPartyPickerPacket, statusUtf8) == 0x178, "HPTJ statusUtf8 offset must match ROM (0x178)");

/* HPTL (0x0016) bidirectional host Battle AI RPC opcodes, modes, and statuses. */
#define POKE_AIB_OP_INIT             0u
#define POKE_AIB_OP_SYNC_SELF        1u
#define POKE_AIB_OP_OBSERVE_EVENTS   2u
#define POKE_AIB_OP_THINK_START      3u
#define POKE_AIB_OP_THINK_POLL       4u

#define POKE_AIB_REQ_ASYNC           0u
#define POKE_AIB_REQ_SYNC_BLOCKING   1u

#define POKE_AIB_STATUS_PENDING      0u
#define POKE_AIB_STATUS_OK           1u
#define POKE_AIB_STATUS_TIMEOUT_BEST 2u
#define POKE_AIB_STATUS_ERR_INVALID  3u
#define POKE_AIB_STATUS_ERR_NO_DB    4u

#define POKE_AIB_INIT_FLAG_FAST_HEADLESS (1u << 0)

/* Host-side battle AI policy tiers forwarded in HPTL OP_INIT (0x00A). */
#define POKE_AIB_POLICY_AUTO_MAX         0u /* Legacy/unset -> treated as OPTIMAL */
#define POKE_AIB_POLICY_OPENING          1u /* Opening Exhibition beginner battle */
#define POKE_AIB_POLICY_STANDARD         2u /* Optional moderated tier */
#define POKE_AIB_POLICY_OPTIMAL          3u /* Full Expectiminimax+PIMC fair-play strength */

/* Host-side policy flags forwarded in HPTL OP_INIT (0x042). */
#define POKE_AIB_POLICY_FLAG_NONE                 0u        /* Strict non-peeking fair-play boundary (tactical EV/history/mixed enabled) */
#define POKE_AIB_POLICY_FLAG_DETERMINISTIC_SELECT (1u << 0) /* Force argmax selection (disable mixed tie-band sampling) */
#define POKE_AIB_POLICY_FLAG_DISABLE_HISTORY      (1u << 1) /* Ignore per-battle opponent Protect/switch behavior history */

/* Per-mon self sync flags forwarded in struct PoketopiaAiBattleSelfMon.monFlags (0x2B). */
#define POKE_AIB_SELF_FLAG_GMAX_FACTOR   (1u << 0)

struct PoketopiaAiBattleSelfMon {
	uint16_t species;
	uint16_t item;
	uint16_t ability;
	uint16_t passiveAbility;
	uint16_t moves[4];
	uint32_t status1;
	uint16_t curHp;
	uint16_t maxHp;
	uint16_t stats[5];
	uint8_t pp[4];
	uint8_t level;
	uint8_t teraType;
	uint8_t nature;
	uint8_t gimmickFlags;
	uint8_t evPreset;
	uint8_t monFlags;
};

struct PoketopiaAiBattleEvent {
	uint32_t eventSeq;
	uint8_t eventType;
	uint8_t battler;
	uint8_t partySlot;
	uint8_t flags;
	uint16_t arg0;
	uint16_t arg1;
	uint16_t arg2;
	uint16_t arg3;
};

struct PoketopiaAiBattleActiveSlot {
	uint16_t species;
	uint16_t ability_or_0;
	uint16_t item_or_0;
	uint16_t passive_or_0;
	uint16_t curHp;
	uint16_t maxHp;
	uint16_t substituteHp;
	uint16_t choicedMove_or_0;
	uint32_t status1;
	uint32_t status2;
	uint32_t status3;
	int8_t statStages[7];
	uint8_t partySlot;
	uint8_t hpPct;
	uint8_t activeGimmick;
	uint8_t teraType;
	uint8_t protectStreak;
	uint8_t tauntTurns;
	uint8_t encoreTurns;
	uint8_t disableTurns;
	uint8_t hpScaled;
	uint8_t transformedFlag;
	uint8_t typeOverride[2];
	uint8_t pad;
};

struct PoketopiaAiBattleDecision {
	uint8_t actionType;
	uint8_t moveSlot;
	uint8_t targetBattler;
	uint8_t switchPartySlot;
	uint8_t gimmickFlags;
	uint8_t reasonCode;
	uint8_t confidence;
	uint8_t pad;
};

/*
 * 464-byte HPTL (0x0016) bidirectional battle AI RPC packet mirrored
 * byte-for-byte with emerald-poketopia include/custom/mgba_ext.h.
 */
struct PoketopiaAiBattlePacket {
	uint32_t magic;
	uint16_t version;
	uint16_t commandId;
	uint32_t sequence;
	uint8_t opCode;
	uint8_t reqMode;
	uint8_t outStatus;
	uint8_t hdrFlags;

	union {
		struct {
			uint32_t battleSeed;
			uint8_t format;
			uint8_t selfCount;
			uint8_t oppCount;
			uint8_t actingSide;
			uint8_t balanceModeMask;
			uint8_t allowedGimmickMask;
			uint8_t difficultyTier;
			uint8_t initFlags;
			uint16_t trainerId;
			uint16_t poolId;
			uint16_t oppSpecies[6];
			uint8_t oppLevel[6];
			uint8_t oppType1[6];
			uint8_t oppType2[6];
			uint8_t oppRevealPolicy[6];
			uint16_t oppPublicPassive[6];
			uint8_t oppTrainerClass;
			uint8_t aiStyleHint;
			uint8_t policyFlags;
			uint8_t padOtsAlign;
			struct PoketopiaAiOppOtsMon oppOts[6]; /* 0x044..0x0A3 inside payload.init (96 B) */
			uint8_t padInit[236];
		} init;

		struct {
			uint8_t slotOffset;
			uint8_t monCount;
			uint8_t padSelf[2];
			struct PoketopiaAiBattleSelfMon mons[6];
			uint8_t padSelfTail[132];
		} syncSelf;

		struct {
			uint8_t eventCount;
			uint8_t padObs[3];
			struct PoketopiaAiBattleEvent events[24];
			uint8_t padObsTail[12];
		} observe;

		struct {
			uint16_t turnNumber;
			uint16_t timeBudgetMs;
			uint8_t promptType;
			uint8_t activeMask;
			uint8_t slotOrderNeeded;
			uint8_t weather;
			uint8_t weatherTurns;
			uint8_t terrain;
			uint8_t terrainTurns;
			uint8_t trickRoomTurns;
			uint8_t gravityTurns;
			uint8_t sideScreens[2][4];
			uint8_t sideHazards[2];
			uint8_t padFld;
			struct PoketopiaAiBattleActiveSlot active[4];
			uint8_t oppPartyFaintedMask;
			uint8_t oppPartySeenMask;
			uint8_t oppGimmickUsedMask;
			uint8_t selfGimmickUsedMask;
			uint8_t selfPartyAliveMask;
			uint8_t selfSwitchForbiddenMask;
			uint16_t forcedSwitchSlotMask;
			uint8_t padThink[176];
		} think;

		uint8_t raw[400];
	} payload;

	struct PoketopiaAiBattleDecision outDecisions[2];
	int32_t outBestScore;
	uint32_t outNodesEvaluated;
	uint16_t outElapsedMs;
	uint8_t outSearchDepth;
	uint8_t outFallbackUsed;
	uint8_t outResultReserved[20];
};

static_assert(sizeof(struct PoketopiaAiBattleSelfMon) == 44, "PoketopiaAiBattleSelfMon ABI size must be 44 B");
static_assert(sizeof(struct PoketopiaAiBattleEvent) == 16, "PoketopiaAiBattleEvent ABI size must be 16 B");
static_assert(sizeof(struct PoketopiaAiBattleActiveSlot) == 48, "PoketopiaAiBattleActiveSlot ABI size must be 48 B");
static_assert(sizeof(struct PoketopiaAiBattleDecision) == 8, "PoketopiaAiBattleDecision ABI size must be 8 B");
static_assert(sizeof(((struct PoketopiaAiBattlePacket*) 0)->payload) == 400, "PoketopiaAiBattlePacket payload size must be 400 B");
static_assert(sizeof(struct PoketopiaAiBattlePacket) == 464, "PoketopiaAiBattlePacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaAiBattlePacket, payload) == 0x010, "HPTL payload offset must match ROM (0x010)");
static_assert(offsetof(struct PoketopiaAiBattlePacket, outDecisions) == 0x1A0, "HPTL outDecisions offset must match ROM (0x1A0)");

/* =========================================================================
 * HPTM v1 (0x0017) — 720x480 Unified Held-Item & Individual BP Shop UI (464 B)
 * Mirrors emerald-poketopia include/custom/mgba_ext.h byte-for-byte.
 * ========================================================================= */

#define POKE_ITEM_UI_MODE_SHOP         0u
#define POKE_ITEM_UI_MODE_EQUIP        1u
#define POKE_ITEM_UI_MODE_TEAM_OVR     2u

/* Row flags in PoketopiaItemUiRow.flags */
#define POKE_ITEM_ROW_FLAG_NONE        (1u << 0)
#define POKE_ITEM_ROW_FLAG_OWNED       (1u << 1)
#define POKE_ITEM_ROW_FLAG_UNLOCKED    (1u << 2)
#define POKE_ITEM_ROW_FLAG_EQUIPPED    (1u << 3)
#define POKE_ITEM_ROW_FLAG_NON_ITEM    (1u << 4)
#define POKE_ITEM_ROW_FLAG_FREE        (1u << 5)

/* Header uiFlags bitmasks in PoketopiaItemUiPacket.uiFlags */
#define POKE_ITEM_UI_FLAG_STANDALONE       (1u << 0)
#define POKE_ITEM_UI_FLAG_RETURN_TO_PICKER (1u << 1)
#define POKE_ITEM_UI_FLAG_SANDBOX          (1u << 2)
#define POKE_ITEM_UI_FLAG_ITEM_FREE        (1u << 3)
#define POKE_ITEM_UI_FLAG_DETAIL_OPEN      (1u << 4)
#define POKE_ITEM_UI_FLAG_CONFIRM_OPEN     (1u << 5)
#define POKE_ITEM_UI_FLAG_CONFIRM_YES      (1u << 6)
#define POKE_ITEM_UI_FLAG_DRAFT_DIRTY      (1u << 7)

struct PoketopiaItemUiRow {
	uint16_t itemOrShopId;
	uint16_t costBp;
	uint8_t rankTier;
	uint8_t gate;
	uint8_t category;
	uint8_t flags;
};

struct PoketopiaItemUiPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;
	uint8_t mode;
	uint8_t category;
	uint8_t filterMode;
	uint8_t rowCount;
	uint16_t cursor;
	uint16_t scrollOffset;
	uint16_t totalCount;
	uint16_t battlePoints;
	uint16_t ownedBattleCount;
	uint16_t totalBattleCount;
	uint16_t targetSpecies;
	uint16_t currentHeldItem;
	uint8_t targetLevel;
	uint8_t targetType1;
	uint8_t targetType2;
	uint8_t balanceModeMask;
	uint8_t uiFlags;
	uint8_t clearedBaseCups;
	uint8_t castleCleared;
	uint8_t teamIndex;
	uint16_t confirmItemId;
	uint16_t confirmCostBp;
	uint8_t confirmIsNonItem;
	uint8_t confirmEquipAfter;
	uint16_t editorPendingBp;
	struct PoketopiaItemUiRow rows[POKE_ITEM_UI_VISIBLE_ROWS];
	uint8_t statusUtf8[96];
	uint8_t targetNickUtf8[24];
	uint8_t sortMode;
	uint8_t sortFilterOpen;
	uint8_t sortFilterCursor;
	uint8_t rowSubGroups[POKE_ITEM_UI_VISIBLE_ROWS];
	uint8_t reserved[212];
};

static_assert(sizeof(struct PoketopiaItemUiRow) == 8, "PoketopiaItemUiRow ABI size must be 8 B");
static_assert(sizeof(struct PoketopiaItemUiPacket) == 464, "PoketopiaItemUiPacket ABI size must be 464 B");
static_assert(offsetof(struct PoketopiaItemUiPacket, rows) == 0x030, "HPTM rows offset must match ROM (0x030)");
static_assert(offsetof(struct PoketopiaItemUiPacket, statusUtf8) == 0x078, "HPTM statusUtf8 offset must match ROM (0x078)");
static_assert(offsetof(struct PoketopiaItemUiPacket, sortMode) == 0x0F0, "HPTM sortMode offset must match ROM (0x0F0)");

/*
 * Lightweight live telemetry aggregated from HPTL (0x0016) RPC traffic for
 * headless real-ROM validation and diagnostics.
 * Reset via GBAPoketopiaExtResetBattleTelemetry(), GBAPoketopiaInit(), or GBAPoketopiaReset().
 */
struct PoketopiaAiBattleTelemetry {
	uint32_t initCount;
	uint32_t syncSelfCount;
	uint32_t observeCount;
	uint32_t thinkCount;
	uint32_t timeoutCount;
	uint32_t fallbackCount;
	uint32_t errorCount;
	uint32_t switchDecisionCount;
	uint32_t totalDecisionCount;
	uint16_t maxElapsedMs;
	uint16_t lastTurnNumber;
	uint8_t lastStatus;
};

struct GBAPoketopiaExt {
	bool probed;
	bool overlayActive;
	bool liveHudActive;
	bool battleUiActive;
	bool battleMsgActive;
	bool battleMsgInBattle;
	bool dirty;
	bool fontChecked;
	bool aiSelectDbChecked;
	uint16_t lastCmd;
	uint16_t activeScreen;
	uint16_t seq;
	uint32_t packetPtr;
	uint16_t vkeys;
	uint16_t lastRenderedVkeys;
	uint8_t activeBalanceModeMask; /* Live mode mask synced from POKE_EXT_REG_MODE and packet snapshots (bits 0..5) */
	uint8_t saveIndState;          /* 0=none, 1=writing, 2=done, 3=error (top-right Report popup) */
	bool saveIndIsAuto;            /* true for Auto-Save, false for Manual Report */
	bool saveIndSkipSlideIn;       /* true when transitioning seamlessly from WRITING -> DONE/ERROR */
	uint16_t saveIndTimer;         /* 60fps animation frame counter for top-right Report popup */
	uint32_t validPacketsReceived;
	uint32_t invalidPacketsRejected;
	struct PoketopiaExtPacket packet;
	struct PoketopiaTeamEditorPacket editorPacket;
	struct PoketopiaStatusEditorPacket statusPacket;
	struct PoketopiaMoveEditorPacket movePacket;
	struct PoketopiaBattleHudPacket battleHudPacket;
	struct PoketopiaBattleLivePacket battleLivePacket;
	struct PoketopiaColosseumPacket colosseumPacket;
	struct PoketopiaColosseumLobbyMeta colosseumLobbyMeta;
	struct PoketopiaBattleUiPacket battleUiPacket;
	struct PoketopiaPartyUiPacket partyUiPacket;
	struct PoketopiaScoutPacket scoutPacket;
	struct PoketopiaHomePacket homePacket;
	struct PoketopiaBoxUiPacket boxUiPacket;
	struct PoketopiaQuestUiPacket questUiPacket;
	struct PoketopiaQuestToastPacket questToastPacket;
	struct PoketopiaBattleMsgPacket battleMsgPacket;
	struct PoketopiaOptionPacket optionPacket;
	struct PoketopiaSummaryPacket summaryPacket;
	struct PoketopiaPartyPickerPacket partyPickerPacket;
	struct PoketopiaPokedexPacket pokedexPacket;
	struct PoketopiaItemUiPacket itemUiPacket;
	char battleMsgRenderedUtf8[256];
	uint16_t battleMsgRevealChars;
	uint8_t battleMsgFrameTick;
	uint8_t battleLogHead;
	uint8_t battleLogCount;
	char battleLog[POKE_BATTLE_LOG_CAP][160];
	struct PoketopiaQuestToastItem questToastQueue[POKE_QUEST_TOAST_QUEUE_CAP];
	uint8_t questToastHead;
	uint8_t questToastTail;
	uint8_t questToastCount;
	uint8_t questToastTimer;
	uint16_t questToastLastBatchSeq;
	struct mImage* canvas;
	struct mImage* modalCanvas;
	uint32_t modalCacheKey;
	bool modalCacheValid;
	struct PoketopiaBattleRenderCache* battleRenderCache;
	struct mFont* font;
	struct mFont* fontBold;
	struct PoketopiaAssetStore* assets;
	struct PoketopiaAiDatabase* aiSelectDb;
	struct PoketopiaAiBattleDatabase* aiBattleDb;
	struct PoketopiaAiBattleSession* aiBattleSession;
	bool aiBattleDbChecked;
	char aiBattleWeightsSinglesPath[512];
	char aiBattleWeightsDoublesPath[512];
	/* Optional non-vanilla profile override paths indexed by [format][profile - 1]. */
	char aiBattleWeightsOverridePaths[2][3][512];
	/* HPTL battle AI host config and lazy async worker thread state. */
	bool headlessSyncMode;
	struct PoketopiaAiBattleWorker* aiBattleWorker;
	struct PoketopiaAiBattleTelemetry aiBattleTelemetry;
	float hudDispHp[4];
	float hudTrailHp[4];
	uint8_t hudTrailHold[4];
	uint16_t hudLastSpecies[4];
	uint8_t hudLastVisibleMask;
	float hudAnimAlpha;
	uint32_t hudFrameCounter;
	uint8_t uiPopFrames;
	/* Optional real-play diagnostic JSONL logger state (activated by POKE_PLAY_LOG_PATH). */
	void* playLogFile;
	bool playLogChecked;
	bool playLogHeaderWritten;
	uint16_t diagArg0;
	uint16_t diagArg1;
	uint16_t lastLoggedScreen;
	uint8_t lastLoggedBalanceMask;
	bool lastLoggedBattleLive;
	bool lastLoggedBattleUi;
	bool lastLoggedSurrenderOpen;
	uint16_t lastLoggedBattleTurn;
	uint8_t lastLoggedPreviewPicked;
	uint8_t lastLoggedPickerCategory;
	uint32_t lastLoggedPickerStatusHash;
	uint8_t lastLoggedColosseumSig[11];
	uint32_t lastLoggedColosseumStatusHash;
	/* Optional dedicated battle JSONL logger state (activated by POKE_BATTLE_LOG_PATH). */
	void* battleLogFile;
	bool battleLogChecked;
	bool battleLogHeaderWritten;
	bool battleLogInBattle;
	uint32_t battleLogId;
	uint16_t battleLogTurn;
	uint32_t battleLogEventCount;
};

static inline bool GBAPoketopiaIsExtAddr(uint32_t address) {
	return address >= POKE_EXT_REG_BASE && address <= POKE_EXT_REG_END;
}

void GBAPoketopiaInit(struct GBAPoketopiaExt* ext);
void GBAPoketopiaReset(struct GBAPoketopiaExt* ext);
void GBAPoketopiaDeinit(struct GBAPoketopiaExt* ext);
/*
 * Enables or disables host headless synchronous battle AI mode, exposed to
 * the ROM via POKE_EXT_CAP_HEADLESS_SYNC on POKE_EXT_REG_CAPS (0x04FFF80E).
 * Safe to call with ext == NULL (no-op). Preserved across GBAPoketopiaReset.
 */
void GBAPoketopiaExtSetHeadlessSyncMode(struct GBAPoketopiaExt* ext, bool enabled);

/*
 * Zeroes ext->aiBattleTelemetry counters without disturbing active sessions,
 * cached databases, or weight paths. Safe to call with ext == NULL (no-op).
 */
void GBAPoketopiaExtResetBattleTelemetry(struct GBAPoketopiaExt* ext);

/*
 * Atomically validates and reloads Singles and/or Doubles 38-key battle AI
 * weight TSVs after cancelling any in-flight HPTL worker job.
 * May be called before assets/DB are initialized: valid paths are recorded and
 * applied lazily when EnsureAiBattleDb() loads the database without locking
 * initialization state. Passing NULL for a path leaves that format unchanged.
 *
 * Returns:
 *   true when every non-NULL path parses cleanly; false on NULL ext or
 *   missing/malformed TSV (existing weights and saved paths remain unchanged).
 */
bool GBAPoketopiaExtReloadBattleWeights(
	struct GBAPoketopiaExt* ext,
	const char* singlesPath,
	const char* doublesPath);

/*
 * Atomically validates and reloads Singles and/or Doubles 38-key battle AI
 * weight TSVs for a specific weight profile (0=VANILLA, 1=PASSIVE, 2=BALANCE,
 * 3=FULL) after cancelling any in-flight HPTL worker job.
 * Safe to call before assets/DB are initialized: valid paths are recorded and
 * applied lazily in EnsureAiBattleDb(). Passing NULL leaves that format unchanged.
 *
 * Returns:
 *   true when profile < 4 and every non-NULL path parses cleanly; false on NULL
 *   ext, invalid profile, or missing/malformed TSV (existing weights untouched).
 */
bool GBAPoketopiaExtReloadBattleWeightsProfile(
	struct GBAPoketopiaExt* ext,
	uint8_t profile,
	const char* singlesPath,
	const char* doublesPath);

void GBAPoketopiaIOWrite16(struct GBA* gba, uint32_t address, uint16_t value);
void GBAPoketopiaIOWrite32(struct GBA* gba, uint32_t address, uint32_t value);
uint16_t GBAPoketopiaIORead16(struct GBA* gba, uint32_t address);

void GBAPoketopiaRenderFrame(struct GBA* gba, const mColor* native240x160, mColor* out720x480, size_t outStride);

CXX_GUARD_END

#endif
