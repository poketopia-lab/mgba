/* Copyright (c) 2026 Poketopia Lab
 *
 * Poketopia 720x480 HD UI & Virtual Input host implementation for mGBA.
 *
 * Handles:
 * - Unused GBA I/O handshake (0x04FFF800: 'PT' 0x5054 -> 'HD' 0x4844 ACK)
 * - EWRAM HPT1 v1 packet snapshot on doorbell write (0x04FFF804 + 0x04FFF800)
 * - Virtual extra buttons register (0x04FFF808: bit 0 = X, bit 1 = Y, bit 2 = ZL, bit 3 = ZR)
 * - 3x integer GBA upscale (240x160 -> 720x480) when overlay is hidden
 * - 720x480 FreeType Japanese v4 Horizontal 6-vs-6 Team Preview rendering with
 *   real 1x PNG Pokemon icons (32x32), front sprites (64x64), held-item icons
 *   (24x24 & 8x8), full Japanese name tables, and TypeDisplayPolicy disclosure
 */
#include <mgba/internal/gba/poketopia_ext.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/memory.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(__linux__)
#include <dlfcn.h>
#include <unistd.h>
#endif

/* Base species IDs used to conceal Plate/Memory colors on opponent disclosure. */
#define POKE_SPECIES_ARCEUS_NORMAL   493u
#define POKE_SPECIES_SILVALLY_NORMAL 773u

#define POKE_SPRITE_CACHE_SIZE       128u

enum PoketopiaSpriteKind {
	POKE_SPRITE_NONE = 0,
	POKE_SPRITE_ICON,
	POKE_SPRITE_FRONT,
	POKE_SPRITE_ITEM,
	POKE_SPRITE_HOLD,
};

struct PoketopiaNameTable {
	char** entries;
	size_t capacity;
};

struct PoketopiaSpriteCacheEntry {
	enum PoketopiaSpriteKind kind;
	uint16_t id;
	bool valid;
	bool missing;
	uint64_t lastUsed;
	struct mImage* image;
};

struct PoketopiaAssetStore {
	bool initialized;
	char assetsDir[512];
	struct PoketopiaNameTable speciesNames;
	struct PoketopiaNameTable itemNames;
	struct PoketopiaNameTable abilityNames;
	struct PoketopiaNameTable moveNames;
	struct PoketopiaSpriteCacheEntry cache[POKE_SPRITE_CACHE_SIZE];
	uint64_t cacheTick;
};

struct IdNameEntry {
	uint16_t id;
	const char* name;
};

/* Compiled-in fallback tables used only if runtime TSV assets are unavailable. */
static const struct IdNameEntry sSpeciesNamesFallback[] = {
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

static const struct IdNameEntry sAbilityNamesFallback[] = {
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

static const struct IdNameEntry sItemNamesFallback[] = {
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
	{ 874, "フィールドキット" },
};

static const struct IdNameEntry sMoveNamesFallback[] = {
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

static bool DirExists(const char* path) {
	if (!path || !path[0]) {
		return false;
	}
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool IsValidAssetsDir(const char* dir) {
	if (!DirExists(dir)) {
		return false;
	}
	char probe[600];
	snprintf(probe, sizeof(probe), "%s/icons", dir);
	if (DirExists(probe)) {
		return true;
	}
	snprintf(probe, sizeof(probe), "%s/names_species.tsv", dir);
	struct stat st;
	return stat(probe, &st) == 0;
}

static void ResolveAssetsDir(char* outDir, size_t outSize) {
	outDir[0] = '\0';

	/* 1. Explicit POKE_HD_ASSETS environment variable override */
	const char* envDir = getenv("POKE_HD_ASSETS");
	if (IsValidAssetsDir(envDir)) {
		snprintf(outDir, outSize, "%s", envDir);
		return;
	}

	/* 2. Relative to running executable (<exe_dir>/poketopia_assets or ../poketopia_assets) */
#if defined(__linux__)
	/* 2a. Relative to libmgba.so location (<lib_dir>/poketopia_assets) */
	Dl_info dlInfo;
	if (dladdr((const void*) GBAPoketopiaRenderFrame, &dlInfo) != 0 && dlInfo.dli_fname && dlInfo.dli_fname[0]) {
		char libPath[512];
		snprintf(libPath, sizeof(libPath), "%s", dlInfo.dli_fname);
		char* lslash = strrchr(libPath, '/');
		if (lslash) {
			*lslash = '\0';
			char lcand[600];
			snprintf(lcand, sizeof(lcand), "%s/poketopia_assets", libPath);
			if (IsValidAssetsDir(lcand)) {
				snprintf(outDir, outSize, "%s", lcand);
				return;
			}
		}
	}

	/* 2b. Relative to running executable (<exe_dir>/poketopia_assets or ../poketopia_assets) */
	char exePath[512];
	ssize_t len = readlink("/proc/self/exe", exePath, sizeof(exePath) - 1);
	if (len > 0) {
		exePath[len] = '\0';
		char* slash = strrchr(exePath, '/');
		if (slash) {
			*slash = '\0';
			char cand[600];
			snprintf(cand, sizeof(cand), "%s/poketopia_assets", exePath);
			if (IsValidAssetsDir(cand)) {
				snprintf(outDir, outSize, "%s", cand);
				return;
			}
			snprintf(cand, sizeof(cand), "%s/../poketopia_assets", exePath);
			if (IsValidAssetsDir(cand)) {
				snprintf(outDir, outSize, "%s", cand);
				return;
			}
		}
	}
#endif

	/* 3. Current working directory candidates */
	if (IsValidAssetsDir("poketopia_assets")) {
		snprintf(outDir, outSize, "poketopia_assets");
		return;
	}
	if (IsValidAssetsDir("build/poketopia_assets")) {
		snprintf(outDir, outSize, "build/poketopia_assets");
		return;
	}

	/* 4. Compile-time build directory fallback (used by libmgba harnesses too) */
#ifdef POKETOPIA_DEFAULT_ASSETS_DIR
	if (IsValidAssetsDir(POKETOPIA_DEFAULT_ASSETS_DIR)) {
		snprintf(outDir, outSize, "%s", POKETOPIA_DEFAULT_ASSETS_DIR);
		return;
	}
#endif
}

static void FreeNameTable(struct PoketopiaNameTable* table) {
	if (!table || !table->entries) {
		return;
	}
	for (size_t i = 0; i < table->capacity; ++i) {
		free(table->entries[i]);
	}
	free(table->entries);
	table->entries = NULL;
	table->capacity = 0;
}

static void LoadNameTableTsv(struct PoketopiaNameTable* table, const char* dir, const char* filename) {
	if (!dir || !dir[0] || !filename) {
		return;
	}
	char path[640];
	snprintf(path, sizeof(path), "%s/%s", dir, filename);
	FILE* f = fopen(path, "r");
	if (!f) {
		return;
	}

	char line[256];
	while (fgets(line, sizeof(line), f)) {
		char* tab = strchr(line, '\t');
		if (!tab) {
			continue;
		}
		*tab = '\0';
		unsigned long id = strtoul(line, NULL, 10);
		if (id >= 4096u) {
			continue;
		}
		char* val = tab + 1;
		size_t vlen = strlen(val);
		while (vlen > 0 && (val[vlen - 1] == '\n' || val[vlen - 1] == '\r')) {
			val[--vlen] = '\0';
		}
		if (vlen == 0) {
			continue;
		}
		if (id >= table->capacity) {
			size_t newCap = table->capacity ? table->capacity : 256u;
			while (newCap <= id) {
				newCap *= 2u;
			}
			char** grown = realloc(table->entries, newCap * sizeof(char*));
			if (!grown) {
				break;
			}
			memset(grown + table->capacity, 0, (newCap - table->capacity) * sizeof(char*));
			table->entries = grown;
			table->capacity = newCap;
		}
		free(table->entries[id]);
		table->entries[id] = malloc(vlen + 1);
		if (table->entries[id]) {
			memcpy(table->entries[id], val, vlen + 1);
		}
	}
	fclose(f);
}

static void EnsureAssetsLoaded(struct GBAPoketopiaExt* ext) {
	if (!ext->assets) {
		ext->assets = calloc(1, sizeof(*ext->assets));
		if (!ext->assets) {
			return;
		}
	}
	struct PoketopiaAssetStore* store = ext->assets;
	if (store->initialized) {
		return;
	}
	store->initialized = true;
	ResolveAssetsDir(store->assetsDir, sizeof(store->assetsDir));
	if (store->assetsDir[0]) {
		LoadNameTableTsv(&store->speciesNames, store->assetsDir, "names_species.tsv");
		LoadNameTableTsv(&store->itemNames, store->assetsDir, "names_items.tsv");
		LoadNameTableTsv(&store->abilityNames, store->assetsDir, "names_abilities.tsv");
		LoadNameTableTsv(&store->moveNames, store->assetsDir, "names_moves.tsv");
	}
}

static void DestroyAssets(struct GBAPoketopiaExt* ext) {
	if (!ext->assets) {
		return;
	}
	struct PoketopiaAssetStore* store = ext->assets;
	FreeNameTable(&store->speciesNames);
	FreeNameTable(&store->itemNames);
	FreeNameTable(&store->abilityNames);
	FreeNameTable(&store->moveNames);
	for (size_t i = 0; i < POKE_SPRITE_CACHE_SIZE; ++i) {
		if (store->cache[i].image) {
			mImageDestroy(store->cache[i].image);
			store->cache[i].image = NULL;
		}
	}
	free(store);
	ext->assets = NULL;
}

static struct mImage* LoadCachedSprite(struct GBAPoketopiaExt* ext, enum PoketopiaSpriteKind kind, uint16_t id) {
#if defined(USE_PNG) && defined(ENABLE_VFS)
	EnsureAssetsLoaded(ext);
	struct PoketopiaAssetStore* store = ext->assets;
	if (!store || !store->assetsDir[0] || kind == POKE_SPRITE_NONE) {
		return NULL;
	}
	if (kind != POKE_SPRITE_HOLD && id == 0) {
		return NULL;
	}

	store->cacheTick++;
	size_t victim = 0;
	uint64_t oldest = UINT64_MAX;
	for (size_t i = 0; i < POKE_SPRITE_CACHE_SIZE; ++i) {
		struct PoketopiaSpriteCacheEntry* e = &store->cache[i];
		if (e->valid && e->kind == kind && e->id == id) {
			e->lastUsed = store->cacheTick;
			return e->missing ? NULL : e->image;
		}
		if (!e->valid) {
			victim = i;
			oldest = 0;
		} else if (e->lastUsed < oldest) {
			oldest = e->lastUsed;
			victim = i;
		}
	}

	char path[640];
	switch (kind) {
	case POKE_SPRITE_ICON:
		snprintf(path, sizeof(path), "%s/icons/%u.png", store->assetsDir, (unsigned) id);
		break;
	case POKE_SPRITE_FRONT:
		snprintf(path, sizeof(path), "%s/fronts/%u.png", store->assetsDir, (unsigned) id);
		break;
	case POKE_SPRITE_ITEM:
		snprintf(path, sizeof(path), "%s/items/%u.png", store->assetsDir, (unsigned) id);
		break;
	case POKE_SPRITE_HOLD:
		snprintf(path, sizeof(path), "%s/hold_icon.png", store->assetsDir);
		break;
	default:
		return NULL;
	}

	struct PoketopiaSpriteCacheEntry* slot = &store->cache[victim];
	if (slot->image) {
		mImageDestroy(slot->image);
		slot->image = NULL;
	}
	slot->kind = kind;
	slot->id = id;
	slot->valid = true;
	slot->lastUsed = store->cacheTick;
	slot->image = mImageLoad(path);
	slot->missing = (slot->image == NULL);
	return slot->image;
#else
	(void) ext; (void) kind; (void) id;
	return NULL;
#endif
}

static const char* LookupName(
	const struct PoketopiaNameTable* dynamicTable,
	const struct IdNameEntry* fallbackTable,
	size_t fallbackCount,
	uint16_t id,
	char* fallbackBuf,
	size_t bufSize,
	const char* prefix) {
	if (dynamicTable && id < dynamicTable->capacity && dynamicTable->entries[id]) {
		return dynamicTable->entries[id];
	}
	for (size_t i = 0; i < fallbackCount; ++i) {
		if (fallbackTable[i].id == id) {
			return fallbackTable[i].name;
		}
	}
	snprintf(fallbackBuf, bufSize, "%s#%u", prefix, (unsigned) id);
	return fallbackBuf;
}

static uint16_t ResolveDisplaySpriteSpecies(const struct PoketopiaPreviewMon* mon, bool isOpponent) {
	if (!mon || mon->species == 0) {
		return 0;
	}
	/* Protect Plate/Memory identity visually on opponent side. */
	if (isOpponent) {
		if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN) {
			return POKE_SPECIES_ARCEUS_NORMAL;
		}
		if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY) {
			return POKE_SPECIES_SILVALLY_NORMAL;
		}
	}
	return mon->species;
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
	DestroyAssets(ext);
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

static unsigned CountActiveMons(const struct PoketopiaPreviewMon* party) {
	unsigned count = 0;
	for (int i = 0; i < 6; ++i) {
		if (party[i].species != 0) {
			count++;
		}
	}
	return count;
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
	EnsureAssetsLoaded(ext);

	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	const struct PoketopiaNameTable* itTable = store ? &store->itemNames : NULL;
	const struct PoketopiaNameTable* abTable = store ? &store->abilityNames : NULL;
	const struct PoketopiaNameTable* mvTable = store ? &store->moveNames : NULL;

	struct mPainter painter;
	mPainterInit(&painter, ext->canvas);
	painter.blend = true;
	painter.font = ext->font;

	const struct PoketopiaExtPacket* pkt = &ext->packet;
	unsigned playerActiveCount = CountActiveMons(pkt->playerParty);
	unsigned oppActiveCount = CountActiveMons(pkt->opponentParty);
	unsigned pickTarget = (pkt->pickCount > 0 && pkt->pickCount <= 6u) ? pkt->pickCount : 4u;

	/* Background */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF0D1422u, 0, 0);

	/* Top header bar (720x42) */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, 42, 0xFF162238u, 0xFF2E446Bu, 1);
	DrawBox(&painter, 0, 0, 6, 42, 0xFF38BDF8u, 0, 0);
	const char* title = (pkt->titleUtf8[0] != 0) ? (const char*) pkt->titleUtf8 : "ポケトピア対戦施設  選出画面（6→4）";
	DrawLabel(&painter, 12, 0xFFF8FAFCu, title, 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* Right-side HPT1 status & live virtual key indicators */
	char seqBuf[48];
	snprintf(seqBuf, sizeof(seqBuf), "HPT1 v%u  SEQ:%u", (unsigned) pkt->version, (unsigned) pkt->sequence);
	DrawLabel(&painter, 8, 0xFF94A3B8u, seqBuf, 540, 21, mALIGN_RIGHT | mALIGN_VCENTER);

	bool xHeld = (ext->vkeys & POKE_EXT_VKEY_X) != 0;
	bool yHeld = (ext->vkeys & POKE_EXT_VKEY_Y) != 0;
	DrawBox(&painter, 554, 9, 72, 24, xHeld ? 0xFF2563EBu : 0xFF1E293Bu, xHeld ? 0xFF93C5FDu : 0xFF475569u, 1);
	DrawLabel(&painter, 8, xHeld ? 0xFFFFFFFFu : 0xFF94A3B8u, xHeld ? "[X] ON" : "[X] OFF", 590, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawBox(&painter, 634, 9, 72, 24, yHeld ? 0xFFD97706u : 0xFF1E293Bu, yHeld ? 0xFFFDE68Au : 0xFF475569u, 1);
	DrawLabel(&painter, 8, yHeld ? 0xFFFFFFFFu : 0xFF94A3B8u, yHeld ? "[Y] ON" : "[Y] OFF", 670, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Dynamic side column labels */
	char leftHeader[64];
	char rightHeader[64];
	snprintf(leftHeader, sizeof(leftHeader), "自分チーム（%u体 → %u体選出）", playerActiveCount, pickTarget);
	snprintf(rightHeader, sizeof(rightHeader), "相手チーム（%u体・タイプ公開ルール適用）", oppActiveCount);

	DrawBox(&painter, 12, 46, 342, 20, 0xFF1A3354u, 0, 0);
	DrawLabel(&painter, 8, 0xFFBAE6FDu, leftHeader, 20, 56, mALIGN_LEFT | mALIGN_VCENTER);
	DrawBox(&painter, 366, 46, 342, 20, 0xFF471B2Au, 0, 0);
	DrawLabel(&painter, 8, 0xFFFECDD3u, rightHeader, 374, 56, mALIGN_LEFT | mALIGN_VCENTER);

	struct mImage* holdIcon = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);

	/* 6-vs-6 Horizontal cards (y=70..310) */
	for (int side = 0; side < 2; ++side) {
		const struct PoketopiaPreviewMon* party = (side == 0) ? pkt->playerParty : pkt->opponentParty;
		int baseX = (side == 0) ? 12 : 366;
		for (int i = 0; i < 6; ++i) {
			const struct PoketopiaPreviewMon* mon = &party[i];
			int y = 70 + i * 40;
			bool empty = (mon->species == 0);
			bool focused = (pkt->focusSide == (uint8_t) side && pkt->focusSlot == (uint8_t) i);
			bool picked = (side == 0 && mon->selectionOrder > 0);

			if (empty) {
				DrawBox(&painter, baseX, y, 342, 36, 0xFF101726u, focused ? 0xFF64748Bu : 0xFF1B2538u, 1);
				continue;
			}

			uint32_t bg = focused
				? (side == 0 ? 0xFF1F3B61u : 0xFF522335u)
				: (picked ? 0xFF182942u : 0xFF141D2Fu);
			uint32_t border = focused ? 0xFFFACC15u : (picked ? 0xFF3B5A87u : 0xFF24324Cu);
			DrawBox(&painter, baseX, y, 342, 36, bg, border, focused ? 2 : 1);
			if (focused) {
				DrawBox(&painter, baseX, y, 4, 36, 0xFFFACC15u, 0, 0);
			}

			int iconX = baseX + 8;
			if (side == 0) {
				/* Selection order badge */
				if (picked) {
					char ordBuf[8];
					snprintf(ordBuf, sizeof(ordBuf), "%u", (unsigned) mon->selectionOrder);
					DrawBox(&painter, baseX + 7, y + 7, 20, 22, 0xFFEAB308u, 0xFFFEF08Au, 1);
					DrawLabel(&painter, 9, 0xFF0F172Au, ordBuf, baseX + 17, y + 18, mALIGN_HCENTER | mALIGN_VCENTER);
				} else {
					DrawBox(&painter, baseX + 7, y + 7, 20, 22, 0xFF0F172Au, 0xFF334155u, 1);
					DrawLabel(&painter, 8, 0xFF64748Bu, "-", baseX + 17, y + 18, mALIGN_HCENTER | mALIGN_VCENTER);
				}
				iconX = baseX + 30;
			}

			/* Real 32x32 1x Pokemon party icon */
			uint16_t spriteSp = ResolveDisplaySpriteSpecies(mon, side == 1);
			struct mImage* iconImg = LoadCachedSprite(ext, POKE_SPRITE_ICON, spriteSp);
			if (iconImg) {
				mImageComposite(ext->canvas, iconImg, iconX, y + 2);
			}

			int textX = iconX + 36;
			uint32_t nameColor = (focused || picked || side == 1) ? 0xFFF8FAFCu : 0xFFB6C2D4u;
			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), mon->species, spBuf, sizeof(spBuf), "MON");
			DrawLabel(&painter, 8, nameColor, spName, textX, y + 12, mALIGN_LEFT | mALIGN_VCENTER);

			char subBuf[64];
			if (side == 0) {
				char itBuf[32];
				const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), mon->item, itBuf, sizeof(itBuf), "ITEM");
				snprintf(subBuf, sizeof(subBuf), "Lv.%u  %s", (unsigned) mon->level, itName);
			} else {
				snprintf(subBuf, sizeof(subBuf), "Lv.%u", (unsigned) mon->level);
			}
			DrawLabel(&painter, 7, 0xFF9FB0C8u, subBuf, textX, y + 26, mALIGN_LEFT | mALIGN_VCENTER);

			/* Type badges respecting TypeDisplayPolicy */
			if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN) {
				DrawTypeBadge(&painter, baseX + 216, y + 9, 118, 18, 10, "？ タイプ非公開", 0xFF475569u);
			} else if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY) {
				DrawTypeBadge(&painter, baseX + 240, y + 9, 94, 18, 1, "ノーマル(基本)", 0xFF787868u);
			} else {
				int badgeRightX = (side == 0) ? (baseX + 264) : (baseX + 278);
				int badgeLeftX = badgeRightX - 58;
				if (mon->type2 != 0 && mon->type2 != mon->type1) {
					DrawTypeBadge(&painter, badgeLeftX, y + 9, 56, 18, mon->type1, NULL, 0);
					DrawTypeBadge(&painter, badgeRightX, y + 9, 56, 18, mon->type2, NULL, 0);
				} else {
					DrawTypeBadge(&painter, badgeRightX, y + 9, 56, 18, mon->type1, NULL, 0);
				}
			}

			/* 8x8 1x held-item indicator at player row right edge (never overlapping Pokemon icon) */
			if (side == 0 && mon->item != 0 && holdIcon) {
				mImageComposite(ext->canvas, holdIcon, baseX + 326, y + 14);
			}
		}
	}

	/* Bottom Detail Band (y=316..450) */
	DrawBox(&painter, 12, 316, 696, 134, 0xFF131D31u, 0xFF334B72u, 1);

	uint8_t fSide = (pkt->focusSide <= 1u) ? pkt->focusSide : 0u;
	uint8_t fSlot = (pkt->focusSlot < 6u) ? pkt->focusSlot : 0u;
	const struct PoketopiaPreviewMon* focusMon = (fSide == 0) ? &pkt->playerParty[fSlot] : &pkt->opponentParty[fSlot];

	if (focusMon->species == 0) {
		DrawLabel(&painter, 10, 0xFF64748Bu, "空スロット", 28, 382, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		/* 64x64 1x front sprite recessed frame */
		DrawBox(&painter, 20, 336, 72, 72, 0xFF0C1322u, 0xFF2A3D5Eu, 1);
		uint16_t frontSp = ResolveDisplaySpriteSpecies(focusMon, fSide == 1);
		struct mImage* frontImg = LoadCachedSprite(ext, POKE_SPRITE_FRONT, frontSp);
		if (frontImg) {
			int fx = 20 + (72 - (int) frontImg->width) / 2;
			int fy = 336 + (72 - (int) frontImg->height) / 2;
			mImageComposite(ext->canvas, frontImg, fx, fy);
		}

		/* Left detail metadata */
		char fSpBuf[32], fItBuf[32], fAbBuf[32], lineBuf[96];
		const char* fSpName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), focusMon->species, fSpBuf, sizeof(fSpBuf), "MON");
		const char* fItName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), focusMon->item, fItBuf, sizeof(fItBuf), "ITEM");
		const char* fAbName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), focusMon->ability, fAbBuf, sizeof(fAbBuf), "AB");

		DrawLabel(&painter, 11, 0xFFFDE047u, fSpName, 102, 334, mALIGN_LEFT | mALIGN_VCENTER);
		snprintf(lineBuf, sizeof(lineBuf), "Lv.%u  (%s)", (unsigned) focusMon->level, fSide == 0 ? "自分" : "相手");
		DrawLabel(&painter, 8, 0xFF94A3B8u, lineBuf, 102, 354, mALIGN_LEFT | mALIGN_VCENTER);

		if (fSide == 0) {
			/* Real 24x24 1x held-item icon + item name */
			if (focusMon->item != 0) {
				struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, focusMon->item);
				if (itemImg) {
					mImageComposite(ext->canvas, itemImg, 100, 368);
					DrawLabel(&painter, 9, 0xFFE2E8F0u, fItName, 128, 380, mALIGN_LEFT | mALIGN_VCENTER);
				} else {
					snprintf(lineBuf, sizeof(lineBuf), "もちもの: %s", fItName);
					DrawLabel(&painter, 9, 0xFFE2E8F0u, lineBuf, 102, 380, mALIGN_LEFT | mALIGN_VCENTER);
				}
			} else {
				DrawLabel(&painter, 9, 0xFF94A3B8u, "もちもの: なし", 102, 380, mALIGN_LEFT | mALIGN_VCENTER);
			}

			snprintf(lineBuf, sizeof(lineBuf), "とくせい: %s", fAbName);
			DrawLabel(&painter, 8, 0xFFE2E8F0u, lineBuf, 102, 404, mALIGN_LEFT | mALIGN_VCENTER);

			uint8_t teraIdx = (focusMon->teraType < 20u) ? focusMon->teraType : 10u;
			DrawLabel(&painter, 8, 0xFF7DD3FCu, "テラス:", 102, 426, mALIGN_LEFT | mALIGN_VCENTER);
			DrawTypeBadge(&painter, 148, 417, 64, 18, teraIdx, NULL, 0);
		} else {
			const char* polText = (focusMon->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN)
				? "公開方針: タイプ非公開（アルセウス）"
				: (focusMon->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY)
					? "公開方針: 基本タイプのみ（シルヴァディ）"
					: "公開方針: 実タイプ公開";
			DrawLabel(&painter, 8, 0xFFFCA5A5u, polText, 102, 382, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabel(&painter, 8, 0xFF94A3B8u, "持ち物・技・能力は対戦開始まで非公開", 102, 406, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Right detail tabs: [L/R] Moves vs Stats */
		bool isMoves = (pkt->detailTab == POKE_DETAIL_TAB_MOVES);
		DrawBox(&painter, 314, 324, 110, 22, isMoves ? 0xFF2563EBu : 0xFF1E293Bu, 0xFF60A5FAu, 1);
		DrawLabel(&painter, 8, 0xFFFFFFFFu, "[L] 技リスト", 369, 335, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawBox(&painter, 430, 324, 110, 22, !isMoves ? 0xFF2563EBu : 0xFF1E293Bu, 0xFF60A5FAu, 1);
		DrawLabel(&painter, 8, 0xFFFFFFFFu, "[R] 能力値", 485, 335, mALIGN_HCENTER | mALIGN_VCENTER);

		if (isMoves) {
			for (int m = 0; m < 4; ++m) {
				int col = m % 2;
				int row = m / 2;
				int mx = 314 + col * 194;
				int my = 354 + row * 42;
				char mvBuf[32];
				const char* mvName = (fSide == 0)
					? LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), focusMon->moves[m], mvBuf, sizeof(mvBuf), "MOVE")
					: "???";
				DrawBox(&painter, mx, my, 186, 34, 0xFF1B2842u, 0xFF3B527Au, 1);
				DrawLabel(&painter, 8, 0xFFF8FAFCu, mvName, mx + 10, my + 17, mALIGN_LEFT | mALIGN_VCENTER);
			}
		} else {
			static const char* sStatLabels[6] = { "HP", "こうげき", "ぼうぎょ", "とくこう", "とくぼう", "すばやさ" };
			for (int s = 0; s < 6; ++s) {
				int col = s / 3;
				int row = s % 3;
				int sx = 314 + col * 194;
				int sy = 356 + row * 28;
				uint16_t val = (fSide == 0) ? focusMon->stats[s] : 0;
				DrawLabel(&painter, 8, 0xFFCBD5E1u, sStatLabels[s], sx, sy + 10, mALIGN_LEFT | mALIGN_VCENTER);
				DrawBox(&painter, sx + 62, sy + 4, 88, 12, 0xFF0F172Au, 0xFF334155u, 1);
				int barW = (int) ((val * 86u) / 250u);
				if (barW > 86) barW = 86;
				if (barW > 0) {
					DrawBox(&painter, sx + 63, sy + 5, barW, 10, (s == 5) ? 0xFF34D399u : 0xFF38BDF8u, 0, 0);
				}
				char valBuf[16];
				if (fSide == 0) {
					snprintf(valBuf, sizeof(valBuf), "%u", (unsigned) val);
				} else {
					snprintf(valBuf, sizeof(valBuf), "???");
				}
				DrawLabel(&painter, 8, 0xFFF8FAFCu, valBuf, sx + 156, sy + 10, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}
	}

	/* Dedicated Footer controls strip (y=454..480) */
	DrawBox(&painter, 0, 454, POKE_EXT_WIDTH, 26, 0xFF0A101Cu, 0, 0);
	DrawBox(&painter, 0, 454, POKE_EXT_WIDTH, 1, 0xFF233045u, 0, 0);
	DrawLabel(&painter, 8, 0xFF94A3B8u, "[十字] カーソル   [A] 選出   [B] 戻す   [L/R・X] 技/能力   [Y] 並替   [START] 決定", 16, 467, mALIGN_LEFT | mALIGN_VCENTER);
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
