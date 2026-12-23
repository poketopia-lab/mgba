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
#define POKE_EXT_ABI_VERSION         1u

#define POKE_EXT_CMD_HIDE            0x0000u
#define POKE_EXT_CMD_TEAM_PREVIEW_V4 0x0001u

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

struct GBAPoketopiaExt {
	bool probed;
	bool overlayActive;
	bool dirty;
	bool fontChecked;
	uint16_t lastCmd;
	uint16_t seq;
	uint32_t packetPtr;
	uint16_t vkeys;
	uint16_t lastRenderedVkeys;
	uint32_t validPacketsReceived;
	uint32_t invalidPacketsRejected;
	struct PoketopiaExtPacket packet;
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
