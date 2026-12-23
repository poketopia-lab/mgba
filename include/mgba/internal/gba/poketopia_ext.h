/* Copyright (c) 2026 Poketopia Lab
 *
 * Poketopia 720x480 HD UI & Virtual Input extension for mGBA (GBA core).
 * ABI matches emerald-poketopia include/custom/mgba_ext.h (HPT1 v1).
 */
#ifndef GBA_POKETOPIA_EXT_H
#define GBA_POKETOPIA_EXT_H

#include <mgba-util/common.h>
#include <mgba-util/image.h>

CXX_GUARD_START

struct GBA;
struct PoketopiaAssetStore;

/* Unused GBA I/O register offsets (0x04FFF800..0x04FFF80F), right after mGBA debug regs. */
#define POKE_EXT_REG_BASE            0xFFF800u
#define POKE_EXT_REG_CTRL            0xFFF800u
#define POKE_EXT_REG_SEQ             0xFFF802u
#define POKE_EXT_REG_PTR_LO          0xFFF804u
#define POKE_EXT_REG_PTR_HI          0xFFF806u
#define POKE_EXT_REG_VKEYS           0xFFF808u
#define POKE_EXT_REG_END             0xFFF80Fu

#define POKE_EXT_PROBE_MAGIC         0x5054u     /* 'P','T' written by ROM */
#define POKE_EXT_ACK_MAGIC           0x4844u     /* 'H','D' echoed by modified mGBA */
#define POKE_EXT_PKT_MAGIC           0x31545048u /* "HPT1" */
#define POKE_EXT_EDITOR_PKT_MAGIC    0x32545048u /* "HPT2" */
#define POKE_EXT_STATUS_PKT_MAGIC    0x33545048u /* "HPT3" */
#define POKE_EXT_MOVE_PKT_MAGIC      0x34545048u /* "HPT4" */
#define POKE_EXT_ABI_VERSION         1u

#define POKE_EXT_CMD_HIDE             0x0000u
#define POKE_EXT_CMD_TEAM_PREVIEW_V4  0x0001u
#define POKE_EXT_CMD_TEAM_EDITOR_V1   0x0002u
#define POKE_EXT_CMD_STATUS_EDITOR_V1 0x0003u
#define POKE_EXT_CMD_MOVE_EDITOR_V1   0x0004u

#define POKE_EDITOR_BOX_SLOTS        30u
#define POKE_EDITOR_ITEM_VISIBLE     10u
#define POKE_MOVE_VISIBLE            10u

/* Virtual button bitmask exposed at 0x04FFF808 (mapped via mCore keys bits 16..31). */
#define POKE_EXT_VKEY_X              (1u << 0)
#define POKE_EXT_VKEY_Y              (1u << 1)
#define POKE_EXT_VKEY_ZL             (1u << 2)
#define POKE_EXT_VKEY_ZR             (1u << 3)
#define POKE_EXT_VKEYS_CORE_SHIFT    16u

/* Fixed 3:2 output canvas (exact 3x integer multiple of GBA 240x160). */
#define POKE_EXT_WIDTH               720u
#define POKE_EXT_HEIGHT              480u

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
	uint8_t typeDisplayPolicy;
	uint8_t selectionOrder;
	uint16_t stats[6];
};

struct PoketopiaExtPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t screenId;
	uint32_t sequence;
	uint8_t focusSide;
	uint8_t focusSlot;
	uint8_t detailTab;
	uint8_t pickCount;
	uint8_t titleUtf8[64];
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
	uint8_t boxNameUtf8[16];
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
	uint8_t reserved[320];
};

static_assert(sizeof(struct PoketopiaStatusEditorPacket) == 464, "PoketopiaStatusEditorPacket ABI size must be 464 B");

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
	uint8_t reserved[188];
};

static_assert(sizeof(struct PoketopiaMoveSlotView) == 12, "PoketopiaMoveSlotView ABI size must be 12 B");
static_assert(sizeof(struct PoketopiaMoveCandidateView) == 12, "PoketopiaMoveCandidateView ABI size must be 12 B");
static_assert(sizeof(struct PoketopiaMoveEditorPacket) == 464, "PoketopiaMoveEditorPacket ABI size must be 464 B");

struct GBAPoketopiaExt {
	bool probed;
	bool overlayActive;
	bool dirty;
	bool fontChecked;
	uint16_t lastCmd;
	uint16_t activeScreen;
	uint16_t seq;
	uint32_t packetPtr;
	uint16_t vkeys;
	uint16_t lastRenderedVkeys;
	uint32_t validPacketsReceived;
	uint32_t invalidPacketsRejected;
	struct PoketopiaExtPacket packet;
	struct PoketopiaTeamEditorPacket editorPacket;
	struct PoketopiaStatusEditorPacket statusPacket;
	struct PoketopiaMoveEditorPacket movePacket;
	struct mImage* canvas;
	struct mFont* font;
	struct PoketopiaAssetStore* assets;
};

static inline bool GBAPoketopiaIsExtAddr(uint32_t address) {
	return address >= POKE_EXT_REG_BASE && address <= POKE_EXT_REG_END;
}

void GBAPoketopiaInit(struct GBAPoketopiaExt* ext);
void GBAPoketopiaReset(struct GBAPoketopiaExt* ext);
void GBAPoketopiaDeinit(struct GBAPoketopiaExt* ext);

void GBAPoketopiaIOWrite16(struct GBA* gba, uint32_t address, uint16_t value);
void GBAPoketopiaIOWrite32(struct GBA* gba, uint32_t address, uint32_t value);
uint16_t GBAPoketopiaIORead16(struct GBA* gba, uint32_t address);

void GBAPoketopiaRenderFrame(struct GBA* gba, const mColor* native240x160, mColor* out720x480, size_t outStride);

CXX_GUARD_END

#endif
