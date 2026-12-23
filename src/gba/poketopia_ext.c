/* Copyright (c) 2026 Poketopia Lab
 *
 * Poketopia 720x480 HD UI & Virtual Input host implementation for mGBA.
 *
 * Handles:
 * - Unused GBA I/O handshake (0x04FFF800: 'PT' 0x5054 -> 'HD' 0x4844 ACK)
 * - EWRAM HPT1 v1 packet snapshot on doorbell write (0x04FFF804 + 0x04FFF800)
 * - Virtual extra buttons register (0x04FFF808: bit 0 = X, bit 1 = Y, bit 2 = ZL, bit 3 = ZR)
 * - 3x integer GBA upscale (240x160 -> 720x480) when overlay is hidden
 * - 720x480 FreeType Japanese v4 Horizontal 6-vs-6 Team Preview rendering when active
 */
#include <mgba/internal/gba/poketopia_ext.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/memory.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct IdNameEntry {
	uint16_t id;
	const char* name;
};

static const struct IdNameEntry sSpeciesNames[] = {
	{ 591,  "モロバレル" },
	{ 727,  "ガオガエン" },
	{ 812,  "ゴリランダー" },
	{ 892,  "ウーラオス(一撃)" },
	{ 1089, "アルセウス" },
	{ 1192, "シルヴァディ" },
	{ 1230, "ウーラオス(連撃)" },
	{ 1379, "ハバタクカミ" },
	{ 1395, "パオジアン" },
	{ 1400, "コライドン" },
	{ 1401, "ミライドン" },
};

static const struct IdNameEntry sAbilityNames[] = {
	{ 22,  "いかく" },
	{ 121, "マルチタイプ" },
	{ 144, "さいせいりょく" },
	{ 225, "ARシステム" },
	{ 229, "グラスメイカー" },
	{ 260, "ふかしのこぶし" },
	{ 281, "こだいかっせい" },
	{ 285, "わざわいのつるぎ" },
	{ 288, "ひひいろのこどう" },
	{ 289, "ハドロンエンジン" },
};

static const struct IdNameEntry sItemNames[] = {
	{ 0,   "なし" },
	{ 266, "せいれいプレート" },
	{ 287, "フェアリーメモリ" },
	{ 442, "こだわりハチマキ" },
	{ 443, "こだわりメガネ" },
	{ 444, "こだわりスカーフ" },
	{ 481, "きあいのタスキ" },
	{ 496, "ゴツゴツメット" },
	{ 503, "とつげきチョッキ" },
	{ 523, "オボンのみ" },
	{ 759, "クリアチャーム" },
};

static const struct IdNameEntry sMoveNames[] = {
	{ 0,   "---" },
	{ 182, "まもる" },
	{ 245, "しんそく" },
	{ 247, "シャドーボール" },
	{ 252, "ねこだまし" },
	{ 370, "インファイト" },
	{ 394, "フレアドライブ" },
	{ 449, "さばきのつぶて" },
	{ 575, "すてゼリフ" },
	{ 585, "ムーンフォース" },
	{ 745, "あんこくきょうだ" },
	{ 746, "すいりゅうれんだ" },
	{ 804, "アクセルブレイク" },
};

struct TypeVisual {
	const char* name;
	uint32_t bg;
};

static const struct TypeVisual sTypes[20] = {
	{ "なし",     0xFF4B5563u },
	{ "ノーマル", 0xFF8C8C78u },
	{ "かくとう", 0xFFC03028u },
	{ "ひこう",   0xFF7B8FE0u },
	{ "どく",     0xFF9E44A1u },
	{ "じめん",   0xFFC8A048u },
	{ "いわ",     0xFFA69038u },
	{ "むし",     0xFF8AA820u },
	{ "ゴースト", 0xFF685094u },
	{ "はがね",   0xFF7B8C9Eu },
	{ "？？？",   0xFF4A6B6Au },
	{ "ほのお",   0xFFE06024u },
	{ "みず",     0xFF3A82E0u },
	{ "くさ",     0xFF4CA844u },
	{ "でんき",   0xFFD4A818u },
	{ "エスパー", 0xFFE04878u },
	{ "こおり",   0xFF4EB8C8u },
	{ "ドラゴン", 0xFF5A48D8u },
	{ "あく",     0xFF5A483Eu },
	{ "フェアリー", 0xFFD86EA8u },
};

static const char* LookupName(const struct IdNameEntry* table, size_t count, uint16_t id, char* fallbackBuf, size_t bufSize, const char* prefix) {
	for (size_t i = 0; i < count; ++i) {
		if (table[i].id == id) {
			return table[i].name;
		}
	}
	snprintf(fallbackBuf, bufSize, "%s#%u", prefix, (unsigned) id);
	return fallbackBuf;
}

static uint16_t ReadLE16(const uint8_t* p) {
	return (uint16_t) p[0] | ((uint16_t) p[1] << 8);
}

static uint32_t ReadLE32(const uint8_t* p) {
	return (uint32_t) p[0]
		| ((uint32_t) p[1] << 8)
		| ((uint32_t) p[2] << 16)
		| ((uint32_t) p[3] << 24);
}

static void ParseMon(const uint8_t* src, struct PoketopiaPreviewMon* dst) {
	dst->species = ReadLE16(src + 0);
	dst->item = ReadLE16(src + 2);
	dst->ability = ReadLE16(src + 4);
	for (int i = 0; i < 4; ++i) {
		dst->moves[i] = ReadLE16(src + 6 + i * 2);
	}
	dst->level = src[14];
	dst->teraType = src[15];
	dst->type1 = src[16];
	dst->type2 = src[17];
	dst->typeDisplayPolicy = src[18];
	dst->selectionOrder = src[19];
	for (int i = 0; i < 6; ++i) {
		dst->stats[i] = ReadLE16(src + 20 + i * 2);
	}
}

static bool SnapshotPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaExtPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0);
	uint16_t version = ReadLE16(raw + 4);
	if (magic != POKE_EXT_PKT_MAGIC || version != POKE_EXT_ABI_VERSION) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaExtPacket* pkt = &ext->packet;
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = ReadLE16(raw + 6);
	pkt->sequence = ReadLE32(raw + 8);
	pkt->focusSide = raw[12];
	pkt->focusSlot = raw[13];
	pkt->detailTab = raw[14];
	pkt->pickCount = raw[15];
	memcpy(pkt->titleUtf8, raw + 16, sizeof(pkt->titleUtf8));
	pkt->titleUtf8[sizeof(pkt->titleUtf8) - 1] = 0;

	const uint8_t* pBase = raw + 80;
	const uint8_t* oBase = raw + 80 + 6 * 32;
	for (int i = 0; i < 6; ++i) {
		ParseMon(pBase + i * 32, &pkt->playerParty[i]);
		ParseMon(oBase + i * 32, &pkt->opponentParty[i]);
	}

	ext->validPacketsReceived++;
	return true;
}

void GBAPoketopiaInit(struct GBAPoketopiaExt* ext) {
	memset(ext, 0, sizeof(*ext));
}

void GBAPoketopiaReset(struct GBAPoketopiaExt* ext) {
	ext->probed = false;
	ext->overlayActive = false;
	ext->dirty = true;
	ext->lastCmd = POKE_EXT_CMD_HIDE;
	ext->seq = 0;
	ext->packetPtr = 0;
	ext->vkeys = 0;
	ext->lastRenderedVkeys = 0;
	ext->validPacketsReceived = 0;
	ext->invalidPacketsRejected = 0;
	memset(&ext->packet, 0, sizeof(ext->packet));
}

void GBAPoketopiaDeinit(struct GBAPoketopiaExt* ext) {
#ifdef USE_FREETYPE
	if (ext->font) {
		mFontDestroy(ext->font);
		ext->font = NULL;
	}
#endif
	if (ext->canvas) {
		mImageDestroy(ext->canvas);
		ext->canvas = NULL;
	}
	ext->fontChecked = false;
}

void GBAPoketopiaIOWrite16(struct GBA* gba, uint32_t address, uint16_t value) {
	struct GBAPoketopiaExt* ext = &gba->poketopia;
	switch (address) {
	case POKE_EXT_REG_CTRL:
		if (value == POKE_EXT_PROBE_MAGIC) {
			ext->probed = true;
		} else if (value == POKE_EXT_CMD_HIDE) {
			ext->lastCmd = value;
			ext->overlayActive = false;
			ext->dirty = true;
		} else if (value == POKE_EXT_CMD_TEAM_PREVIEW_V4) {
			ext->lastCmd = value;
			if (SnapshotPacketFromEwram(gba, ext)) {
				ext->overlayActive = (ext->packet.screenId != POKE_EXT_CMD_HIDE);
				ext->dirty = true;
			}
		} else {
			ext->lastCmd = value;
		}
		break;
	case POKE_EXT_REG_SEQ:
		ext->seq = value;
		break;
	case POKE_EXT_REG_PTR_LO:
		ext->packetPtr = (ext->packetPtr & 0xFFFF0000u) | value;
		break;
	case POKE_EXT_REG_PTR_HI:
		ext->packetPtr = (ext->packetPtr & 0x0000FFFFu) | ((uint32_t) value << 16);
		break;
	case POKE_EXT_REG_VKEYS:
		/* Read-only host virtual button register; ignore guest writes cleanly. */
		break;
	default:
		break;
	}
}

void GBAPoketopiaIOWrite32(struct GBA* gba, uint32_t address, uint32_t value) {
	struct GBAPoketopiaExt* ext = &gba->poketopia;
	if (address == POKE_EXT_REG_PTR_LO) {
		ext->packetPtr = value;
		return;
	}
	GBAPoketopiaIOWrite16(gba, address, (uint16_t) (value & 0xFFFFu));
	GBAPoketopiaIOWrite16(gba, address + 2u, (uint16_t) (value >> 16));
}

uint16_t GBAPoketopiaIORead16(struct GBA* gba, uint32_t address) {
	const struct GBAPoketopiaExt* ext = &gba->poketopia;
	switch (address) {
	case POKE_EXT_REG_CTRL:
		return ext->probed ? POKE_EXT_ACK_MAGIC : 0u;
	case POKE_EXT_REG_SEQ:
		return ext->seq;
	case POKE_EXT_REG_PTR_LO:
		return (uint16_t) (ext->packetPtr & 0xFFFFu);
	case POKE_EXT_REG_PTR_HI:
		return (uint16_t) (ext->packetPtr >> 16);
	case POKE_EXT_REG_VKEYS:
		return ext->vkeys;
	default:
		return 0u;
	}
}

#ifdef USE_FREETYPE
static void EnsureFontLoaded(struct GBAPoketopiaExt* ext) {
	if (ext->fontChecked) {
		return;
	}
	ext->fontChecked = true;
	const char* candidates[] = {
		getenv("POKE_HD_FONT"),
		"/usr/share/fonts/opentype/ipaexfont-gothic/ipaexg.ttf",
		"/usr/share/fonts/truetype/fonts-japanese-gothic.ttf",
		"/usr/share/fonts/opentype/ipafont-gothic/ipagp.ttf",
		"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
	};
	for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
		if (!candidates[i] || !candidates[i][0]) {
			continue;
		}
		ext->font = mFontOpen(candidates[i]);
		if (ext->font) {
			break;
		}
	}
}
#endif

static void DrawBox(struct mPainter* p, int x, int y, int w, int h, uint32_t fill, uint32_t stroke, unsigned strokeW) {
	p->fill = true;
	p->fillColor = fill;
	p->strokeWidth = strokeW;
	p->strokeColor = stroke;
	mPainterDrawRectangle(p, x, y, w, h);
}

static void DrawLabel(struct mPainter* p, int pt, uint32_t color, const char* text, int x, int y, enum mAlignment align) {
#ifdef USE_FREETYPE
	if (!p->font || !text || !text[0]) {
		return;
	}
	mFontSetSize(p->font, (unsigned) pt << mFONT_FRACT_BITS);
	p->fill = true;
	p->fillColor = color;
	p->strokeWidth = 0;
	mPainterDrawText(p, text, x, y, align);
#else
	(void) p; (void) pt; (void) color; (void) text; (void) x; (void) y; (void) align;
#endif
}

static void DrawTypeBadge(struct mPainter* p, int x, int y, int w, int h, uint8_t typeId, const char* overrideText, uint32_t overrideBg) {
	const char* label = overrideText;
	uint32_t bg = overrideBg;
	if (!label) {
		uint8_t idx = (typeId < 20u) ? typeId : 10u;
		label = sTypes[idx].name;
		bg = sTypes[idx].bg;
	}
	DrawBox(p, x, y, w, h, bg, 0xFF1F2937u, 1);
	DrawLabel(p, 7, 0xFFFFFFFFu, label, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

static void RenderTeamPreviewOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_WIDTH, POKE_EXT_HEIGHT, mCOLOR_NATIVE);
		if (!ext->canvas) {
			return;
		}
	}
#ifdef USE_FREETYPE
	EnsureFontLoaded(ext);
#endif

	struct mPainter painter;
	mPainterInit(&painter, ext->canvas);
	painter.blend = true;
	painter.font = ext->font;

	const struct PoketopiaExtPacket* pkt = &ext->packet;

	/* Background */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF0E1525u, 0, 0);

	/* Top header bar (720x44) */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, 44, 0xFF18243Cu, 0xFF334E7Bu, 1);
	DrawBox(&painter, 0, 0, 6, 44, 0xFF38BDF8u, 0, 0);
	const char* title = (pkt->titleUtf8[0] != 0) ? (const char*) pkt->titleUtf8 : "ポケトピア対戦施設  選出画面（6→4）";
	DrawLabel(&painter, 12, 0xFFF8FAFCu, title, 16, 22, mALIGN_LEFT | mALIGN_VCENTER);

	/* Right-side HPT1 status & live virtual key indicators */
	char seqBuf[48];
	snprintf(seqBuf, sizeof(seqBuf), "HPT1 v%u  SEQ:%u", (unsigned) pkt->version, (unsigned) pkt->sequence);
	DrawLabel(&painter, 8, 0xFF94A3B8u, seqBuf, 540, 22, mALIGN_RIGHT | mALIGN_VCENTER);

	bool xHeld = (ext->vkeys & POKE_EXT_VKEY_X) != 0;
	bool yHeld = (ext->vkeys & POKE_EXT_VKEY_Y) != 0;
	DrawBox(&painter, 554, 10, 72, 24, xHeld ? 0xFF2563EBu : 0xFF1E293Bu, xHeld ? 0xFF93C5FDu : 0xFF475569u, 1);
	DrawLabel(&painter, 8, xHeld ? 0xFFFFFFFFu : 0xFF94A3B8u, xHeld ? "[X] ON" : "[X] OFF", 590, 22, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawBox(&painter, 634, 10, 72, 24, yHeld ? 0xFFD97706u : 0xFF1E293Bu, yHeld ? 0xFFFDE68Au : 0xFF475569u, 1);
	DrawLabel(&painter, 8, yHeld ? 0xFFFFFFFFu : 0xFF94A3B8u, yHeld ? "[Y] ON" : "[Y] OFF", 670, 22, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Side column labels */
	DrawBox(&painter, 14, 50, 336, 20, 0xFF1E3A5Fu, 0, 0);
	DrawLabel(&painter, 8, 0xFFBAE6FDu, "自分チーム（6→4 選出）", 22, 60, mALIGN_LEFT | mALIGN_VCENTER);
	DrawBox(&painter, 370, 50, 336, 20, 0xFF4C1D2Cu, 0, 0);
	DrawLabel(&painter, 8, 0xFFFECDD3u, "相手チーム（タイプ公開ルール適用）", 378, 60, mALIGN_LEFT | mALIGN_VCENTER);

	/* 6-vs-6 Horizontal cards */
	for (int side = 0; side < 2; ++side) {
		const struct PoketopiaPreviewMon* party = (side == 0) ? pkt->playerParty : pkt->opponentParty;
		int baseX = (side == 0) ? 14 : 370;
		for (int i = 0; i < 6; ++i) {
			const struct PoketopiaPreviewMon* mon = &party[i];
			int y = 74 + i * 41;
			bool focused = (pkt->focusSide == (uint8_t) side && pkt->focusSlot == (uint8_t) i);
			uint32_t bg = focused ? (side == 0 ? 0xFF1D3B60u : 0xFF522335u) : 0xFF151F34u;
			uint32_t border = focused ? 0xFFFACC15u : 0xFF2B3A57u;
			DrawBox(&painter, baseX, y, 336, 37, bg, border, focused ? 2 : 1);

			/* Selection order badge */
			if (mon->selectionOrder > 0) {
				char ordBuf[8];
				snprintf(ordBuf, sizeof(ordBuf), "%u", (unsigned) mon->selectionOrder);
				DrawBox(&painter, baseX + 6, y + 7, 22, 22, 0xFFEAB308u, 0xFFFEF08Au, 1);
				DrawLabel(&painter, 9, 0xFF0F172Au, ordBuf, baseX + 17, y + 18, mALIGN_HCENTER | mALIGN_VCENTER);
			} else {
				DrawBox(&painter, baseX + 6, y + 7, 22, 22, 0xFF0F172Au, 0xFF334155u, 1);
			}

			char spBuf[32];
			const char* spName = LookupName(sSpeciesNames, sizeof(sSpeciesNames) / sizeof(sSpeciesNames[0]), mon->species, spBuf, sizeof(spBuf), "MON");
			DrawLabel(&painter, 9, 0xFFF8FAFCu, spName, baseX + 36, y + 13, mALIGN_LEFT | mALIGN_VCENTER);

			char subBuf[64];
			if (side == 0) {
				char itBuf[32];
				const char* itName = LookupName(sItemNames, sizeof(sItemNames) / sizeof(sItemNames[0]), mon->item, itBuf, sizeof(itBuf), "ITEM");
				snprintf(subBuf, sizeof(subBuf), "Lv.%u  %s", (unsigned) mon->level, itName);
			} else {
				snprintf(subBuf, sizeof(subBuf), "Lv.%u", (unsigned) mon->level);
			}
			DrawLabel(&painter, 7, 0xFFCBD5E1u, subBuf, baseX + 36, y + 28, mALIGN_LEFT | mALIGN_VCENTER);

			/* Type badges respecting TypeDisplayPolicy */
			if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN) {
				DrawTypeBadge(&painter, baseX + 216, y + 9, 112, 19, 10, "タイプ非公開", 0xFF475569u);
			} else if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY) {
				DrawTypeBadge(&painter, baseX + 244, y + 9, 84, 19, 1, "ノーマル(基本)", 0xFF787868u);
			} else {
				if (mon->type2 != 0 && mon->type2 != mon->type1) {
					DrawTypeBadge(&painter, baseX + 194, y + 9, 64, 19, mon->type1, NULL, 0);
					DrawTypeBadge(&painter, baseX + 262, y + 9, 64, 19, mon->type2, NULL, 0);
				} else {
					DrawTypeBadge(&painter, baseX + 262, y + 9, 64, 19, mon->type1, NULL, 0);
				}
			}
		}
	}

	/* Bottom Detail Band (y=324..470) */
	DrawBox(&painter, 14, 324, 692, 146, 0xFF131D31u, 0xFF3B527Au, 1);

	uint8_t fSide = (pkt->focusSide <= 1u) ? pkt->focusSide : 0u;
	uint8_t fSlot = (pkt->focusSlot < 6u) ? pkt->focusSlot : 0u;
	const struct PoketopiaPreviewMon* focusMon = (fSide == 0) ? &pkt->playerParty[fSlot] : &pkt->opponentParty[fSlot];

	/* Left detail summary */
	char fSpBuf[32], fItBuf[32], fAbBuf[32], lineBuf[96];
	const char* fSpName = LookupName(sSpeciesNames, sizeof(sSpeciesNames) / sizeof(sSpeciesNames[0]), focusMon->species, fSpBuf, sizeof(fSpBuf), "MON");
	const char* fItName = LookupName(sItemNames, sizeof(sItemNames) / sizeof(sItemNames[0]), focusMon->item, fItBuf, sizeof(fItBuf), "ITEM");
	const char* fAbName = LookupName(sAbilityNames, sizeof(sAbilityNames) / sizeof(sAbilityNames[0]), focusMon->ability, fAbBuf, sizeof(fAbBuf), "AB");

	DrawLabel(&painter, 12, 0xFFFDE047u, fSpName, 28, 344, mALIGN_LEFT | mALIGN_VCENTER);
	snprintf(lineBuf, sizeof(lineBuf), "Lv.%u  (%s)", (unsigned) focusMon->level, fSide == 0 ? "自分" : "相手");
	DrawLabel(&painter, 8, 0xFF94A3B8u, lineBuf, 28, 366, mALIGN_LEFT | mALIGN_VCENTER);

	if (fSide == 0) {
		snprintf(lineBuf, sizeof(lineBuf), "もちもの: %s", fItName);
		DrawLabel(&painter, 9, 0xFFE2E8F0u, lineBuf, 28, 392, mALIGN_LEFT | mALIGN_VCENTER);
		snprintf(lineBuf, sizeof(lineBuf), "とくせい: %s", fAbName);
		DrawLabel(&painter, 9, 0xFFE2E8F0u, lineBuf, 28, 414, mALIGN_LEFT | mALIGN_VCENTER);
		uint8_t teraIdx = (focusMon->teraType < 20u) ? focusMon->teraType : 10u;
		snprintf(lineBuf, sizeof(lineBuf), "テラス: %s", sTypes[teraIdx].name);
		DrawLabel(&painter, 9, 0xFF7DD3FCu, lineBuf, 28, 436, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		const char* polText = (focusMon->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN)
			? "公開方針: タイプ非公開（アルセウス）"
			: (focusMon->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY)
				? "公開方針: 基本タイプのみ（シルヴァディ）"
				: "公開方針: 実タイプ公開";
		DrawLabel(&painter, 8, 0xFFFCA5A5u, polText, 28, 396, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFF94A3B8u, "持ち物・技・能力は対戦開始まで非公開", 28, 420, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Right detail tabs: [L/R] Moves vs Stats */
	bool isMoves = (pkt->detailTab == POKE_DETAIL_TAB_MOVES);
	DrawBox(&painter, 310, 332, 110, 22, isMoves ? 0xFF2563EBu : 0xFF1E293Bu, 0xFF60A5FAu, 1);
	DrawLabel(&painter, 8, 0xFFFFFFFFu, "[L] 技リスト", 365, 343, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawBox(&painter, 428, 332, 110, 22, !isMoves ? 0xFF2563EBu : 0xFF1E293Bu, 0xFF60A5FAu, 1);
	DrawLabel(&painter, 8, 0xFFFFFFFFu, "[R] 能力値", 483, 343, mALIGN_HCENTER | mALIGN_VCENTER);

	if (isMoves) {
		for (int m = 0; m < 4; ++m) {
			int col = m % 2;
			int row = m / 2;
			int mx = 310 + col * 194;
			int my = 362 + row * 40;
			char mvBuf[32];
			const char* mvName = (fSide == 0)
				? LookupName(sMoveNames, sizeof(sMoveNames) / sizeof(sMoveNames[0]), focusMon->moves[m], mvBuf, sizeof(mvBuf), "MOVE")
				: "???";
			DrawBox(&painter, mx, my, 186, 32, 0xFF1B2842u, 0xFF3B527Au, 1);
			DrawLabel(&painter, 9, 0xFFF8FAFCu, mvName, mx + 10, my + 16, mALIGN_LEFT | mALIGN_VCENTER);
		}
	} else {
		static const char* sStatLabels[6] = { "HP", "こうげき", "ぼうぎょ", "とくこう", "とくぼう", "すばやさ" };
		for (int s = 0; s < 6; ++s) {
			int col = s / 3;
			int row = s % 3;
			int sx = 310 + col * 196;
			int sy = 364 + row * 28;
			uint16_t val = (fSide == 0) ? focusMon->stats[s] : 0;
			DrawLabel(&painter, 8, 0xFFCBD5E1u, sStatLabels[s], sx, sy + 10, mALIGN_LEFT | mALIGN_VCENTER);
			DrawBox(&painter, sx + 64, sy + 4, 88, 12, 0xFF0F172Au, 0xFF334155u, 1);
			int barW = (int) ((val * 86u) / 250u);
			if (barW > 86) barW = 86;
			if (barW > 0) {
				DrawBox(&painter, sx + 65, sy + 5, barW, 10, 0xFF38BDF8u, 0, 0);
			}
			char valBuf[16];
			if (fSide == 0) {
				snprintf(valBuf, sizeof(valBuf), "%u", (unsigned) val);
			} else {
				snprintf(valBuf, sizeof(valBuf), "???");
			}
			DrawLabel(&painter, 8, 0xFFF8FAFCu, valBuf, sx + 158, sy + 10, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}

	/* Footer controls strip inside detail band */
	DrawLabel(&painter, 7, 0xFF94A3B8u, "[十字] カーソル  [A] 選出  [L/R] 技/能力  [C/V -> X/Y] 仮想入力 0x04FFF808", 310, 456, mALIGN_LEFT | mALIGN_VCENTER);
}

void GBAPoketopiaRenderFrame(struct GBA* gba, const mColor* native240x160, mColor* out720x480, size_t outStride) {
	if (!out720x480 || outStride < POKE_EXT_WIDTH) {
		return;
	}
	struct GBAPoketopiaExt* ext = &gba->poketopia;
	if (ext->overlayActive) {
		if (ext->dirty || ext->vkeys != ext->lastRenderedVkeys || !ext->canvas) {
			RenderTeamPreviewOverlay(ext);
			ext->lastRenderedVkeys = ext->vkeys;
			ext->dirty = false;
		}
		if (ext->canvas && ext->canvas->data) {
			const mColor* src = (const mColor*) ext->canvas->data;
			for (unsigned y = 0; y < POKE_EXT_HEIGHT; ++y) {
				memcpy(out720x480 + y * outStride, src + y * POKE_EXT_WIDTH, POKE_EXT_WIDTH * sizeof(mColor));
			}
			return;
		}
	}

	/* Exact 3x integer nearest-neighbor upscale of native 240x160 GBA framebuffer -> 720x480. */
	for (unsigned y = 0; y < GBA_VIDEO_VERTICAL_PIXELS; ++y) {
		const mColor* srcRow = native240x160 + y * GBA_VIDEO_HORIZONTAL_PIXELS;
		mColor* dstRow0 = out720x480 + (y * 3u) * outStride;
		for (unsigned x = 0; x < GBA_VIDEO_HORIZONTAL_PIXELS; ++x) {
			mColor px = srcRow[x];
			dstRow0[x * 3u + 0u] = px;
			dstRow0[x * 3u + 1u] = px;
			dstRow0[x * 3u + 2u] = px;
		}
		memcpy(dstRow0 + outStride, dstRow0, POKE_EXT_WIDTH * sizeof(mColor));
		memcpy(dstRow0 + outStride * 2u, dstRow0, POKE_EXT_WIDTH * sizeof(mColor));
	}
}
