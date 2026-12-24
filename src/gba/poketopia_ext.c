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
#include <dirent.h>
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

/*
 * Static catalog of authored Stadium HPT8 UI PNG sprites loaded lazily from
 * <assetsDir>/ui/. Every consumer falls back cleanly to code-drawn primitives
 * when LoadUiSprite() returns NULL.
 */
enum PoketopiaUiAssetId {
	POKE_UI_HP_PLAYER_SINGLE = 0,
	POKE_UI_HP_OPP_SINGLE,
	POKE_UI_HP_PLAYER_DOUBLE,
	POKE_UI_HP_OPP_DOUBLE,
	POKE_UI_CAT_PHYSICAL,
	POKE_UI_CAT_SPECIAL,
	POKE_UI_CAT_STATUS,
	POKE_UI_GIMMICK_MEGA,
	POKE_UI_GIMMICK_ZMOVE,
	POKE_UI_GIMMICK_DYNAMAX,
	POKE_UI_GIMMICK_TERA,
	POKE_UI_BALL_ALIVE,
	POKE_UI_BALL_STATUS,
	POKE_UI_BALL_FAINTED,
	POKE_UI_BALL_EMPTY,
	POKE_UI_TOP_BAR_BG,
	POKE_UI_DOCK_BG,
	POKE_UI_WATERMARK_BALL,
	POKE_UI_MOVE_CARD_FRAME,
	POKE_UI_MOVE_CARD_FOCUS,
	POKE_UI_CHIP_ROUND_BG,
	POKE_UI_CHIP_ROUND_PRESSED,
	POKE_UI_EMBLEM_FIGHT,
	POKE_UI_EMBLEM_POKEMON,
	POKE_UI_EMBLEM_BAG,
	POKE_UI_EMBLEM_RUN,
	POKE_UI_TYPE_BASE,
	POKE_UI_ASSET_COUNT = POKE_UI_TYPE_BASE + 20,
};

struct PoketopiaUiSpriteSlot {
	bool attempted;
	struct mImage* image;
};

struct PoketopiaNameTable {
	char** entries;
	size_t capacity;
};

/* Per-move metadata loaded from moves_meta.tsv (compiled ROM enum values). */
#define POKE_MOVE_META_CAPACITY 4096u
struct PoketopiaMoveMeta {
	uint8_t valid;
	uint8_t type;     /* enum Type */
	uint8_t category; /* enum DamageCategory: 1 = Physical, 2 = Special, 3 = Status */
	uint8_t power;    /* 0 = variable / status */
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
	struct PoketopiaMoveMeta moveMeta[POKE_MOVE_META_CAPACITY];
	struct PoketopiaSpriteCacheEntry cache[POKE_SPRITE_CACHE_SIZE];
	struct PoketopiaUiSpriteSlot uiSprites[POKE_UI_ASSET_COUNT];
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

static const struct TypeVisual sTypes[21] = {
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
	{ "ステラ",   0xFF3E8C9Au },
};

/*
 * Canonical 25 Pokemon natures indexed by pokeemerald NATURE_* (0..24).
 * upStat / downStat use UI display order: 1=Atk, 2=Def, 3=SpA, 4=SpD, 5=Spe (0 = neutral).
 */
struct NatureVisual {
	const char* name;
	uint8_t upStat;
	uint8_t downStat;
};

static const struct NatureVisual sNatures[25] = {
	{ "がんばりや", 0, 0 }, /* 0  HARDY */
	{ "さみしがり", 1, 2 }, /* 1  LONELY   +Atk -Def */
	{ "ゆうかん",   1, 5 }, /* 2  BRAVE    +Atk -Spe */
	{ "いじっぱり", 1, 3 }, /* 3  ADAMANT  +Atk -SpA */
	{ "やんちゃ",   1, 4 }, /* 4  NAUGHTY  +Atk -SpD */
	{ "ずぶとい",   2, 1 }, /* 5  BOLD     +Def -Atk */
	{ "すなお",     0, 0 }, /* 6  DOCILE */
	{ "のんき",     2, 5 }, /* 7  RELAXED  +Def -Spe */
	{ "わんぱく",   2, 3 }, /* 8  IMPISH   +Def -SpA */
	{ "のうてんき", 2, 4 }, /* 9  LAX      +Def -SpD */
	{ "おくびょう", 5, 1 }, /* 10 TIMID    +Spe -Atk */
	{ "せっかち",   5, 2 }, /* 11 HASTY    +Spe -Def */
	{ "まじめ",     0, 0 }, /* 12 SERIOUS */
	{ "ようき",     5, 3 }, /* 13 JOLLY    +Spe -SpA */
	{ "むじゃき",   5, 4 }, /* 14 NAIVE    +Spe -SpD */
	{ "ひかえめ",   3, 1 }, /* 15 MODEST   +SpA -Atk */
	{ "おっとり",   3, 2 }, /* 16 MILD     +SpA -Def */
	{ "れいせい",   3, 5 }, /* 17 QUIET    +SpA -Spe */
	{ "てれや",     0, 0 }, /* 18 BASHFUL */
	{ "うっかりや", 3, 4 }, /* 19 RASH     +SpA -SpD */
	{ "おだやか",   4, 1 }, /* 20 CALM     +SpD -Atk */
	{ "おとなしい", 4, 2 }, /* 21 GENTLE   +SpD -Def */
	{ "なまいき",   4, 5 }, /* 22 SASSY    +SpD -Spe */
	{ "しんちょう", 4, 3 }, /* 23 CAREFUL  +SpD -SpA */
	{ "きまぐれ",   0, 0 }, /* 24 QUIRKY */
};

/* Japanese Poke Ball names indexed by pokeemerald enum PokeBall (0..27). */
static const char* const sBallNames[28] = {
	"ストレンジボール", /* 0  BALL_STRANGE */
	"モンスターボール", /* 1  BALL_POKE */
	"スーパーボール",   /* 2  BALL_GREAT */
	"ハイパーボール",   /* 3  BALL_ULTRA */
	"マスターボール",   /* 4  BALL_MASTER */
	"プレミアボール",   /* 5  BALL_PREMIER */
	"ヒールボール",     /* 6  BALL_HEAL */
	"ネットボール",     /* 7  BALL_NET */
	"ネストボール",     /* 8  BALL_NEST */
	"ダイブボール",     /* 9  BALL_DIVE */
	"ダークボール",     /* 10 BALL_DUSK */
	"タイマーボール",   /* 11 BALL_TIMER */
	"クイックボール",   /* 12 BALL_QUICK */
	"リピートボール",   /* 13 BALL_REPEAT */
	"ゴージャスボール", /* 14 BALL_LUXURY */
	"レベルボール",     /* 15 BALL_LEVEL */
	"ルアーボール",     /* 16 BALL_LURE */
	"ムーンボール",     /* 17 BALL_MOON */
	"フレンドボール",   /* 18 BALL_FRIEND */
	"ラブラブボール",   /* 19 BALL_LOVE */
	"スピードボール",   /* 20 BALL_FAST */
	"ヘビーボール",     /* 21 BALL_HEAVY */
	"ドリームボール",   /* 22 BALL_DREAM */
	"サファリボール",   /* 23 BALL_SAFARI */
	"コンペボール",     /* 24 BALL_SPORT */
	"パークボール",     /* 25 BALL_PARK */
	"ウルトラボール",   /* 26 BALL_BEAST */
	"プレシャスボール", /* 27 BALL_CHERISH */
};

static const char* const sPresetLabels[6] = {
	"個別調整",
	"AS振り (A32/S32/H2)",
	"CS振り (C32/S32/H2)",
	"HA振り (H32/A32/B2)",
	"HC振り (H32/C32/D2)",
	"HB振り (H32/B32/D2)",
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

/*
 * Loads moves_meta.tsv ("<id>\t<type> <category> <power>") into store->moveMeta.
 * Missing or malformed files leave every entry invalid so move cards fall back to
 * name-only rendering.
 */
static void LoadMoveMetaTsv(struct PoketopiaAssetStore* store) {
	char path[640];
	snprintf(path, sizeof(path), "%s/moves_meta.tsv", store->assetsDir);
	FILE* f = fopen(path, "r");
	if (!f) {
		return;
	}
	char line[128];
	while (fgets(line, sizeof(line), f)) {
		unsigned id = 0, type = 0, category = 0, power = 0;
		if (sscanf(line, "%u %u %u %u", &id, &type, &category, &power) != 4 || id >= POKE_MOVE_META_CAPACITY) {
			continue;
		}
		store->moveMeta[id].valid = 1;
		store->moveMeta[id].type = (uint8_t) type;
		store->moveMeta[id].category = (uint8_t) category;
		store->moveMeta[id].power = (uint8_t) (power > 255u ? 255u : power);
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
		LoadMoveMetaTsv(store);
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
	for (size_t i = 0; i < POKE_UI_ASSET_COUNT; ++i) {
		if (store->uiSprites[i].image) {
			mImageDestroy(store->uiSprites[i].image);
			store->uiSprites[i].image = NULL;
		}
	}
	free(store);
	ext->assets = NULL;
}

/*
 * Lazily loads one authored Stadium HPT8 UI RGBA PNG from <assetsDir>/ui/.
 *
 * Params:
 *   ext - Active Poketopia extension context.
 *   id  - Asset identifier in [0, POKE_UI_ASSET_COUNT).
 * Returns:
 *   Cached mImage* owned by ext->assets, or NULL if unavailable/missing
 *   (callers fall back safely to code-drawn primitives).
 */
static struct mImage* LoadUiSprite(struct GBAPoketopiaExt* ext, enum PoketopiaUiAssetId id) {
#if defined(USE_PNG) && defined(ENABLE_VFS)
	if (!ext || (unsigned) id >= (unsigned) POKE_UI_ASSET_COUNT) {
		return NULL;
	}
	EnsureAssetsLoaded(ext);
	struct PoketopiaAssetStore* store = ext->assets;
	if (!store || !store->assetsDir[0]) {
		return NULL;
	}

	struct PoketopiaUiSpriteSlot* slot = &store->uiSprites[id];
	if (slot->attempted) {
		return slot->image;
	}
	slot->attempted = true;

	char path[640];
	if ((unsigned) id >= (unsigned) POKE_UI_TYPE_BASE) {
		unsigned typeNum = (unsigned) (id - POKE_UI_TYPE_BASE) + 1u;
		snprintf(path, sizeof(path), "%s/ui/type_%02u.png", store->assetsDir, typeNum);
	} else {
		static const char* const sUiFilenames[POKE_UI_TYPE_BASE] = {
			"hp_plate_player_single.png",
			"hp_plate_opp_single.png",
			"hp_plate_player_double.png",
			"hp_plate_opp_double.png",
			"cat_physical.png",
			"cat_special.png",
			"cat_status.png",
			"gimmick_mega.png",
			"gimmick_zmove.png",
			"gimmick_dynamax.png",
			"gimmick_tera.png",
			"ball_alive.png",
			"ball_status.png",
			"ball_fainted.png",
			"ball_empty.png",
			"top_bar_bg.png",
			"dock_bg.png",
			"watermark_pokeball.png",
			"move_card_frame.png",
			"move_card_focus.png",
			"chip_round_bg.png",
			"chip_round_pressed.png",
			"emblem_fight.png",
			"emblem_pokemon.png",
			"emblem_bag.png",
			"emblem_run.png",
		};
		snprintf(path, sizeof(path), "%s/ui/%s", store->assetsDir, sUiFilenames[id]);
	}

	slot->image = mImageLoad(path);
	return slot->image;
#else
	(void) ext; (void) id;
	return NULL;
#endif
}

/*
 * Alpha-composites src onto dst at (x, y) scaled by global opacity alpha in [0, 1].
 * Safe no-op when dst/src is NULL or alpha <= 0.
 */
static void CompositeImageAlpha(struct mImage* dst, const struct mImage* src, int x, int y, float alpha) {
	if (!dst || !src || alpha <= 0.001f) {
		return;
	}
	if (alpha >= 0.999f) {
		mImageComposite(dst, src, x, y);
		return;
	}
	mImageCompositeWithAlpha(dst, src, x, y, alpha);
}

/*
 * Alpha-composites src onto dst at (x, y) while clipping strictly inside
 * [clipX, clipX + clipW) x [clipY, clipY + clipH) (used for dock watermarks).
 */
static void CompositeImageAlphaClipped(
	struct mImage* dst, const struct mImage* src,
	int x, int y,
	int clipX, int clipY, int clipW, int clipH,
	float alpha) {
	if (!dst || !src || !dst->data || !src->data || alpha <= 0.001f || clipW <= 0 || clipH <= 0) {
		return;
	}
	if (alpha > 1.0f) {
		alpha = 1.0f;
	}
	int x0 = (x > clipX) ? x : clipX;
	int y0 = (y > clipY) ? y : clipY;
	int x1 = (x + (int) src->width < clipX + clipW) ? (x + (int) src->width) : (clipX + clipW);
	int y1 = (y + (int) src->height < clipY + clipH) ? (y + (int) src->height) : (clipY + clipH);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > (int) dst->width) x1 = (int) dst->width;
	if (y1 > (int) dst->height) y1 = (int) dst->height;
	if (x0 >= x1 || y0 >= y1) {
		return;
	}

	uint32_t aScale = (uint32_t) (alpha * 256.0f + 0.5f);
	for (int dy = y0; dy < y1; ++dy) {
		unsigned sy = (unsigned) (dy - y);
		for (int dx = x0; dx < x1; ++dx) {
			unsigned sx = (unsigned) (dx - x);
			uint32_t sp = mImageGetPixel(src, sx, sy);
			uint32_t sa = ((sp >> 24) * aScale) >> 8;
			if (sa == 0) {
				continue;
			}
			if (sa > 255u) {
				sa = 255u;
			}
			uint32_t sc = (sa << 24) | (sp & 0x00FFFFFFu);
			uint32_t dp = mImageGetPixel(dst, (unsigned) dx, (unsigned) dy);
			uint32_t out = mColorMixARGB8(sc, dp);
			mImageSetPixel(dst, (unsigned) dx, (unsigned) dy, out);
		}
	}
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
		uint8_t pol = POKE_PREVIEW_POLICY(mon->typeDisplayPolicy);
		if (pol == POKE_TYPE_DISPLAY_HIDDEN) {
			return POKE_SPECIES_ARCEUS_NORMAL;
		}
		if (pol == POKE_TYPE_DISPLAY_BASE_ONLY) {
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

static bool SnapshotEditorPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaTeamEditorPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0);
	uint16_t version = ReadLE16(raw + 4);
	uint16_t screenId = ReadLE16(raw + 6);
	if (magic != POKE_EXT_EDITOR_PKT_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_TEAM_EDITOR_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaTeamEditorPacket* pkt = &ext->editorPacket;
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 8);
	pkt->activeTeam = raw[12];
	pkt->pane = raw[13];
	pkt->teamCursor = raw[14];
	pkt->boxId = raw[15];
	pkt->boxCursor = raw[16];
	pkt->swapSourceSlot = raw[17];
	pkt->ruleCode = raw[18];
	pkt->ruleSlotA = raw[19];
	pkt->ruleSlotB = raw[20];
	pkt->boxOccupiedCount = raw[21];
	memcpy(pkt->teamCounts, raw + 22, 6);
	pkt->itemTotalCount = ReadLE16(raw + 28);
	pkt->itemCursor = ReadLE16(raw + 30);
	pkt->itemScrollOffset = ReadLE16(raw + 32);
	pkt->itemVisibleCount = raw[34];
	pkt->boxCount = raw[35];
	for (unsigned i = 0; i < POKE_EDITOR_ITEM_VISIBLE; ++i) {
		pkt->visibleItems[i] = ReadLE16(raw + 36 + i * 2);
	}
	memcpy(pkt->boxNameUtf8, raw + 56, sizeof(pkt->boxNameUtf8));
	pkt->boxNameUtf8[sizeof(pkt->boxNameUtf8) - 1] = '\0';
	pkt->itemCategory = raw[71];
	memcpy(pkt->statusUtf8, raw + 72, sizeof(pkt->statusUtf8));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1] = '\0';

	const uint8_t* tBase = raw + 120;
	for (unsigned i = 0; i < 6; ++i) {
		const uint8_t* s = tBase + i * 12;
		pkt->teamSlots[i].species = ReadLE16(s + 0);
		pkt->teamSlots[i].effectiveItem = ReadLE16(s + 2);
		pkt->teamSlots[i].overrideItem = ReadLE16(s + 4);
		pkt->teamSlots[i].level = s[6];
		pkt->teamSlots[i].boxId = s[7];
		pkt->teamSlots[i].boxPos = s[8];
		pkt->teamSlots[i].teraType = s[9];
		pkt->teamSlots[i].type1 = s[10];
		pkt->teamSlots[i].type2 = s[11];
	}

	const uint8_t* bBase = raw + 192;
	for (unsigned i = 0; i < POKE_EDITOR_BOX_SLOTS; ++i) {
		const uint8_t* c = bBase + i * 8;
		pkt->boxCells[i].species = ReadLE16(c + 0);
		pkt->boxCells[i].heldItem = ReadLE16(c + 2);
		pkt->boxCells[i].teamMask = c[4];
		pkt->boxCells[i].flags = c[5];
		pkt->boxCells[i].reserved = ReadLE16(c + 6);
	}

	ParseMon(raw + 432, &pkt->focusedMon);
	ext->validPacketsReceived++;
	return true;
}

static bool SnapshotStatusPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	/* Reject pointers outside EWRAM before indexing gba->memory.wram. */
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaStatusEditorPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	/* Validate HPT3 v1 magic, ABI version, and screen command header. */
	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0);
	uint16_t version = ReadLE16(raw + 4);
	uint16_t screenId = ReadLE16(raw + 6);
	if (magic != POKE_EXT_STATUS_PKT_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_STATUS_EDITOR_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	/* Decode little-endian fields at explicit ABI offsets matching mgba_ext.h. */
	struct PoketopiaStatusEditorPacket* pkt = &ext->statusPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008);

	pkt->species = ReadLE16(raw + 0x00C);
	pkt->heldItem = ReadLE16(raw + 0x00E);
	pkt->ability = ReadLE16(raw + 0x010);
	for (unsigned i = 0; i < 3; ++i) {
		pkt->speciesAbilities[i] = ReadLE16(raw + 0x012 + i * 2);
	}

	for (unsigned i = 0; i < 6; ++i) {
		pkt->stats[i] = ReadLE16(raw + 0x018 + i * 2);
	}
	pkt->evTotal = ReadLE16(raw + 0x024);
	pkt->evMaxPerStat = ReadLE16(raw + 0x026);
	pkt->evMaxTotal = ReadLE16(raw + 0x028);
	for (unsigned i = 0; i < 4; ++i) {
		pkt->moves[i] = ReadLE16(raw + 0x02A + i * 2);
	}

	memcpy(pkt->baseStats, raw + 0x032, 6);
	memcpy(pkt->evs, raw + 0x038, 6);
	memcpy(pkt->ivs, raw + 0x03E, 6);

	pkt->abilitySlot = raw[0x044];
	pkt->nature = raw[0x045];
	pkt->originalNature = raw[0x046];
	pkt->ball = raw[0x047];
	pkt->gender = raw[0x048];
	pkt->genderLocked = raw[0x049];
	pkt->level = raw[0x04A];
	pkt->maxEditableLevel = raw[0x04B];
	pkt->teraType = raw[0x04C];
	pkt->teraLocked = raw[0x04D];
	pkt->dynamaxLevel = raw[0x04E];
	pkt->gmaxFactor = raw[0x04F];
	pkt->friendship = raw[0x050];
	pkt->isShiny = raw[0x051];
	pkt->type1 = raw[0x052];
	pkt->type2 = raw[0x053];

	pkt->evMode = raw[0x054];
	pkt->ivFixed = raw[0x055];
	pkt->levelFixed = raw[0x056];
	pkt->activeTab = raw[0x057];
	pkt->cursorRow = raw[0x058];
	pkt->presetIndex = raw[0x059];
	pkt->sourceKind = raw[0x05A];
	pkt->sourceSlot = raw[0x05B];
	pkt->sourceBoxId = raw[0x05C];
	pkt->targetOrdinal = raw[0x05D];
	pkt->targetTotal = raw[0x05E];
	pkt->statusCode = raw[0x05F];

	memcpy(pkt->statusUtf8, raw + 0x060, sizeof(pkt->statusUtf8));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1] = '\0';

	pkt->itemPickerActive = raw[0x090];
	pkt->itemCategory = raw[0x091];
	pkt->itemVisibleCount = raw[0x092];
	if (pkt->itemVisibleCount > POKE_EDITOR_ITEM_VISIBLE) {
		pkt->itemVisibleCount = POKE_EDITOR_ITEM_VISIBLE;
	}
	pkt->itemReserved = raw[0x093];
	pkt->itemTotalCount = ReadLE16(raw + 0x094);
	pkt->itemCursor = ReadLE16(raw + 0x096);
	pkt->itemScrollOffset = ReadLE16(raw + 0x098);
	for (unsigned i = 0; i < POKE_EDITOR_ITEM_VISIBLE; ++i) {
		pkt->visibleItems[i] = ReadLE16(raw + 0x09A + i * 2);
	}
	pkt->itemReserved2 = ReadLE16(raw + 0x0AE);

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots a 464-byte HPT4 v1 Move Editor packet from GBA EWRAM with explicit
 * bounds, magic/version/screenId checks, and little-endian field decoding.
 *
 * Params:
 *   gba - Active GBA core instance owning EWRAM.
 *   ext - Poketopia extension state receiving decoded movePacket.
 * Returns:
 *   true on valid HPT4 packet; false on bounds or header mismatch.
 */
static bool SnapshotMovePacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	/* Reject pointers outside EWRAM before indexing gba->memory.wram. */
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaMoveEditorPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	/* Validate HPT4 v1 magic, ABI version, and screen command header. */
	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x000);
	uint16_t version = ReadLE16(raw + 0x004);
	uint16_t screenId = ReadLE16(raw + 0x006);
	if (magic != POKE_EXT_MOVE_PKT_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_MOVE_EDITOR_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	/* Decode little-endian fields at explicit ABI offsets matching mgba_ext.h. */
	struct PoketopiaMoveEditorPacket* pkt = &ext->movePacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008);

	pkt->species = ReadLE16(raw + 0x00C);
	pkt->heldItem = ReadLE16(raw + 0x00E);
	pkt->ability = ReadLE16(raw + 0x010);
	pkt->level = raw[0x012];
	pkt->gender = raw[0x013];
	pkt->isShiny = raw[0x014];
	pkt->type1 = raw[0x015];
	pkt->type2 = raw[0x016];
	pkt->teraType = raw[0x017];

	pkt->candidateTotal = ReadLE16(raw + 0x018);
	pkt->candidateCursor = ReadLE16(raw + 0x01A);
	pkt->candidateScroll = ReadLE16(raw + 0x01C);
	pkt->allCandidateTotal = ReadLE16(raw + 0x01E);

	pkt->candidateVisibleCount = raw[0x020];
	if (pkt->candidateVisibleCount > POKE_MOVE_VISIBLE) {
		pkt->candidateVisibleCount = POKE_MOVE_VISIBLE;
	}
	pkt->pane = raw[0x021];
	pkt->slotCursor = raw[0x022];
	pkt->swapSourceSlot = raw[0x023];
	pkt->activeFilter = raw[0x024];
	pkt->moveCount = raw[0x025];
	pkt->sourceKind = raw[0x026];
	pkt->sourceSlot = raw[0x027];
	pkt->sourceBoxId = raw[0x028];
	pkt->targetOrdinal = raw[0x029];
	pkt->targetTotal = raw[0x02A];
	pkt->statusCode = raw[0x02B];
	pkt->nature = raw[0x02C];
	pkt->abilitySlot = raw[0x02D];
	pkt->headerReserved = ReadLE16(raw + 0x02E);

	for (unsigned i = 0; i < 6; ++i) {
		pkt->stats[i] = ReadLE16(raw + 0x030 + i * 2);
	}
	memcpy(pkt->statusUtf8, raw + 0x03C, sizeof(pkt->statusUtf8));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1] = '\0';

	const uint8_t* slotBase = raw + 0x06C;
	for (unsigned i = 0; i < 4; ++i) {
		const uint8_t* s = slotBase + i * 12;
		pkt->moveSlots[i].move = ReadLE16(s + 0);
		pkt->moveSlots[i].power = ReadLE16(s + 2);
		pkt->moveSlots[i].type = s[4];
		pkt->moveSlots[i].category = s[5];
		pkt->moveSlots[i].accuracy = s[6];
		pkt->moveSlots[i].pp = s[7];
		pkt->moveSlots[i].maxPp = s[8];
		pkt->moveSlots[i].ppBonus = s[9];
		pkt->moveSlots[i].priority = (int8_t) s[10];
		pkt->moveSlots[i].flags = s[11];
	}

	const uint8_t* candBase = raw + 0x09C;
	for (unsigned i = 0; i < POKE_MOVE_VISIBLE; ++i) {
		const uint8_t* c = candBase + i * 12;
		pkt->visibleCandidates[i].move = ReadLE16(c + 0);
		pkt->visibleCandidates[i].power = ReadLE16(c + 2);
		pkt->visibleCandidates[i].type = c[4];
		pkt->visibleCandidates[i].category = c[5];
		pkt->visibleCandidates[i].accuracy = c[6];
		pkt->visibleCandidates[i].basePp = c[7];
		pkt->visibleCandidates[i].sourceMask = c[8];
		pkt->visibleCandidates[i].knownSlot = c[9];
		pkt->visibleCandidates[i].priority = (int8_t) c[10];
		pkt->visibleCandidates[i].reserved = c[11];
	}

	pkt->sortMode = raw[0x114];
	pkt->categoryFilter = raw[0x115];
	pkt->stabOnly = raw[0x116];
	pkt->hasForgetEntry = raw[0x117];

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 464-byte HPT5 v1 Battle Field HUD packet from
 * GBA EWRAM at explicit ABI offsets matching emerald-poketopia mgba_ext.h.
 */
static bool SnapshotBattleHudPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	/* Reject pointers outside EWRAM before indexing gba->memory.wram. */
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaBattleHudPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	/* Validate HPT5 v1 magic, ABI version, and screen command header. */
	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0);
	uint16_t version = ReadLE16(raw + 4);
	uint16_t screenId = ReadLE16(raw + 6);
	if (magic != POKE_EXT_BATTLE_HUD_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_BATTLE_HUD_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	/* Decode little-endian fields at explicit ABI offsets. */
	struct PoketopiaBattleHudPacket* pkt = &ext->battleHudPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008);

	pkt->turnNumber = ReadLE16(raw + 0x00C);
	pkt->isDoubles = raw[0x00E];
	pkt->focusSlot = raw[0x00F];
	pkt->actingSlot = raw[0x010];
	pkt->weather = raw[0x011];
	pkt->weatherTurns = raw[0x012];
	pkt->weatherTotal = raw[0x013];
	pkt->terrain = raw[0x014];
	pkt->terrainTurns = raw[0x015];
	pkt->terrainTotal = raw[0x016];
	pkt->trickRoomTurns = raw[0x017];
	pkt->gravityTurns = raw[0x018];
	pkt->magicRoomTurns = raw[0x019];
	pkt->wonderRoomTurns = raw[0x01A];
	pkt->mudSportTurns = raw[0x01B];
	pkt->waterSportTurns = raw[0x01C];
	pkt->fairyLockTurns = raw[0x01D];
	pkt->fieldFlags = raw[0x01E];
	pkt->headerReserved = raw[0x01F];

	const uint8_t* sideBase = raw + 0x020;
	for (unsigned s = 0; s < 2u; ++s) {
		const uint8_t* sb = sideBase + s * 16u;
		pkt->sides[s].sideStatusMask = ReadLE16(sb + 0x00);
		pkt->sides[s].reflectTurns = sb[0x02];
		pkt->sides[s].reflectTotal = sb[0x03];
		pkt->sides[s].lightScreenTurns = sb[0x04];
		pkt->sides[s].lightScreenTotal = sb[0x05];
		pkt->sides[s].auroraVeilTurns = sb[0x06];
		pkt->sides[s].auroraVeilTotal = sb[0x07];
		pkt->sides[s].tailwindTurns = sb[0x08];
		pkt->sides[s].safeguardTurns = sb[0x09];
		pkt->sides[s].mistTurns = sb[0x0A];
		pkt->sides[s].pledgeTurns = sb[0x0B];
		pkt->sides[s].spikesLayers = sb[0x0C];
		pkt->sides[s].toxicSpikesLayers = sb[0x0D];
		pkt->sides[s].hazardFlags = sb[0x0E];
		pkt->sides[s].alivePartyCount = sb[0x0F];
	}

	const uint8_t* monBase = raw + 0x040;
	for (unsigned b = 0; b < 4u; ++b) {
		const uint8_t* mb = monBase + b * 48u;
		struct PoketopiaBattleMonView* dst = &pkt->battlers[b];
		dst->volatileFlags = ReadLE32(mb + 0x00);
		dst->species = ReadLE16(mb + 0x04);
		dst->hp = ReadLE16(mb + 0x06);
		dst->maxHp = ReadLE16(mb + 0x08);
		dst->ability = ReadLE16(mb + 0x0A);
		dst->heldItem = ReadLE16(mb + 0x0C);
		for (unsigned m = 0; m < 4u; ++m) {
			dst->moves[m] = ReadLE16(mb + 0x0E + m * 2u);
			dst->movePp[m] = mb[0x16 + m];
		}
		dst->hpPercent = mb[0x1A];
		dst->level = mb[0x1B];
		dst->status1Code = mb[0x1C];
		dst->type1 = mb[0x1D];
		dst->type2 = mb[0x1E];
		dst->type3 = mb[0x1F];
		dst->teraType = mb[0x20];
		dst->activeGimmick = mb[0x21];
		dst->typeDisplayPolicy = mb[0x22];
		dst->flags = mb[0x23];
		for (unsigned st = 0; st < 7u; ++st) {
			dst->statStages[st] = (int8_t) mb[0x24 + st];
		}
		dst->perishTurns = mb[0x2B];
		dst->tauntTurns = mb[0x2C];
		dst->encoreTurns = mb[0x2D];
		dst->wishTurns = mb[0x2E];
		dst->futureSightTurns = mb[0x2F];
	}

	memcpy(pkt->playerMoveMaxPp, raw + 0x100, sizeof(pkt->playerMoveMaxPp));
	memcpy(pkt->playerMoveTypes, raw + 0x108, sizeof(pkt->playerMoveTypes));
	for (unsigned s = 0; s < 2u; ++s) {
		for (unsigned m = 0; m < 4u; ++m) {
			pkt->playerMovePower[s][m] = ReadLE16(raw + 0x110 + (s * 4u + m) * 2u);
		}
	}
	memcpy(pkt->playerMoveCategory, raw + 0x120, sizeof(pkt->playerMoveCategory));
	memcpy(pkt->playerMoveEffVsOpp, raw + 0x128, sizeof(pkt->playerMoveEffVsOpp));
	pkt->oppKnownAbility[0] = ReadLE16(raw + 0x130);
	pkt->oppKnownAbility[1] = ReadLE16(raw + 0x132);
	for (unsigned o = 0; o < 2u; ++o) {
		for (unsigned m = 0; m < 4u; ++m) {
			pkt->oppKnownMoves[o][m] = ReadLE16(raw + 0x134 + (o * 4u + m) * 2u);
		}
	}
	memcpy(pkt->oppKnownMoveTypes, raw + 0x144, sizeof(pkt->oppKnownMoveTypes));

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 32-byte HPT6 v1 non-modal live battle HUD packet
 * from GBA EWRAM describing Doubles opponent HP% badge coordinates and values.
 */
static bool SnapshotBattleLivePacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaBattleLivePacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0);
	uint16_t version = ReadLE16(raw + 4);
	uint16_t screenId = ReadLE16(raw + 6);
	if (magic != POKE_EXT_BATTLE_LIVE_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_BATTLE_LIVE_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaBattleLivePacket* pkt = &ext->battleLivePacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x08);
	pkt->active = raw[0x0C];
	pkt->isDoubles = raw[0x0D];
	pkt->reserved = ReadLE16(raw + 0x0E);

	for (unsigned k = 0; k < 2u; ++k) {
		const uint8_t* b = raw + 0x10 + k * 8u;
		pkt->oppBadges[k].visible = b[0];
		pkt->oppBadges[k].hpPercent = b[1];
		pkt->oppBadges[k].gbaX = (int16_t) ReadLE16(b + 2);
		pkt->oppBadges[k].gbaY = (int16_t) ReadLE16(b + 4);
		pkt->oppBadges[k].reserved = ReadLE16(b + 6);
	}

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 464-byte HPT7 v1 Poketopia Colosseum packet from
 * GBA EWRAM (Lobby, 7-battle Intermission, and Result screens).
 */
static bool SnapshotColosseumPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaColosseumPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0);
	uint16_t version = ReadLE16(raw + 4);
	uint16_t screenId = ReadLE16(raw + 6);
	if (magic != POKE_EXT_COLOSSEUM_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_COLOSSEUM_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaColosseumPacket* pkt = &ext->colosseumPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008);

	pkt->screenMode = raw[0x00C];
	pkt->activeTab = raw[0x00D];
	pkt->selectedCup = raw[0x00E];
	pkt->selectedFormat = raw[0x00F];
	pkt->selectedRank = raw[0x010];
	pkt->entrySource = raw[0x011];
	pkt->entryIndex = raw[0x012];
	pkt->setupCursor = raw[0x013];
	pkt->shopCursor = raw[0x014];
	pkt->sandboxUnlocked = raw[0x015];
	pkt->entryValid = raw[0x016];
	pkt->entryViolation = raw[0x017];

	pkt->battlePoints = ReadLE16(raw + 0x018);
	pkt->totalWins = ReadLE16(raw + 0x01A);
	pkt->totalLosses = ReadLE16(raw + 0x01C);
	pkt->currentStreak = ReadLE16(raw + 0x01E);
	pkt->lifetimeBp = ReadLE32(raw + 0x020);
	pkt->shopPurchasedMask = ReadLE32(raw + 0x024);
	pkt->rentalUnlockedMask = raw[0x028];
	pkt->rentalEligibleMask = raw[0x029];
	pkt->battleIndex = raw[0x02A];
	pkt->battlesWonInRun = raw[0x02B];
	pkt->bpEarnedInRun = ReadLE16(raw + 0x02C);
	pkt->lastBattleBpAwarded = ReadLE16(raw + 0x02E);
	pkt->runCleared = raw[0x030];
	pkt->opponentIsLeader = raw[0x031];
	pkt->previewCount = raw[0x032];
	pkt->oppPreviewCount = raw[0x033];
	pkt->newlyUnlockedMask = raw[0x034];
	pkt->retireConfirm = raw[0x035];

	for (unsigned c = 0; c < POKE_COLOSSEUM_CUP_COUNT; ++c) {
		const uint8_t* p = raw + 0x038 + c * 12u;
		pkt->cups[c].unlocked = p[0];
		pkt->cups[c].masterUnlocked = p[1];
		pkt->cups[c].restrictedPolicy = p[2];
		pkt->cups[c].gimmickMask = p[3];
		pkt->cups[c].rentalOnly = p[4];
		pkt->cups[c].singlesClearRank = p[5];
		pkt->cups[c].doublesClearRank = p[6];
		pkt->cups[c].singlesBestWins = p[7];
		pkt->cups[c].doublesBestWins = p[8];
		pkt->cups[c].bpClearStd = p[9];
		pkt->cups[c].totalClears = ReadLE16(p + 10);
	}

	for (unsigned m = 0; m < 6u; ++m) {
		const uint8_t* p = raw + 0x074 + m * 4u;
		pkt->previewTeam[m].species = ReadLE16(p + 0);
		pkt->previewTeam[m].heldItem = ReadLE16(p + 2);
		const uint8_t* o = raw + 0x08C + m * 4u;
		pkt->oppPreview[m].species = ReadLE16(o + 0);
		pkt->oppPreview[m].heldItem = ReadLE16(o + 2);
	}

	memcpy(pkt->opponentNameUtf8, raw + 0x0A4, sizeof(pkt->opponentNameUtf8));
	pkt->opponentNameUtf8[sizeof(pkt->opponentNameUtf8) - 1] = '\0';
	memcpy(pkt->opponentThemeUtf8, raw + 0x0C4, sizeof(pkt->opponentThemeUtf8));
	pkt->opponentThemeUtf8[sizeof(pkt->opponentThemeUtf8) - 1] = '\0';
	memcpy(pkt->teamLabelUtf8, raw + 0x104, sizeof(pkt->teamLabelUtf8));
	pkt->teamLabelUtf8[sizeof(pkt->teamLabelUtf8) - 1] = '\0';
	memcpy(pkt->statusUtf8, raw + 0x134, sizeof(pkt->statusUtf8));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1] = '\0';

	ext->validPacketsReceived++;
	return true;
}

static bool SnapshotBattleUiPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t addr = ext->packetPtr;
	if (addr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = addr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaBattleUiPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}
	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;

	uint32_t magic = ReadLE32(raw + 0x000);
	uint16_t version = ReadLE16(raw + 0x004);
	uint16_t screenId = ReadLE16(raw + 0x006);
	if (magic != POKE_EXT_BATTLE_UI_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_BATTLE_UI_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaBattleUiPacket* pkt = &ext->battleUiPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008);

	pkt->active = raw[0x00C];
	pkt->phase = raw[0x00D];
	pkt->isDoubles = raw[0x00E];
	pkt->isWild = raw[0x00F];
	pkt->bagEnabled = raw[0x010];
	pkt->canCancelPartner = raw[0x011];
	pkt->actionCursor = raw[0x012];
	pkt->moveCursor = raw[0x013];
	pkt->moveCount = raw[0x014];
	pkt->actingSlot = raw[0x015];
	pkt->targetMask = raw[0x016];
	pkt->primaryTargetSlot = raw[0x017];
	pkt->surrenderMode = raw[0x018];
	pkt->surrenderDialogOpen = raw[0x019];
	pkt->surrenderCursor = raw[0x01A];
	pkt->surrenderHoldPct = raw[0x01B];

	pkt->turnNumber = ReadLE16(raw + 0x01C);
	pkt->playerAliveCount = raw[0x01E];
	pkt->playerTotalCount = raw[0x01F];
	pkt->oppAliveCount = raw[0x020];
	pkt->oppTotalCount = raw[0x021];
	pkt->weather = raw[0x022];
	pkt->terrain = raw[0x023];
	pkt->usableGimmickMask = raw[0x024];
	pkt->selectedGimmick = raw[0x025];
	pkt->gimmickArmed = raw[0x026];
	pkt->zmoveViable = raw[0x027];
	pkt->zmoveViewing = raw[0x028];
	pkt->actingTeraType = raw[0x029];
	pkt->uiFlags = raw[0x02A];
	pkt->headerReserved = raw[0x02B];
	pkt->lastUsedBallItem = ReadLE16(raw + 0x02C);
	pkt->headerReserved2 = ReadLE16(raw + 0x02E);

	for (unsigned i = 0; i < 4u; ++i) {
		const uint8_t* p = raw + 0x030u + i * 20u;
		struct PoketopiaBattleUiSlot* sv = &pkt->battlers[i];
		sv->species = ReadLE16(p + 0x00);
		sv->hp = ReadLE16(p + 0x02);
		sv->maxHp = ReadLE16(p + 0x04);
		sv->heldItem = ReadLE16(p + 0x06);
		sv->hpPercent = p[0x08];
		sv->level = p[0x09];
		sv->status1Code = p[0x0A];
		sv->type1 = p[0x0B];
		sv->type2 = p[0x0C];
		sv->typeDisplayPolicy = p[0x0D];
		sv->activeGimmick = p[0x0E];
		sv->teraType = p[0x0F];
		sv->flags = p[0x10];
	}

	for (unsigned i = 0; i < 4u; ++i) {
		const uint8_t* p = raw + 0x080u + i * 16u;
		struct PoketopiaBattleUiMove* mv = &pkt->moves[i];
		mv->move = ReadLE16(p + 0x00);
		mv->baseMove = ReadLE16(p + 0x02);
		mv->power = ReadLE16(p + 0x04);
		mv->type = p[0x06];
		mv->category = p[0x07];
		mv->accuracy = p[0x08];
		mv->pp = p[0x09];
		mv->maxPp = p[0x0A];
		mv->targetClass = p[0x0B];
		mv->effVsOpp0 = p[0x0C];
		mv->effVsOpp1 = p[0x0D];
		mv->moveFlags = p[0x0E];
		mv->reserved = p[0x0F];
	}

	memcpy(pkt->promptUtf8, raw + 0x0C0, sizeof(pkt->promptUtf8));
	pkt->promptUtf8[sizeof(pkt->promptUtf8) - 1] = '\0';

	pkt->actingAbility = ReadLE16(raw + 0x100);
	pkt->slotHudVisibleMask = raw[0x102];
	pkt->slotActionDoneMask = raw[0x103];
	pkt->weatherTurns = raw[0x104];
	pkt->terrainTurns = raw[0x105];
	pkt->trickRoomTurns = raw[0x106];
	pkt->gravityTurns = raw[0x107];
	for (unsigned s = 0; s < 2u; ++s) {
		pkt->sideReflectTurns[s] = raw[0x108u + s];
		pkt->sideLightScreenTurns[s] = raw[0x10Au + s];
		pkt->sideAuroraVeilTurns[s] = raw[0x10Cu + s];
		pkt->sideTailwindTurns[s] = raw[0x10Eu + s];
		pkt->sideHazardFlags[s] = raw[0x110u + s];
		pkt->sideSpikes[s] = raw[0x112u + s];
		pkt->sideToxicSpikes[s] = raw[0x114u + s];
		pkt->sideExtraFlags[s] = raw[0x116u + s];
	}
	for (unsigned i = 0; i < 4u; ++i) {
		pkt->slotGender[i] = raw[0x118u + i];
		pkt->slotHpFrac[i] = raw[0x11Cu + i];
		for (unsigned st = 0; st < 7u; ++st) {
			pkt->statStages[i][st] = (int8_t) raw[0x120u + i * 7u + st];
		}
	}
	memcpy(pkt->playerBallState, raw + 0x13Cu, sizeof(pkt->playerBallState));
	memcpy(pkt->oppBallState, raw + 0x142u, sizeof(pkt->oppBallState));

	ext->validPacketsReceived++;
	return true;
}

void GBAPoketopiaInit(struct GBAPoketopiaExt* ext) {
	memset(ext, 0, sizeof(*ext));
	ext->hudAnimAlpha = 1.0f;
}

void GBAPoketopiaReset(struct GBAPoketopiaExt* ext) {
	ext->probed = false;
	ext->overlayActive = false;
	ext->liveHudActive = false;
	ext->battleUiActive = false;
	ext->dirty = true;
	ext->lastCmd = POKE_EXT_CMD_HIDE;
	ext->activeScreen = POKE_EXT_CMD_HIDE;
	ext->seq = 0;
	ext->packetPtr = 0;
	ext->vkeys = 0;
	ext->lastRenderedVkeys = 0;
	ext->validPacketsReceived = 0;
	ext->invalidPacketsRejected = 0;
	memset(&ext->packet, 0, sizeof(ext->packet));
	memset(&ext->editorPacket, 0, sizeof(ext->editorPacket));
	memset(&ext->statusPacket, 0, sizeof(ext->statusPacket));
	memset(&ext->movePacket, 0, sizeof(ext->movePacket));
	memset(&ext->battleHudPacket, 0, sizeof(ext->battleHudPacket));
	memset(&ext->battleLivePacket, 0, sizeof(ext->battleLivePacket));
	memset(&ext->colosseumPacket, 0, sizeof(ext->colosseumPacket));
	memset(&ext->battleUiPacket, 0, sizeof(ext->battleUiPacket));
	memset(ext->hudDispHp, 0, sizeof(ext->hudDispHp));
	memset(ext->hudTrailHp, 0, sizeof(ext->hudTrailHp));
	memset(ext->hudTrailHold, 0, sizeof(ext->hudTrailHold));
	memset(ext->hudLastSpecies, 0, sizeof(ext->hudLastSpecies));
	ext->hudLastVisibleMask = 0;
	ext->hudAnimAlpha = 1.0f;
	ext->hudFrameCounter = 0;
}

void GBAPoketopiaDeinit(struct GBAPoketopiaExt* ext) {
	DestroyAssets(ext);
#ifdef USE_FREETYPE
	if (ext->fontBold) {
		mFontDestroy(ext->fontBold);
		ext->fontBold = NULL;
	}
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
			ext->activeScreen = POKE_EXT_CMD_HIDE;
			ext->overlayActive = false;
			ext->dirty = true;
		} else if (value == POKE_EXT_CMD_TEAM_PREVIEW_V4) {
			ext->lastCmd = value;
			if (SnapshotPacketFromEwram(gba, ext)) {
				ext->activeScreen = ext->packet.screenId;
				ext->overlayActive = (ext->packet.screenId != POKE_EXT_CMD_HIDE);
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_TEAM_EDITOR_V1) {
			ext->lastCmd = value;
			if (SnapshotEditorPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_TEAM_EDITOR_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_STATUS_EDITOR_V1) {
			ext->lastCmd = value;
			if (SnapshotStatusPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_STATUS_EDITOR_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_MOVE_EDITOR_V1) {
			ext->lastCmd = value;
			if (SnapshotMovePacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_MOVE_EDITOR_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_BATTLE_HUD_V1) {
			ext->lastCmd = value;
			if (SnapshotBattleHudPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_BATTLE_HUD_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_BATTLE_LIVE_V1) {
			ext->lastCmd = value;
			if (SnapshotBattleLivePacketFromEwram(gba, ext)) {
				ext->liveHudActive = (ext->battleLivePacket.active != 0);
			}
		} else if (value == POKE_EXT_CMD_COLOSSEUM_V1) {
			ext->lastCmd = value;
			if (SnapshotColosseumPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_COLOSSEUM_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_BATTLE_UI_V1) {
			ext->lastCmd = value;
			if (SnapshotBattleUiPacketFromEwram(gba, ext)) {
				ext->battleUiActive = (ext->battleUiPacket.active != 0);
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
/*
 * Probes candidate directories in priority order for the first readable font file
 * matching any filename in files[] (local runtime lookup; zero font bundling).
 */
static struct mFont* OpenFirstFontFromDirs(
	char (*dirs)[256], size_t dirCount,
	const char* const* files, size_t fileCount) {
	char path[512];
	for (size_t f = 0; f < fileCount; ++f) {
		if (!files[f] || !files[f][0]) {
			continue;
		}
		for (size_t d = 0; d < dirCount; ++d) {
			if (!dirs[d][0]) {
				continue;
			}
			snprintf(path, sizeof(path), "%s/%s", dirs[d], files[f]);
			struct mFont* font = mFontOpen(path);
			if (font) {
				return font;
			}
		}
	}
	return NULL;
}

/*
 * Loads the 2-weight Japanese font stack (Bold for headings/names/numbers,
 * Regular/Medium for secondary copy) from local OS/WSL font directories with
 * environment-variable overrides and graceful fallback to IPAexGothic.
 */
static void EnsureFontLoaded(struct GBAPoketopiaExt* ext) {
	if (ext->fontChecked) {
		return;
	}
	ext->fontChecked = true;

	char fontDirs[16][256];
	size_t dirCount = 0;

	const char* localAppData = getenv("LOCALAPPDATA");
	if (localAppData && localAppData[0] && dirCount < 16u) {
		snprintf(fontDirs[dirCount++], sizeof(fontDirs[0]), "%s/Microsoft/Windows/Fonts", localAppData);
	}

#if defined(__linux__)
	/* Check active Linux user's Windows user-fonts directory first under WSL. */
	const char* curUser = getenv("USER");
	if (curUser && curUser[0] && dirCount < 16u) {
		char cand[256];
		snprintf(cand, sizeof(cand), "/mnt/c/Users/%s/AppData/Local/Microsoft/Windows/Fonts", curUser);
		if (DirExists(cand)) {
			snprintf(fontDirs[dirCount++], sizeof(fontDirs[0]), "%s", cand);
		}
	}
	/* Also scan /mnt/c/Users/<user>/AppData/Local/Microsoft/Windows/Fonts dynamically. */
	DIR* usersDir = opendir("/mnt/c/Users");
	if (usersDir) {
		struct dirent* ent;
		while ((ent = readdir(usersDir)) != NULL && dirCount < 10u) {
			if (ent->d_name[0] == '.' || !strcmp(ent->d_name, "Public")
			 || !strcmp(ent->d_name, "Default") || !strcmp(ent->d_name, "Default User")
			 || !strcmp(ent->d_name, "All Users")) {
				continue;
			}
			char cand[256];
			snprintf(cand, sizeof(cand), "/mnt/c/Users/%s/AppData/Local/Microsoft/Windows/Fonts", ent->d_name);
			if (!DirExists(cand)) {
				continue;
			}
			bool dup = false;
			for (size_t i = 0; i < dirCount; ++i) {
				if (!strcmp(fontDirs[i], cand)) {
					dup = true;
					break;
				}
			}
			if (!dup) {
				snprintf(fontDirs[dirCount++], sizeof(fontDirs[0]), "%s", cand);
			}
		}
		closedir(usersDir);
	}
	if (DirExists("/mnt/c/Windows/Fonts") && dirCount < 16u) {
		snprintf(fontDirs[dirCount++], sizeof(fontDirs[0]), "/mnt/c/Windows/Fonts");
	}
#elif defined(_WIN32)
	if (dirCount < 16u) {
		snprintf(fontDirs[dirCount++], sizeof(fontDirs[0]), "C:/Windows/Fonts");
	}
#endif

	static const char* const sLinuxDirs[] = {
		"/usr/share/fonts/opentype/ipaexfont-gothic",
		"/usr/share/fonts/opentype/noto",
		"/usr/share/fonts/truetype",
		"/usr/share/fonts/opentype/ipafont-gothic",
	};
	for (size_t i = 0; i < sizeof(sLinuxDirs) / sizeof(sLinuxDirs[0]) && dirCount < 16u; ++i) {
		if (DirExists(sLinuxDirs[i])) {
			snprintf(fontDirs[dirCount++], sizeof(fontDirs[0]), "%s", sLinuxDirs[i]);
		}
	}

	/* 1. Bold face (headings, species, moves, HP figures, action titles) */
	const char* envBold = getenv("POKETOPIA_FONT_BOLD");
	if (envBold && envBold[0]) {
		ext->fontBold = mFontOpen(envBold);
	}
	if (!ext->fontBold) {
		static const char* const sBoldFiles[] = {
			"FOT-UD角ゴ_ラージ Pr6N - B.otf",
			"FOT-UD角ゴ_ラージ Pr6N - DB.otf",
			"NotoSansJP-Bold.otf",
			"BIZ-UDGothicB.ttc",
		};
		ext->fontBold = OpenFirstFontFromDirs(
			fontDirs, dirCount, sBoldFiles, sizeof(sBoldFiles) / sizeof(sBoldFiles[0]));
	}

	/* 2. Regular/Medium face (body, sub-labels, key chips, fallback) */
	const char* envReg = getenv("POKETOPIA_FONT_REGULAR");
	if (envReg && envReg[0]) {
		ext->font = mFontOpen(envReg);
	}
	if (!ext->font) {
		const char* legacyEnv = getenv("POKE_HD_FONT");
		if (legacyEnv && legacyEnv[0]) {
			ext->font = mFontOpen(legacyEnv);
		}
	}
	if (!ext->font) {
		static const char* const sRegFiles[] = {
			"FOT-UD角ゴ_ラージ Pr6N - M.otf",
			"FOT-UD角ゴ_ラージ Pr6N - R.otf",
			"NotoSansJP-Medium.otf",
			"NotoSansJP-Regular.otf",
			"BIZ-UDGothicR.ttc",
			"ipaexg.ttf",
			"fonts-japanese-gothic.ttf",
			"ipagp.ttf",
			"NotoSansCJK-Regular.ttc",
		};
		ext->font = OpenFirstFontFromDirs(
			fontDirs, dirCount, sRegFiles, sizeof(sRegFiles) / sizeof(sRegFiles[0]));
	}
}
#endif

static uint32_t ScaleColorAlpha(uint32_t argb, float alphaMul) {
	if (alphaMul >= 0.999f) {
		return argb;
	}
	if (alphaMul <= 0.0f) {
		return argb & 0x00FFFFFFu;
	}
	uint32_t a = (argb >> 24) & 0xFFu;
	uint32_t na = (uint32_t) ((float) a * alphaMul + 0.5f);
	if (na > 255u) {
		na = 255u;
	}
	return (na << 24) | (argb & 0x00FFFFFFu);
}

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

/*
 * Draws UTF-8 text using the Bold font face when loaded (falling back cleanly
 * to the Regular/Medium face if no distinct Bold font is installed).
 */
static void DrawLabelBold(struct GBAPoketopiaExt* ext, struct mPainter* p, int pt, uint32_t color, const char* text, int x, int y, enum mAlignment align) {
#ifdef USE_FREETYPE
	struct mFont* prev = p->font;
	if (ext && ext->fontBold) {
		p->font = ext->fontBold;
	}
	DrawLabel(p, pt, color, text, x, y, align);
	p->font = prev;
#else
	(void) ext;
	DrawLabel(p, pt, color, text, x, y, align);
#endif
}

/*
 * Measures UTF-8 text width using the Bold font face when loaded.
 */
static int TextWidthPxBold(struct GBAPoketopiaExt* ext, struct mPainter* p, int pt, const char* text) {
#ifdef USE_FREETYPE
	struct mFont* f = (ext && ext->fontBold) ? ext->fontBold : p->font;
	if (!f || !text || !text[0]) {
		return 0;
	}
	struct mTextRunMetrics metrics;
	mFontSetSize(f, (unsigned) pt << mFONT_FRACT_BITS);
	mFontRunMetrics(f, text, &metrics);
	return metrics.width >> 6;
#else
	(void) ext; (void) p;
	return text ? (int) strlen(text) * pt / 2 : 0;
#endif
}

static void DrawTypeBadge(struct mPainter* p, int x, int y, int w, int h, uint8_t typeId, const char* overrideText, uint32_t overrideBg) {
	const char* label = overrideText;
	uint32_t bg = overrideBg;
	if (!label) {
		uint8_t idx = (typeId < 21u) ? typeId : 10u;
		label = sTypes[idx].name;
		bg = sTypes[idx].bg;
	}
	DrawBox(p, x, y, w, h, bg, 0xFF1F2937u, 1);
	DrawLabel(p, 7, 0xFFFFFFFFu, label, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * ---------------------------------------------------------------------------
 * Shared HD UI components: controller button glyphs, control guides, move cards
 * ---------------------------------------------------------------------------
 * Every HPT screen draws its footer and inline key hints through
 * DrawControlGuide() so key names, glyph shapes, and spacing stay identical.
 * Shapes follow input type: face buttons (A/B/X/Y) are discs, shoulders and
 * triggers (L/R/ZL/ZR) are short slabs, START/SELECT are pills, and the D-Pad
 * is a cross whose highlighted arms show the usable directions. All glyphs use
 * a flat 1px bevel (bright top edge, dark offset shadow) instead of blur.
 */

#define POKE_GLYPH_FILL    0xFFEFF7F1u
#define POKE_GLYPH_EDGE    0xFF0E3B30u
#define POKE_GLYPH_INK     0xFF1F6B58u
#define POKE_GLYPH_HILITE  0xFFFFFFFFu
#define POKE_GLYPH_DIR     0xFFF6C038u

static void DrawMoveCategoryBadge(struct mPainter* p, int x, int y, int w, int h, uint8_t category);

/*
 * Measures the pixel advance of UTF-8 text at the given point size.
 *
 * Returns:
 *   Width in whole pixels, or 0 when the font is unavailable or text is empty.
 */
static int TextWidthPx(struct mPainter* p, int pt, const char* text) {
#ifdef USE_FREETYPE
	if (!p->font || !text || !text[0]) {
		return 0;
	}
	struct mTextRunMetrics metrics;
	mFontSetSize(p->font, (unsigned) pt << mFONT_FRACT_BITS);
	mFontRunMetrics(p->font, text, &metrics);
	return metrics.width >> 6;
#else
	(void) p;
	return text ? (int) strlen(text) * pt / 2 : 0;
#endif
}

/* D-Pad arm highlight bits for DrawButtonGlyph(). */
enum {
	POKE_DPAD_UP = 1 << 0,
	POKE_DPAD_DOWN = 1 << 1,
	POKE_DPAD_LEFT = 1 << 2,
	POKE_DPAD_RIGHT = 1 << 3,
};

/*
 * Resolves a guide key token to a D-Pad highlight mask.
 *
 * Returns:
 *   Non-zero arm mask for D-Pad tokens (十字/上下/左右/上/下/左/右), 0 otherwise.
 */
static unsigned DpadMaskForToken(const char* token) {
	if (!strcmp(token, "十字")) return POKE_DPAD_UP | POKE_DPAD_DOWN | POKE_DPAD_LEFT | POKE_DPAD_RIGHT;
	if (!strcmp(token, "上下")) return POKE_DPAD_UP | POKE_DPAD_DOWN;
	if (!strcmp(token, "左右")) return POKE_DPAD_LEFT | POKE_DPAD_RIGHT;
	if (!strcmp(token, "上")) return POKE_DPAD_UP;
	if (!strcmp(token, "下")) return POKE_DPAD_DOWN;
	if (!strcmp(token, "左")) return POKE_DPAD_LEFT;
	if (!strcmp(token, "右")) return POKE_DPAD_RIGHT;
	return 0;
}

/*
 * Draws (or only measures, when draw == false) one controller button glyph
 * vertically centered on cy.
 *
 * Params:
 *   token - Key name: A/B/X/Y, L/R/ZL/ZR, START/SELECT (SEL accepted), or a D-Pad token.
 *
 * Returns:
 *   Glyph width in pixels.
 */
static int DrawButtonGlyph(struct mPainter* p, int x, int cy, const char* token, bool draw) {
	if (!strcmp(token, "SEL")) {
		token = "SELECT";
	}

	unsigned dpad = DpadMaskForToken(token);
	if (dpad) {
		if (draw) {
			/* Dark offset cross (shadow + outline), cream arms, gold active arms. */
			DrawBox(p, x + 4, cy - 7, 7, 17, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x - 1, cy - 2, 17, 7, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x + 5, cy - 7, 5, 15, POKE_GLYPH_FILL, 0, 0);
			DrawBox(p, x, cy - 2, 15, 5, POKE_GLYPH_FILL, 0, 0);
			if (dpad & POKE_DPAD_UP) DrawBox(p, x + 5, cy - 7, 5, 5, POKE_GLYPH_DIR, 0, 0);
			if (dpad & POKE_DPAD_DOWN) DrawBox(p, x + 5, cy + 3, 5, 5, POKE_GLYPH_DIR, 0, 0);
			if (dpad & POKE_DPAD_LEFT) DrawBox(p, x, cy - 2, 5, 5, POKE_GLYPH_DIR, 0, 0);
			if (dpad & POKE_DPAD_RIGHT) DrawBox(p, x + 10, cy - 2, 5, 5, POKE_GLYPH_DIR, 0, 0);
			DrawBox(p, x + 6, cy - 1, 3, 3, POKE_GLYPH_EDGE, 0, 0);
		}
		return 15;
	}

	bool face = (!strcmp(token, "A") || !strcmp(token, "B") || !strcmp(token, "X") || !strcmp(token, "Y"));
	if (face) {
		if (draw) {
			/* Pixel-crisp 16x16 rounded disc with 1px drop shadow, dark outline, cream fill, top bevel. */
			DrawBox(p, x + 3, cy - 7, 10, 16, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x + 1, cy - 5, 14, 12, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x, cy - 3, 16, 8, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x + 3, cy - 8, 10, 16, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x + 1, cy - 6, 14, 12, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x, cy - 4, 16, 8, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x + 3, cy - 7, 10, 14, POKE_GLYPH_FILL, 0, 0);
			DrawBox(p, x + 1, cy - 5, 14, 10, POKE_GLYPH_FILL, 0, 0);
			DrawBox(p, x + 4, cy - 7, 8, 1, POKE_GLYPH_HILITE, 0, 0);
			DrawLabel(p, 7, POKE_GLYPH_INK, token, x + 8, cy - 1, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		return 16;
	}

	bool pill = (!strcmp(token, "START") || !strcmp(token, "SELECT"));
	if (pill) {
		int textW = TextWidthPx(p, 6, token);
		int w = textW + 12;
		if (draw) {
			/* Pixel-crisp rounded pill with 1px drop shadow, dark outline, cream fill, top bevel. */
			DrawBox(p, x + 3, cy - 5, w - 6, 12, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x + 1, cy - 3, w - 2, 8, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x + 3, cy - 6, w - 6, 12, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x + 1, cy - 4, w - 2, 8, POKE_GLYPH_EDGE, 0, 0);
			DrawBox(p, x + 3, cy - 5, w - 6, 10, POKE_GLYPH_FILL, 0, 0);
			DrawBox(p, x + 1, cy - 3, w - 2, 6, POKE_GLYPH_FILL, 0, 0);
			DrawBox(p, x + 3, cy - 5, w - 6, 1, POKE_GLYPH_HILITE, 0, 0);
			DrawLabel(p, 6, POKE_GLYPH_INK, token, x + w / 2, cy - 1, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		return w;
	}

	/* Shoulder / trigger slab (L, R, ZL, ZR) and generic fallback for unknown tokens. */
	bool shoulder = (!strcmp(token, "L") || !strcmp(token, "R"));
	bool trigger = (!strcmp(token, "ZL") || !strcmp(token, "ZR"));
	int w = shoulder ? 18 : (trigger ? 24 : TextWidthPx(p, 6, token) + 10);
	if (draw) {
		DrawBox(p, x, cy - 6, w, 14, POKE_GLYPH_EDGE, 0, 0);
		DrawBox(p, x, cy - 7, w, 13, POKE_GLYPH_FILL, POKE_GLYPH_EDGE, 1);
		DrawBox(p, x + 1, cy - 6, w - 2, 1, POKE_GLYPH_HILITE, 0, 0);
		DrawLabel(p, (shoulder || trigger) ? 7 : 6, POKE_GLYPH_INK, token, x + w / 2, cy - 1, mALIGN_HCENTER | mALIGN_VCENTER);
	}
	return w;
}

#define POKE_GUIDE_MAX_ITEMS 16
#define POKE_GUIDE_MAX_KEYS  4

struct PoketopiaGuideItem {
	char keys[POKE_GUIDE_MAX_KEYS][16];
	unsigned keyCount;
	char label[64];
};

/*
 * Parses a guide spec such as "[十字]移動 [L/R]ボックス [A]登録" into items.
 * Text before the first '[' becomes a key-less label item. Key groups may hold
 * several keys separated by '/' or '・' (drawn as adjacent glyphs).
 *
 * Returns:
 *   Number of parsed items (at most POKE_GUIDE_MAX_ITEMS).
 */
static unsigned ParseControlGuide(const char* spec, struct PoketopiaGuideItem* items) {
	unsigned count = 0;
	const char* s = spec;
	while (*s && count < POKE_GUIDE_MAX_ITEMS) {
		while (*s == ' ') {
			s++;
		}
		if (!*s) {
			break;
		}
		struct PoketopiaGuideItem* item = &items[count];
		memset(item, 0, sizeof(*item));
		if (*s == '[') {
			const char* close = strchr(s, ']');
			if (!close) {
				break;
			}
			char group[64];
			size_t glen = (size_t) (close - s - 1);
			if (glen >= sizeof(group)) {
				glen = sizeof(group) - 1;
			}
			memcpy(group, s + 1, glen);
			group[glen] = '\0';
			/* Split on '/' and the UTF-8 middle dot (E3 83 BB). */
			char* tok = group;
			while (tok && *tok && item->keyCount < POKE_GUIDE_MAX_KEYS) {
				char* slash = strchr(tok, '/');
				char* dot = strstr(tok, "・");
				char* sep = slash;
				size_t sepLen = 1;
				if (dot && (!sep || dot < sep)) {
					sep = dot;
					sepLen = strlen("・");
				}
				if (sep) {
					*sep = '\0';
				}
				while (*tok == ' ') tok++;
				size_t tl = strlen(tok);
				while (tl > 0 && tok[tl - 1] == ' ') tok[--tl] = '\0';
				if (tl > 0) {
					snprintf(item->keys[item->keyCount++], sizeof(item->keys[0]), "%s", tok);
				}
				tok = sep ? sep + sepLen : NULL;
			}
			s = close + 1;
		}
		const char* next = strstr(s, " [");
		const char* bracket = (*s == '[') ? s : NULL;
		const char* end = bracket ? bracket : (next ? next : s + strlen(s));
		size_t llen = (size_t) (end - s);
		while (llen > 0 && s[llen - 1] == ' ') llen--;
		while (llen > 0 && *s == ' ') { s++; llen--; }
		if (llen >= sizeof(item->label)) {
			llen = sizeof(item->label) - 1;
		}
		memcpy(item->label, s, llen);
		item->label[llen] = '\0';
		s = end;
		if (item->keyCount > 0 || item->label[0]) {
			count++;
		}
	}
	return count;
}

/*
 * Lays out parsed guide items left to right (draw == false only measures).
 *
 * Returns:
 *   Total width in pixels.
 */
static int LayoutControlGuide(struct mPainter* p, const struct PoketopiaGuideItem* items, unsigned count, int x, int cy, int pt, int gap, uint32_t textColor, bool draw) {
	int cx = x;
	for (unsigned i = 0; i < count; ++i) {
		if (i > 0) {
			cx += gap;
		}
		for (unsigned k = 0; k < items[i].keyCount; ++k) {
			if (k > 0) {
				cx += 2;
			}
			cx += DrawButtonGlyph(p, cx, cy, items[i].keys[k], draw);
		}
		if (items[i].label[0]) {
			if (items[i].keyCount > 0) {
				cx += 4;
			}
			if (draw) {
				DrawLabel(p, pt, textColor, items[i].label, cx, cy, mALIGN_LEFT | mALIGN_VCENTER);
			}
			cx += TextWidthPx(p, pt, items[i].label);
		}
	}
	return cx - x;
}

/*
 * Draws a control guide spec with consistent glyphs, shrinking label size and
 * spacing until it fits between x and maxRight.
 *
 * Params:
 *   align - mALIGN_LEFT draws from x; mALIGN_HCENTER centers within [x, maxRight].
 */
static void DrawControlGuide(struct mPainter* p, const char* spec, int x, int cy, int maxRight, uint32_t textColor, int basePt, enum mAlignment align) {
	struct PoketopiaGuideItem items[POKE_GUIDE_MAX_ITEMS];
	unsigned count = ParseControlGuide(spec, items);
	static const int sGaps[] = { 14, 10, 7, 5 };
	int pt = basePt;
	int gap = sGaps[0];
	int width = 0;
	bool fits = false;
	for (int ptStep = 0; ptStep < 2 && !fits; ++ptStep) {
		pt = basePt - ptStep;
		for (size_t g = 0; g < sizeof(sGaps) / sizeof(sGaps[0]); ++g) {
			gap = sGaps[g];
			width = LayoutControlGuide(p, items, count, x, cy, pt, gap, textColor, false);
			if (x + width <= maxRight) {
				fits = true;
				break;
			}
		}
	}
	int startX = x;
	if ((align & mALIGN_HCENTER) && width < maxRight - x) {
		startX = x + (maxRight - x - width) / 2;
	}
	LayoutControlGuide(p, items, count, startX, cy, pt, gap, textColor, true);
}

/* Draws the shared 26px footer strip and its control guide. */
static void DrawFooterGuide(struct mPainter* p, const char* spec) {
	DrawBox(p, 0, 454, POKE_EXT_WIDTH, 26, 0xFF1F6B58u, 0, 0);
	DrawBox(p, 0, 454, POKE_EXT_WIDTH, 1, 0xFF62B48Bu, 0, 0);
	DrawControlGuide(p, spec, 16, 467, POKE_EXT_WIDTH - 12, 0xFFEAF7EEu, 8, mALIGN_LEFT);
}

/*
 * Draws a base-only type badge ("<type>(基本)") using the badge colour of type.
 */
static void DrawBaseOnlyTypeBadge(struct mPainter* p, int x, int y, int w, int h, uint8_t typeId) {
	uint8_t idx = (typeId < 21u) ? typeId : 1u;
	char label[32];
	snprintf(label, sizeof(label), "%s(基本)", sTypes[idx].name);
	DrawTypeBadge(p, x, y, w, h, idx, label, sTypes[idx].bg);
}

/*
 * Draws one move card shared by HPT1 / HPT2 detail bands: type-coloured left
 * strip, move name (auto-shrunk to fit), and damage-category badge.
 *
 * Params:
 *   store  - Asset store with optional moves_meta.tsv data (may be NULL).
 *   hidden - TRUE draws a concealed "???" card (opponent side).
 */
static void DrawMoveCard(const struct PoketopiaAssetStore* store, struct mPainter* p, int x, int y, int w, int h, uint16_t moveId, const char* name, bool hidden) {
	const struct PoketopiaMoveMeta* meta = (store && moveId < POKE_MOVE_META_CAPACITY && store->moveMeta[moveId].valid)
		? &store->moveMeta[moveId] : NULL;
	bool empty = (moveId == 0);

	DrawBox(p, x, y, w, h, (hidden || empty) ? 0xFFF1F6F3u : 0xFFFFFFFFu, 0xFF9ABBA8u, 1);
	if (hidden || empty) {
		DrawLabel(p, 8, 0xFF7A8C82u, hidden ? "???" : "---", x + 12, y + h / 2, mALIGN_LEFT | mALIGN_VCENTER);
		return;
	}

	int nameX = x + 12;
	int nameMaxW = w - 20;
	if (meta) {
		uint8_t tIdx = (meta->type < 21u) ? meta->type : 10u;
		DrawBox(p, x + 1, y + 1, 6, h - 2, sTypes[tIdx].bg, 0, 0);
		nameX = x + 14;
		nameMaxW = w - 14 - 42;
		DrawMoveCategoryBadge(p, x + w - 38, y + h / 2 - 8, 32, 16, meta->category);
	}

	int pt = 8;
	while (pt > 6 && TextWidthPx(p, pt, name) > nameMaxW) {
		pt--;
	}
	DrawLabel(p, pt, 0xFF343A37u, name, nameX, y + h / 2, mALIGN_LEFT | mALIGN_VCENTER);
}

/*
 * ---------------------------------------------------------------------------
 * Reusable High-Contrast Unified Button Chips & Slanted Contrast Slabs
 * (inspired by high-contrast action-game HUD readability, kept strictly within
 * the Emerald unified palette: #1F6B58 / #3A8B70 / #EFF7F1 / #FFFFFF /
 * #343836 / #F06824 / #F6C038 / #217A63 / #B8564E + #1F2925 charcoal chips).
 *
 * Currently wired into HPT8 (DrawBattleUiOverlay) and designed for future
 * reuse across HPT1..HPT7 without changing packet ABIs.
 * ---------------------------------------------------------------------------
 */

enum PoketopiaUiChipState {
	POKE_UI_CHIP_DEFAULT = 0,  /* Raised physical bevel, charcoal fill, white text */
	POKE_UI_CHIP_PRESSED = 1,  /* Depressed +1px, gold active rim (#F6C038) */
	POKE_UI_CHIP_DISABLED = 2, /* Flat muted slate, dimmed ink, no drop shadow */
};

enum PoketopiaUiChipShape {
	POKE_UI_CHIP_ROUND = 0,     /* Face buttons: A / B / X / Y */
	POKE_UI_CHIP_SHOULDER = 1,  /* Shoulder & trigger wide rounded chips: L / R / ZL / ZR */
	POKE_UI_CHIP_PILL = 2,      /* Functional & stick pills: START / SELECT / SEL / L3/F */
	POKE_UI_CHIP_ARROW_LR = 3,  /* Left/Right directional arrow chip: ◀/▶ */
	POKE_UI_CHIP_ARROW_L = 4,   /* Single left arrow chip: ◀ */
	POKE_UI_CHIP_ARROW_R = 5,   /* Single right arrow chip: ▶ */
	POKE_UI_CHIP_DPAD = 6,      /* Four-way directional cross chip: 十字 */
};

#define POKE_UICHIP_SHADOW      0xFF0A120Fu
#define POKE_UICHIP_FILL        0xFF1F2925u
#define POKE_UICHIP_RIM         0xFFE6F3ECu
#define POKE_UICHIP_BEVEL_TOP   0xFF42574Fu
#define POKE_UICHIP_BEVEL_BOT   0xFF101714u
#define POKE_UICHIP_INK         0xFFFFFFFFu

#define POKE_UICHIP_PRESS_FILL  0xFF121A17u
#define POKE_UICHIP_PRESS_RIM   0xFFF6C038u
#define POKE_UICHIP_PRESS_TOP   0xFFF06824u
#define POKE_UICHIP_PRESS_BOT   0xFF0A0F0Du
#define POKE_UICHIP_PRESS_INK   0xFFF6C038u

#define POKE_UICHIP_DIS_FILL    0xFF4B5853u
#define POKE_UICHIP_DIS_RIM     0xFF83948Du
#define POKE_UICHIP_DIS_TOP     0xFF5F6F69u
#define POKE_UICHIP_DIS_BOT     0xFF3A4541u
#define POKE_UICHIP_DIS_INK     0xFFBAC7C2u

/*
 * Draws a horizontal contrast slab with angled left/right end-cuts, gap-free
 * diagonal borders, and an optional 1px inner top highlight bevel.
 *
 * Params:
 *   leftSlant  - Horizontal shift from top-left to bottom-left (e.g. -10 leans '/').
 *   rightSlant - Horizontal shift from top-right to bottom-right (e.g. -10 leans '/').
 *   border     - Outline ARGB color, or 0 to draw borderless.
 *   topHilite  - Inner 1px top highlight color, or 0 to disable.
 *
 * Precondition:
 *   Caller ensures [y, y + h) stays inside the intended HUD band (e.g. y=0..27).
 */
static void DrawSlantedSlab(
	struct mPainter* p, int x, int y, int w, int h,
	int leftSlant, int rightSlant,
	uint32_t fill, uint32_t border, uint32_t topHilite) {
	if (w <= 0 || h <= 0) {
		return;
	}
	int denom = (h > 1) ? (h - 1) : 1;
	for (int row = 0; row < h; ++row) {
		int lOff = (leftSlant * row) / denom;
		int rOff = (rightSlant * row) / denom;
		int rx0 = x + lOff;
		int rx1 = x + w + rOff;
		int rw = rx1 - rx0;
		if (rw <= 0) {
			continue;
		}
		if (border != 0 && (row == 0 || row == h - 1 || rw <= 4)) {
			DrawBox(p, rx0, y + row, rw, 1, border, 0, 0);
			continue;
		}
		if (border != 0) {
			int lbw = (leftSlant != 0) ? 2 : 1;
			int rbw = (rightSlant != 0) ? 2 : 1;
			if (lbw + rbw >= rw) {
				DrawBox(p, rx0, y + row, rw, 1, border, 0, 0);
				continue;
			}
			DrawBox(p, rx0, y + row, lbw, 1, border, 0, 0);
			DrawBox(p, rx1 - rbw, y + row, rbw, 1, border, 0, 0);
			uint32_t rowFill = (row == 1 && topHilite != 0) ? topHilite : fill;
			DrawBox(p, rx0 + lbw, y + row, rw - lbw - rbw, 1, rowFill, 0, 0);
		} else {
			uint32_t rowFill = (row == 0 && topHilite != 0) ? topHilite : fill;
			DrawBox(p, rx0, y + row, rw, 1, rowFill, 0, 0);
		}
	}
}

/*
 * Draws a filled horizontal progress bar clipped strictly inside a slanted slab
 * (used by the top-bar Surrender hold gauge so fill never leaks past the cut).
 */
static void DrawSlantedProgressFill(
	struct mPainter* p, int x, int y, int w, int h,
	int leftSlant, int rightSlant, int fillW, uint32_t fillColor) {
	if (w <= 4 || h <= 4 || fillW <= 0) {
		return;
	}
	int denom = (h > 1) ? (h - 1) : 1;
	for (int row = 2; row < h - 2; ++row) {
		int lOff = (leftSlant * row) / denom;
		int rOff = (rightSlant * row) / denom;
		int ix0 = x + lOff + ((leftSlant != 0) ? 3 : 2);
		int ix1 = x + w + rOff - ((rightSlant != 0) ? 3 : 2);
		int endX = ix0 + fillW;
		if (endX > ix1) {
			endX = ix1;
		}
		if (endX > ix0) {
			DrawBox(p, ix0, y + row, endX - ix0, 1, fillColor, 0, 0);
		}
	}
}

/*
 * Draws a pixel-crisp 4x7 triangular directional arrow centered at (cx, cy).
 * dir < 0 points left ('◀'), dir > 0 points right ('▶').
 */
static void DrawPixelTriArrow(struct mPainter* p, int cx, int cy, int dir, uint32_t color) {
	if (dir < 0) {
		DrawBox(p, cx - 2, cy,     1, 1, color, 0, 0);
		DrawBox(p, cx - 1, cy - 1, 1, 3, color, 0, 0);
		DrawBox(p, cx,     cy - 2, 1, 5, color, 0, 0);
		DrawBox(p, cx + 1, cy - 3, 1, 7, color, 0, 0);
	} else {
		DrawBox(p, cx - 1, cy - 3, 1, 7, color, 0, 0);
		DrawBox(p, cx,     cy - 2, 1, 5, color, 0, 0);
		DrawBox(p, cx + 1, cy - 1, 1, 3, color, 0, 0);
		DrawBox(p, cx + 2, cy,     1, 1, color, 0, 0);
	}
}

/*
 * Resolves chip colors and vertical press offset from enum PoketopiaUiChipState.
 */
static void ResolveUiChipPalette(
	enum PoketopiaUiChipState state,
	uint32_t* outFill, uint32_t* outRim,
	uint32_t* outTop, uint32_t* outBot,
	uint32_t* outInk, int* outYShift, bool* outShadow) {
	if (state == POKE_UI_CHIP_PRESSED) {
		*outFill = POKE_UICHIP_PRESS_FILL;
		*outRim = POKE_UICHIP_PRESS_RIM;
		*outTop = POKE_UICHIP_PRESS_TOP;
		*outBot = POKE_UICHIP_PRESS_BOT;
		*outInk = POKE_UICHIP_PRESS_INK;
		*outYShift = 1;
		*outShadow = false;
	} else if (state == POKE_UI_CHIP_DISABLED) {
		*outFill = POKE_UICHIP_DIS_FILL;
		*outRim = POKE_UICHIP_DIS_RIM;
		*outTop = POKE_UICHIP_DIS_TOP;
		*outBot = POKE_UICHIP_DIS_BOT;
		*outInk = POKE_UICHIP_DIS_INK;
		*outYShift = 0;
		*outShadow = false;
	} else {
		*outFill = POKE_UICHIP_FILL;
		*outRim = POKE_UICHIP_RIM;
		*outTop = POKE_UICHIP_BEVEL_TOP;
		*outBot = POKE_UICHIP_BEVEL_BOT;
		*outInk = POKE_UICHIP_INK;
		*outYShift = 0;
		*outShadow = true;
	}
}

/*
 * Draws a pixel-crisp 16x16 circular button body with optional 1px drop shadow,
 * bright outer ring, charcoal interior, and subtle 1px top/bottom physical bevel.
 * Uses explicit horizontal spans to avoid mPainterDrawCircle strokeWidth=0 gaps.
 */
static void DrawUiChipCircle16(
	struct mPainter* p, int x, int cy, enum PoketopiaUiChipState state) {
	static const int sOuterInset[8] = { 5, 3, 2, 1, 1, 0, 0, 0 };
	static const int sInnerInset[7] = { 5, 3, 2, 2, 1, 1, 1 };
	uint32_t fill, rim, topB, botB, ink;
	int yShift = 0;
	bool shadow = false;
	ResolveUiChipPalette(state, &fill, &rim, &topB, &botB, &ink, &yShift, &shadow);
	(void) ink;

	int topY = cy - 8 + yShift;
	if (shadow) {
		for (int i = 0; i < 8; ++i) {
			int ins = sOuterInset[i];
			DrawBox(p, x + ins, topY + i + 1, 16 - ins * 2, 1, POKE_UICHIP_SHADOW, 0, 0);
			DrawBox(p, x + ins, topY + 15 - i + 1, 16 - ins * 2, 1, POKE_UICHIP_SHADOW, 0, 0);
		}
	}
	for (int i = 0; i < 8; ++i) {
		int ins = sOuterInset[i];
		DrawBox(p, x + ins, topY + i, 16 - ins * 2, 1, rim, 0, 0);
		DrawBox(p, x + ins, topY + 15 - i, 16 - ins * 2, 1, rim, 0, 0);
	}
	for (int i = 0; i < 7; ++i) {
		int ins = sInnerInset[i];
		uint32_t cTop = (i == 0) ? topB : fill;
		uint32_t cBot = (i == 0) ? botB : fill;
		DrawBox(p, x + ins, topY + 1 + i, 16 - ins * 2, 1, cTop, 0, 0);
		DrawBox(p, x + ins, topY + 14 - i, 16 - ins * 2, 1, cBot, 0, 0);
	}
}

/*
 * Draws a rounded shoulder/trigger or pill chip body centered vertically on cy.
 *
 * Params:
 *   pillShape - TRUE uses capsule corners (radius 4); FALSE uses shoulder corners (radius 2).
 */
static void DrawUiChipRoundedRect(
	struct mPainter* p, int x, int cy, int w, int h,
	bool pillShape, enum PoketopiaUiChipState state) {
	if (w < 8 || h < 8) {
		return;
	}
	uint32_t fill, rim, topB, botB, ink;
	int yShift = 0;
	bool shadow = false;
	ResolveUiChipPalette(state, &fill, &rim, &topB, &botB, &ink, &yShift, &shadow);
	(void) ink;

	int topY = cy - h / 2 + yShift;
	int c0 = pillShape ? 4 : 2;
	int c1 = pillShape ? 2 : 1;
	int c2 = pillShape ? 1 : 0;

	/* Drop shadow shifted +1px down for raised DEFAULT state. */
	if (shadow) {
		for (int row = 0; row < h; ++row) {
			int d = (row < h - 1 - row) ? row : (h - 1 - row);
			int ins = (d == 0) ? c0 : ((d == 1) ? c1 : ((d == 2) ? c2 : 0));
			if (w > ins * 2) {
				DrawBox(p, x + ins, topY + row + 1, w - ins * 2, 1, POKE_UICHIP_SHADOW, 0, 0);
			}
		}
	}

	/* Crisp outer rim + charcoal fill + 1px inner top/bottom bevel. */
	for (int row = 0; row < h; ++row) {
		int d = (row < h - 1 - row) ? row : (h - 1 - row);
		int ins = (d == 0) ? c0 : ((d == 1) ? c1 : ((d == 2) ? c2 : 0));
		if (w <= ins * 2) {
			continue;
		}
		DrawBox(p, x + ins, topY + row, w - ins * 2, 1, rim, 0, 0);
		if (row == 0 || row == h - 1) {
			continue;
		}
		int innerIns = ins + 1;
		if (d == 1 && pillShape) {
			innerIns = c0;
		} else if (d == 1 && !pillShape) {
			innerIns = c0;
		}
		if (w > innerIns * 2) {
			uint32_t rFill = (row == 1) ? topB : ((row == h - 2) ? botB : fill);
			DrawBox(p, x + innerIns, topY + row, w - innerIns * 2, 1, rFill, 0, 0);
		}
	}
}

/*
 * Classifies a key token into its canonical controller button silhouette.
 */
static enum PoketopiaUiChipShape ClassifyUiChipToken(const char* token) {
	if (!token || !token[0]) {
		return POKE_UI_CHIP_PILL;
	}
	if (!strcmp(token, "A") || !strcmp(token, "B") || !strcmp(token, "X") || !strcmp(token, "Y")) {
		return POKE_UI_CHIP_ROUND;
	}
	if (!strcmp(token, "L") || !strcmp(token, "R") || !strcmp(token, "ZL") || !strcmp(token, "ZR")) {
		return POKE_UI_CHIP_SHOULDER;
	}
	if (!strcmp(token, "◀/▶") || !strcmp(token, "左右")) {
		return POKE_UI_CHIP_ARROW_LR;
	}
	if (!strcmp(token, "◀") || !strcmp(token, "左")) {
		return POKE_UI_CHIP_ARROW_L;
	}
	if (!strcmp(token, "▶") || !strcmp(token, "右")) {
		return POKE_UI_CHIP_ARROW_R;
	}
	if (!strcmp(token, "十字")) {
		return POKE_UI_CHIP_DPAD;
	}
	return POKE_UI_CHIP_PILL;
}

/*
 * Draws (or only measures when draw == false) one unified high-contrast button
 * chip vertically centered on cy.
 *
 * Params:
 *   token - Key name (A/B/X/Y, L/R/ZL/ZR, START/SELECT/SEL/L3/F, ◀/▶, ◀, ▶, 十字).
 *   state - Visual state (DEFAULT, PRESSED, DISABLED).
 *   draw  - FALSE measures width without modifying the canvas.
 *
 * Returns:
 *   Chip width in pixels (0 when token is NULL/empty).
 */
static int DrawUiButtonChip(
	struct mPainter* p, int x, int cy,
	const char* token, enum PoketopiaUiChipState state, bool draw) {
	if (!token || !token[0]) {
		return 0;
	}
	enum PoketopiaUiChipShape shape = ClassifyUiChipToken(token);
	uint32_t fill, rim, topB, botB, ink;
	int yShift = 0;
	bool shadow = false;
	ResolveUiChipPalette(state, &fill, &rim, &topB, &botB, &ink, &yShift, &shadow);

	if (shape == POKE_UI_CHIP_ROUND) {
		if (draw) {
			DrawUiChipCircle16(p, x, cy, state);
			DrawLabel(p, 7, ink, token, x + 8, cy + yShift - 1, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		return 16;
	}

	if (shape == POKE_UI_CHIP_SHOULDER) {
		bool twoChar = (token[1] != '\0');
		int w = twoChar ? 28 : 22;
		if (draw) {
			DrawUiChipRoundedRect(p, x, cy, w, 15, false, state);
			DrawLabel(p, 7, ink, token, x + w / 2, cy + yShift - 1, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		return w;
	}

	if (shape == POKE_UI_CHIP_ARROW_LR) {
		int w = 28;
		if (draw) {
			DrawUiChipRoundedRect(p, x, cy, w, 15, true, state);
			DrawPixelTriArrow(p, x + 8, cy + yShift, -1, ink);
			DrawBox(p, x + 13, cy + yShift - 2, 2, 5, (state == POKE_UI_CHIP_DISABLED) ? topB : 0xFF62B48Bu, 0, 0);
			DrawPixelTriArrow(p, x + 20, cy + yShift, +1, ink);
		}
		return w;
	}

	if (shape == POKE_UI_CHIP_ARROW_L || shape == POKE_UI_CHIP_ARROW_R) {
		int w = 18;
		if (draw) {
			DrawUiChipRoundedRect(p, x, cy, w, 15, true, state);
			DrawPixelTriArrow(p, x + w / 2, cy + yShift, (shape == POKE_UI_CHIP_ARROW_L) ? -1 : +1, ink);
		}
		return w;
	}

	if (shape == POKE_UI_CHIP_DPAD) {
		if (draw) {
			int by = cy + yShift;
			if (shadow) {
				DrawBox(p, x + 4, by - 7, 8, 17, POKE_UICHIP_SHADOW, 0, 0);
				DrawBox(p, x,     by - 3, 16, 8, POKE_UICHIP_SHADOW, 0, 0);
			}
			/* Bright outer rim cross */
			DrawBox(p, x + 4, by - 8, 8, 16, rim, 0, 0);
			DrawBox(p, x,     by - 4, 16, 8, rim, 0, 0);
			/* Dark charcoal cross body */
			DrawBox(p, x + 5, by - 7, 6, 14, fill, 0, 0);
			DrawBox(p, x + 1, by - 3, 14, 6, fill, 0, 0);
			/* High-contrast directional pips + subtle center hub */
			uint32_t pipCol = (state == POKE_UI_CHIP_DISABLED) ? ink : 0xFFF6C038u;
			DrawBox(p, x + 7, by - 6, 2, 2, pipCol, 0, 0);
			DrawBox(p, x + 7, by + 4, 2, 2, pipCol, 0, 0);
			DrawBox(p, x + 2, by - 1, 2, 2, pipCol, 0, 0);
			DrawBox(p, x + 12, by - 1, 2, 2, pipCol, 0, 0);
			DrawBox(p, x + 7, by - 1, 2, 2, topB, 0, 0);
		}
		return 16;
	}

	/* Functional / Stick pill: START, SELECT, SEL, L3/F, etc. */
	const char* disp = token;
	int pt = 6;
	int tw = TextWidthPx(p, pt, disp);
	int w = tw + 14;
	if (w < 26) {
		w = 26;
	}
	if (draw) {
		DrawUiChipRoundedRect(p, x, cy, w, 15, true, state);
		DrawLabel(p, pt, ink, disp, x + w / 2, cy + yShift - 1, mALIGN_HCENTER | mALIGN_VCENTER);
	}
	return w;
}

#define POKE_UIGUIDE_MAX_SEGMENTS 24

struct PoketopiaUiGuideSegment {
	bool isChip;
	char text[64];
	bool joinedPrev; /* TRUE for adjacent chips parsed from [A/B] or [R/SEL] */
};

/*
 * Tokenizes a mixed prose + [TOKEN] guide string into ordered chip and text
 * segments. Keeps compound single-button tokens ([L3/F], [◀/▶]) intact while
 * splitting multi-key pairs ([A/B], [R/SEL]) into adjacent chips.
 *
 * Returns:
 *   Number of parsed segments (at most POKE_UIGUIDE_MAX_SEGMENTS).
 */
static unsigned ParseUiChipGuideSegments(const char* spec, struct PoketopiaUiGuideSegment* out) {
	if (!spec || !out) {
		return 0;
	}
	unsigned count = 0;
	const char* s = spec;
	while (*s && count < POKE_UIGUIDE_MAX_SEGMENTS) {
		while (*s == ' ') {
			s++;
		}
		if (!*s) {
			break;
		}
		if (*s == '[') {
			const char* close = strchr(s, ']');
			if (!close) {
				break;
			}
			char group[48];
			size_t glen = (size_t) (close - s - 1);
			if (glen >= sizeof(group)) {
				glen = sizeof(group) - 1;
			}
			memcpy(group, s + 1, glen);
			group[glen] = '\0';

			/* Preserve single physical/directional chips that naturally contain '/'. */
			if (!strcmp(group, "L3/F") || !strcmp(group, "◀/▶")) {
				out[count].isChip = true;
				out[count].joinedPrev = false;
				snprintf(out[count].text, sizeof(out[count].text), "%s", group);
				count++;
			} else {
				char* tok = group;
				bool firstInGroup = true;
				while (tok && *tok && count < POKE_UIGUIDE_MAX_SEGMENTS) {
					char* slash = strchr(tok, '/');
					if (slash) {
						*slash = '\0';
					}
					while (*tok == ' ') tok++;
					size_t tl = strlen(tok);
					while (tl > 0 && tok[tl - 1] == ' ') tok[--tl] = '\0';
					if (tl > 0) {
						out[count].isChip = true;
						out[count].joinedPrev = !firstInGroup;
						snprintf(out[count].text, sizeof(out[count].text), "%s", tok);
						count++;
						firstInGroup = false;
					}
					tok = slash ? (slash + 1) : NULL;
				}
			}
			s = close + 1;
		} else {
			/* Consume plain text up to the next '[' or double-space item break. */
			const char* end = s;
			while (*end && *end != '[') {
				if (end[0] == ' ' && end[1] == ' ') {
					break;
				}
				end++;
			}
			size_t tlen = (size_t) (end - s);
			while (tlen > 0 && s[tlen - 1] == ' ') {
				tlen--;
			}
			if (tlen > 0) {
				if (tlen >= sizeof(out[count].text)) {
					tlen = sizeof(out[count].text) - 1;
				}
				out[count].isChip = false;
				out[count].joinedPrev = false;
				memcpy(out[count].text, s, tlen);
				out[count].text[tlen] = '\0';
				count++;
			}
			s = end;
		}
	}
	return count;
}

/*
 * Measures or renders parsed unified button-chip guide segments left-to-right.
 */
static int LayoutUiChipGuide(
	struct mPainter* p,
	const struct PoketopiaUiGuideSegment* segs, unsigned count,
	int x, int cy, int pt, int itemGap, uint32_t textColor,
	const char* pressedToken, const char* disabledToken, bool draw) {
	int cx = x;
	for (unsigned i = 0; i < count; ++i) {
		if (i > 0) {
			if (segs[i].isChip && segs[i].joinedPrev) {
				cx += 2;
			} else if (!segs[i].isChip && segs[i - 1].isChip) {
				cx += 4;
			} else if (segs[i].isChip && !segs[i - 1].isChip) {
				size_t plen = strlen(segs[i - 1].text);
				bool inlineDash = (plen >= 3u
					&& (uint8_t) segs[i - 1].text[plen - 3u] == 0xE2u
					&& (uint8_t) segs[i - 1].text[plen - 2u] == 0x80u
					&& (uint8_t) segs[i - 1].text[plen - 1u] == 0x94u);
				cx += inlineDash ? 5 : itemGap;
			} else {
				cx += itemGap;
			}
		}
		if (segs[i].isChip) {
			enum PoketopiaUiChipState st = POKE_UI_CHIP_DEFAULT;
			if (disabledToken && !strcmp(segs[i].text, disabledToken)) {
				st = POKE_UI_CHIP_DISABLED;
			} else if (pressedToken && !strcmp(segs[i].text, pressedToken)) {
				st = POKE_UI_CHIP_PRESSED;
			}
			cx += DrawUiButtonChip(p, cx, cy, segs[i].text, st, draw);
		} else {
			if (draw) {
				DrawLabel(p, pt, textColor, segs[i].text, cx, cy, mALIGN_LEFT | mALIGN_VCENTER);
			}
			cx += TextWidthPx(p, pt, segs[i].text);
		}
	}
	return cx - x;
}

/*
 * Draws a high-contrast unified button-chip guide strip, automatically shrinking
 * inter-item gap and font size so it never overflows [x, maxRight].
 *
 * Params:
 *   align         - mALIGN_LEFT starts at x; mALIGN_HCENTER centers within [x, maxRight].
 *   pressedToken  - Optional token name rendered in POKE_UI_CHIP_PRESSED (may be NULL).
 *   disabledToken - Optional token name rendered in POKE_UI_CHIP_DISABLED (may be NULL).
 */
static void DrawUiChipGuide(
	struct mPainter* p, const char* spec,
	int x, int cy, int maxRight,
	uint32_t textColor, int basePt, enum mAlignment align,
	const char* pressedToken, const char* disabledToken) {
	struct PoketopiaUiGuideSegment segs[POKE_UIGUIDE_MAX_SEGMENTS];
	unsigned count = ParseUiChipGuideSegments(spec, segs);
	if (count == 0) {
		return;
	}
	static const int sGaps[] = { 12, 9, 6, 4 };
	int pt = basePt;
	int gap = sGaps[0];
	int width = 0;
	bool fits = false;
	for (int ptStep = 0; ptStep < 2 && !fits; ++ptStep) {
		pt = basePt - ptStep;
		if (pt < 6) {
			pt = 6;
		}
		for (size_t g = 0; g < sizeof(sGaps) / sizeof(sGaps[0]); ++g) {
			gap = sGaps[g];
			width = LayoutUiChipGuide(p, segs, count, x, cy, pt, gap, textColor, pressedToken, disabledToken, false);
			if (x + width <= maxRight) {
				fits = true;
				break;
			}
		}
	}
	int startX = x;
	if ((align & mALIGN_HCENTER) && width < maxRight - x) {
		startX = x + (maxRight - x - width) / 2;
	}
	LayoutUiChipGuide(p, segs, count, startX, cy, pt, gap, textColor, pressedToken, disabledToken, true);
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
	unsigned pickedCount = 0;
	for (int i = 0; i < 6; ++i) {
		if (pkt->playerParty[i].species != 0 && pkt->playerParty[i].selectionOrder > 0) {
			pickedCount++;
		}
	}

	/*
	 * Unified Pokemon Emerald UI Palette (derived from summary_screen/tiles.png,
	 * party_menu/bg.png, bag/bag.pal, bag/check_berry.pal, option_menu_text.pal).
	 */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF3A8B70u, 0, 0);
	/* Subtle Emerald horizontal scan-band rhythm matching native GBA menus */
	for (int sy = 42; sy < 454; sy += 16) {
		DrawBox(&painter, 0, sy, POKE_EXT_WIDTH, 8, 0xFF348168u, 0, 0);
	}

	/* Top header bar (720x42): Emerald Pine with bright mint trim */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, 42, 0xFF1F6B58u, 0xFF154E40u, 1);
	DrawBox(&painter, 0, 0, 6, 42, 0xFF73D89Au, 0, 0);
	DrawBox(&painter, 0, 41, POKE_EXT_WIDTH, 2, 0xFF62B48Bu, 0, 0);
	const char* title = (pkt->titleUtf8[0] != 0) ? (const char*) pkt->titleUtf8 : "ポケトピア対戦施設  選出画面";
	DrawLabel(&painter, 12, 0xFFFFFFFFu, title, 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* Player-facing selection progress pill (no developer SEQ/debug chrome) */
	char statusPill[48];
	bool ready = (pickedCount >= pickTarget);
	if (ready) {
		snprintf(statusPill, sizeof(statusPill), "選出完了（%u/%u体） [START] 決定", pickedCount, pickTarget);
	} else {
		snprintf(statusPill, sizeof(statusPill), "選出中  %u / %u体", pickedCount, pickTarget);
	}
	DrawBox(&painter, 488, 8, 220, 26,
		ready ? 0xFFF6C038u : 0xFF175546u,
		ready ? 0xFFC57B00u : 0xFF62B48Bu, 1);
	DrawLabel(&painter, 8, ready ? 0xFF382400u : 0xFFEAF7EEu, statusPill, 598, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Dynamic side column headers: Emerald Jade (Player) vs Emerald Coral (Opponent) */
	char leftHeader[64];
	char rightHeader[64];
	snprintf(leftHeader, sizeof(leftHeader), "自分チーム（%u体 → %u体選出）", playerActiveCount, pickTarget);
	snprintf(rightHeader, sizeof(rightHeader), "相手チーム（%u体・タイプ公開ルール適用）", oppActiveCount);

	DrawBox(&painter, 12, 47, 342, 20, 0xFF217A63u, 0xFF155343u, 1);
	DrawLabel(&painter, 8, 0xFFFFFFFFu, leftHeader, 20, 57, mALIGN_LEFT | mALIGN_VCENTER);
	DrawBox(&painter, 366, 47, 342, 20, 0xFFB8564Eu, 0xFF8C3B34u, 1);
	DrawLabel(&painter, 8, 0xFFFFFFFFu, rightHeader, 374, 57, mALIGN_LEFT | mALIGN_VCENTER);

	struct mImage* holdIcon = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);

	/* 6-vs-6 Horizontal cards (y=70..310) on crisp Emerald cream-white surfaces */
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
				DrawBox(&painter, baseX, y, 342, 36, 0xFFD5E6DCu, focused ? 0xFFF06824u : 0xFFA4C2B0u, focused ? 2 : 1);
				continue;
			}

			uint32_t bg = focused
				? 0xFFFFFFFFu
				: (picked ? 0xFFFFF8DFu : (side == 0 ? 0xFFEFF7F1u : 0xFFFAF2F0u));
			uint32_t border = focused
				? 0xFFF06824u
				: (picked ? 0xFFD4901Au : (side == 0 ? 0xFF8BB59Eu : 0xFFD4A29Cu));
			DrawBox(&painter, baseX, y, 342, 36, bg, border, focused ? 2 : 1);
			if (focused) {
				DrawBox(&painter, baseX, y, 4, 36, 0xFFF06824u, 0, 0);
			}

			int iconX = baseX + 8;
			if (side == 0) {
				/* Selection order badge: Emerald gold when picked, soft sage when unselected */
				if (picked) {
					char ordBuf[8];
					snprintf(ordBuf, sizeof(ordBuf), "%u", (unsigned) mon->selectionOrder);
					DrawBox(&painter, baseX + 7, y + 7, 20, 22, 0xFFF6C038u, 0xFFC57B00u, 1);
					DrawLabel(&painter, 9, 0xFF382400u, ordBuf, baseX + 17, y + 18, mALIGN_HCENTER | mALIGN_VCENTER);
				} else {
					DrawBox(&painter, baseX + 7, y + 7, 20, 22, 0xFFDCEBE2u, 0xFF9EBCA9u, 1);
					DrawLabel(&painter, 8, 0xFF6B7F73u, "-", baseX + 17, y + 18, mALIGN_HCENTER | mALIGN_VCENTER);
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
			uint32_t nameColor = (focused || picked || side == 1) ? 0xFF343836u : 0xFF4A544Eu;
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
			DrawLabel(&painter, 7, 0xFF637068u, subBuf, textX, y + 26, mALIGN_LEFT | mALIGN_VCENTER);

			/* Type badges respecting TypeDisplayPolicy (lower 2 bits; upper bits hold player nature) */
			uint8_t monPol = POKE_PREVIEW_POLICY(mon->typeDisplayPolicy);
			if (monPol == POKE_TYPE_DISPLAY_HIDDEN) {
				DrawTypeBadge(&painter, baseX + 216, y + 9, 118, 18, 10, "？ タイプ非公開", 0xFF6E7A74u);
			} else if (monPol == POKE_TYPE_DISPLAY_BASE_ONLY) {
				DrawBaseOnlyTypeBadge(&painter, baseX + 240, y + 9, 94, 18, mon->type1);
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

	/* Bottom Detail Band (y=316..450): Emerald cream panel framed in pine */
	DrawBox(&painter, 12, 316, 696, 134, 0xFFF7FBF8u, 0xFF1F6B58u, 2);

	uint8_t fSide = (pkt->focusSide <= 1u) ? pkt->focusSide : 0u;
	uint8_t fSlot = (pkt->focusSlot < 6u) ? pkt->focusSlot : 0u;
	const struct PoketopiaPreviewMon* focusMon = (fSide == 0) ? &pkt->playerParty[fSlot] : &pkt->opponentParty[fSlot];

	if (focusMon->species == 0) {
		DrawLabel(&painter, 10, 0xFF6B7C72u, "空スロット", 28, 382, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		/* 64x64 1x front sprite recessed mint frame (sprites pop cleanly on light surface) */
		DrawBox(&painter, 20, 336, 72, 72, 0xFFE3F1E8u, 0xFF8EB8A0u, 1);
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

		DrawLabel(&painter, 11, 0xFF1A5E4Cu, fSpName, 102, 334, mALIGN_LEFT | mALIGN_VCENTER);
		snprintf(lineBuf, sizeof(lineBuf), "Lv.%u  (%s)", (unsigned) focusMon->level, fSide == 0 ? "自分" : "相手");
		DrawLabel(&painter, 8, 0xFF607067u, lineBuf, 102, 354, mALIGN_LEFT | mALIGN_VCENTER);

		if (fSide == 0) {
			/* Real 24x24 1x held-item icon + item name */
			if (focusMon->item != 0) {
				struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, focusMon->item);
				if (itemImg) {
					mImageComposite(ext->canvas, itemImg, 100, 368);
					DrawLabel(&painter, 9, 0xFF343A37u, fItName, 128, 380, mALIGN_LEFT | mALIGN_VCENTER);
				} else {
					snprintf(lineBuf, sizeof(lineBuf), "もちもの: %s", fItName);
					DrawLabel(&painter, 9, 0xFF343A37u, lineBuf, 102, 380, mALIGN_LEFT | mALIGN_VCENTER);
				}
			} else {
				DrawLabel(&painter, 9, 0xFF6B7C72u, "もちもの: なし", 102, 380, mALIGN_LEFT | mALIGN_VCENTER);
			}

			snprintf(lineBuf, sizeof(lineBuf), "とくせい: %s", fAbName);
			DrawLabel(&painter, 8, 0xFF3B4540u, lineBuf, 102, 404, mALIGN_LEFT | mALIGN_VCENTER);

			uint8_t teraIdx = (focusMon->teraType < 20u) ? focusMon->teraType : 10u;
			DrawLabel(&painter, 8, 0xFF1F6B58u, "テラス:", 102, 426, mALIGN_LEFT | mALIGN_VCENTER);
			DrawTypeBadge(&painter, 148, 417, 64, 18, teraIdx, NULL, 0);
		} else {
			uint8_t focusPol = POKE_PREVIEW_POLICY(focusMon->typeDisplayPolicy);
			const char* polText = (focusPol == POKE_TYPE_DISPLAY_HIDDEN)
				? "公開方針: タイプ非公開（アルセウス）"
				: (focusPol == POKE_TYPE_DISPLAY_BASE_ONLY)
					? "公開方針: 基本タイプのみ（シルヴァディ）"
					: "公開方針: 実タイプ公開";
			DrawLabel(&painter, 8, 0xFFA6433Bu, polText, 102, 382, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabel(&painter, 8, 0xFF607067u, "持ち物・技・能力は対戦開始まで非公開", 102, 406, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Right detail tabs: [L/R] Moves vs Stats in Emerald Jade */
		bool isMoves = (pkt->detailTab == POKE_DETAIL_TAB_MOVES);
		DrawBox(&painter, 314, 324, 110, 22, isMoves ? 0xFF217A63u : 0xFFDFECE4u, isMoves ? 0xFF155343u : 0xFF9ABBA8u, 1);
		DrawLabel(&painter, 8, isMoves ? 0xFFFFFFFFu : 0xFF475A50u, "[L] 技リスト", 369, 335, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawBox(&painter, 430, 324, 110, 22, !isMoves ? 0xFF217A63u : 0xFFDFECE4u, !isMoves ? 0xFF155343u : 0xFF9ABBA8u, 1);
		DrawLabel(&painter, 8, !isMoves ? 0xFFFFFFFFu : 0xFF475A50u, "[R] 能力値", 485, 335, mALIGN_HCENTER | mALIGN_VCENTER);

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
				DrawMoveCard(store, &painter, mx, my, 186, 34, (fSide == 0) ? focusMon->moves[m] : 0u, mvName, fSide != 0);
			}
		} else {
			static const char* sStatLabels[6] = { "HP", "こうげき", "ぼうぎょ", "とくこう", "とくぼう", "すばやさ" };
			uint8_t natUp = (fSide == 0) ? POKE_PREVIEW_NATURE_UP(focusMon->typeDisplayPolicy) : 0u;
			uint8_t natDown = (fSide == 0) ? POKE_PREVIEW_NATURE_DOWN(focusMon->typeDisplayPolicy) : 0u;
			for (int s = 0; s < 6; ++s) {
				int col = s / 3;
				int row = s % 3;
				int sx = 314 + col * 194;
				int sy = 356 + row * 28;
				uint16_t val = (fSide == 0) ? focusMon->stats[s] : 0;
				bool isUp = (s > 0 && natUp == (uint8_t) s);
				bool isDown = (s > 0 && natDown == (uint8_t) s);
				uint32_t lblColor = isUp ? 0xFFB84336u : (isDown ? 0xFF2D62B5u : 0xFF44524Au);
				uint32_t valColor = isUp ? 0xFFB84336u : (isDown ? 0xFF2D62B5u : 0xFF343A37u);
				char lblBuf[24];
				snprintf(lblBuf, sizeof(lblBuf), "%s%s", sStatLabels[s], isUp ? "↑" : (isDown ? "↓" : ""));
				DrawLabel(&painter, 8, lblColor, lblBuf, sx, sy + 10, mALIGN_LEFT | mALIGN_VCENTER);
				DrawBox(&painter, sx + 62, sy + 4, 88, 12, 0xFFD9E8DFu, 0xFF9BBAA8u, 1);
				int barW = (int) ((val * 86u) / 250u);
				if (barW > 86) barW = 86;
				if (barW > 0) {
					DrawBox(&painter, sx + 63, sy + 5, barW, 10, (s == 5) ? 0xFFF08824u : 0xFF2EA372u, 0, 0);
				}
				char valBuf[16];
				if (fSide == 0) {
					snprintf(valBuf, sizeof(valBuf), "%u", (unsigned) val);
				} else {
					snprintf(valBuf, sizeof(valBuf), "???");
				}
				DrawLabel(&painter, 8, valColor, valBuf, sx + 156, sy + 10, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}
	}

	/* Dedicated Footer controls strip (y=454..480) */
	DrawFooterGuide(&painter, "[十字]カーソル [A]選出 [B]戻す [L/R・X]技/能力 [Y]並替 [START]決定");
}

static void RenderTeamEditorOverlay(struct GBAPoketopiaExt* ext) {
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

	const struct PoketopiaTeamEditorPacket* pkt = &ext->editorPacket;
	uint8_t activeTeam = (pkt->activeTeam < 6u) ? pkt->activeTeam : 0u;
	uint8_t teamCursor = (pkt->teamCursor < 6u) ? pkt->teamCursor : 0u;
	uint8_t boxCursor = (pkt->boxCursor < POKE_EDITOR_BOX_SLOTS) ? pkt->boxCursor : 0u;
	bool inTeam = (pkt->pane == POKE_EDITOR_PANE_TEAM);
	bool inBox = (pkt->pane == POKE_EDITOR_PANE_BOX);
	bool inPicker = (pkt->pane == POKE_EDITOR_PANE_ITEM_PICKER);
	bool swapping = (pkt->swapSourceSlot < 6u);

	/* Unified Pokemon Emerald Backdrop */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF3A8B70u, 0, 0);
	for (int sy = 42; sy < 454; sy += 16) {
		DrawBox(&painter, 0, sy, POKE_EXT_WIDTH, 8, 0xFF348168u, 0, 0);
	}

	/* Top header bar (720x42): Emerald Pine */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, 42, 0xFF1F6B58u, 0xFF154E40u, 1);
	DrawBox(&painter, 0, 0, 6, 42, 0xFF73D89Au, 0, 0);
	DrawBox(&painter, 0, 41, POKE_EXT_WIDTH, 2, 0xFF62B48Bu, 0, 0);
	DrawLabel(&painter, 11, 0xFFFFFFFFu, "バトルチーム編成", 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* 6 Team tabs (x=156..514): Emerald Gold active vs Pine inactive */
	for (unsigned t = 0; t < 6; ++t) {
		int tx = 156 + (int) t * 59;
		bool sel = (t == activeTeam);
		uint32_t bg = sel ? 0xFFF6C038u : 0xFF175546u;
		uint32_t bd = sel ? 0xFFC57B00u : 0xFF49967Cu;
		uint32_t fg = sel ? 0xFF382400u : 0xFFD9F2E4u;
		DrawBox(&painter, tx, 8, 55, 26, bg, bd, 1);
		char tabBuf[24];
		snprintf(tabBuf, sizeof(tabBuf), "T%u(%u)", t + 1u, (unsigned) pkt->teamCounts[t]);
		DrawLabel(&painter, 8, fg, tabBuf, tx + 27, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Live Rule Status badge (x=518..708) */
	uint32_t ruleBg = 0xFF175546u;
	uint32_t ruleBd = 0xFF62B48Bu;
	uint32_t ruleFg = 0xFFEAF7EEu;
	char ruleBuf[48];
	switch (pkt->ruleCode) {
	case 0: /* CUSTOM_RULE_OK */
		ruleBg = 0xFF2EA36Au; ruleBd = 0xFF9CDEA4u; ruleFg = 0xFFFFFFFFu;
		snprintf(ruleBuf, sizeof(ruleBuf), "ルールOK（%u/6体）", (unsigned) pkt->teamCounts[activeTeam]);
		break;
	case 1: /* DUPLICATE_HELD_ITEM */
		ruleBg = 0xFFE68A1Eu; ruleBd = 0xFFFFE08Au; ruleFg = 0xFFFFFFFFu;
		snprintf(ruleBuf, sizeof(ruleBuf), "道具重複（枠%u・%u）", (unsigned) pkt->ruleSlotA + 1u, (unsigned) pkt->ruleSlotB + 1u);
		break;
	case 2: /* DUPLICATE_SPECIES */
		ruleBg = 0xFFC83E34u; ruleBd = 0xFFFFB4ACu; ruleFg = 0xFFFFFFFFu;
		snprintf(ruleBuf, sizeof(ruleBuf), "種族重複（枠%u・%u）", (unsigned) pkt->ruleSlotA + 1u, (unsigned) pkt->ruleSlotB + 1u);
		break;
	case 3: /* EGG_NOT_ALLOWED */
		ruleBg = 0xFFC83E34u; ruleBd = 0xFFFFB4ACu; ruleFg = 0xFFFFFFFFu;
		snprintf(ruleBuf, sizeof(ruleBuf), "タマゴ不可");
		break;
	default:
		snprintf(ruleBuf, sizeof(ruleBuf), "編成中（%u/6体）", (unsigned) pkt->teamCounts[activeTeam]);
		break;
	}
	DrawBox(&painter, 518, 8, 190, 26, ruleBg, ruleBd, 1);
	DrawLabel(&painter, 8, ruleFg, ruleBuf, 613, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Left Pane: Active Team 6 Slots (x=12..300, y=47..316) */
	char teamHdr[64];
	if (swapping) {
		snprintf(teamHdr, sizeof(teamHdr), "並替中: 枠%u → 移動先を選択", (unsigned) pkt->swapSourceSlot + 1u);
	} else {
		snprintf(teamHdr, sizeof(teamHdr), "チーム %u（%u/6体）", (unsigned) activeTeam + 1u, (unsigned) pkt->teamCounts[activeTeam]);
	}
	DrawBox(&painter, 12, 47, 288, 20, swapping ? 0xFFD97706u : (inTeam ? 0xFF217A63u : 0xFF2B6F5Cu), 0xFF155343u, 1);
	DrawLabel(&painter, 8, 0xFFFFFFFFu, teamHdr, 20, 57, mALIGN_LEFT | mALIGN_VCENTER);

	struct mImage* holdIcon = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);

	for (unsigned i = 0; i < 6; ++i) {
		const struct PoketopiaEditorTeamSlot* slot = &pkt->teamSlots[i];
		int y = 70 + (int) i * 41;
		bool empty = (slot->species == 0);
		bool focused = (teamCursor == i);
		bool isSwapSrc = (pkt->swapSourceSlot == i);
		bool isRuleErr = (pkt->ruleCode != 0 && (pkt->ruleSlotA == i || pkt->ruleSlotB == i));

		uint32_t bg = empty
			? (focused && inTeam ? 0xFFEAF5EEu : 0xFFD5E6DCu)
			: (isSwapSrc ? 0xFFFFF4D2u : (isRuleErr && !focused ? 0xFFFDECEAu : (focused ? 0xFFFFFFFFu : 0xFFEFF7F1u)));
		uint32_t border = isSwapSrc
			? 0xFFE68A1Eu
			: (focused && inTeam ? 0xFFF06824u : (isRuleErr ? 0xFFD83020u : (focused ? 0xFF217A63u : 0xFF8BB59Eu)));

		DrawBox(&painter, 12, y, 288, 37, bg, border, (focused && inTeam) || isSwapSrc || isRuleErr ? 2 : 1);
		if (focused && inTeam) {
			DrawBox(&painter, 12, y, 4, 37, 0xFFF06824u, 0, 0);
		} else if (isSwapSrc) {
			DrawBox(&painter, 12, y, 4, 37, 0xFFE68A1Eu, 0, 0);
		}

		/* Slot index badge */
		char numBuf[8];
		snprintf(numBuf, sizeof(numBuf), "%u", i + 1u);
		uint32_t badgeBg = isSwapSrc ? 0xFFF6C038u : (isRuleErr ? 0xFFD83020u : (!empty ? 0xFF217A63u : 0xFFC5DBCEu));
		uint32_t badgeBd = isRuleErr ? 0xFFA42014u : (!empty ? 0xFF155343u : 0xFF98B8A6u);
		uint32_t badgeFg = isSwapSrc ? 0xFF382400u : (!empty || isRuleErr ? 0xFFFFFFFFu : 0xFF5D7066u);
		DrawBox(&painter, 19, y + 7, 18, 23, badgeBg, badgeBd, 1);
		DrawLabel(&painter, 8, badgeFg, numBuf, 28, y + 18, mALIGN_HCENTER | mALIGN_VCENTER);

		if (empty) {
			DrawLabel(&painter, 8, focused && inTeam ? 0xFF1F6B58u : 0xFF6B7E73u,
				focused && inTeam ? "空き枠（Aでボックスから登録）" : "空き枠", 46, y + 18, mALIGN_LEFT | mALIGN_VCENTER);
			continue;
		}

		struct mImage* iconImg = LoadCachedSprite(ext, POKE_SPRITE_ICON, slot->species);
		if (iconImg) {
			mImageComposite(ext->canvas, iconImg, 40, y + 2);
		}

		char spBuf[32], itBuf[32], subBuf[64];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), slot->species, spBuf, sizeof(spBuf), "MON");
		const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), slot->effectiveItem, itBuf, sizeof(itBuf), "ITEM");
		DrawLabel(&painter, 8, 0xFF343A37u, spName, 76, y + 12, mALIGN_LEFT | mALIGN_VCENTER);
		snprintf(subBuf, sizeof(subBuf), "Lv.%u  %s", (unsigned) slot->level, itName);
		DrawLabel(&painter, 7, slot->overrideItem != 0 ? 0xFF0E746Au : 0xFF607067u, subBuf, 76, y + 26, mALIGN_LEFT | mALIGN_VCENTER);

		if (slot->overrideItem != 0) {
			DrawBox(&painter, 230, y + 10, 34, 17, 0xFF20948Bu, 0xFF126B64u, 1);
			DrawLabel(&painter, 7, 0xFFFFFFFFu, "上書", 247, y + 18, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		if (slot->effectiveItem != 0) {
			struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, slot->effectiveItem);
			if (itemImg) {
				mImageComposite(ext->canvas, itemImg, 270, y + 6);
			} else if (holdIcon) {
				mImageComposite(ext->canvas, holdIcon, 282, y + 14);
			}
		}
	}

	/* Right Pane (x=310..708, y=47..316): Box Grid OR Held-Item Override Picker */
	if (inPicker) {
		static const char* const sItemCatLabels[POKE_ITEM_CAT_COUNT] = { "すべて", "対戦道具", "きのみ" };
		static const int sItemCatW[POKE_ITEM_CAT_COUNT] = { 48, 62, 48 };
		uint8_t activeCat = (pkt->itemCategory < POKE_ITEM_CAT_COUNT) ? pkt->itemCategory : 0u;
		char pickHdr[64];
		snprintf(pickHdr, sizeof(pickHdr), "持ち物上書き（枠%u・%u/%u）",
			(unsigned) teamCursor + 1u,
			pkt->itemTotalCount > 0 ? (unsigned) pkt->itemCursor + 1u : 0u,
			(unsigned) pkt->itemTotalCount);
		DrawBox(&painter, 310, 47, 398, 20, 0xFFC57B00u, 0xFF8C5600u, 1);
		DrawLabel(&painter, 8, 0xFFFFFFFFu, pickHdr, 318, 57, mALIGN_LEFT | mALIGN_VCENTER);

		int catX = 536;
		for (unsigned c = 0; c < POKE_ITEM_CAT_COUNT; ++c) {
			bool cSel = (c == activeCat);
			int cw = sItemCatW[c];
			DrawBox(&painter, catX, 49, cw, 16,
				cSel ? 0xFFF6C038u : 0xFF9C6200u,
				cSel ? 0xFF7A4800u : 0xFFD8A848u, 1);
			DrawLabel(&painter, 7, cSel ? 0xFF382400u : 0xFFFFF4D4u, sItemCatLabels[c], catX + cw / 2, 57, mALIGN_HCENTER | mALIGN_VCENTER);
			catX += cw + 4;
		}

		for (unsigned k = 0; k < POKE_EDITOR_ITEM_VISIBLE; ++k) {
			int col = (int) (k % 2u);
			int row = (int) (k / 2u);
			int cx = 310 + col * 201;
			int cy = 70 + row * 49;
			if (k >= pkt->itemVisibleCount) {
				DrawBox(&painter, cx, cy, 197, 45, 0xFFD5E6DCu, 0xFFA4C2B0u, 1);
				continue;
			}
			uint16_t absIdx = (uint16_t) (pkt->itemScrollOffset + k);
			bool sel = (absIdx == pkt->itemCursor);
			uint16_t itemId = pkt->visibleItems[k];
			DrawBox(&painter, cx, cy, 197, 45, sel ? 0xFFFFFFFFu : 0xFFEFF7F1u, sel ? 0xFFF06824u : 0xFF8BB59Eu, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, cx, cy, 4, 45, 0xFFF06824u, 0, 0);
			}
			if (itemId == 0) {
				DrawLabel(&painter, 8, sel ? 0xFF1B5E4Bu : 0xFF5E7066u, "上書き解除（原本を使用）", cx + 12, cy + 22, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, itemId);
				if (itemImg) {
					mImageComposite(ext->canvas, itemImg, cx + 10, cy + 10);
				}
				char itBuf[32];
				const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), itemId, itBuf, sizeof(itBuf), "ITEM");
				DrawLabel(&painter, 8, 0xFF343A37u, itName, cx + 40, cy + 22, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}
	} else {
		char boxHdr[80];
		const char* bName = (pkt->boxNameUtf8[0] != 0) ? (const char*) pkt->boxNameUtf8 : "BOX";
		unsigned totalBoxes = (pkt->boxCount > 0) ? pkt->boxCount : 14u;
		snprintf(boxHdr, sizeof(boxHdr), "◀ ボックス %u / %u（%s）▶", (unsigned) pkt->boxId + 1u, totalBoxes, bName);
		DrawBox(&painter, 310, 47, 398, 20, inBox ? 0xFF217A63u : 0xFF2B6F5Cu, 0xFF155343u, 1);
		DrawLabel(&painter, 8, 0xFFFFFFFFu, boxHdr, 318, 57, mALIGN_LEFT | mALIGN_VCENTER);

		char cntBuf[24];
		snprintf(cntBuf, sizeof(cntBuf), "%u/30体", (unsigned) pkt->boxOccupiedCount);
		DrawLabel(&painter, 8, 0xFFEAF7EEu, cntBuf, 700, 57, mALIGN_RIGHT | mALIGN_VCENTER);

		for (unsigned c = 0; c < POKE_EDITOR_BOX_SLOTS; ++c) {
			const struct PoketopiaEditorBoxCell* cell = &pkt->boxCells[c];
			int col = (int) (c % 6u);
			int row = (int) (c / 6u);
			int cx = 310 + col * 67;
			int cy = 70 + row * 49;
			bool empty = (cell->species == 0);
			bool focused = (inBox && boxCursor == c);
			bool inCurTeam = (cell->flags & 2u) != 0;
			bool inOtherTeam = (!inCurTeam && cell->teamMask != 0);

			uint32_t bg = focused
				? 0xFFFFFFFFu
				: (empty ? 0xFFD5E6DCu : (inCurTeam ? 0xFFFFF8DFu : 0xFFEFF7F1u));
			uint32_t bd = focused
				? 0xFFF06824u
				: (inCurTeam ? 0xFFD4901Au : (inOtherTeam ? 0xFF20948Bu : 0xFF9ABAA7u));
			DrawBox(&painter, cx, cy, 63, 45, bg, bd, focused ? 2 : 1);

			if (empty) {
				continue;
			}

			struct mImage* iconImg = LoadCachedSprite(ext, POKE_SPRITE_ICON, cell->species);
			if (iconImg) {
				mImageComposite(ext->canvas, iconImg, cx + 15, cy + 3);
			}
			if (cell->heldItem != 0 && holdIcon) {
				mImageComposite(ext->canvas, holdIcon, cx + 51, cy + 4);
			}
			if (inCurTeam) {
				DrawBox(&painter, cx + 4, cy + 31, 34, 11, 0xFFF6C038u, 0xFFC57B00u, 1);
				DrawLabel(&painter, 6, 0xFF382400u, "編成済", cx + 21, cy + 36, mALIGN_HCENTER | mALIGN_VCENTER);
			} else if (inOtherTeam) {
				DrawBox(&painter, cx + 4, cy + 31, 24, 11, 0xFF20948Bu, 0, 0);
				DrawLabel(&painter, 6, 0xFFFFFFFFu, "他T", cx + 16, cy + 36, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}
	}

	/* Bottom Detail Band (y=322..448): Emerald cream panel */
	DrawBox(&painter, 12, 322, 696, 126, 0xFFF7FBF8u, 0xFF1F6B58u, 2);

	const struct PoketopiaPreviewMon* fMon = &pkt->focusedMon;
	if (fMon->species == 0) {
		DrawLabel(&painter, 10, 0xFF6B7C72u, inBox ? "空のボックス枠" : "空きスロット（Aでボックスから選択）", 28, 384, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		DrawBox(&painter, 20, 340, 72, 72, 0xFFE3F1E8u, 0xFF8EB8A0u, 1);
		struct mImage* frontImg = LoadCachedSprite(ext, POKE_SPRITE_FRONT, fMon->species);
		if (frontImg) {
			int fx = 20 + (72 - (int) frontImg->width) / 2;
			int fy = 340 + (72 - (int) frontImg->height) / 2;
			mImageComposite(ext->canvas, frontImg, fx, fy);
		}

		char fSpBuf[32], fItBuf[32], fAbBuf[32], lineBuf[96];
		const char* fSpName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), fMon->species, fSpBuf, sizeof(fSpBuf), "MON");
		const char* fItName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), fMon->item, fItBuf, sizeof(fItBuf), "ITEM");
		const char* fAbName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), fMon->ability, fAbBuf, sizeof(fAbBuf), "AB");

		DrawLabel(&painter, 11, 0xFF1A5E4Cu, fSpName, 102, 338, mALIGN_LEFT | mALIGN_VCENTER);
		if (inBox) {
			snprintf(lineBuf, sizeof(lineBuf), "Lv.%u  (B%02u-%02u)", (unsigned) fMon->level, (unsigned) pkt->boxId + 1u, (unsigned) boxCursor + 1u);
		} else {
			const struct PoketopiaEditorTeamSlot* curSlot = &pkt->teamSlots[teamCursor];
			snprintf(lineBuf, sizeof(lineBuf), "Lv.%u  (枠%u / B%02u-%02u)", (unsigned) fMon->level, (unsigned) teamCursor + 1u, (unsigned) curSlot->boxId + 1u, (unsigned) curSlot->boxPos + 1u);
		}
		DrawLabel(&painter, 8, 0xFF607067u, lineBuf, 102, 358, mALIGN_LEFT | mALIGN_VCENTER);

		if (fMon->item != 0) {
			struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, fMon->item);
			if (itemImg) {
				mImageComposite(ext->canvas, itemImg, 100, 371);
				DrawLabel(&painter, 9, 0xFF343A37u, fItName, 128, 383, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				snprintf(lineBuf, sizeof(lineBuf), "もちもの: %s", fItName);
				DrawLabel(&painter, 9, 0xFF343A37u, lineBuf, 102, 383, mALIGN_LEFT | mALIGN_VCENTER);
			}
		} else {
			DrawLabel(&painter, 9, 0xFF6B7C72u, "もちもの: なし", 102, 383, mALIGN_LEFT | mALIGN_VCENTER);
		}

		snprintf(lineBuf, sizeof(lineBuf), "とくせい: %s", fAbName);
		DrawLabel(&painter, 8, 0xFF3B4540u, lineBuf, 102, 407, mALIGN_LEFT | mALIGN_VCENTER);

		uint8_t teraIdx = (fMon->teraType < 20u) ? fMon->teraType : 10u;
		DrawLabel(&painter, 8, 0xFF1F6B58u, "テラス:", 102, 429, mALIGN_LEFT | mALIGN_VCENTER);
		DrawTypeBadge(&painter, 148, 420, 64, 18, teraIdx, NULL, 0);

		/* 2x2 Japanese moves grid on right of detail panel */
		for (int m = 0; m < 4; ++m) {
			int col = m % 2;
			int row = m / 2;
			int mx = 314 + col * 194;
			int my = 358 + row * 40;
			char mvBuf[32];
			const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), fMon->moves[m], mvBuf, sizeof(mvBuf), "MOVE");
			DrawMoveCard(store, &painter, mx, my, 186, 33, fMon->moves[m], mvName, false);
		}
	}

	/* Status feedback toast (top right of detail band): box_selection_popup.pal cream-gold */
	if (pkt->statusUtf8[0] != 0) {
		DrawBox(&painter, 314, 329, 380, 22, 0xFFFFF4CCu, 0xFFD4901Au, 1);
		DrawLabel(&painter, 8, 0xFF5A3B00u, (const char*) pkt->statusUtf8, 324, 340, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Context-sensitive Footer controls strip (y=454..480) */
	const char* footer = inPicker
		? "[十字]選択 [L/R]ページ [X/START]分類切替 [SELECT]解除 [A]上書き決定 [B]戻る"
		: (inBox
			? "[十字]移動 [L/R]ボックス [A]チーム登録 [ZL/X/START]能力編集 [ZR]技編集 [B]戻る"
			: (swapping
				? "[十字]移動先選択 [A/Y]入れ替え確定 [B]並替キャンセル"
				: "[十字]移動 [A]登録 [X]道具 [Y]並替 [ZL]能力 [ZR]技 [SELECT]外す [L/R]チーム [B]終了"));
	DrawFooterGuide(&painter, footer);
}

static void DrawLockedPill(struct mPainter* p, int x, int y, int w, int h) {
	DrawBox(p, x, y, w, h, 0xFFDCEAE2u, 0xFF8EB09Du, 1);
	DrawLabel(p, 7, 0xFF455C52u, "固定中", x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

static void RenderStatusEditorOverlay(struct GBAPoketopiaExt* ext) {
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

	struct mPainter painter;
	mPainterInit(&painter, ext->canvas);
	painter.blend = true;
	painter.font = ext->font;

	const struct PoketopiaStatusEditorPacket* pkt = &ext->statusPacket;
	uint8_t activeTab = (pkt->activeTab < POKE_STATUS_TAB_COUNT) ? pkt->activeTab : 0u;
	uint8_t natIdx = (pkt->nature < 25u) ? pkt->nature : 0u;
	uint8_t origNatIdx = (pkt->originalNature < 25u) ? pkt->originalNature : 0u;
	const struct NatureVisual* natVis = &sNatures[natIdx];
	uint16_t evMaxPerStat = (pkt->evMaxPerStat > 0) ? pkt->evMaxPerStat : 32u;
	uint16_t evMaxTotal = (pkt->evMaxTotal > 0) ? pkt->evMaxTotal : 66u;
	bool isChampions = (pkt->evMode == 0);
	bool ivLocked = (pkt->ivFixed != 0);
	bool lvLocked = (pkt->levelFixed != 0);

	static const char* const sStatLabels[6] = { "HP", "こうげき", "ぼうぎょ", "とくこう", "とくぼう", "すばやさ" };
	static const char* const sStatShort[6] = { "HP", "攻撃", "防御", "特攻", "特防", "素早" };

	/* Unified Pokemon Emerald Backdrop (#3A8B70 + #348168 scan stripes) */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF3A8B70u, 0, 0);
	for (int sy = 42; sy < 454; sy += 16) {
		DrawBox(&painter, 0, sy, POKE_EXT_WIDTH, 8, 0xFF348168u, 0, 0);
	}

	/* Top Header Bar (720x42): Emerald Pine #1F6B58 + Mint trim #62B48B */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, 42, 0xFF1F6B58u, 0xFF154E40u, 1);
	DrawBox(&painter, 0, 0, 6, 42, 0xFF73D89Au, 0, 0);
	DrawBox(&painter, 0, 41, POKE_EXT_WIDTH, 2, 0xFF62B48Bu, 0, 0);
	DrawLabel(&painter, 11, 0xFFFFFFFFu, "ステータス編集", 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* Target Container Pill (x=144..326) */
	char targetPill[48];
	if (pkt->sourceKind == POKE_STATUS_SOURCE_BOX) {
		snprintf(targetPill, sizeof(targetPill), "B%02u-%02u（%u/%u体）",
			(unsigned) pkt->sourceBoxId + 1u, (unsigned) pkt->sourceSlot + 1u,
			(unsigned) pkt->targetOrdinal, (unsigned) pkt->targetTotal);
	} else {
		snprintf(targetPill, sizeof(targetPill), "手持ち 枠%u（%u/%u体）",
			(unsigned) pkt->sourceSlot + 1u,
			(unsigned) pkt->targetOrdinal, (unsigned) pkt->targetTotal);
	}
	DrawBox(&painter, 144, 8, 182, 26, 0xFF175546u, 0xFF62B48Bu, 1);
	DrawLabel(&painter, 8, 0xFFEAF7EEu, targetPill, 235, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Active Rule Mode Pills (x=334..708) */
	DrawBox(&painter, 334, 8, 150, 26, 0xFF175546u, 0xFF62B48Bu, 1);
	DrawLabel(&painter, 8, 0xFFEAF7EEu,
		isChampions ? "能力Pt (0〜32 / 計66)" : "バニラEV (0〜252 / 計510)",
		409, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawBox(&painter, 492, 8, 104, 26,
		ivLocked ? 0xFF175546u : 0xFFF6C038u,
		ivLocked ? 0xFF62B48Bu : 0xFFC57B00u, 1);
	DrawLabel(&painter, 8, ivLocked ? 0xFFEAF7EEu : 0xFF382400u,
		ivLocked ? "個体値: 31固定" : "個体値: 自由",
		544, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawBox(&painter, 604, 8, 104, 26,
		lvLocked ? 0xFF175546u : 0xFFF6C038u,
		lvLocked ? 0xFF62B48Bu : 0xFFC57B00u, 1);
	DrawLabel(&painter, 8, lvLocked ? 0xFFEAF7EEu : 0xFF382400u,
		lvLocked ? "Lv: 50固定" : "Lv: 自由",
		656, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* =====================================================================
	 * Left Pane: Live Pokemon Summary, 1x Front Sprite, & 6 Real Stat Bars
	 * ===================================================================== */
	DrawBox(&painter, 12, 50, 286, 396, 0xFFF7FBF8u, 0xFF1F6B58u, 2);

	if (pkt->species == 0) {
		DrawLabel(&painter, 10, 0xFF60726Bu, "対象のポケモンがいません", 155, 248, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		/* 1x Front Sprite (64x64) inside recessed mint frame */
		DrawBox(&painter, 22, 60, 72, 72, 0xFFE3F1E8u, 0xFF8EB8A0u, 1);
		struct mImage* frontImg = LoadCachedSprite(ext, POKE_SPRITE_FRONT, pkt->species);
		if (frontImg) {
			int fx = 22 + (72 - (int) frontImg->width) / 2;
			int fy = 60 + (72 - (int) frontImg->height) / 2;
			mImageComposite(ext->canvas, frontImg, fx, fy);
		}
		if (pkt->isShiny) {
			DrawLabel(&painter, 8, 0xFFD4901Au, "★", 88, 69, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Species name + gender marker */
		char spBuf[32], itBuf[32], abBuf[32];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), pkt->species, spBuf, sizeof(spBuf), "MON");
		const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), pkt->heldItem, itBuf, sizeof(itBuf), "ITEM");
		const char* abName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->ability, abBuf, sizeof(abBuf), "AB");

		DrawLabel(&painter, 10, 0xFF1A5E4Cu, spName, 102, 70, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->gender == 0x00u) {
			DrawLabel(&painter, 10, 0xFF2A72C4u, "♂", 286, 70, mALIGN_RIGHT | mALIGN_VCENTER);
		} else if (pkt->gender == 0xFEu) {
			DrawLabel(&painter, 10, 0xFFC84B68u, "♀", 286, 70, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Level + Species Type badges */
		char lvBuf[24];
		snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) pkt->level);
		DrawLabel(&painter, 9, 0xFF343836u, lvBuf, 102, 95, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->type2 != 0 && pkt->type2 != pkt->type1) {
			DrawTypeBadge(&painter, 162, 86, 58, 18, pkt->type1, NULL, 0);
			DrawTypeBadge(&painter, 224, 86, 58, 18, pkt->type2, NULL, 0);
		} else {
			DrawTypeBadge(&painter, 162, 86, 58, 18, pkt->type1, NULL, 0);
		}

		/* Tera badge + Nature label */
		uint8_t teraIdx = (pkt->teraType < 20u) ? pkt->teraType : 10u;
		DrawLabel(&painter, 7, 0xFF60726Bu, "テラス", 102, 120, mALIGN_LEFT | mALIGN_VCENTER);
		DrawTypeBadge(&painter, 138, 111, 58, 18, teraIdx, NULL, 0);
		DrawLabel(&painter, 8, 0xFF343836u, natVis->name, 286, 120, mALIGN_RIGHT | mALIGN_VCENTER);

		/* Metadata block (Ability, Held Item, Ball & Friendship) */
		DrawBox(&painter, 22, 140, 266, 1, 0xFFCBE0D4u, 0, 0);

		char lineBuf[96];
		const char* slotTag = (pkt->abilitySlot == 2u) ? "夢" : ((pkt->abilitySlot == 1u) ? "2" : "1");
		snprintf(lineBuf, sizeof(lineBuf), "とくせい: %s", abName);
		DrawLabel(&painter, 8, 0xFF343836u, lineBuf, 22, 155, mALIGN_LEFT | mALIGN_VCENTER);
		DrawBox(&painter, 260, 147, 26, 16,
			pkt->abilitySlot == 2u ? 0xFFF6C038u : 0xFFE3F1E8u,
			pkt->abilitySlot == 2u ? 0xFFC57B00u : 0xFFA7C7B7u, 1);
		DrawLabel(&painter, 7, pkt->abilitySlot == 2u ? 0xFF382400u : 0xFF1F6B58u, slotTag, 273, 155, mALIGN_HCENTER | mALIGN_VCENTER);

		snprintf(lineBuf, sizeof(lineBuf), "もちもの: %s", pkt->heldItem != 0 ? itName : "なし");
		DrawLabel(&painter, 8, pkt->heldItem != 0 ? 0xFF343836u : 0xFF60726Bu, lineBuf, 22, 175, mALIGN_LEFT | mALIGN_VCENTER);

		const char* ballName = (pkt->ball < 28u) ? sBallNames[pkt->ball] : sBallNames[1];
		DrawLabel(&painter, 7, 0xFF60726Bu, ballName, 22, 194, mALIGN_LEFT | mALIGN_VCENTER);
		snprintf(lineBuf, sizeof(lineBuf), "なつき %u", (unsigned) pkt->friendship);
		DrawLabel(&painter, 7, 0xFF60726Bu, lineBuf, 286, 194, mALIGN_RIGHT | mALIGN_VCENTER);

		/* 6 Real Stat Bars with Nature Arrows */
		DrawBox(&painter, 22, 206, 266, 1, 0xFFCBE0D4u, 0, 0);
		DrawLabel(&painter, 8, 0xFF1F6B58u, "実数値・性格補正", 22, 220, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 7, 0xFF60726Bu, "種族 / 振 / 実数", 286, 220, mALIGN_RIGHT | mALIGN_VCENTER);

		unsigned barMaxScale = (pkt->level > 60u) ? 460u : 260u;
		for (int s = 0; s < 6; ++s) {
			int sy = 232 + s * 28;
			bool linkedFocus = ((activeTab == POKE_STATUS_TAB_EV || activeTab == POKE_STATUS_TAB_IV_LV) && pkt->cursorRow == (uint8_t) s);
			if (linkedFocus) {
				DrawBox(&painter, 18, sy, 274, 25, 0xFFFFF8DFu, 0xFFF06824u, 1);
			}

			bool isUp = (s > 0 && natVis->upStat == (uint8_t) s);
			bool isDown = (s > 0 && natVis->downStat == (uint8_t) s);
			uint32_t lblColor = isUp ? 0xFFC83E34u : (isDown ? 0xFF2D6CB4u : 0xFF343836u);
			char sLbl[24];
			snprintf(sLbl, sizeof(sLbl), "%s%s", sStatLabels[s], isUp ? "▲" : (isDown ? "▼" : ""));
			DrawLabel(&painter, 8, lblColor, sLbl, 24, sy + 12, mALIGN_LEFT | mALIGN_VCENTER);

			char baseBuf[8];
			snprintf(baseBuf, sizeof(baseBuf), "%u", (unsigned) pkt->baseStats[s]);
			DrawLabel(&painter, 7, 0xFF60726Bu, baseBuf, 114, sy + 12, mALIGN_RIGHT | mALIGN_VCENTER);

			DrawBox(&painter, 120, sy + 7, 94, 11, 0xFFD9E8DFu, 0xFFA7C7B7u, 1);
			int barW = (int) (((uint32_t) pkt->stats[s] * 92u) / barMaxScale);
			if (barW > 92) {
				barW = 92;
			}
			if (barW > 0) {
				uint32_t fillCol = isUp ? 0xFFD95338u : (isDown ? 0xFF4682C4u : ((pkt->evs[s] >= evMaxPerStat) ? 0xFFF08824u : 0xFF2EA372u));
				DrawBox(&painter, 121, sy + 8, barW, 9, fillCol, 0, 0);
			}

			char evBuf[12];
			if (pkt->evs[s] > 0) {
				snprintf(evBuf, sizeof(evBuf), "+%u", (unsigned) pkt->evs[s]);
			} else {
				snprintf(evBuf, sizeof(evBuf), "0");
			}
			DrawLabel(&painter, 7, pkt->evs[s] > 0 ? 0xFF1F6B58u : 0xFF8AA096u, evBuf, 248, sy + 12, mALIGN_RIGHT | mALIGN_VCENTER);

			char valBuf[12];
			snprintf(valBuf, sizeof(valBuf), "%u", (unsigned) pkt->stats[s]);
			DrawLabel(&painter, 9, 0xFF242A27u, valBuf, 286, sy + 12, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Total Ability Point / EV Gauge at bottom of Left Pane */
		DrawBox(&painter, 22, 405, 266, 1, 0xFFCBE0D4u, 0, 0);
		bool totalMaxed = (pkt->evTotal >= evMaxTotal);
		DrawLabel(&painter, 8, 0xFF1F6B58u, isChampions ? "合計能力ポイント" : "合計努力値 (EV)", 22, 417, mALIGN_LEFT | mALIGN_VCENTER);
		char totBuf[24];
		snprintf(totBuf, sizeof(totBuf), "%u / %u", (unsigned) pkt->evTotal, (unsigned) evMaxTotal);
		DrawLabel(&painter, 8, totalMaxed ? 0xFFB86B00u : 0xFF1F6B58u, totBuf, 286, 417, mALIGN_RIGHT | mALIGN_VCENTER);

		DrawBox(&painter, 22, 428, 264, 10, 0xFFD9E8DFu, 0xFFA7C7B7u, 1);
		int totW = (int) (((uint32_t) pkt->evTotal * 262u) / evMaxTotal);
		if (totW > 262) {
			totW = 262;
		}
		if (totW > 0) {
			DrawBox(&painter, 23, 429, totW, 8, totalMaxed ? 0xFFF6C038u : 0xFF2EA372u, 0, 0);
		}
	}

	/* =====================================================================
	 * Right Pane: 4 Tabs (or Held Item Picker) + Editable Rows + Feedback
	 * ===================================================================== */
	bool inItemPicker = (pkt->itemPickerActive != 0);
	if (inItemPicker) {
		static const char* const sItemCatTabs[POKE_ITEM_CAT_COUNT] = {
			"すべて",
			"対戦道具",
			"きのみ",
		};
		uint8_t activeCat = (pkt->itemCategory < POKE_ITEM_CAT_COUNT) ? pkt->itemCategory : 0u;
		for (unsigned c = 0; c < POKE_ITEM_CAT_COUNT; ++c) {
			int tx = 308 + (int) c * 135;
			bool sel = (c == activeCat);
			DrawBox(&painter, tx, 50, 130, 28,
				sel ? 0xFFF6C038u : 0xFF1F6B58u,
				sel ? 0xFFC57B00u : 0xFF62B48Bu, 1);
			DrawLabel(&painter, 8, sel ? 0xFF382400u : 0xFFEAF7EEu, sItemCatTabs[c], tx + 65, 64, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Right Picker Panel Body (x=308..708, y=82..446) */
		DrawBox(&painter, 308, 82, 400, 364, 0xFFF7FBF8u, 0xFF1F6B58u, 2);

		char subLeft[64], subRight[64], curItBuf[32];
		const char* curItName = (pkt->heldItem != 0)
			? LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), pkt->heldItem, curItBuf, sizeof(curItBuf), "ITEM")
			: "なし";
		snprintf(subLeft, sizeof(subLeft), "もちもの選択  %u / %u 件",
			pkt->itemTotalCount > 0 ? (unsigned) pkt->itemCursor + 1u : 0u,
			(unsigned) pkt->itemTotalCount);
		snprintf(subRight, sizeof(subRight), "現在: %s", curItName);
		DrawBox(&painter, 318, 90, 380, 22, 0xFFE6F3EBu, 0xFFA7C7B7u, 1);
		DrawLabel(&painter, 8, 0xFF1F6B58u, subLeft, 326, 101, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 7, 0xFF60726Bu, subRight, 690, 101, mALIGN_RIGHT | mALIGN_VCENTER);

		/* 2x5 Held Item Grid (y=118..388, 10 visible items with real 24x24 item icons) */
		for (unsigned k = 0; k < POKE_EDITOR_ITEM_VISIBLE; ++k) {
			int col = (int) (k % 2u);
			int row = (int) (k / 2u);
			int cx = 318 + col * 194;
			int cy = 118 + row * 55;
			if (k >= pkt->itemVisibleCount) {
				DrawBox(&painter, cx, cy, 186, 50, 0xFFDDECE3u, 0xFFB5CFC0u, 1);
				continue;
			}
			uint16_t absIdx = (uint16_t) (pkt->itemScrollOffset + k);
			bool sel = (absIdx == pkt->itemCursor);
			uint16_t itemId = pkt->visibleItems[k];
			bool equipped = (itemId != 0 && itemId == pkt->heldItem);

			DrawBox(&painter, cx, cy, 186, 50,
				sel ? 0xFFFFFFFFu : (equipped ? 0xFFE4F3EBu : 0xFFEFF7F1u),
				sel ? 0xFFF06824u : (equipped ? 0xFF2EA372u : 0xFFA7C7B7u),
				sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, cx, cy, 4, 50, 0xFFF06824u, 0, 0);
			}
			if (itemId == 0) {
				DrawLabel(&painter, 8, sel ? 0xFF1B5E4Bu : 0xFF5E7066u, "もちものを外す（なし）", cx + 12, cy + 25, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, itemId);
				if (itemImg) {
					mImageComposite(ext->canvas, itemImg, cx + 10, cy + 13);
				}
				char itNameBuf[32];
				const char* nm = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), itemId, itNameBuf, sizeof(itNameBuf), "ITEM");
				DrawLabel(&painter, 8, sel ? 0xFF1A5E4Cu : 0xFF343836u, nm, cx + 40, cy + (equipped ? 18 : 25), mALIGN_LEFT | mALIGN_VCENTER);
				if (equipped) {
					DrawBox(&painter, cx + 40, cy + 30, 40, 14, 0xFF1F6B58u, 0xFF154E40u, 1);
					DrawLabel(&painter, 6, 0xFFFFFFFFu, "装備中", cx + 60, cy + 37, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			}
		}
	} else {
	const char* tabNames[POKE_STATUS_TAB_COUNT] = {
		isChampions ? "能力ポイント" : "努力値(EV)",
		"個体値・Lv",
		"特性・性格",
		"ギミック・他",
	};
	for (unsigned t = 0; t < POKE_STATUS_TAB_COUNT; ++t) {
		int tx = 308 + (int) t * 101;
		bool sel = (t == activeTab);
		DrawBox(&painter, tx, 50, 97, 28,
			sel ? 0xFFF6C038u : 0xFF1F6B58u,
			sel ? 0xFFC57B00u : 0xFF62B48Bu, 1);
		DrawLabel(&painter, 8, sel ? 0xFF382400u : 0xFFEAF7EEu, tabNames[t], tx + 48, 64, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Right Editor Panel Body (x=308..708, y=82..446) */
	DrawBox(&painter, 308, 82, 400, 364, 0xFFF7FBF8u, 0xFF1F6B58u, 2);

	/* Panel Context Subheader (y=90..112) */
	char subLeft[64];
	char subRight[64];
	subLeft[0] = '\0';
	subRight[0] = '\0';
	if (activeTab == POKE_STATUS_TAB_EV) {
		uint8_t pIdx = (pkt->presetIndex < 6u) ? pkt->presetIndex : 0u;
		snprintf(subLeft, sizeof(subLeft), "各能力 0〜%u  合計 %u / %u", (unsigned) evMaxPerStat, (unsigned) pkt->evTotal, (unsigned) evMaxTotal);
		snprintf(subRight, sizeof(subRight), "%s", sPresetLabels[pIdx]);
	} else if (activeTab == POKE_STATUS_TAB_IV_LV) {
		snprintf(subLeft, sizeof(subLeft), "%s", ivLocked ? "個体値31固定中（[X]で6V統一）" : "個体値 0〜31 自由編集");
		snprintf(subRight, sizeof(subRight), lvLocked ? "Lv50固定中" : "上限 Lv.%u", (unsigned) pkt->maxEditableLevel);
	} else if (activeTab == POKE_STATUS_TAB_TRAITS) {
		snprintf(subLeft, sizeof(subLeft), "性格・特性・性別・ボール・もちもの");
		snprintf(subRight, sizeof(subRight), (natIdx != origNatIdx) ? "ミント補正中" : "本来の性格");
	} else {
		snprintf(subLeft, sizeof(subLeft), "テラス・ダイマックス・キョダイ・なつき度");
		snprintf(subRight, sizeof(subRight), "編集内容は即時反映");
	}
	DrawBox(&painter, 318, 90, 380, 22, 0xFFE6F3EBu, 0xFFA7C7B7u, 1);
	DrawLabel(&painter, 8, 0xFF1F6B58u, subLeft, 326, 101, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabel(&painter, 7, 0xFF60726Bu, subRight, 690, 101, mALIGN_RIGHT | mALIGN_VCENTER);

	/* Render active tab rows (y=118..406) */
	if (activeTab == POKE_STATUS_TAB_EV) {
		for (unsigned r = 0; r < 6; ++r) {
			int ry = 120 + (int) r * 46;
			bool focused = (pkt->cursorRow == r);
			bool isUp = (r > 0 && natVis->upStat == (uint8_t) r);
			bool isDown = (r > 0 && natVis->downStat == (uint8_t) r);
			bool atCap = (pkt->evs[r] >= evMaxPerStat);

			DrawBox(&painter, 318, ry, 380, 41,
				focused ? 0xFFFFFFFFu : 0xFFEFF7F1u,
				focused ? 0xFFF06824u : 0xFFA7C7B7u,
				focused ? 2 : 1);
			if (focused) {
				DrawBox(&painter, 318, ry, 4, 41, 0xFFF06824u, 0, 0);
			}

			char lbl[24];
			snprintf(lbl, sizeof(lbl), "%s%s", sStatLabels[r], isUp ? "▲" : (isDown ? "▼" : ""));
			DrawLabel(&painter, 9, isUp ? 0xFFC83E34u : (isDown ? 0xFF2D6CB4u : 0xFF343836u), lbl, 332, ry + 20, mALIGN_LEFT | mALIGN_VCENTER);

			DrawBox(&painter, 416, ry + 14, 134, 13, 0xFFD9E8DFu, 0xFFA7C7B7u, 1);
			int bw = (int) (((uint32_t) pkt->evs[r] * 132u) / evMaxPerStat);
			if (bw > 132) {
				bw = 132;
			}
			if (bw > 0) {
				DrawBox(&painter, 417, ry + 15, bw, 11, atCap ? 0xFFF6C038u : 0xFF2EA372u, 0, 0);
			}

			char evText[24];
			snprintf(evText, sizeof(evText), "◀ %u ▶", (unsigned) pkt->evs[r]);
			DrawLabel(&painter, 9, focused ? 0xFFF06824u : 0xFF1F6B58u, evText, 594, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);

			char statText[24];
			snprintf(statText, sizeof(statText), "実数 %u", (unsigned) pkt->stats[r]);
			DrawLabel(&painter, 8, 0xFF60726Bu, statText, 688, ry + 20, mALIGN_RIGHT | mALIGN_VCENTER);
		}
	} else if (activeTab == POKE_STATUS_TAB_IV_LV) {
		for (unsigned r = 0; r < 7; ++r) {
			int ry = 119 + (int) r * 40;
			bool focused = (pkt->cursorRow == r);
			bool isLevelRow = (r == 6);
			bool rowLocked = isLevelRow ? lvLocked : ivLocked;

			DrawBox(&painter, 318, ry, 380, 35,
				focused ? 0xFFFFFFFFu : (isLevelRow ? 0xFFEAF4EEu : 0xFFEFF7F1u),
				focused ? 0xFFF06824u : 0xFFA7C7B7u,
				focused ? 2 : 1);
			if (focused) {
				DrawBox(&painter, 318, ry, 4, 35, 0xFFF06824u, 0, 0);
			}

			if (!isLevelRow) {
				char lbl[32];
				snprintf(lbl, sizeof(lbl), "%s 個体値", sStatLabels[r]);
				DrawLabel(&painter, 8, 0xFF343836u, lbl, 332, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);

				DrawBox(&painter, 434, ry + 12, 96, 11, 0xFFD9E8DFu, 0xFFA7C7B7u, 1);
				int bw = (int) (((uint32_t) pkt->ivs[r] * 94u) / 31u);
				if (bw > 94) {
					bw = 94;
				}
				if (bw > 0) {
					DrawBox(&painter, 435, ry + 13, bw, 9, (pkt->ivs[r] == 31u) ? 0xFFF6C038u : 0xFF2EA372u, 0, 0);
				}

				if (rowLocked) {
					char ivBuf[16];
					snprintf(ivBuf, sizeof(ivBuf), "%u / 31", (unsigned) pkt->ivs[r]);
					DrawLabel(&painter, 8, 0xFF60726Bu, ivBuf, 608, ry + 17, mALIGN_RIGHT | mALIGN_VCENTER);
					DrawLockedPill(&painter, 620, ry + 8, 66, 19);
				} else {
					char ivBuf[24];
					snprintf(ivBuf, sizeof(ivBuf), "◀ %2u / 31 ▶", (unsigned) pkt->ivs[r]);
					DrawLabel(&painter, 9, focused ? 0xFFF06824u : 0xFF1F6B58u, ivBuf, 686, ry + 17, mALIGN_RIGHT | mALIGN_VCENTER);
				}
			} else {
				DrawLabel(&painter, 9, 0xFF1A5E4Cu, "レベル", 332, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);
				char capBuf[32];
				snprintf(capBuf, sizeof(capBuf), "上限 Lv.%u", (unsigned) pkt->maxEditableLevel);
				DrawLabel(&painter, 8, 0xFF60726Bu, capBuf, 434, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);

				if (rowLocked) {
					char lvText[16];
					snprintf(lvText, sizeof(lvText), "Lv.%u", (unsigned) pkt->level);
					DrawLabel(&painter, 9, 0xFF60726Bu, lvText, 608, ry + 17, mALIGN_RIGHT | mALIGN_VCENTER);
					DrawLockedPill(&painter, 620, ry + 8, 66, 19);
				} else {
					char lvText[24];
					snprintf(lvText, sizeof(lvText), "◀ Lv.%u ▶", (unsigned) pkt->level);
					DrawLabel(&painter, 9, focused ? 0xFFF06824u : 0xFF1F6B58u, lvText, 686, ry + 17, mALIGN_RIGHT | mALIGN_VCENTER);
				}
			}
		}
	} else if (activeTab == POKE_STATUS_TAB_TRAITS) {
		for (unsigned r = 0; r < 5; ++r) {
			int ry = 118 + (int) r * 56;
			bool focused = (pkt->cursorRow == r);

			DrawBox(&painter, 318, ry, 380, 51,
				focused ? 0xFFFFFFFFu : 0xFFEFF7F1u,
				focused ? 0xFFF06824u : 0xFFA7C7B7u,
				focused ? 2 : 1);
			if (focused) {
				DrawBox(&painter, 318, ry, 4, 51, 0xFFF06824u, 0, 0);
			}

			if (r == 0) {
				DrawLabel(&painter, 8, 0xFF60726Bu, "性格（ミント補正）", 332, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
				char valBuf[32];
				snprintf(valBuf, sizeof(valBuf), "◀ %s ▶", natVis->name);
				DrawLabel(&painter, 10, focused ? 0xFFF06824u : 0xFF1F6B58u, valBuf, 686, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);

				char descBuf[64];
				if (natVis->upStat != 0 && natVis->downStat != 0) {
					snprintf(descBuf, sizeof(descBuf), "%s▲ / %s▼%s",
						sStatShort[natVis->upStat], sStatShort[natVis->downStat],
						(natIdx != origNatIdx) ? "（ミント適用）" : "");
				} else {
					snprintf(descBuf, sizeof(descBuf), "能力補正なし%s", (natIdx != origNatIdx) ? "（ミント適用）" : "");
				}
				DrawLabel(&painter, 7, 0xFF343836u, descBuf, 332, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
				if (natIdx != origNatIdx) {
					char origBuf[48];
					snprintf(origBuf, sizeof(origBuf), "本来の性格: %s", sNatures[origNatIdx].name);
					DrawLabel(&painter, 7, 0xFF60726Bu, origBuf, 686, ry + 37, mALIGN_RIGHT | mALIGN_VCENTER);
				}
			} else if (r == 1) {
				const char* slotName = (pkt->abilitySlot == 2u) ? "隠れ特性(夢)" : ((pkt->abilitySlot == 1u) ? "通常特性 2" : "通常特性 1");
				char abBuf[32], valBuf[48];
				const char* abName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->ability, abBuf, sizeof(abBuf), "AB");
				DrawLabel(&painter, 8, 0xFF60726Bu, "特性", 332, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
				DrawBox(&painter, 376, ry + 7, 76, 18,
					pkt->abilitySlot == 2u ? 0xFFF6C038u : 0xFFE3F1E8u,
					pkt->abilitySlot == 2u ? 0xFFC57B00u : 0xFFA7C7B7u, 1);
				DrawLabel(&painter, 7, pkt->abilitySlot == 2u ? 0xFF382400u : 0xFF1F6B58u, slotName, 414, ry + 16, mALIGN_HCENTER | mALIGN_VCENTER);

				snprintf(valBuf, sizeof(valBuf), "◀ %s ▶", abName);
				DrawLabel(&painter, 10, focused ? 0xFFF06824u : 0xFF1F6B58u, valBuf, 686, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);

				char candBuf[96];
				char a0[24], a1[24], a2[24];
				const char* n0 = pkt->speciesAbilities[0] ? LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->speciesAbilities[0], a0, sizeof(a0), "AB") : "-";
				const char* n1 = pkt->speciesAbilities[1] ? LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->speciesAbilities[1], a1, sizeof(a1), "AB") : "-";
				const char* n2 = pkt->speciesAbilities[2] ? LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->speciesAbilities[2], a2, sizeof(a2), "AB") : "-";
				snprintf(candBuf, sizeof(candBuf), "候補: %s / %s / 夢:%s", n0, n1, n2);
				DrawLabel(&painter, 7, 0xFF60726Bu, candBuf, 332, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
			} else if (r == 2) {
				DrawLabel(&painter, 8, 0xFF60726Bu, "性別", 332, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
				if (pkt->genderLocked) {
					const char* gText = (pkt->gender == 0x00u) ? "♂ オスのみ" : ((pkt->gender == 0xFEu) ? "♀ メスのみ" : "性別不明");
					DrawLabel(&painter, 9, 0xFF60726Bu, gText, 608, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);
					DrawLockedPill(&painter, 620, ry + 7, 66, 19);
					DrawLabel(&painter, 7, 0xFF60726Bu, "性別固定種・性別不明種のため変更不可", 332, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
				} else {
					bool isMale = (pkt->gender == 0x00u);
					DrawLabel(&painter, 10, isMale ? 0xFF2A72C4u : 0xFFC84B68u,
						isMale ? "◀ ♂ オス ▶" : "◀ ♀ メス ▶", 686, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);
					DrawLabel(&painter, 7, 0xFF60726Bu, "色違い・隠れ性格・テラスタイプを保持したまま切替", 332, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
				}
			} else if (r == 3) {
				const char* bName = (pkt->ball < 28u) ? sBallNames[pkt->ball] : sBallNames[1];
				char valBuf[48];
				snprintf(valBuf, sizeof(valBuf), "◀ %s ▶", bName);
				DrawLabel(&painter, 8, 0xFF60726Bu, "ボール", 332, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
				DrawLabel(&painter, 10, focused ? 0xFFF06824u : 0xFF1F6B58u, valBuf, 686, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);
				DrawLabel(&painter, 7, 0xFF60726Bu, "モンスターボール〜プレシャスボール（27種・[X]で初期化）", 332, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				char itBuf[32];
				const char* itName = (pkt->heldItem != 0)
					? LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), pkt->heldItem, itBuf, sizeof(itBuf), "ITEM")
					: "なし";
				DrawLabel(&painter, 8, 0xFF60726Bu, "もちもの", 332, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
				if (pkt->heldItem != 0) {
					struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, pkt->heldItem);
					if (itemImg) {
						mImageComposite(ext->canvas, itemImg, 392, ry + 2);
					}
				}
				DrawLabel(&painter, 10, focused ? 0xFFF06824u : (pkt->heldItem != 0 ? 0xFF1F6B58u : 0xFF60726Bu),
					itName, 686, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);
				DrawLabel(&painter, 7, 0xFF60726Bu, "[A/左右/ZL] 所持品一覧から選択  [X/START] もちものを外す", 332, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}
	} else {
		/* Tab 3: GIMMICK (Tera Type, Dynamax Lv 0/10, Gigantamax, Friendship) */
		for (unsigned r = 0; r < 4; ++r) {
			int ry = 122 + (int) r * 68;
			bool focused = (pkt->cursorRow == r);

			DrawBox(&painter, 318, ry, 380, 60,
				focused ? 0xFFFFFFFFu : 0xFFEFF7F1u,
				focused ? 0xFFF06824u : 0xFFA7C7B7u,
				focused ? 2 : 1);
			if (focused) {
				DrawBox(&painter, 318, ry, 4, 60, 0xFFF06824u, 0, 0);
			}

			if (r == 0) {
				uint8_t teraIdx = (pkt->teraType < 20u) ? pkt->teraType : 10u;
				DrawLabel(&painter, 8, 0xFF60726Bu, "テラスタイプ", 332, ry + 19, mALIGN_LEFT | mALIGN_VCENTER);
				if (pkt->teraLocked) {
					DrawTypeBadge(&painter, 536, ry + 10, 74, 20, teraIdx, NULL, 0);
					DrawLockedPill(&painter, 620, ry + 10, 66, 20);
					DrawLabel(&painter, 7, 0xFF60726Bu, "種族固有の強制テラスタイプのため変更不可", 332, ry + 43, mALIGN_LEFT | mALIGN_VCENTER);
				} else {
					DrawLabel(&painter, 9, focused ? 0xFFF06824u : 0xFF60726Bu, "◀", 576, ry + 20, mALIGN_RIGHT | mALIGN_VCENTER);
					DrawTypeBadge(&painter, 584, ry + 10, 78, 20, teraIdx, NULL, 0);
					DrawLabel(&painter, 9, focused ? 0xFFF06824u : 0xFF60726Bu, "▶", 670, ry + 20, mALIGN_LEFT | mALIGN_VCENTER);
					DrawLabel(&painter, 7, 0xFF60726Bu, "標準18タイプから選択（[X]で基本タイプへ戻す）", 332, ry + 43, mALIGN_LEFT | mALIGN_VCENTER);
				}
			} else if (r == 1) {
				bool dMax = (pkt->dynamaxLevel >= 10u);
				DrawLabel(&painter, 8, 0xFF60726Bu, "ダイマックスLv", 332, ry + 19, mALIGN_LEFT | mALIGN_VCENTER);
				DrawBox(&painter, 524, ry + 9, 76, 22,
					!dMax ? 0xFF217A63u : 0xFFE0ECE5u,
					!dMax ? 0xFF155343u : 0xFFA7C7B7u, 1);
				DrawLabel(&painter, 8, !dMax ? 0xFFFFFFFFu : 0xFF60726Bu, "0 (OFF)", 562, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
				DrawBox(&painter, 608, ry + 9, 78, 22,
					dMax ? 0xFFF6C038u : 0xFFE0ECE5u,
					dMax ? 0xFFC57B00u : 0xFFA7C7B7u, 1);
				DrawLabel(&painter, 8, dMax ? 0xFF382400u : 0xFF60726Bu, "10 (MAX)", 647, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
				DrawLabel(&painter, 7, 0xFF60726Bu, "0 または 10 の2値切替（[X]/START でも即切替）", 332, ry + 43, mALIGN_LEFT | mALIGN_VCENTER);
			} else if (r == 2) {
				bool gMax = (pkt->gmaxFactor != 0);
				DrawLabel(&painter, 8, 0xFF60726Bu, "キョダイマックス", 332, ry + 19, mALIGN_LEFT | mALIGN_VCENTER);
				DrawBox(&painter, 524, ry + 9, 76, 22,
					!gMax ? 0xFF217A63u : 0xFFE0ECE5u,
					!gMax ? 0xFF155343u : 0xFFA7C7B7u, 1);
				DrawLabel(&painter, 8, !gMax ? 0xFFFFFFFFu : 0xFF60726Bu, "OFF", 562, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
				DrawBox(&painter, 608, ry + 9, 78, 22,
					gMax ? 0xFFF6C038u : 0xFFE0ECE5u,
					gMax ? 0xFFC57B00u : 0xFFA7C7B7u, 1);
				DrawLabel(&painter, 8, gMax ? 0xFF382400u : 0xFF60726Bu, "ON", 647, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
				DrawLabel(&painter, 7, 0xFF60726Bu, "キョダイマックス個体の有効 / 無効を切替", 332, ry + 43, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				DrawLabel(&painter, 8, 0xFF60726Bu, "なつき度", 332, ry + 19, mALIGN_LEFT | mALIGN_VCENTER);
				DrawBox(&painter, 412, ry + 14, 146, 12, 0xFFD9E8DFu, 0xFFA7C7B7u, 1);
				int bw = (int) (((uint32_t) pkt->friendship * 144u) / 255u);
				if (bw > 144) {
					bw = 144;
				}
				if (bw > 0) {
					DrawBox(&painter, 413, ry + 15, bw, 10, (pkt->friendship == 255u) ? 0xFFF6C038u : 0xFF2EA372u, 0, 0);
				}
				char frBuf[24];
				snprintf(frBuf, sizeof(frBuf), "◀ %u / 255 ▶", (unsigned) pkt->friendship);
				DrawLabel(&painter, 9, focused ? 0xFFF06824u : 0xFF1F6B58u, frBuf, 686, ry + 19, mALIGN_RIGHT | mALIGN_VCENTER);
				DrawLabel(&painter, 7, 0xFF60726Bu, "おんがえし(255) / やつあたり(0) 対応（[X]/START で 0↔255）", 332, ry + 43, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}
	}
	}

	/* Status / Lock Feedback Banner (x=318..698, y=412..436) */
	if (pkt->statusUtf8[0] != 0) {
		bool isWarn = (pkt->statusCode != 0);
		DrawBox(&painter, 318, 412, 380, 24,
			isWarn ? 0xFFFFF4CCu : 0xFFE3F5EAu,
			isWarn ? 0xFFD4901Au : 0xFF2EA372u, 1);
		DrawLabel(&painter, 8, isWarn ? 0xFF5A3B00u : 0xFF16533Du, (const char*) pkt->statusUtf8, 328, 424, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		const char* hint = inItemPicker
			? "ヒント: [X/START] で分類切替、[L/R] でページ送り、[A] で即装備"
			: ((activeTab == POKE_STATUS_TAB_EV)
				? "ヒント: [A] で 0 / 最大を即切替、[X/START] で 32/32/2 プリセット切替"
				: ((activeTab == POKE_STATUS_TAB_IV_LV)
					? "ヒント: 固定モードの解除はオプション画面の CUSTOM タブから切替可能"
					: ((activeTab == POKE_STATUS_TAB_TRAITS)
						? "ヒント: [ZL] でどのタブからでももちもの選択、[ZR] で技編集へ切替"
						: "ヒント: ダイマックスは 0/10 切替、なつき度は [X/START] で 0↔255")));
		DrawBox(&painter, 318, 412, 380, 24, 0xFFEFF7F1u, 0xFFC5DDD0u, 1);
		DrawLabel(&painter, 7, 0xFF60726Bu, hint, 328, 424, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Dedicated Footer Controls Strip (y=454..480) */
	DrawBox(&painter, 0, 454, POKE_EXT_WIDTH, 26, 0xFF1F6B58u, 0, 0);
	DrawBox(&painter, 0, 454, POKE_EXT_WIDTH, 1, 0xFF62B48Bu, 0, 0);
	const char* footer = inItemPicker
		? "[十字]選択  [L/R]ページ  [X/START]分類切替  [SELECT]外す  [A]装備決定  [B/ZL]戻る"
		: ((activeTab == POKE_STATUS_TAB_EV)
			? "[L/R]タブ [十字]調整 [A]最大/0 [X/START]振分 [SEL]クリア [Y]個体 [ZL]道具 [ZR]技 [B]終了"
			: ((activeTab == POKE_STATUS_TAB_IV_LV)
				? "[L/R]タブ [十字]調整 [X/START]6V/Lv50 [A]0↔31 [Y]個体 [ZL]道具 [ZR]技 [B]終了"
				: ((activeTab == POKE_STATUS_TAB_TRAITS)
					? "[L/R]タブ [十字/A]変更 [X/START]既定/外す [Y]個体 [ZL]道具 [ZR]技 [B]終了"
					: "[L/R]タブ [十字]変更 [X/START]0↔10/0↔255 [Y]個体 [ZL]道具 [ZR]技 [B]終了")));
	DrawLabel(&painter, 8, 0xFFEAF7EEu, footer, 16, 467, mALIGN_LEFT | mALIGN_VCENTER);
}

/*
 * Draws a compact damage category badge ("物理" / "特殊" / "変化") using
 * colorblind-conscious Emerald-compatible accents.
 */
static void DrawMoveCategoryBadge(struct mPainter* p, int x, int y, int w, int h, uint8_t category) {
	const char* label = "変化";
	uint32_t bg = 0xFF687872u;
	if (category == 1u) {
		label = "物理";
		bg = 0xFFC84428u;
	} else if (category == 2u) {
		label = "特殊";
		bg = 0xFF3868B8u;
	}
	DrawBox(p, x, y, w, h, bg, 0xFF1F2937u, 1);
	DrawLabel(p, 7, 0xFFFFFFFFu, label, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}


/*
 * Draws a compact move-learn-source pill ("ス"/"固"/"Lv"/"卵"/"TM"/"教"/"前").
 * Prefers the tag matching the active filter tab so filtered views (such as the
 * Egg or TM/Tutor tab) always display their corresponding origin badge.
 */
static void DrawMoveSourceBadge(struct mPainter* p, int x, int y, int w, int h, uint8_t sourceMask, uint8_t activeFilter) {
	const char* label = "技";
	uint32_t bg = 0xFF5C7A68u;
	if (activeFilter == POKE_MOVE_FILTER_EGG && (sourceMask & (1u << 2))) {
		label = "卵";
		bg = 0xFFB85272u;
	} else if (activeFilter == POKE_MOVE_FILTER_TM_TUTOR) {
		if (sourceMask & (1u << 5)) {
			label = "ス";
			bg = 0xFF7B4CA8u;
		} else if (sourceMask & (1u << 3)) {
			label = "TM";
			bg = 0xFF3868B8u;
		} else if (sourceMask & (1u << 4)) {
			label = "教";
			bg = 0xFF4F7866u;
		}
	} else if (activeFilter == POKE_MOVE_FILTER_LEVEL) {
		if (sourceMask & (1u << 6)) {
			label = "固";
			bg = 0xFFD47B14u;
		} else if (sourceMask & (1u << 0)) {
			label = "Lv";
			bg = 0xFF1F6B58u;
		} else if (sourceMask & (1u << 1)) {
			label = "前";
			bg = 0xFF2B846Cu;
		}
	} else if (sourceMask & (1u << 5)) {
		label = "ス";
		bg = 0xFF7B4CA8u;
	} else if (sourceMask & (1u << 6)) {
		label = "固";
		bg = 0xFFD47B14u;
	} else if (sourceMask & (1u << 0)) {
		label = "Lv";
		bg = 0xFF1F6B58u;
	} else if (sourceMask & (1u << 2)) {
		label = "卵";
		bg = 0xFFB85272u;
	} else if (sourceMask & (1u << 3)) {
		label = "TM";
		bg = 0xFF3868B8u;
	} else if (sourceMask & (1u << 4)) {
		label = "教";
		bg = 0xFF4F7866u;
	} else if (sourceMask & (1u << 1)) {
		label = "前";
		bg = 0xFF2B846Cu;
	}
	DrawBox(p, x, y, w, h, bg, 0xFF1F2937u, 1);
	DrawLabel(p, 7, 0xFFFFFFFFu, label, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}


/*
 * Renders the 720x480 HD Move Editor (HPT4 v1) using the unified Emerald
 * palette (#1F6B58/#62B48B/#3A8B70/#348168/#EFF7F1/#FFFFFF/#A7C7B7/#343836/#F06824/#F6C038).
 */
static void RenderMoveEditorOverlay(struct GBAPoketopiaExt* ext) {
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
	const struct PoketopiaNameTable* mvTable = store ? &store->moveNames : NULL;

	struct mPainter painter;
	mPainterInit(&painter, ext->canvas);
	painter.blend = true;
	painter.font = ext->font;

	const struct PoketopiaMoveEditorPacket* pkt = &ext->movePacket;
	uint8_t activeFilter = (pkt->activeFilter < POKE_MOVE_FILTER_COUNT) ? pkt->activeFilter : 0u;
	uint8_t natIdx = (pkt->nature < 25u) ? pkt->nature : 0u;
	const struct NatureVisual* natVis = &sNatures[natIdx];
	bool inCandidates = (pkt->pane == POKE_MOVE_PANE_CANDIDATES);

	/* Unified Pokemon Emerald Backdrop (#3A8B70 + #348168 scan stripes) */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF3A8B70u, 0, 0);
	for (int sy = 42; sy < 454; sy += 16) {
		DrawBox(&painter, 0, sy, POKE_EXT_WIDTH, 8, 0xFF348168u, 0, 0);
	}

	/* Top Header Bar (720x42): Emerald Pine #1F6B58 + Mint trim #62B48B */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, 42, 0xFF1F6B58u, 0xFF154E40u, 1);
	DrawBox(&painter, 0, 0, 6, 42, 0xFF73D89Au, 0, 0);
	DrawBox(&painter, 0, 41, POKE_EXT_WIDTH, 2, 0xFF62B48Bu, 0, 0);
	DrawLabel(&painter, 11, 0xFFFFFFFFu, "わざ編集", 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* Target Container Pill (x=114..300) */
	char targetPill[48];
	if (pkt->sourceKind == POKE_STATUS_SOURCE_BOX) {
		snprintf(targetPill, sizeof(targetPill), "B%02u-%02u（%u/%u体）",
			(unsigned) pkt->sourceBoxId + 1u, (unsigned) pkt->sourceSlot + 1u,
			(unsigned) pkt->targetOrdinal, (unsigned) pkt->targetTotal);
	} else {
		snprintf(targetPill, sizeof(targetPill), "手持ち 枠%u（%u/%u体）",
			(unsigned) pkt->sourceSlot + 1u,
			(unsigned) pkt->targetOrdinal, (unsigned) pkt->targetTotal);
	}
	DrawBox(&painter, 114, 8, 186, 26, 0xFF175546u, 0xFF62B48Bu, 1);
	DrawLabel(&painter, 8, 0xFFEAF7EEu, targetPill, 207, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Focus Pane Pill (x=310..476) */
	DrawBox(&painter, 310, 8, 166, 26,
		inCandidates ? 0xFFF6C038u : 0xFF175546u,
		inCandidates ? 0xFFC57B00u : 0xFF62B48Bu, 1);
	DrawLabel(&painter, 8, inCandidates ? 0xFF382400u : 0xFFEAF7EEu,
		inCandidates ? "操作中: 候補技リスト" : "操作中: 覚えている技",
		393, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Total All-Generation Learnable Pool Pill (x=486..708) */
	char poolPill[48];
	snprintf(poolPill, sizeof(poolPill), "全世代 習得候補 %u 技", (unsigned) pkt->allCandidateTotal);
	DrawBox(&painter, 486, 8, 222, 26, 0xFF175546u, 0xFF62B48Bu, 1);
	DrawLabel(&painter, 8, 0xFFEAF7EEu, poolPill, 597, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* =====================================================================
	 * Left Pane: Target Pokemon Summary + 4 Current Move Cards (x=12..298)
	 * ===================================================================== */
	DrawBox(&painter, 12, 50, 286, 396, 0xFFF7FBF8u, 0xFF1F6B58u, 2);

	if (pkt->species == 0) {
		DrawLabel(&painter, 10, 0xFF60726Bu, "対象のポケモンがいません", 155, 248, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		/* 1x Front Sprite (64x64) inside recessed mint frame */
		DrawBox(&painter, 20, 58, 68, 68, 0xFFE3F1E8u, 0xFF8EB8A0u, 1);
		struct mImage* frontImg = LoadCachedSprite(ext, POKE_SPRITE_FRONT, pkt->species);
		if (frontImg) {
			int fx = 20 + (68 - (int) frontImg->width) / 2;
			int fy = 58 + (68 - (int) frontImg->height) / 2;
			mImageComposite(ext->canvas, frontImg, fx, fy);
		}
		if (pkt->isShiny) {
			DrawLabel(&painter, 8, 0xFFD4901Au, "★", 84, 67, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Species Name + Gender */
		char spBuf[32];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), pkt->species, spBuf, sizeof(spBuf), "MON");
		DrawLabel(&painter, 10, 0xFF1A5E4Cu, spName, 96, 68, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->gender == 0x00u) {
			DrawLabel(&painter, 10, 0xFF2A72C4u, "♂", 288, 68, mALIGN_RIGHT | mALIGN_VCENTER);
		} else if (pkt->gender == 0xFEu) {
			DrawLabel(&painter, 10, 0xFFC84B68u, "♀", 288, 68, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Level + Species Type Badges */
		char lvBuf[16];
		snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) pkt->level);
		DrawLabel(&painter, 8, 0xFF343836u, lvBuf, 96, 91, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->type2 != 0 && pkt->type2 != pkt->type1) {
			DrawTypeBadge(&painter, 152, 82, 64, 18, pkt->type1, NULL, 0);
			DrawTypeBadge(&painter, 220, 82, 64, 18, pkt->type2, NULL, 0);
		} else {
			DrawTypeBadge(&painter, 152, 82, 64, 18, pkt->type1, NULL, 0);
		}

		/* Compact Atk/SpA/Spe + Nature context so Physical/Special choices are immediate */
		char statCtx[48];
		snprintf(statCtx, sizeof(statCtx), "攻%u 特攻%u 素%u  %s",
			(unsigned) pkt->stats[1], (unsigned) pkt->stats[3], (unsigned) pkt->stats[5], natVis->name);
		DrawLabel(&painter, 7, 0xFF60726Bu, statCtx, 96, 114, mALIGN_LEFT | mALIGN_VCENTER);

		/* Divider & Move Slots Section Header */
		DrawBox(&painter, 20, 134, 270, 1, 0xFFCBE0D4u, 0, 0);
		char slotHdr[32];
		snprintf(slotHdr, sizeof(slotHdr), "覚えている技（%u / 4）", (unsigned) pkt->moveCount);
		DrawLabel(&painter, 8, 0xFF1F6B58u, slotHdr, 20, 146, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->swapSourceSlot < 4u) {
			char swapTag[24];
			snprintf(swapTag, sizeof(swapTag), "枠%uを入替中", (unsigned) pkt->swapSourceSlot + 1u);
			DrawBox(&painter, 214, 138, 76, 17, 0xFFF6C038u, 0xFFC57B00u, 1);
			DrawLabel(&painter, 7, 0xFF382400u, swapTag, 252, 146, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawLabel(&painter, 7, 0xFF60726Bu, inCandidates ? "対象枠へ習得" : "[A] 候補から変更", 288, 146, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* 4 Active Move Cards (y=158..428, 69px pitch, 63px height) */
		for (unsigned i = 0; i < 4; ++i) {
			const struct PoketopiaMoveSlotView* s = &pkt->moveSlots[i];
			int cy = 158 + (int) i * 69;
			bool isFocused = (pkt->slotCursor == (uint8_t) i);
			bool isSwapSrc = (pkt->swapSourceSlot == (uint8_t) i);

			uint32_t bg = 0xFFEFF7F1u;
			uint32_t border = 0xFFA7C7B7u;
			unsigned bw = 1;
			uint32_t accent = 0;
			if (isSwapSrc) {
				bg = 0xFFFFF4CCu;
				border = 0xFFD4901Au;
				bw = 2;
				accent = 0xFFF6C038u;
			} else if (isFocused && !inCandidates) {
				bg = 0xFFFFFFFFu;
				border = 0xFFF06824u;
				bw = 2;
				accent = 0xFFF06824u;
			} else if (isFocused && inCandidates) {
				bg = 0xFFFFF9EBu;
				border = 0xFFD4901Au;
				bw = 2;
				accent = 0xFFF6C038u;
			}

			DrawBox(&painter, 20, cy, 270, 63, bg, border, bw);
			if (accent != 0) {
				DrawBox(&painter, 20, cy, 4, 63, accent, 0, 0);
			}

			if (s->move == 0) {
				char emptyBuf[40];
				snprintf(emptyBuf, sizeof(emptyBuf), "枠%u  --- 空きスロット ---", i + 1u);
				DrawLabel(&painter, 8, 0xFF7A8E85u, emptyBuf, 155, cy + 31, mALIGN_HCENTER | mALIGN_VCENTER);
			} else {
				/* Row 1: Slot Number Pill + Japanese Move Name + Type Badge */
				char idxBuf[4];
				snprintf(idxBuf, sizeof(idxBuf), "%u", i + 1u);
				DrawBox(&painter, 28, cy + 8, 17, 18,
					(isFocused && !inCandidates) ? 0xFFF06824u : 0xFFE3F1E8u,
					(isFocused && !inCandidates) ? 0xFFC54A0Fu : 0xFFA7C7B7u, 1);
				DrawLabel(&painter, 7, (isFocused && !inCandidates) ? 0xFFFFFFFFu : 0xFF1F6B58u,
					idxBuf, 36, cy + 17, mALIGN_HCENTER | mALIGN_VCENTER);

				char mvBuf[32];
				const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), s->move, mvBuf, sizeof(mvBuf), "MV");
				DrawLabel(&painter, 9, 0xFF242A27u, mvName, 50, cy + 17, mALIGN_LEFT | mALIGN_VCENTER);
				DrawTypeBadge(&painter, 224, cy + 8, 58, 18, s->type, NULL, 0);

				/* Row 2: Category Badge + Power/Accuracy + PP & PP Max Badge */
				DrawMoveCategoryBadge(&painter, 28, cy + 36, 36, 18, s->category);

				char powStr[8], accStr[8], metaBuf[32];
				if (s->power > 1u) {
					snprintf(powStr, sizeof(powStr), "%u", (unsigned) s->power);
				} else {
					snprintf(powStr, sizeof(powStr), "--");
				}
				if (s->accuracy > 0) {
					snprintf(accStr, sizeof(accStr), "%u", (unsigned) s->accuracy);
				} else {
					snprintf(accStr, sizeof(accStr), "--");
				}
				snprintf(metaBuf, sizeof(metaBuf), "威%s 命%s", powStr, accStr);
				DrawLabel(&painter, 7, 0xFF4B5C55u, metaBuf, 70, cy + 45, mALIGN_LEFT | mALIGN_VCENTER);

				char ppBuf[20];
				snprintf(ppBuf, sizeof(ppBuf), "PP %u/%u", (unsigned) s->pp, (unsigned) s->maxPp);
				if (s->ppBonus >= 3u) {
					DrawLabel(&painter, 8, 0xFF1F6B58u, ppBuf, 242, cy + 45, mALIGN_RIGHT | mALIGN_VCENTER);
					DrawBox(&painter, 248, cy + 36, 34, 18, 0xFFF6C038u, 0xFFC57B00u, 1);
					DrawLabel(&painter, 7, 0xFF382400u, "MAX", 265, cy + 45, mALIGN_HCENTER | mALIGN_VCENTER);
				} else {
					DrawLabel(&painter, 8, 0xFF343836u, ppBuf, 282, cy + 45, mALIGN_RIGHT | mALIGN_VCENTER);
				}
			}
		}
	}

	/* =====================================================================
	 * Right Pane: 4 Filter Tabs + 10-Row Scrollable Candidate List + Toast
	 * ===================================================================== */
	static const char* const sFilterTabNames[POKE_MOVE_FILTER_COUNT] = {
		"すべて",
		"レベル",
		"TM・教",
		"タマゴ",
	};
	for (unsigned t = 0; t < POKE_MOVE_FILTER_COUNT; ++t) {
		int tx = 308 + (int) t * 101;
		bool sel = (t == activeFilter);
		DrawBox(&painter, tx, 50, 97, 28,
			sel ? 0xFFF6C038u : 0xFF1F6B58u,
			sel ? 0xFFC57B00u : 0xFF62B48Bu, 1);
		DrawLabel(&painter, 8, sel ? 0xFF382400u : 0xFFEAF7EEu, sFilterTabNames[t], tx + 48, 64, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Right Panel Body (x=308..708, y=82..446) */
	DrawBox(&painter, 308, 82, 400, 364, 0xFFF7FBF8u, 0xFF1F6B58u, 2);

	/* Sort / Category / STAB Searchability Toolbar Strip (y=86..106) */
	static const char* const sSortLabels[POKE_MOVE_SORT_COUNT] = {
		"並替: 標準",
		"並替: 威力",
		"並替: タイプ",
		"並替: 分類",
	};
	static const char* const sCatLabels[POKE_MOVE_CAT_COUNT] = {
		"分類: 全て",
		"分類: 物理",
		"分類: 特殊",
		"分類: 変化",
	};
	uint8_t sortIdx = (pkt->sortMode < POKE_MOVE_SORT_COUNT) ? pkt->sortMode : 0u;
	uint8_t catIdx = (pkt->categoryFilter < POKE_MOVE_CAT_COUNT) ? pkt->categoryFilter : 0u;
	bool stabActive = (pkt->stabOnly != 0);

	char subLeft[48];
	if (pkt->candidateTotal > 0) {
		snprintf(subLeft, sizeof(subLeft), "枠%u  %u/%u件",
			(unsigned) pkt->slotCursor + 1u,
			(unsigned) pkt->candidateCursor + 1u,
			(unsigned) pkt->candidateTotal);
	} else {
		snprintf(subLeft, sizeof(subLeft), "枠%u  0件", (unsigned) pkt->slotCursor + 1u);
	}
	DrawLabel(&painter, 7, 0xFF1F6B58u, subLeft, 318, 96, mALIGN_LEFT | mALIGN_VCENTER);

	DrawBox(&painter, 444, 87, 90, 18,
		sortIdx != 0 ? 0xFFF6C038u : 0xFFE6F3EBu,
		sortIdx != 0 ? 0xFFC57B00u : 0xFFA7C7B7u, 1);
	DrawLabel(&painter, 7, sortIdx != 0 ? 0xFF382400u : 0xFF1F6B58u, sSortLabels[sortIdx], 489, 96, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawBox(&painter, 538, 87, 78, 18,
		catIdx != 0 ? 0xFFF6C038u : 0xFFE6F3EBu,
		catIdx != 0 ? 0xFFC57B00u : 0xFFA7C7B7u, 1);
	DrawLabel(&painter, 7, catIdx != 0 ? 0xFF382400u : 0xFF1F6B58u, sCatLabels[catIdx], 577, 96, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawBox(&painter, 620, 87, 80, 18,
		stabActive ? 0xFFF6C038u : 0xFFE6F3EBu,
		stabActive ? 0xFFC57B00u : 0xFFA7C7B7u, 1);
	DrawLabel(&painter, 7, stabActive ? 0xFF382400u : 0xFF1F6B58u, stabActive ? "タイプ一致" : "全タイプ", 660, 96, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Column Labels Strip (y=109..126) */
	DrawBox(&painter, 316, 109, 384, 17, 0xFFE6F3EBu, 0xFFA7C7B7u, 1);
	DrawLabel(&painter, 7, 0xFF60726Bu, "わざ名", 350, 117, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabel(&painter, 7, 0xFF60726Bu, "タイプ", 505, 117, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabel(&painter, 7, 0xFF60726Bu, "分類", 551, 117, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabel(&painter, 7, 0xFF60726Bu, "威力", 596, 117, mALIGN_RIGHT | mALIGN_VCENTER);
	DrawLabel(&painter, 7, 0xFF60726Bu, "命中", 625, 117, mALIGN_RIGHT | mALIGN_VCENTER);
	DrawLabel(&painter, 7, 0xFF60726Bu, "PP", 650, 117, mALIGN_RIGHT | mALIGN_VCENTER);
	DrawLabel(&painter, 7, 0xFF60726Bu, "状態", 670, 117, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Scrollable Candidate Rows (y=129..399, 10 rows x 27px pitch, 24px height) */
	if (pkt->candidateTotal == 0 || pkt->candidateVisibleCount == 0) {
		DrawBox(&painter, 316, 129, 384, 270, 0xFFEFF7F1u, 0xFFC5DDD0u, 1);
		DrawLabel(&painter, 9, 0xFF60726Bu, "この絞り込みに該当する候補技はありません", 508, 250, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabel(&painter, 7, 0xFF7A8E85u, "[L/R] 経路  [X/START] 分類  [SELECT] タイプ一致 を変更できます", 508, 274, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		for (unsigned i = 0; i < pkt->candidateVisibleCount && i < POKE_MOVE_VISIBLE; ++i) {
			const struct PoketopiaMoveCandidateView* c = &pkt->visibleCandidates[i];
			int ry = 129 + (int) i * 27;
			uint16_t absIdx = (uint16_t) (pkt->candidateScroll + i);
			bool focused = (inCandidates && pkt->candidateCursor == absIdx);

			/* Row 0 virtual "Forget Move" entry (c->move == 0) */
			if (c->move == 0) {
				bool blocked = (pkt->moveCount <= 1u);
				DrawBox(&painter, 316, ry, 374, 24,
					focused ? 0xFFFFF4F0u : 0xFFFBF0ECu,
					focused ? 0xFFF06824u : 0xFFD49A8Cu,
					focused ? 2 : 1);
				if (focused) {
					DrawBox(&painter, 316, ry, 4, 24, 0xFFF06824u, 0, 0);
				}
				DrawBox(&painter, 322, ry + 3, 28, 18, blocked ? 0xFF8C7B72u : 0xFFB84A39u, 0xFF5A241Cu, 1);
				DrawLabel(&painter, 7, 0xFFFFFFFFu, "忘却", 336, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
				DrawLabel(&painter, 8, blocked ? 0xFF7A6B64u : 0xFF7A281Cu, "この枠の技をわすれる", 356, ry + 12, mALIGN_LEFT | mALIGN_VCENTER);

				char forgetHint[24];
				if (blocked) {
					snprintf(forgetHint, sizeof(forgetHint), "最後1技は不可");
				} else {
					snprintf(forgetHint, sizeof(forgetHint), "枠%uを空ける", (unsigned) pkt->slotCursor + 1u);
				}
				DrawBox(&painter, 594, ry + 3, 90, 18,
					blocked ? 0xFFEAE2D8u : 0xFFF5DCD5u,
					blocked ? 0xFFB8A896u : 0xFFD49A8Cu, 1);
				DrawLabel(&painter, 7, blocked ? 0xFF6E5840u : 0xFF8C2F20u, forgetHint, 639, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
				continue;
			}

			bool known = (c->knownSlot < 4u);

			uint32_t bg = focused ? 0xFFFFFFFFu : (known ? 0xFFE4F2EAu : 0xFFEFF7F1u);
			uint32_t border = focused ? 0xFFF06824u : (known ? 0xFF8CB9A2u : 0xFFA7C7B7u);
			DrawBox(&painter, 316, ry, 374, 24, bg, border, focused ? 2 : 1);
			if (focused) {
				DrawBox(&painter, 316, ry, 4, 24, 0xFFF06824u, 0, 0);
			}

			/* Learn-source pill */
			DrawMoveSourceBadge(&painter, 322, ry + 3, 24, 18, c->sourceMask, activeFilter);

			/* Japanese Move Name */
			char mvBuf[32];
			const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), c->move, mvBuf, sizeof(mvBuf), "MV");
			DrawLabel(&painter, 8, focused ? 0xFF1A5E4Cu : 0xFF242A27u, mvName, 350, ry + 12, mALIGN_LEFT | mALIGN_VCENTER);

			/* Type + Category Badges */
			DrawTypeBadge(&painter, 478, ry + 3, 54, 18, c->type, NULL, 0);
			DrawMoveCategoryBadge(&painter, 535, ry + 3, 32, 18, c->category);

			/* Power / Accuracy / Base PP (pokeemerald uses power <= 1 for variable/OHKO moves) */
			char numBuf[12];
			if (c->power > 1u) {
				snprintf(numBuf, sizeof(numBuf), "%u", (unsigned) c->power);
			} else {
				snprintf(numBuf, sizeof(numBuf), "--");
			}
			DrawLabel(&painter, 7, 0xFF343836u, numBuf, 596, ry + 12, mALIGN_RIGHT | mALIGN_VCENTER);

			if (c->accuracy > 0) {
				snprintf(numBuf, sizeof(numBuf), "%u", (unsigned) c->accuracy);
			} else {
				snprintf(numBuf, sizeof(numBuf), "--");
			}
			DrawLabel(&painter, 7, 0xFF60726Bu, numBuf, 625, ry + 12, mALIGN_RIGHT | mALIGN_VCENTER);

			snprintf(numBuf, sizeof(numBuf), "%u", (unsigned) c->basePp);
			DrawLabel(&painter, 7, 0xFF60726Bu, numBuf, 650, ry + 12, mALIGN_RIGHT | mALIGN_VCENTER);

			/* Status Pill: Known Slot ("済1".."済4") or Move Priority ("+1", "-6") */
			if (known) {
				char knownBuf[8];
				snprintf(knownBuf, sizeof(knownBuf), "済%u", (unsigned) c->knownSlot + 1u);
				DrawBox(&painter, 654, ry + 3, 32, 18, 0xFF1F6B58u, 0xFF154E40u, 1);
				DrawLabel(&painter, 7, 0xFFFFFFFFu, knownBuf, 670, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
			} else if (c->priority != 0) {
				char prioBuf[8];
				snprintf(prioBuf, sizeof(prioBuf), "%+d", (int) c->priority);
				bool fast = (c->priority > 0);
				DrawBox(&painter, 654, ry + 3, 32, 18,
					fast ? 0xFFE3F5EAu : 0xFFEDE8F5u,
					fast ? 0xFF62B48Bu : 0xFFA79BC7u, 1);
				DrawLabel(&painter, 7, fast ? 0xFF1F6B58u : 0xFF5A4880u, prioBuf, 670, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		/* Scrollbar track & thumb when candidate list exceeds 10 visible rows */
		int trackX = 694;
		int trackY = 129;
		int trackH = 267;
		DrawBox(&painter, trackX, trackY, 6, trackH, 0xFFD9E8DFu, 0xFFA7C7B7u, 1);
		if (pkt->candidateTotal > POKE_MOVE_VISIBLE) {
			int thumbH = (int) (((uint32_t) POKE_MOVE_VISIBLE * (uint32_t) (trackH - 2)) / pkt->candidateTotal);
			if (thumbH < 18) {
				thumbH = 18;
			}
			int maxScroll = (int) (pkt->candidateTotal - POKE_MOVE_VISIBLE);
			int thumbTravel = (trackH - 2) - thumbH;
			int thumbY = trackY + 1 + (maxScroll > 0 ? (int) (((uint32_t) pkt->candidateScroll * (uint32_t) thumbTravel) / (uint32_t) maxScroll) : 0);
			DrawBox(&painter, trackX + 1, thumbY, 4, thumbH, inCandidates ? 0xFFF06824u : 0xFF1F6B58u, 0, 0);
		} else {
			DrawBox(&painter, trackX + 1, trackY + 1, 4, trackH - 2, 0xFF9AC2AEu, 0, 0);
		}
	}

	/* Feedback / Contextual Hint Banner (x=316..700, y=412..438) */
	if (pkt->statusUtf8[0] != 0) {
		bool isWarn = (pkt->statusCode != 0);
		DrawBox(&painter, 316, 412, 384, 26,
			isWarn ? 0xFFFFF4CCu : 0xFFE3F5EAu,
			isWarn ? 0xFFD4901Au : 0xFF2EA372u, 1);
		DrawLabel(&painter, 8, isWarn ? 0xFF5A3B00u : 0xFF16533Du, (const char*) pkt->statusUtf8, 326, 425, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		const char* hint = inCandidates
			? "ヒント: [Y]並替 [X/START]分類 [SEL]タイプ一致 [ZL]能力編集 [A]決定(先頭で忘却)"
			: "ヒント: [A]候補から変更/忘却 [X/START]PP最大 [SEL]全PP [ZL]能力編集";
		DrawBox(&painter, 316, 412, 384, 26, 0xFFEFF7F1u, 0xFFC5DDD0u, 1);
		DrawLabel(&painter, 7, 0xFF60726Bu, hint, 326, 425, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Dedicated Footer Controls Strip (y=454..480) */
	DrawBox(&painter, 0, 454, POKE_EXT_WIDTH, 26, 0xFF1F6B58u, 0, 0);
	DrawBox(&painter, 0, 454, POKE_EXT_WIDTH, 1, 0xFF62B48Bu, 0, 0);
	const char* footer = inCandidates
		? "[上下]移動 [左右]10件 [L/R]経路 [Y]並替 [X]分類 [SEL]一致 [A]決定 [ZL]能力 [ZR]個体 [B]戻る"
		: "[上下]枠 [A/右]変更・忘却 [X/START]PP最大 [SEL]全PP [Y]入替 [L/R]経路 [ZL]能力 [ZR]個体 [B]終了";
	DrawLabel(&painter, 8, 0xFFEAF7EEu, footer, 16, 467, mALIGN_LEFT | mALIGN_VCENTER);
}

/*
 * Estimates pixel width of a short UTF-8 pill label at FreeType size 7pt so
 * battle chips auto-size cleanly without clipping or overlapping.
 */
static int EstimatePillWidth7pt(const char* text) {
	int w = 12;
	if (!text) {
		return w;
	}
	const unsigned char* p = (const unsigned char*) text;
	while (*p) {
		if (*p < 0x80u) {
			w += 5;
			p += 1;
		} else if ((*p & 0xE0u) == 0xC0u) {
			w += 8;
			p += (p[1] ? 2 : 1);
		} else if ((*p & 0xF0u) == 0xE0u) {
			w += 10;
			p += (p[1] && p[2] ? 3 : 1);
		} else {
			w += 10;
			p += 1;
		}
	}
	return w;
}

/*
 * Draws a compact auto-sized pill inside [x..maxX] if space remains; returns
 * true and advances *ioX when drawn, or returns false if insufficient space.
 */
static bool TryDrawFlowPill(struct mPainter* p, int* ioX, int maxX, int y, int h, uint32_t bg, uint32_t border, uint32_t fg, const char* text) {
	int w = EstimatePillWidth7pt(text);
	if (*ioX + w > maxX) {
		return false;
	}
	DrawBox(p, *ioX, y, w, h, bg, border, 1);
	DrawLabel(p, 7, fg, text, *ioX + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	*ioX += w + 4;
	return true;
}

static uint16_t ResolveBattleSpriteSpecies(const struct PoketopiaBattleMonView* mon) {
	/* Conceal Arceus Plate / Silvally Memory sprite palette for non-Tera opponents. */
	if ((mon->flags & POKE_BATTLE_MON_FLAG_OPPONENT) != 0) {
		if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN) {
			return POKE_SPECIES_ARCEUS_NORMAL;
		}
		if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY) {
			return POKE_SPECIES_SILVALLY_NORMAL;
		}
	}
	return mon->species;
}

struct BattleVolatileLabel {
	uint32_t bit;
	const char* label;
};

static const struct BattleVolatileLabel sBattleVolatileLabels[] = {
	{ POKE_BATTLE_VOL_SUBSTITUTE,     "みがわり" },
	{ POKE_BATTLE_VOL_PERISH_SONG,    "ほろび" },
	{ POKE_BATTLE_VOL_TAUNT,          "ちょうはつ" },
	{ POKE_BATTLE_VOL_ENCORE,         "アンコ" },
	{ POKE_BATTLE_VOL_YAWN,           "あくび" },
	{ POKE_BATTLE_VOL_CONFUSED,       "こんらん" },
	{ POKE_BATTLE_VOL_LEECH_SEED,     "やどりぎ" },
	{ POKE_BATTLE_VOL_SALT_CURE,      "しおづけ" },
	{ POKE_BATTLE_VOL_TRAPPED,        "バインド" },
	{ POKE_BATTLE_VOL_DISABLED,       "かなしばり" },
	{ POKE_BATTLE_VOL_TORMENT,        "いちゃもん" },
	{ POKE_BATTLE_VOL_HEAL_BLOCK,     "かいふくふうじ" },
	{ POKE_BATTLE_VOL_THROAT_CHOP,    "じごくづき" },
	{ POKE_BATTLE_VOL_CURSED,         "のろい" },
	{ POKE_BATTLE_VOL_GASTRO_ACID,    "特性無効" },
	{ POKE_BATTLE_VOL_BOOSTER_ENERGY, "ブースト" },
	{ POKE_BATTLE_VOL_UNBURDEN,       "かるわざ" },
	{ POKE_BATTLE_VOL_FLASH_FIRE,     "もらいび" },
	{ POKE_BATTLE_VOL_RUIN_AURA,      "わざわい" },
	{ POKE_BATTLE_VOL_FOCUS_ENERGY,   "きあいだめ" },
	{ POKE_BATTLE_VOL_DESTINY_BOND,   "みちづれ" },
	{ POKE_BATTLE_VOL_AQUA_RING,      "アクアリング" },
	{ POKE_BATTLE_VOL_INGRAIN,        "ねをはる" },
	{ POKE_BATTLE_VOL_MAGNET_RISE,    "でんじふゆう" },
	{ POKE_BATTLE_VOL_CHARGE,         "じゅうでん" },
	{ POKE_BATTLE_VOL_SMACK_DOWN,     "うちおとす" },
	{ POKE_BATTLE_VOL_INFATUATED,     "メロメロ" },
	{ POKE_BATTLE_VOL_EMBARGO,        "さしおさえ" },
	{ POKE_BATTLE_VOL_TELEKINESIS,    "テレキネシス" },
	{ POKE_BATTLE_VOL_IMPRISON,       "ふういん" },
	{ POKE_BATTLE_VOL_GLAIVE_RUSH,    "きょけんとつげき" },
	{ POKE_BATTLE_VOL_SYRUP_BOMB,     "みずあめ" },
};

/*
 * Draws active side buffs (screens, Tailwind, Safeguard, Mist, pledges) and
 * entry hazards inside a compact single-line side bar.
 */
static void DrawBattleSideConditions(struct mPainter* p, const struct PoketopiaBattleSideState* side, int x, int y, int w, int h, bool isOpp) {
	DrawBox(p, x, y, w, h, isOpp ? 0xFFFAF2F0u : 0xFFEFF7F1u, isOpp ? 0xFFD4A29Cu : 0xFF8BB59Eu, 1);

	int curX = x + 6;
	int maxX = x + w - 6;
	int py = y + 4;
	int ph = h - 8;
	unsigned drawn = 0;
	unsigned overflow = 0;
	char buf[32];

	#define ADD_SIDE_PILL(bgCol, bdCol, fgCol, textStr) do { \
		if (TryDrawFlowPill(p, &curX, maxX - 28, py, ph, (bgCol), (bdCol), (fgCol), (textStr))) { \
			drawn++; \
		} else { \
			overflow++; \
		} \
	} while (0)

	if (side->sideStatusMask & (1u << 4)) { /* TAILWIND */
		if (side->tailwindTurns > 0) {
			snprintf(buf, sizeof(buf), "おいかぜ %u", (unsigned) side->tailwindTurns);
		} else {
			snprintf(buf, sizeof(buf), "おいかぜ ∞");
		}
		ADD_SIDE_PILL(0xFF2E86ABu, 0xFF1E5B75u, 0xFFFFFFFFu, buf);
	}
	if (side->sideStatusMask & (1u << 0)) { /* REFLECT */
		if (side->reflectTurns > 0) {
			snprintf(buf, sizeof(buf), "リフレク %u/%u", (unsigned) side->reflectTurns, (unsigned) side->reflectTotal);
		} else {
			snprintf(buf, sizeof(buf), "リフレク ∞");
		}
		ADD_SIDE_PILL(0xFFD48824u, 0xFF9A5F12u, 0xFFFFFFFFu, buf);
	}
	if (side->sideStatusMask & (1u << 1)) { /* LIGHT SCREEN */
		if (side->lightScreenTurns > 0) {
			snprintf(buf, sizeof(buf), "ひかり %u/%u", (unsigned) side->lightScreenTurns, (unsigned) side->lightScreenTotal);
		} else {
			snprintf(buf, sizeof(buf), "ひかり ∞");
		}
		ADD_SIDE_PILL(0xFFC29B18u, 0xFF8A6C0Cu, 0xFFFFFFFFu, buf);
	}
	if (side->sideStatusMask & (1u << 5)) { /* AURORA VEIL */
		if (side->auroraVeilTurns > 0) {
			snprintf(buf, sizeof(buf), "ベール %u/%u", (unsigned) side->auroraVeilTurns, (unsigned) side->auroraVeilTotal);
		} else {
			snprintf(buf, sizeof(buf), "ベール ∞");
		}
		ADD_SIDE_PILL(0xFF3E9EB4u, 0xFF256D7Eu, 0xFFFFFFFFu, buf);
	}
	if (side->sideStatusMask & (1u << 2)) { /* SAFEGUARD */
		snprintf(buf, sizeof(buf), side->safeguardTurns > 0 ? "しんぴ %u" : "しんぴ", (unsigned) side->safeguardTurns);
		ADD_SIDE_PILL(0xFF569E6Au, 0xFF366E45u, 0xFFFFFFFFu, buf);
	}
	if (side->sideStatusMask & (1u << 3)) { /* MIST */
		snprintf(buf, sizeof(buf), side->mistTurns > 0 ? "しろいきり %u" : "しろいきり", (unsigned) side->mistTurns);
		ADD_SIDE_PILL(0xFF6B8A9Eu, 0xFF476273u, 0xFFFFFFFFu, buf);
	}
	if (side->sideStatusMask & (1u << 8)) { /* RAINBOW */
		snprintf(buf, sizeof(buf), side->pledgeTurns > 0 ? "にじ %u" : "にじ", (unsigned) side->pledgeTurns);
		ADD_SIDE_PILL(0xFF3E8E7Eu, 0xFF266256u, 0xFFFFFFFFu, buf);
	}
	if (side->sideStatusMask & (1u << 9)) { /* SEA OF FIRE */
		snprintf(buf, sizeof(buf), side->pledgeTurns > 0 ? "ひのうみ %u" : "ひのうみ", (unsigned) side->pledgeTurns);
		ADD_SIDE_PILL(0xFFC94A2Eu, 0xFF8C2F1Au, 0xFFFFFFFFu, buf);
	}
	if (side->sideStatusMask & (1u << 10)) { /* SWAMP */
		snprintf(buf, sizeof(buf), side->pledgeTurns > 0 ? "しつげん %u" : "しつげん", (unsigned) side->pledgeTurns);
		ADD_SIDE_PILL(0xFF5F6E3Au, 0xFF3F4A24u, 0xFFFFFFFFu, buf);
	}
	if (side->hazardFlags & POKE_BATTLE_HAZARD_STEALTH_ROCK) {
		ADD_SIDE_PILL(0xFF8D724Au, 0xFF5E4A2Eu, 0xFFFFFFFFu, "ステロ");
	}
	if (side->spikesLayers > 0) {
		snprintf(buf, sizeof(buf), "まきびし×%u", (unsigned) side->spikesLayers);
		ADD_SIDE_PILL(0xFF9C6B3Cu, 0xFF6B4724u, 0xFFFFFFFFu, buf);
	}
	if (side->toxicSpikesLayers > 0) {
		snprintf(buf, sizeof(buf), "どくびし×%u", (unsigned) side->toxicSpikesLayers);
		ADD_SIDE_PILL(0xFF8A4496u, 0xFF5E2B68u, 0xFFFFFFFFu, buf);
	}
	if (side->hazardFlags & POKE_BATTLE_HAZARD_STICKY_WEB) {
		ADD_SIDE_PILL(0xFF6B8A2Cu, 0xFF475E1Cu, 0xFFFFFFFFu, "ねばねば");
	}
	if (side->hazardFlags & POKE_BATTLE_HAZARD_STEELSURGE) {
		ADD_SIDE_PILL(0xFF6A7B8Cu, 0xFF475461u, 0xFFFFFFFFu, "はがね");
	}

	#undef ADD_SIDE_PILL

	if (overflow > 0) {
		snprintf(buf, sizeof(buf), "+%u", overflow);
		DrawBox(p, maxX - 24, py, 24, ph, 0xFF1F6B58u, 0xFF154E40u, 1);
		DrawLabel(p, 7, 0xFFFFFFFFu, buf, maxX - 12, py + ph / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (drawn == 0) {
		DrawLabel(p, 7, 0xFF7A8E85u, "サイド効果・設置技なし", x + 10, y + h / 2, mALIGN_LEFT | mALIGN_VCENTER);
	}
}

/*
 * Draws one active battler card (342x91) with 1x front sprite, HP gauge,
 * types/Tera/status, and compact stat-stage + volatile chips.
 */
static void DrawBattleMonCard(struct GBAPoketopiaExt* ext, struct mPainter* p, const struct PoketopiaBattleHudPacket* pkt, uint8_t slot, int x, int y, int w, int h) {
	const struct PoketopiaBattleMonView* mon = &pkt->battlers[slot];
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	bool isOpp = (slot >= 2u);
	bool focused = (pkt->focusSlot == slot);
	bool present = ((mon->flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0 && mon->species != 0);

	if (!present) {
		DrawBox(p, x, y, w, h, isOpp ? 0xFFECDEDBu : 0xFFD9EAE0u, focused ? 0xFFF06824u : (isOpp ? 0xFFCBA6A0u : 0xFFA4C2B0u), focused ? 2 : 1);
		const char* emptyMsg = (pkt->isDoubles == 0 && (slot == 1u || slot == 3u))
			? "シングルバトル（2体目スロットなし）"
			: "空きスロット";
		DrawLabel(p, 8, 0xFF6B7F73u, emptyMsg, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		return;
	}

	uint32_t bg = focused ? 0xFFFFFFFFu : (isOpp ? 0xFFFAF2F0u : 0xFFEFF7F1u);
	uint32_t border = focused ? 0xFFF06824u : (isOpp ? 0xFFD4A29Cu : 0xFF8BB59Eu);
	DrawBox(p, x, y, w, h, bg, border, focused ? 2 : 1);
	if (focused) {
		DrawBox(p, x, y, 4, h, 0xFFF06824u, 0, 0);
	}

	/* Left 64x64 1x front sprite box */
	DrawBox(p, x + 8, y + 13, 64, 64, 0xFFFFFFFFu, isOpp ? 0xFFE2C3BEu : 0xFFC5DDD0u, 1);
	struct mImage* frontImg = LoadCachedSprite(ext, POKE_SPRITE_FRONT, ResolveBattleSpriteSpecies(mon));
	if (frontImg) {
		mImageComposite(ext->canvas, frontImg, x + 8, y + 13);
	}
	if ((mon->flags & POKE_BATTLE_MON_FLAG_ACTING) != 0) {
		DrawBox(p, x + 8, y + 4, 40, 14, 0xFFF6C038u, 0xFFC57B00u, 1);
		DrawLabel(p, 7, 0xFF382400u, "行動中", x + 28, y + 11, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Line 1: Species Name (+ Shiny) + Status1 Pill + Level */
	char spBuf[32];
	const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), mon->species, spBuf, sizeof(spBuf), "MON");
	char titleBuf[40];
	snprintf(titleBuf, sizeof(titleBuf), "%s%s", spName, (mon->flags & POKE_BATTLE_MON_FLAG_SHINY) ? " ★" : "");
	DrawLabel(p, 9, 0xFF242A27u, titleBuf, x + 78, y + 14, mALIGN_LEFT | mALIGN_VCENTER);

	static const char* const sStatus1Names[8] = { "", "ねむり", "どく", "もうどく", "やけど", "まひ", "こおり", "しもやけ" };
	static const uint32_t sStatus1Colors[8] = { 0, 0xFF6B7280u, 0xFF9E44A1u, 0xFF6B2A78u, 0xFFD9532Fu, 0xFFC89B14u, 0xFF3FA6C4u, 0xFF3B76B8u };
	if (mon->status1Code > 0 && mon->status1Code < 8u) {
		DrawBox(p, x + 236, y + 6, 48, 16, sStatus1Colors[mon->status1Code], 0xFF1F2937u, 1);
		DrawLabel(p, 7, 0xFFFFFFFFu, sStatus1Names[mon->status1Code], x + 260, y + 14, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if ((mon->flags & POKE_BATTLE_MON_FLAG_ALIVE) == 0) {
		DrawBox(p, x + 236, y + 6, 48, 16, 0xFF6B7280u, 0xFF374151u, 1);
		DrawLabel(p, 7, 0xFFFFFFFFu, "ひんし", x + 260, y + 14, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	char lvBuf[16];
	snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) mon->level);
	DrawLabel(p, 8, 0xFF4B5C55u, lvBuf, x + w - 8, y + 14, mALIGN_RIGHT | mALIGN_VCENTER);

	/* Line 2: HP Bar + Exact HP (Player) or Approximate Percentage Only (Opponent) */
	int barX = x + 78;
	int barY = y + 28;
	int barW = 140;
	int barH = 10;
	DrawBox(p, barX, barY, barW, barH, 0xFFD5E3DBu, 0xFF9AB5A6u, 1);
	uint8_t pct = (mon->hpPercent <= 100u) ? mon->hpPercent : 100u;
	if (pct > 0) {
		int fillW = (int) (((uint32_t) (barW - 2) * (uint32_t) pct) / 100u);
		if (fillW < 2) {
			fillW = 2;
		}
		uint32_t hpCol = (pct > 50u) ? 0xFF2EA372u : ((pct > 20u) ? 0xFFE6A817u : 0xFFD64545u);
		DrawBox(p, barX + 1, barY + 1, fillW, barH - 2, hpCol, 0, 0);
	}

	char hpBuf[32];
	if (!isOpp) {
		snprintf(hpBuf, sizeof(hpBuf), "%u/%u (%u%%)", (unsigned) mon->hp, (unsigned) mon->maxHp, (unsigned) pct);
	} else {
		snprintf(hpBuf, sizeof(hpBuf), "%u%%", (unsigned) pct);
	}
	DrawLabel(p, 8, 0xFF242A27u, hpBuf, x + w - 8, y + 33, mALIGN_RIGHT | mALIGN_VCENTER);

	/* Line 3: Type Badges (respecting disclosure policy) + Active Gimmick / Player Tera */
	int ty = y + 44;
	if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN) {
		DrawTypeBadge(p, x + 78, ty, 108, 17, 10, "？ タイプ非公開", 0xFF6E7A74u);
	} else if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY) {
		DrawTypeBadge(p, x + 78, ty, 96, 17, 1, "ノーマル(基本)", 0xFF8C8C78u);
	} else {
		DrawTypeBadge(p, x + 78, ty, 54, 17, mon->type1, NULL, 0);
		int nextTx = x + 135;
		if (mon->type2 != 0 && mon->type2 != mon->type1) {
			DrawTypeBadge(p, nextTx, ty, 54, 17, mon->type2, NULL, 0);
			nextTx += 57;
		}
		if (mon->type3 != 0 && mon->type3 != 10u && mon->type3 != mon->type1 && mon->type3 != mon->type2) {
			DrawTypeBadge(p, nextTx, ty, 48, 17, mon->type3, NULL, 0);
		}
	}

	if (mon->activeGimmick == 5u) { /* GIMMICK_TERA */
		DrawBox(p, x + w - 74, ty, 66, 17, 0xFFF6C038u, 0xFFC57B00u, 1);
		DrawLabel(p, 7, 0xFF382400u, "★テラス発動", x + w - 41, ty + 8, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (mon->activeGimmick == 1u) { /* GIMMICK_MEGA */
		DrawBox(p, x + w - 62, ty, 54, 17, 0xFF6B5CE7u, 0xFF473AA8u, 1);
		DrawLabel(p, 7, 0xFFFFFFFFu, "メガ進化", x + w - 35, ty + 8, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (mon->activeGimmick == 4u) { /* GIMMICK_DYNAMAX */
		DrawBox(p, x + w - 62, ty, 54, 17, 0xFFC83C68u, 0xFF8C2445u, 1);
		DrawLabel(p, 7, 0xFFFFFFFFu, "ダイマ中", x + w - 35, ty + 8, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (!isOpp && mon->teraType > 0 && mon->teraType < 21u) {
		DrawLabel(p, 7, 0xFF60726Bu, "T:", x + w - 76, ty + 8, mALIGN_LEFT | mALIGN_VCENTER);
		DrawTypeBadge(p, x + w - 62, ty, 54, 17, mon->teraType, NULL, 0);
	}

	/* Line 4: Compact Non-Zero Stat Stage Chips + Volatile Summary Pills */
	static const char* const sStatShort[7] = { "攻", "防", "特攻", "特防", "素", "命", "回" };
	int cx = x + 78;
	int maxCx = x + w - 8;
	int cy = y + 66;
	unsigned shown = 0;
	unsigned hidden = 0;
	char chipBuf[28];

	for (unsigned st = 0; st < 7u; ++st) {
		int8_t v = mon->statStages[st];
		if (v == 0) {
			continue;
		}
		snprintf(chipBuf, sizeof(chipBuf), "%s%+d", sStatShort[st], (int) v);
		uint32_t cBg = (v > 0) ? 0xFFE0F4E8u : 0xFFFBE5E3u;
		uint32_t cBd = (v > 0) ? 0xFF2E8B66u : 0xFFC94A42u;
		uint32_t cFg = (v > 0) ? 0xFF15573Eu : 0xFF9C2B24u;
		if (TryDrawFlowPill(p, &cx, maxCx - 26, cy, 18, cBg, cBd, cFg, chipBuf)) {
			shown++;
		} else {
			hidden++;
		}
	}

	for (size_t vi = 0; vi < sizeof(sBattleVolatileLabels) / sizeof(sBattleVolatileLabels[0]); ++vi) {
		uint32_t bit = sBattleVolatileLabels[vi].bit;
		if ((mon->volatileFlags & bit) == 0) {
			continue;
		}
		if (bit == POKE_BATTLE_VOL_PERISH_SONG && mon->perishTurns > 0) {
			snprintf(chipBuf, sizeof(chipBuf), "ほろび%u", (unsigned) mon->perishTurns);
		} else if (bit == POKE_BATTLE_VOL_TAUNT && mon->tauntTurns > 0) {
			snprintf(chipBuf, sizeof(chipBuf), "ちょうはつ%u", (unsigned) mon->tauntTurns);
		} else if (bit == POKE_BATTLE_VOL_ENCORE && mon->encoreTurns > 0) {
			snprintf(chipBuf, sizeof(chipBuf), "アンコ%u", (unsigned) mon->encoreTurns);
		} else {
			snprintf(chipBuf, sizeof(chipBuf), "%s", sBattleVolatileLabels[vi].label);
		}
		if (TryDrawFlowPill(p, &cx, maxCx - 26, cy, 18, 0xFFEDE8F5u, 0xFF8C7AB5u, 0xFF473670u, chipBuf)) {
			shown++;
		} else {
			hidden++;
		}
	}

	if (hidden > 0) {
		snprintf(chipBuf, sizeof(chipBuf), "+%u", hidden);
		DrawBox(p, maxCx - 24, cy, 24, 18, 0xFF1F6B58u, 0xFF154E40u, 1);
		DrawLabel(p, 7, 0xFFFFFFFFu, chipBuf, maxCx - 12, cy + 9, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (shown == 0) {
		DrawLabel(p, 7, 0xFF7A8E85u, "ランク変化・状態変化なし", x + 78, cy + 9, mALIGN_LEFT | mALIGN_VCENTER);
	}
}

/*
 * Draws one compact public type-effectiveness pill (x4, x2, x1, 1/2, 1/4, 0, ?).
 */
static void DrawBattleEffChip(struct mPainter* p, int x, int y, int w, int h, uint8_t effCode, bool foeHidden) {
	uint32_t bg = 0xFFE4EFE9u;
	uint32_t bd = 0xFF9AB5A6u;
	uint32_t fg = 0xFF4B5C55u;
	const char* label = "×1";

	switch (effCode) {
	case POKE_EFF_QUAD:
		bg = 0xFFC8321Eu; bd = 0xFF8C1F10u; fg = 0xFFFFFFFFu; label = "×4";
		break;
	case POKE_EFF_SUPER:
		bg = 0xFFE06B1Fu; bd = 0xFFA3490Fu; fg = 0xFFFFFFFFu; label = "×2";
		break;
	case POKE_EFF_NEUTRAL:
		bg = 0xFFE4EFE9u; bd = 0xFF9AB5A6u; fg = 0xFF4B5C55u; label = "×1";
		break;
	case POKE_EFF_HALF:
		bg = 0xFF5B738Au; bd = 0xFF3E5061u; fg = 0xFFFFFFFFu; label = "半減";
		break;
	case POKE_EFF_QUARTER:
		bg = 0xFF3F5266u; bd = 0xFF273442u; fg = 0xFFFFFFFFu; label = "1/4";
		break;
	case POKE_EFF_IMMUNE:
		bg = 0xFF374151u; bd = 0xFF1F2937u; fg = 0xFFFFFFFFu; label = "無効";
		break;
	case POKE_EFF_NONE:
	default:
		if (!foeHidden) {
			return;
		}
		bg = 0xFF6E7A74u; bd = 0xFF47524Cu; fg = 0xFFFFFFFFu; label = "？";
		break;
	}

	DrawBox(p, x, y, w, h, bg, bd, 1);
	DrawLabel(p, 7, fg, label, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws compact 1-kanji category badge ("物" / "特" / "変") for HPT5 move cards.
 */
static void DrawBattleCatMiniBadge(struct mPainter* p, int x, int y, int w, int h, uint8_t cat) {
	uint32_t bg = 0xFF6B7280u;
	const char* label = "変";
	if (cat == 1u) {
		bg = 0xFFD9532Fu;
		label = "物";
	} else if (cat == 2u) {
		bg = 0xFF3B76B8u;
		label = "特";
	}
	DrawBox(p, x, y, w, h, bg, 0xFF1F2937u, 1);
	DrawLabel(p, 7, 0xFFFFFFFFu, label, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}


/*
 * Draws non-modal Champions-style opponent HP percentage badges directly next
 * to settled Doubles GBA healthboxes on top of the 3x upscaled battle frame.
 */
static void DrawBattleLiveBadges(struct GBAPoketopiaExt* ext, mColor* out720x480, size_t outStride, int yOffset) {
	if (!ext->liveHudActive || !ext->battleLivePacket.active || !ext->battleLivePacket.isDoubles) {
		return;
	}
#ifdef USE_FREETYPE
	EnsureFontLoaded(ext);
#endif
	struct mImage frameImg = {
		.data = out720x480,
		.palette = NULL,
		.width = POKE_EXT_WIDTH,
		.height = POKE_EXT_HEIGHT,
		.stride = (unsigned) outStride,
		.depth = BYTES_PER_PIXEL,
		.palSize = 0,
		.format = mCOLOR_NATIVE,
	};
	struct mPainter painter;
	mPainterInit(&painter, &frameImg);
	painter.blend = true;
	painter.font = ext->font;

	for (unsigned k = 0; k < 2u; ++k) {
		const struct PoketopiaBattleLiveBadge* b = &ext->battleLivePacket.oppBadges[k];
		if (!b->visible) {
			continue;
		}
		int bw = 46;
		int bh = 20;
		int bx = ((int) b->gbaX + 61) * 3;
		int by = ((int) b->gbaY + 1) * 3 + yOffset;
		if (bx < 4) {
			bx = 4;
		} else if (bx > (int) POKE_EXT_WIDTH - bw - 4) {
			bx = (int) POKE_EXT_WIDTH - bw - 4;
		}
		if (by < 4) {
			by = 4;
		} else if (by > (int) POKE_EXT_HEIGHT - bh - 4) {
			by = (int) POKE_EXT_HEIGHT - bh - 4;
		}

		uint8_t pct = (b->hpPercent <= 100u) ? b->hpPercent : 100u;
		uint32_t accentCol = (pct > 50u) ? 0xFF2EA372u : ((pct > 20u) ? 0xFFE6A817u : 0xFFD64545u);
		uint32_t textCol = (pct <= 20u) ? 0xFFB83B34u : 0xFF343836u;

		/* Authentic Emerald healthbox cream surface with dark pine frame + HP color edge */
		DrawBox(&painter, bx, by, bw, bh, 0xFFF8F8D8u, 0xFF506860u, 2);
		DrawBox(&painter, bx + 2, by + 2, 4, bh - 4, accentCol, 0, 0);

		char pctBuf[8];
		snprintf(pctBuf, sizeof(pctBuf), "%u%%", (unsigned) pct);
		DrawLabel(&painter, 8, textCol, pctBuf, bx + 6 + (bw - 8) / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	}
}

/*
 * Renders the 720x480 In-Battle Field State HD HUD (HPT5 v1) using the unified
 * Pokemon Emerald UI palette with strict opponent secret redaction.
 */
static void RenderBattleHudOverlay(struct GBAPoketopiaExt* ext) {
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

	const struct PoketopiaBattleHudPacket* pkt = &ext->battleHudPacket;
	uint8_t pTotal = (pkt->sides[0].hazardFlags >> 4) & 0x0Fu;
	uint8_t oTotal = (pkt->sides[1].hazardFlags >> 4) & 0x0Fu;

	/* Emerald Backdrop with subtle horizontal scan bands */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF3A8B70u, 0, 0);
	for (int sy = 42; sy < 454; sy += 16) {
		DrawBox(&painter, 0, sy, POKE_EXT_WIDTH, 8, 0xFF348168u, 0, 0);
	}

	/* Top Header Bar (720x42): Emerald Pine with mint trim */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, 42, 0xFF1F6B58u, 0xFF154E40u, 1);
	DrawBox(&painter, 0, 0, 6, 42, 0xFF73D89Au, 0, 0);
	DrawBox(&painter, 0, 41, POKE_EXT_WIDTH, 2, 0xFF62B48Bu, 0, 0);
	DrawLabel(&painter, 12, 0xFFFFFFFFu, "バトル状況", 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

	char fmtBuf[48];
	snprintf(fmtBuf, sizeof(fmtBuf), "%s  第%uターン",
		pkt->isDoubles ? "ダブルバトル" : "シングルバトル",
		(unsigned) (pkt->turnNumber > 0 ? pkt->turnNumber : 1u));
	DrawBox(&painter, 114, 8, 178, 26, 0xFF175546u, 0xFF62B48Bu, 1);
	DrawLabel(&painter, 8, 0xFFEAF7EEu, fmtBuf, 203, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	char remBuf[64];
	snprintf(remBuf, sizeof(remBuf), "自分 残%u/%u体  vs  相手 残%u/%u体",
		(unsigned) pkt->sides[0].alivePartyCount, (unsigned) pTotal,
		(unsigned) pkt->sides[1].alivePartyCount, (unsigned) oTotal);
	DrawBox(&painter, 302, 8, 248, 26, 0xFF175546u, 0xFF62B48Bu, 1);
	DrawLabel(&painter, 8, 0xFFEAF7EEu, remBuf, 426, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawBox(&painter, 560, 8, 148, 26, 0xFF175546u, 0xFF62B48Bu, 1);
	DrawLabel(&painter, 8, 0xFFF6E3A4u, "公開情報のみ表示", 634, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* =====================================================================
	 * Global Field Strip (y=48..80): Weather, Terrain, Rooms, Global Effects
	 * ===================================================================== */
	DrawBox(&painter, 12, 48, 696, 32, 0xFFF7FBF8u, 0xFF1F6B58u, 1);
	DrawBox(&painter, 12, 48, 48, 32, 0xFF217A63u, 0xFF155343u, 1);
	DrawLabel(&painter, 8, 0xFFFFFFFFu, "場全体", 36, 64, mALIGN_HCENTER | mALIGN_VCENTER);

	int fx = 66;
	int maxFx = 702;
	int fy = 54;
	int fh = 20;
	char fBuf[40];

	/* Weather Pill */
	static const char* const sWeatherNames[11] = {
		"天候なし", "あめ", "おおあめ", "豪雨", "にほんばれ", "おおひでり",
		"すなあらし", "あられ", "ゆき", "きり", "らんきりゅう"
	};
	static const uint32_t sWeatherBgs[11] = {
		0xFFE6EFEAu, 0xFF3A82E0u, 0xFF225CB0u, 0xFF225CB0u, 0xFFE06024u, 0xFFC43B14u,
		0xFFB8923Au, 0xFF4EB8C8u, 0xFF5DAFD4u, 0xFF7B8C9Eu, 0xFF3A9478u
	};
	uint8_t wId = (pkt->weather < 11u) ? pkt->weather : 0u;
	if (wId == 0) {
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFFE8F1ECu, 0xFFA7C7B7u, 0xFF60726Bu, "天候: なし");
	} else {
		if ((pkt->fieldFlags & POKE_BATTLE_FIELD_WEATHER_PERM) != 0 || pkt->weatherTurns == 0) {
			snprintf(fBuf, sizeof(fBuf), "%s ∞", sWeatherNames[wId]);
		} else {
			snprintf(fBuf, sizeof(fBuf), "%s %u/%u", sWeatherNames[wId], (unsigned) pkt->weatherTurns, (unsigned) pkt->weatherTotal);
		}
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, sWeatherBgs[wId], 0xFF1F2937u, 0xFFFFFFFFu, fBuf);
	}

	/* Terrain Pill */
	static const char* const sTerrainNames[5] = { "フィールドなし", "グラス", "ミスト", "エレキ", "サイコ" };
	static const uint32_t sTerrainBgs[5] = { 0xFFE6EFEAu, 0xFF4CA844u, 0xFFD86EA8u, 0xFFD4A818u, 0xFFE04878u };
	uint8_t tId = (pkt->terrain < 5u) ? pkt->terrain : 0u;
	if (tId == 0) {
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFFE8F1ECu, 0xFFA7C7B7u, 0xFF60726Bu, "フィールド: なし");
	} else {
		if ((pkt->fieldFlags & POKE_BATTLE_FIELD_TERRAIN_PERM) != 0 || pkt->terrainTurns == 0) {
			snprintf(fBuf, sizeof(fBuf), "%s ∞", sTerrainNames[tId]);
		} else {
			snprintf(fBuf, sizeof(fBuf), "%s %u/%u", sTerrainNames[tId], (unsigned) pkt->terrainTurns, (unsigned) pkt->terrainTotal);
		}
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, sTerrainBgs[tId], 0xFF1F2937u, 0xFFFFFFFFu, fBuf);
	}

	/* Global Rooms, Gravity, Sports, Fairy Lock, Neutralizing Gas, Ion Deluge */
	unsigned extraGlobal = 0;
	if (pkt->trickRoomTurns > 0 || (pkt->fieldFlags & POKE_BATTLE_FIELD_TRICK_ROOM_PERM)) {
		snprintf(fBuf, sizeof(fBuf), pkt->trickRoomTurns > 0 ? "トリックルーム %u" : "トリックルーム ∞", (unsigned) pkt->trickRoomTurns);
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFF6A4CA8u, 0xFF452E75u, 0xFFFFFFFFu, fBuf);
		extraGlobal++;
	}
	if (pkt->gravityTurns > 0 || (pkt->fieldFlags & POKE_BATTLE_FIELD_GRAVITY_PERM)) {
		snprintf(fBuf, sizeof(fBuf), pkt->gravityTurns > 0 ? "じゅうりょく %u" : "じゅうりょく ∞", (unsigned) pkt->gravityTurns);
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFF4F5F9Au, 0xFF333F6Bu, 0xFFFFFFFFu, fBuf);
		extraGlobal++;
	}
	if (pkt->magicRoomTurns > 0 || (pkt->fieldFlags & POKE_BATTLE_FIELD_MAGIC_ROOM_PERM)) {
		snprintf(fBuf, sizeof(fBuf), pkt->magicRoomTurns > 0 ? "マジックルーム %u" : "マジックルーム ∞", (unsigned) pkt->magicRoomTurns);
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFF964B8Au, 0xFF632D5Au, 0xFFFFFFFFu, fBuf);
		extraGlobal++;
	}
	if (pkt->wonderRoomTurns > 0 || (pkt->fieldFlags & POKE_BATTLE_FIELD_WONDER_ROOM_PERM)) {
		snprintf(fBuf, sizeof(fBuf), pkt->wonderRoomTurns > 0 ? "ワンダールーム %u" : "ワンダールーム ∞", (unsigned) pkt->wonderRoomTurns);
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFF2E7D8Bu, 0xFF1D525Cu, 0xFFFFFFFFu, fBuf);
		extraGlobal++;
	}
	if (pkt->fairyLockTurns > 0) {
		snprintf(fBuf, sizeof(fBuf), "フェアリーロック %u", (unsigned) pkt->fairyLockTurns);
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFFC2588Cu, 0xFF85375Du, 0xFFFFFFFFu, fBuf);
		extraGlobal++;
	}
	if (pkt->fieldFlags & POKE_BATTLE_FIELD_NEUTRALIZING_GAS) {
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFF586368u, 0xFF363E42u, 0xFFFFFFFFu, "かがくへんかガス");
		extraGlobal++;
	}
	if (pkt->fieldFlags & POKE_BATTLE_FIELD_ION_DELUGE) {
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFFC28B1Au, 0xFF855E0Eu, 0xFFFFFFFFu, "プラズマシャワー");
		extraGlobal++;
	}
	if (pkt->mudSportTurns > 0) {
		snprintf(fBuf, sizeof(fBuf), "どろあそび %u", (unsigned) pkt->mudSportTurns);
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFF9A7844u, 0xFF69502Bu, 0xFFFFFFFFu, fBuf);
		extraGlobal++;
	}
	if (pkt->waterSportTurns > 0) {
		snprintf(fBuf, sizeof(fBuf), "みずあそび %u", (unsigned) pkt->waterSportTurns);
		TryDrawFlowPill(&painter, &fx, maxFx, fy, fh, 0xFF3A82C8u, 0xFF24578Au, 0xFFFFFFFFu, fBuf);
		extraGlobal++;
	}
	if (extraGlobal == 0) {
		DrawLabel(&painter, 7, 0xFF7A8E85u, "ルーム・その他全体効果: なし", fx + 4, 64, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* =====================================================================
	 * Two-Column Side Panels & Active Battler Cards (y=86..328)
	 * ===================================================================== */
	char pSideHdr[48], oSideHdr[48];
	snprintf(pSideHdr, sizeof(pSideHdr), "残 %u / %u体", (unsigned) pkt->sides[0].alivePartyCount, (unsigned) pTotal);
	snprintf(oSideHdr, sizeof(oSideHdr), "残 %u / %u体", (unsigned) pkt->sides[1].alivePartyCount, (unsigned) oTotal);

	DrawBox(&painter, 12, 86, 342, 20, 0xFF217A63u, 0xFF155343u, 1);
	DrawLabel(&painter, 8, 0xFFFFFFFFu, "自分サイド", 20, 96, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabel(&painter, 8, 0xFFD9F5E5u, pSideHdr, 346, 96, mALIGN_RIGHT | mALIGN_VCENTER);

	DrawBox(&painter, 366, 86, 342, 20, 0xFFB8564Eu, 0xFF8C3B34u, 1);
	DrawLabel(&painter, 8, 0xFFFFFFFFu, "相手サイド", 374, 96, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabel(&painter, 8, 0xFFFFE5E2u, oSideHdr, 700, 96, mALIGN_RIGHT | mALIGN_VCENTER);

	DrawBattleSideConditions(&painter, &pkt->sides[0], 12, 108, 342, 26, false);
	DrawBattleSideConditions(&painter, &pkt->sides[1], 366, 108, 342, 26, true);

	DrawBattleMonCard(ext, &painter, pkt, 0, 12, 140, 342, 91);
	DrawBattleMonCard(ext, &painter, pkt, 1, 12, 237, 342, 91);
	DrawBattleMonCard(ext, &painter, pkt, 2, 366, 140, 342, 91);
	DrawBattleMonCard(ext, &painter, pkt, 3, 366, 237, 342, 91);

	/* =====================================================================
	 * Bottom Focused-Battler Detail Band (y=334..448)
	 * ===================================================================== */
	uint8_t fSlot = (pkt->focusSlot < 4u) ? pkt->focusSlot : 0u;
	const struct PoketopiaBattleMonView* fMon = &pkt->battlers[fSlot];
	bool fIsOpp = (fSlot >= 2u);
	uint32_t hdrBg = fIsOpp ? 0xFFB8564Eu : 0xFF217A63u;
	uint32_t hdrBd = fIsOpp ? 0xFF8C3B34u : 0xFF155343u;

	DrawBox(&painter, 12, 334, 696, 114, 0xFFF7FBF8u, hdrBg, 2);
	DrawBox(&painter, 12, 334, 696, 22, hdrBg, hdrBd, 1);

	if ((fMon->flags & POKE_BATTLE_MON_FLAG_PRESENT) == 0 || fMon->species == 0) {
		DrawLabel(&painter, 8, 0xFFFFFFFFu, "選択中: なし", 20, 345, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		char fSpBuf[32], fHdrBuf[128];
		const char* fSpName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), fMon->species, fSpBuf, sizeof(fSpBuf), "MON");

		if (!fIsOpp) {
			char fAbBuf[32], fItBuf[32];
			const char* abName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), fMon->ability, fAbBuf, sizeof(fAbBuf), "AB");
			const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), fMon->heldItem, fItBuf, sizeof(fItBuf), "なし");
			snprintf(fHdrBuf, sizeof(fHdrBuf), "選択中（自分）: %s  Lv.%u   特性: %s   持ち物: %s",
				fSpName, (unsigned) fMon->level, abName, itName);
			DrawLabel(&painter, 8, 0xFFFFFFFFu, fHdrBuf, 20, 345, mALIGN_LEFT | mALIGN_VCENTER);
			const char* effLegend = pkt->isDoubles
				? "相性: [相手上 / 相手下]（公開タイプ）"
				: "相性: 公開タイプ基準";
			DrawLabel(&painter, 7, 0xFFD9F5E5u, effLegend, 700, 345, mALIGN_RIGHT | mALIGN_VCENTER);
		} else {
			snprintf(fHdrBuf, sizeof(fHdrBuf), "選択中（相手）: %s  Lv.%u", fSpName, (unsigned) fMon->level);
			DrawLabel(&painter, 8, 0xFFFFFFFFu, fHdrBuf, 20, 345, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabel(&painter, 7, 0xFFFFE5E2u, "※ HP実数値・未確認の特性/技・持ち物・未発動テラスは非公開", 700, 345, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Left Sub-Pane (x=20..364, y=362..442) */
		if (!fIsOpp && fSlot < 2u) {
			bool opp0Present = ((pkt->battlers[2].flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0 && pkt->battlers[2].species != 0);
			bool opp1Present = (pkt->isDoubles != 0 && (pkt->battlers[3].flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0 && pkt->battlers[3].species != 0);
			bool opp0Hidden = (opp0Present && pkt->battlers[2].typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);
			bool opp1Hidden = (opp1Present && pkt->battlers[3].typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);

			for (unsigned m = 0; m < 4u; ++m) {
				int mx = 20 + (int) (m & 1u) * 174;
				int my = 362 + (int) (m >> 1u) * 40;
				uint16_t mv = fMon->moves[m];
				DrawBox(&painter, mx, my, 168, 36, 0xFFEFF7F1u, 0xFFA7C7B7u, 1);
				if (mv == 0) {
					DrawLabel(&painter, 8, 0xFF7A8E85u, "---", mx + 84, my + 18, mALIGN_HCENTER | mALIGN_VCENTER);
				} else {
					char mvBuf[32], powBuf[12], ppBuf[16];
					const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), mv, mvBuf, sizeof(mvBuf), "MV");
					uint8_t mvType = pkt->playerMoveTypes[fSlot][m];
					uint16_t mvPow = pkt->playerMovePower[fSlot][m];
					uint8_t mvCat = pkt->playerMoveCategory[fSlot][m];
					uint8_t effPacked = pkt->playerMoveEffVsOpp[fSlot][m];
					uint8_t eff0 = effPacked & 0x0Fu;
					uint8_t eff1 = (effPacked >> 4) & 0x0Fu;
					uint8_t curPp = fMon->movePp[m];
					uint8_t maxPp = pkt->playerMoveMaxPp[fSlot][m];

					/* Row 1: Move Name + Colored Type Badge */
					DrawLabel(&painter, 8, 0xFF242A27u, mvName, mx + 5, my + 10, mALIGN_LEFT | mALIGN_VCENTER);
					DrawTypeBadge(&painter, mx + 112, my + 3, 52, 15, mvType, NULL, 0);

					/* Row 2: Category Micro-Badge + Power + PP + Public Effectiveness vs Opp(s) */
					DrawBattleCatMiniBadge(&painter, mx + 5, my + 20, 16, 13, mvCat);
					if (mvPow > 1u) {
						snprintf(powBuf, sizeof(powBuf), "%u", (unsigned) mvPow);
					} else {
						snprintf(powBuf, sizeof(powBuf), "--");
					}
					DrawLabel(&painter, 7, 0xFF4B5C55u, powBuf, mx + 24, my + 26, mALIGN_LEFT | mALIGN_VCENTER);

					if (maxPp > 0) {
						snprintf(ppBuf, sizeof(ppBuf), "%u/%u", (unsigned) curPp, (unsigned) maxPp);
					} else {
						snprintf(ppBuf, sizeof(ppBuf), "%u", (unsigned) curPp);
					}
					uint32_t ppCol = (curPp == 0) ? 0xFFC83C34u : ((maxPp > 0 && curPp * 4u <= maxPp) ? 0xFFB8740Cu : 0xFF4B5C55u);
					DrawLabel(&painter, 7, ppCol, ppBuf, mx + 52, my + 26, mALIGN_LEFT | mALIGN_VCENTER);

					if (mvCat != 3u) { /* Damaging move: show public type matchups */
						if (pkt->isDoubles) {
							if (opp0Present) {
								DrawBattleEffChip(&painter, mx + 104, my + 19, 28, 14, eff0, opp0Hidden);
							}
							if (opp1Present) {
								DrawBattleEffChip(&painter, mx + 135, my + 19, 29, 14, eff1, opp1Hidden);
							}
						} else if (opp0Present) {
							DrawBattleEffChip(&painter, mx + 130, my + 19, 34, 14, eff0, opp0Hidden);
						}
					}
				}
			}
		} else {
			uint8_t oppIdx = (fSlot >= 2u && fSlot < 4u) ? (uint8_t) (fSlot - 2u) : 0u;
			uint16_t knownAb = pkt->oppKnownAbility[oppIdx];
			DrawBox(&painter, 20, 362, 344, 78, 0xFFFAF2F0u, 0xFFD4A29Cu, 1);

			/* Top Line: Revealed Ability + HP% */
			if (knownAb != 0) {
				char abBuf[32], abLine[64];
				const char* abName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), knownAb, abBuf, sizeof(abBuf), "AB");
				snprintf(abLine, sizeof(abLine), "既出特性: %s", abName);
				DrawLabel(&painter, 8, 0xFF1F6B58u, abLine, 28, 374, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				DrawLabel(&painter, 8, 0xFF8A7370u, "既出特性: 未確認", 28, 374, mALIGN_LEFT | mALIGN_VCENTER);
			}
			char oppHpBuf[24];
			snprintf(oppHpBuf, sizeof(oppHpBuf), "HP: %u%%", (unsigned) fMon->hpPercent);
			DrawLabel(&painter, 8, 0xFF343836u, oppHpBuf, 356, 374, mALIGN_RIGHT | mALIGN_VCENTER);
			DrawBox(&painter, 28, 385, 328, 1, 0xFFE4C6C1u, 0, 0);

			/* Observed Moves 2x2 Grid (strictly player-observed moves only) */
			DrawLabel(&painter, 7, 0xFF8C3B34u, "既出技（バトル中に確認済み）", 28, 394, mALIGN_LEFT | mALIGN_VCENTER);
			for (unsigned m = 0; m < 4u; ++m) {
				int ox = 28 + (int) (m & 1u) * 166;
				int oy = 402 + (int) (m >> 1u) * 18;
				uint16_t omv = pkt->oppKnownMoves[oppIdx][m];
				if (omv != 0) {
					char omvBuf[32];
					const char* omvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), omv, omvBuf, sizeof(omvBuf), "MV");
					DrawBox(&painter, ox, oy, 162, 16, 0xFFFFFFFFu, 0xFFD4A29Cu, 1);
					DrawLabel(&painter, 7, 0xFF242A27u, omvName, ox + 5, oy + 8, mALIGN_LEFT | mALIGN_VCENTER);
					DrawTypeBadge(&painter, ox + 109, oy + 1, 52, 14, pkt->oppKnownMoveTypes[oppIdx][m], NULL, 0);
				} else {
					DrawBox(&painter, ox, oy, 162, 16, 0xFFF3E6E3u, 0xFFDFBDB8u, 1);
					DrawLabel(&painter, 7, 0xFF9A827Eu, "--- 未確認 ---", ox + 81, oy + 8, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			}
		}

		/* Right Sub-Pane Row 1 (x=374..700, y=362..396): Full 7-Stat Rank Stage Grid */
		static const char* const sFullStatNames[7] = { "攻撃", "防御", "特攻", "特防", "素早", "命中", "回避" };
		for (unsigned st = 0; st < 7u; ++st) {
			int sx = 374 + (int) st * 47;
			int8_t v = fMon->statStages[st];
			uint32_t sBg = (v > 0) ? 0xFFE3F5EAu : ((v < 0) ? 0xFFFBE5E3u : 0xFFEFF7F1u);
			uint32_t sBd = (v > 0) ? 0xFF2E8B66u : ((v < 0) ? 0xFFC94A42u : 0xFFA7C7B7u);
			uint32_t sFg = (v > 0) ? 0xFF15573Eu : ((v < 0) ? 0xFF9C2B24u : 0xFF60726Bu);
			DrawBox(&painter, sx, 362, 44, 34, sBg, sBd, 1);
			DrawLabel(&painter, 7, 0xFF4B5C55u, sFullStatNames[st], sx + 22, 371, mALIGN_HCENTER | mALIGN_VCENTER);
			char stBuf[8];
			if (v == 0) {
				snprintf(stBuf, sizeof(stBuf), "±0");
			} else {
				snprintf(stBuf, sizeof(stBuf), "%+d", (int) v);
			}
			DrawLabel(&painter, 8, sFg, stBuf, sx + 22, 386, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Right Sub-Pane Row 2 (x=374..700, y=402..440): Volatiles & Turn Countdowns */
		DrawBox(&painter, 374, 402, 326, 38, fIsOpp ? 0xFFFAF2F0u : 0xFFEFF7F1u, fIsOpp ? 0xFFD4A29Cu : 0xFFA7C7B7u, 1);
		DrawLabel(&painter, 7, fIsOpp ? 0xFF8C3B34u : 0xFF1F6B58u, "状態変化・カウント", 382, 412, mALIGN_LEFT | mALIGN_VCENTER);

		int vx = 382;
		int maxVx = 694;
		int vy = 420;
		unsigned vDrawn = 0;
		unsigned vOverflow = 0;
		char vBuf[32];

		if (fMon->wishTurns > 0) {
			snprintf(vBuf, sizeof(vBuf), "ねがいごと 残%u", (unsigned) fMon->wishTurns);
			if (TryDrawFlowPill(&painter, &vx, maxVx - 26, vy, 16, 0xFFE3F5EAu, 0xFF2E8B66u, 0xFF15573Eu, vBuf)) {
				vDrawn++;
			} else {
				vOverflow++;
			}
		}
		if (fMon->futureSightTurns > 0) {
			snprintf(vBuf, sizeof(vBuf), "みらいよち 残%u", (unsigned) fMon->futureSightTurns);
			if (TryDrawFlowPill(&painter, &vx, maxVx - 26, vy, 16, 0xFFEDE8F5u, 0xFF7B5EA7u, 0xFF473670u, vBuf)) {
				vDrawn++;
			} else {
				vOverflow++;
			}
		}
		for (size_t vi = 0; vi < sizeof(sBattleVolatileLabels) / sizeof(sBattleVolatileLabels[0]); ++vi) {
			uint32_t bit = sBattleVolatileLabels[vi].bit;
			if ((fMon->volatileFlags & bit) == 0) {
				continue;
			}
			if (bit == POKE_BATTLE_VOL_PERISH_SONG && fMon->perishTurns > 0) {
				snprintf(vBuf, sizeof(vBuf), "ほろび 残%u", (unsigned) fMon->perishTurns);
			} else if (bit == POKE_BATTLE_VOL_TAUNT && fMon->tauntTurns > 0) {
				snprintf(vBuf, sizeof(vBuf), "ちょうはつ 残%u", (unsigned) fMon->tauntTurns);
			} else if (bit == POKE_BATTLE_VOL_ENCORE && fMon->encoreTurns > 0) {
				snprintf(vBuf, sizeof(vBuf), "アンコ 残%u", (unsigned) fMon->encoreTurns);
			} else {
				snprintf(vBuf, sizeof(vBuf), "%s", sBattleVolatileLabels[vi].label);
			}
			if (TryDrawFlowPill(&painter, &vx, maxVx - 26, vy, 16, 0xFFEDE8F5u, 0xFF8C7AB5u, 0xFF473670u, vBuf)) {
				vDrawn++;
			} else {
				vOverflow++;
			}
		}
		if (vOverflow > 0) {
			snprintf(vBuf, sizeof(vBuf), "+%u", vOverflow);
			DrawBox(&painter, maxVx - 24, vy, 24, 16, 0xFF1F6B58u, 0xFF154E40u, 1);
			DrawLabel(&painter, 7, 0xFFFFFFFFu, vBuf, maxVx - 12, vy + 8, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (vDrawn == 0) {
			DrawLabel(&painter, 7, 0xFF7A8E85u, "なし", 382, vy + 8, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}

	/* Dedicated Footer Controls Strip (y=454..480) */
	DrawBox(&painter, 0, 454, POKE_EXT_WIDTH, 26, 0xFF1F6B58u, 0, 0);
	DrawBox(&painter, 0, 454, POKE_EXT_WIDTH, 1, 0xFF62B48Bu, 0, 0);
	DrawLabel(&painter, 8, 0xFFEAF7EEu, "[十字 / L / R] ポケモン切替    [ZL / B] バトル画面へ戻る", 16, 467, mALIGN_LEFT | mALIGN_VCENTER);
}

/* =========================================================================
 * 720x480 HD Poketopia Colosseum UI (HPT7 v1: Lobby / Intermission / Result)
 * ========================================================================= */

struct ColosseumCupUiMeta {
	const char* name;
	const char* subtitle;
	const char* ruleSummary;
	const char* gimmickLabel;
	const char* unlockHint;
	uint8_t bpWinStd;
	uint8_t bpWinMst;
	uint8_t bpClrStd;
	uint8_t bpClrMst;
};

struct ColosseumShopUiMeta {
	const char* catLabel;
	uint32_t catBg;
	const char* name;
	const char* desc1;
	const char* desc2;
	uint16_t costBp;
};

static const struct ColosseumCupUiMeta sColosseumCupMeta[POKE_COLOSSEUM_CUP_COUNT] = {
	{
		"ゲートコロシアム", "標準ルール・テラスタル",
		"Lv50固定 / 禁伝・幻なし", "テラス可", "最初から解放",
		2, 4, 20, 40,
	},
	{
		"サンセットコロシアム", "ノーギミック純戦術",
		"Lv50固定 / 禁伝・幻なし", "ギミックなし", "最初から解放",
		2, 4, 22, 44,
	},
	{
		"ファクトリーコロシアム", "レンタル構築限定・テラス",
		"Lv50固定 / レンタル限定", "テラス可", "最初から解放",
		2, 4, 24, 48,
	},
	{
		"キャッスルコロシアム", "GSルール・禁伝2体・テラス",
		"Lv50固定 / 禁伝2体まで", "テラス可", "初期カップ制覇 または BP交換",
		3, 5, 30, 60,
	},
	{
		"スタービューコロシアム", "全解禁・全ギミック許可",
		"Lv50固定 / 禁伝・幻解禁", "全ギミック可", "キャッスル制覇 または BP交換",
		4, 6, 40, 80,
	},
};

static const struct ColosseumShopUiMeta sColosseumShopMeta[POKE_COLOSSEUM_SHOP_COUNT] = {
	{ "道具", 0xFF2B7A5Fu, "こだわり・火力パック", "ハチマキ / メガネ / スカーフ", "いのちのたま / きあいのタスキ", 15 },
	{ "道具", 0xFF2B7A5Fu, "耐久・対策道具パック", "たべのこし / チョッキ / ゴツメ", "ブーツ / しんかのきせき / マント等", 15 },
	{ "道具", 0xFF2B7A5Fu, "対戦きのみパック", "オボン / ラム / ヤチェのみ", "シュカ / バンジのみをまとめて解放", 12 },
	{ "道具", 0xFF2B7A5Fu, "展開・特殊道具パック", "ブーストエナジー / かえんだま", "ハーブ / 保険 / サイコロ / 天候岩等", 18 },
	{ "道具", 0xFF2B7A5Fu, "ギミック・専用道具パック", "リザY・グロス・マンダメガ石", "ウルトラネクロZ / 剣盾 / お面等", 25 },
	{ "レンタル", 0xFF2A6FA8u, "レンタル: ハイパー攻め", "サーフゴー＋カイリュー＋パオジアン", "標準カップ向けの高速アタッカー構築", 20 },
	{ "レンタル", 0xFF2A6FA8u, "レンタル: オールスター", "ミライドン＋メガレック＋ネクロZ", "全ギミック対応スタービュー構築", 30 },
	{ "招待状", 0xFFB06D00u, "キャッスル招待状", "GSルール（禁伝2体）カップを", "先行カップ未制覇でも即時解放", 25 },
	{ "招待状", 0xFFB06D00u, "スタービュー招待状", "全解禁・全ギミック頂点カップを", "キャッスル未制覇でも即時解放", 40 },
};

static const char* ColosseumClearRankLabel(uint8_t rank) {
	if (rank >= 2u) {
		return "マスター制覇★";
	}
	if (rank == 1u) {
		return "スタンダード済";
	}
	return "未制覇";
}

static const char* ColosseumViolationReason(uint8_t code) {
	switch (code) {
	case 2: return "参加ポケモン数が不足";
	case 3: return "参加ポケモン数が上限超過";
	case 4: return "タマゴ・空き枠あり";
	case 5: return "持ち物重複あり";
	case 6: return "同種ポケモン重複あり";
	case 7: return "禁止伝説の上限超過";
	case 8: return "幻のポケモンは参加不可";
	case 0xFE: return "未解放のレンタル構築";
	case 0xFF: return "未解放のカップ/ランク";
	default: return "ルール条件を満たしていません";
	}
}

static void DrawColosseumMiniMonGrid(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	const struct PoketopiaColosseumMonSlot* mons,
	uint8_t count,
	int startX,
	int startY,
	int cardW,
	int cardH,
	int gapX,
	int gapY,
	bool showHeldItem) {
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	const struct PoketopiaNameTable* itTable = store ? &store->itemNames : NULL;

	for (unsigned i = 0; i < 6u; ++i) {
		int col = (int) (i % 2u);
		int row = (int) (i / 2u);
		int cx = startX + col * (cardW + gapX);
		int cy = startY + row * (cardH + gapY);
		bool present = (i < count && mons[i].species != 0);

		DrawBox(painter, cx, cy, cardW, cardH,
			present ? 0xFFFFFFFFu : 0xFFE6EFE9u,
			present ? 0xFFA7C7B7u : 0xFFC5D8CEu, 1);

		if (!present) {
			DrawLabel(painter, 7, 0xFF8AA196u, "---", cx + cardW / 2, cy + cardH / 2, mALIGN_HCENTER | mALIGN_VCENTER);
			continue;
		}

		struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, mons[i].species);
		if (icon) {
			int ix = cx + 4;
			int iy = cy + (cardH - (int) icon->height) / 2;
			mImageComposite(ext->canvas, icon, ix, iy);
		}
		if (showHeldItem && mons[i].heldItem != 0) {
			struct mImage* holdImg = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);
			if (holdImg) {
				mImageComposite(ext->canvas, holdImg, cx + 28, cy + cardH - 12);
			}
		}

		char spBuf[32];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			mons[i].species, spBuf, sizeof(spBuf), "MON");
		int spPt = (strlen(spName) > 21u) ? 7 : 8;
		DrawLabel(painter, spPt, 0xFF1A5E4Cu, spName, cx + 40, cy + (showHeldItem ? 18 : cardH / 2), mALIGN_LEFT | mALIGN_VCENTER);

		if (showHeldItem) {
			char itBuf[32];
			const char* itName = (mons[i].heldItem != 0)
				? LookupName(itTable, sItemNamesFallback,
					sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
					mons[i].heldItem, itBuf, sizeof(itBuf), "ITEM")
				: "もちものなし";
			DrawLabel(painter, 7, 0xFF60726Bu, itName, cx + 40, cy + 40, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}
}

static void RenderColosseumOverlay(struct GBAPoketopiaExt* ext) {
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

	struct mPainter painter;
	mPainterInit(&painter, ext->canvas);
	painter.blend = true;
	painter.font = ext->font;

	const struct PoketopiaColosseumPacket* pkt = &ext->colosseumPacket;
	uint8_t cupIdx = (pkt->selectedCup < POKE_COLOSSEUM_CUP_COUNT) ? pkt->selectedCup : 0u;
	uint8_t activeTab = (pkt->activeTab < POKE_COLOSSEUM_TAB_COUNT) ? pkt->activeTab : 0u;
	uint8_t shopIdx = (pkt->shopCursor < POKE_COLOSSEUM_SHOP_COUNT) ? pkt->shopCursor : 0u;
	const struct ColosseumCupUiMeta* cupMeta = &sColosseumCupMeta[cupIdx];
	const struct PoketopiaColosseumCupView* cupView = &pkt->cups[cupIdx];

	/* Unified Pokemon Emerald Backdrop (#3A8B70 + #348168 scan stripes) */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF3A8B70u, 0, 0);
	for (int sy = 42; sy < 454; sy += 16) {
		DrawBox(&painter, 0, sy, POKE_EXT_WIDTH, 8, 0xFF348168u, 0, 0);
	}

	/* Top Header Bar (720x42): Emerald Pine #1F6B58 + Mint trim #62B48B */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, 42, 0xFF1F6B58u, 0xFF154E40u, 1);
	DrawBox(&painter, 0, 0, 6, 42, 0xFF73D89Au, 0, 0);
	DrawBox(&painter, 0, 41, POKE_EXT_WIDTH, 2, 0xFF62B48Bu, 0, 0);
	DrawLabel(&painter, 10, 0xFFFFFFFFu, "ポケトピア・コロシアム", 14, 21, mALIGN_LEFT | mALIGN_VCENTER);

	if (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY) {
		static const char* const sTabLabels[POKE_COLOSSEUM_TAB_COUNT] = {
			"コロシアム", "挑戦設定", "BP交換", "戦績"
		};
		for (unsigned t = 0; t < POKE_COLOSSEUM_TAB_COUNT; ++t) {
			int tx = 194 + (int) t * 76;
			bool sel = (t == activeTab);
			DrawBox(&painter, tx, 8, 72, 26,
				sel ? 0xFFF6C038u : 0xFF175546u,
				sel ? 0xFFC57B00u : 0xFF62B48Bu, 1);
			DrawLabel(&painter, 8, sel ? 0xFF382400u : 0xFFEAF7EEu,
				sTabLabels[t], tx + 36, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	} else if (pkt->screenMode == POKE_COLOSSEUM_MODE_INTERMISSION) {
		char roundHdr[48];
		bool isLeader = (pkt->battleIndex >= 6u || pkt->opponentIsLeader != 0);
		if (isLeader) {
			snprintf(roundHdr, sizeof(roundHdr), "FINAL 第7戦 / 7  リーダー戦");
		} else {
			snprintf(roundHdr, sizeof(roundHdr), "7連戦チャレンジ  第%u戦 / 7", (unsigned) pkt->battleIndex + 1u);
		}
		DrawBox(&painter, 210, 8, 250, 26,
			isLeader ? 0xFFF6C038u : 0xFF175546u,
			isLeader ? 0xFFC57B00u : 0xFF62B48Bu, 1);
		DrawLabel(&painter, 9, isLeader ? 0xFF382400u : 0xFFFFFFFFu, roundHdr, 335, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		bool cleared = (pkt->runCleared != 0);
		DrawBox(&painter, 210, 8, 250, 26,
			cleared ? 0xFFF6C038u : 0xFF175546u,
			cleared ? 0xFFC57B00u : 0xFF62B48Bu, 1);
		DrawLabel(&painter, 9, cleared ? 0xFF382400u : 0xFFFFFFFFu,
			cleared ? "★ コロシアム制覇！ ★" : "チャレンジ結果", 335, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	if (pkt->sandboxUnlocked != 0) {
		DrawBox(&painter, 504, 8, 70, 26, 0xFFF6C038u, 0xFFC57B00u, 1);
		DrawLabel(&painter, 7, 0xFF382400u, "全解放中", 539, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	char bpHdr[32];
	snprintf(bpHdr, sizeof(bpHdr), "BP: %u", (unsigned) pkt->battlePoints);
	DrawBox(&painter, 582, 8, 126, 26, 0xFF175546u, 0xFF62B48Bu, 1);
	DrawLabel(&painter, 9, 0xFFFFF3B0u, bpHdr, 645, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* =====================================================================
	 * Body Area (y = 50..414)
	 * ===================================================================== */
	const char* footerText = "";

	if (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY && activeTab == POKE_COLOSSEUM_TAB_CUPS) {
		/* Left Pane: 5 Theme Colosseum Cards */
		DrawBox(&painter, 12, 50, 322, 362, 0xFFF7FBF8u, 0xFF1F6B58u, 2);
		for (unsigned c = 0; c < POKE_COLOSSEUM_CUP_COUNT; ++c) {
			int ry = 58 + (int) c * 70;
			bool sel = (c == cupIdx);
			bool open = (pkt->cups[c].unlocked != 0);
			uint32_t bg = sel ? 0xFFFFF4E8u : (open ? 0xFFFFFFFFu : 0xFFE5ECE8u);
			uint32_t border = sel ? 0xFFF06824u : 0xFFA7C7B7u;

			DrawBox(&painter, 20, ry, 306, 64, bg, border, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, 20, ry, 5, 64, 0xFFF06824u, 0, 0);
			}
			DrawLabel(&painter, 10, open ? 0xFF1A5E4Cu : 0xFF7A8B84u,
				sColosseumCupMeta[c].name, 32, ry + 20, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabel(&painter, 7, open ? 0xFF52665Eu : 0xFF8C9B95u,
				sColosseumCupMeta[c].subtitle, 32, ry + 45, mALIGN_LEFT | mALIGN_VCENTER);

			if (!open) {
				DrawBox(&painter, 258, ry + 8, 60, 20, 0xFFD2DDD7u, 0xFF9AB0A6u, 1);
				DrawLabel(&painter, 7, 0xFF5A6B64u, "未解放", 288, ry + 18, mALIGN_HCENTER | mALIGN_VCENTER);
			} else {
				uint8_t sRank = pkt->cups[c].singlesClearRank;
				uint8_t dRank = pkt->cups[c].doublesClearRank;
				DrawBox(&painter, 244, ry + 8, 34, 19,
					sRank >= 2u ? 0xFFF6C038u : (sRank == 1u ? 0xFF2D8A6Bu : 0xFFE5EFE9u),
					sRank >= 2u ? 0xFFC57B00u : 0xFF8EB8A0u, 1);
				DrawLabel(&painter, 7, sRank >= 2u ? 0xFF382400u : (sRank == 1u ? 0xFFFFFFFFu : 0xFF70827Bu),
					sRank >= 2u ? "S★" : (sRank == 1u ? "S済" : "S-"), 261, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);

				DrawBox(&painter, 282, ry + 8, 34, 19,
					dRank >= 2u ? 0xFFF6C038u : (dRank == 1u ? 0xFF2D8A6Bu : 0xFFE5EFE9u),
					dRank >= 2u ? 0xFFC57B00u : 0xFF8EB8A0u, 1);
				DrawLabel(&painter, 7, dRank >= 2u ? 0xFF382400u : (dRank == 1u ? 0xFFFFFFFFu : 0xFF70827Bu),
					dRank >= 2u ? "D★" : (dRank == 1u ? "D済" : "D-"), 299, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		/* Right Pane: Selected Colosseum Detail + Leader Spotlight */
		DrawBox(&painter, 344, 50, 364, 362, 0xFFF7FBF8u, 0xFF1F6B58u, 2);
		DrawBox(&painter, 346, 52, 360, 44, 0xFFE3F1E8u, 0, 0);
		DrawLabel(&painter, 11, 0xFF1A5E4Cu, cupMeta->name, 358, 74, mALIGN_LEFT | mALIGN_VCENTER);

		/* Quick Format Toggle Pill */
		DrawBox(&painter, 554, 60, 144, 28, 0xFF1F6B58u, 0xFF62B48Bu, 1);
		DrawLabel(&painter, 8, 0xFFFFFFFFu,
			pkt->selectedFormat ? "< ダブル 6→4 >" : "< シングル 6→3 >",
			626, 74, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Rule Pills */
		DrawBox(&painter, 356, 106, 176, 24, 0xFFFFFFFFu, 0xFFA7C7B7u, 1);
		DrawLabel(&painter, 8, 0xFF343836u, cupMeta->ruleSummary, 444, 118, mALIGN_HCENTER | mALIGN_VCENTER);

		bool multiGimmick = (cupView->gimmickMask != 0 && (cupView->gimmickMask & (uint8_t) (cupView->gimmickMask - 1u)) != 0);
		DrawBox(&painter, 538, 106, 106, 24,
			cupView->gimmickMask == 0 ? 0xFFE8ECEAu : (multiGimmick ? 0xFFF6C038u : 0xFFE3F1E8u),
			multiGimmick ? 0xFFC57B00u : 0xFF8EB8A0u, 1);
		DrawLabel(&painter, 8, multiGimmick ? 0xFF382400u : 0xFF1A5E4Cu, cupMeta->gimmickLabel, 591, 118, mALIGN_HCENTER | mALIGN_VCENTER);

		DrawBox(&painter, 648, 106, 48, 24, 0xFFE3F1E8u, 0xFF8EB8A0u, 1);
		DrawLabel(&painter, 8, 0xFF1A5E4Cu, "7連戦", 672, 118, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Reward & Clear Box */
		DrawBox(&painter, 356, 138, 340, 82, 0xFFFFFFFFu, 0xFFA7C7B7u, 1);
		char rewardStd[64], rewardMst[64], recLine[80];
		snprintf(rewardStd, sizeof(rewardStd), "スタンダード報酬: 1勝 +%u BP / 制覇 +%u BP",
			(unsigned) cupMeta->bpWinStd, (unsigned) cupMeta->bpClrStd);
		snprintf(rewardMst, sizeof(rewardMst), "マスター報酬:     1勝 +%u BP / 制覇 +%u BP%s",
			(unsigned) cupMeta->bpWinMst, (unsigned) cupMeta->bpClrMst,
			cupView->masterUnlocked ? "" : " (未解放)");
		snprintf(recLine, sizeof(recLine), "シングル: %s  /  ダブル: %s",
			ColosseumClearRankLabel(cupView->singlesClearRank),
			ColosseumClearRankLabel(cupView->doublesClearRank));
		DrawLabel(&painter, 8, 0xFF343836u, rewardStd, 366, 154, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 8, cupView->masterUnlocked ? 0xFF343836u : 0xFF7A8B84u, rewardMst, 366, 178, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFF1A5E4Cu, recLine, 366, 204, mALIGN_LEFT | mALIGN_VCENTER);

		/* Leader Spotlight + 6-Mon 1x Icon Strip */
		DrawBox(&painter, 356, 228, 340, 126, 0xFFEFF7F1u, 0xFFA7C7B7u, 1);
		char leaderLine[64];
		snprintf(leaderLine, sizeof(leaderLine), "最終戦リーダー: %s", (const char*) pkt->opponentNameUtf8);
		DrawLabel(&painter, 9, 0xFF1A5E4Cu, leaderLine, 366, 246, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 7, 0xFF52665Eu, (const char*) pkt->opponentThemeUtf8, 366, 266, mALIGN_LEFT | mALIGN_VCENTER);

		for (unsigned m = 0; m < 6u; ++m) {
			int mx = 364 + (int) m * 54;
			int my = 282;
			DrawBox(&painter, mx, my, 48, 58, 0xFFFFFFFFu, 0xFFA7C7B7u, 1);
			if (m < pkt->oppPreviewCount && pkt->oppPreview[m].species != 0) {
				struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, pkt->oppPreview[m].species);
				if (icon) {
					mImageComposite(ext->canvas, icon, mx + (48 - (int) icon->width) / 2, my + 8);
				}
				if (pkt->oppPreview[m].heldItem != 0) {
					struct mImage* holdImg = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);
					if (holdImg) {
						mImageComposite(ext->canvas, holdImg, mx + 36, my + 44);
					}
				}
			}
		}

		/* Bottom CTA Banner inside Right Pane */
		if (cupView->unlocked) {
			DrawBox(&painter, 356, 364, 340, 36, 0xFF1F6B58u, 0xFF62B48Bu, 1);
			DrawLabel(&painter, 9, 0xFFFFFFFFu, "A: 挑戦設定へ進む    START: すぐ挑戦", 526, 382, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			char lockBuf[80];
			snprintf(lockBuf, sizeof(lockBuf), "解放条件: %s", cupMeta->unlockHint);
			DrawBox(&painter, 356, 364, 340, 36, 0xFFDCE5E0u, 0xFF9AB0A6u, 1);
			DrawLabel(&painter, 8, 0xFF52665Eu, lockBuf, 526, 382, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		footerText = "[L/R] タブ切替  [上下] コロシアム  [左右] 形式切替  [A] 挑戦設定  [START] 挑戦  [B] 閉じる";

	} else if (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY && activeTab == POKE_COLOSSEUM_TAB_SETUP) {
		/* Left Pane: 5 Setup Controls */
		DrawBox(&painter, 12, 50, 346, 362, 0xFFF7FBF8u, 0xFF1F6B58u, 2);
		DrawBox(&painter, 14, 52, 342, 34, 0xFFE3F1E8u, 0, 0);
		DrawLabel(&painter, 10, 0xFF1A5E4Cu, cupMeta->name, 24, 69, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFF52665Eu, "7連戦エントリー設定", 346, 69, mALIGN_RIGHT | mALIGN_VCENTER);

		static const char* const sSourceLabels[3] = { "てもち", "バトルチーム", "レンタル構築" };
		const char* srcLabel = (pkt->entrySource < 3u) ? sSourceLabels[pkt->entrySource] : "レンタル構築";

		for (unsigned row = 0; row < 5u; ++row) {
			int ry = 96 + (int) row * 62;
			bool sel = (pkt->setupCursor == row);

			if (row == 4u) {
				bool ok = (pkt->entryValid != 0);
				uint32_t bg = sel ? (ok ? 0xFFF06824u : 0xFFA65246u) : (ok ? 0xFF1F6B58u : 0xFF9AA8A1u);
				uint32_t bd = sel ? 0xFFF6C038u : 0xFF154E40u;
				DrawBox(&painter, 22, ry + 4, 326, 48, bg, bd, sel ? 2 : 1);
				DrawLabel(&painter, 11, 0xFFFFFFFFu,
					ok ? "7連戦に挑戦する！" : "エントリー条件を確認してください",
					185, ry + 28, mALIGN_HCENTER | mALIGN_VCENTER);
				continue;
			}

			DrawBox(&painter, 22, ry, 326, 54,
				sel ? 0xFFFFF4E8u : 0xFFFFFFFFu,
				sel ? 0xFFF06824u : 0xFFA7C7B7u, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, 22, ry, 5, 54, 0xFFF06824u, 0, 0);
			}

			const char* label = "";
			char valBuf[64] = "";
			if (row == 0u) {
				label = "対戦形式";
				snprintf(valBuf, sizeof(valBuf), "< %s >",
					pkt->selectedFormat ? "ダブル (6→4)" : "シングル (6→3)");
			} else if (row == 1u) {
				label = "ランク";
				snprintf(valBuf, sizeof(valBuf), "< %s%s >",
					pkt->selectedRank ? "マスター" : "スタンダード",
					(pkt->selectedRank && !cupView->masterUnlocked) ? " [未解放]" : "");
			} else if (row == 2u) {
				label = "エントリー元";
				snprintf(valBuf, sizeof(valBuf), cupView->rentalOnly ? "%s (固定)" : "< %s >", srcLabel);
			} else {
				label = "使用構築";
				if (pkt->entrySource == 0u) {
					snprintf(valBuf, sizeof(valBuf), "てもちのポケモン");
				} else if (pkt->entrySource == 1u) {
					snprintf(valBuf, sizeof(valBuf), "< バトルチーム %u >", (unsigned) pkt->entryIndex + 1u);
				} else {
					bool rOpen = (pkt->rentalUnlockedMask & (1u << pkt->entryIndex)) != 0;
					snprintf(valBuf, sizeof(valBuf), "< #%u %s%s >",
						(unsigned) pkt->entryIndex + 1u,
						(const char*) pkt->teamLabelUtf8,
						rOpen ? "" : " [未解放]");
				}
			}
			DrawLabel(&painter, 8, 0xFF60726Bu, label, 34, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabel(&painter, 9, 0xFF1A5E4Cu, valBuf, 34, ry + 38, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Right Pane: Live 6-Pokemon Team Preview + Rule Check */
		DrawBox(&painter, 368, 50, 340, 362, 0xFFF7FBF8u, 0xFF1F6B58u, 2);
		DrawBox(&painter, 370, 52, 336, 34, 0xFFE3F1E8u, 0, 0);
		DrawLabel(&painter, 9, 0xFF1A5E4Cu, (const char*) pkt->teamLabelUtf8, 380, 69, mALIGN_LEFT | mALIGN_VCENTER);

		bool valid = (pkt->entryValid != 0);
		DrawBox(&painter, 378, 94, 320, 28,
			valid ? 0xFFE0F4E8u : 0xFFFEECE9u,
			valid ? 0xFF2D8A6Bu : 0xFFC83E32u, 1);
		char eligBuf[80];
		if (valid) {
			snprintf(eligBuf, sizeof(eligBuf), "エントリーOK（Lv50・全ルール適合）");
		} else {
			snprintf(eligBuf, sizeof(eligBuf), "エントリー不可: %s", ColosseumViolationReason(pkt->entryViolation));
		}
		DrawLabel(&painter, 8, valid ? 0xFF176045u : 0xFFB02A20u, eligBuf, 538, 108, mALIGN_HCENTER | mALIGN_VCENTER);

		DrawColosseumMiniMonGrid(ext, &painter, pkt->previewTeam, pkt->previewCount,
			378, 132, 156, 76, 8, 8, true);

		DrawLabel(&painter, 7, 0xFF60726Bu, "手持ち・ボックスの実データは変更されません（Lv50対戦コピー使用）",
			538, 396, mALIGN_HCENTER | mALIGN_VCENTER);
		footerText = "[L/R] タブ切替  [上下] 項目  [左右] 変更  [A/START] 7連戦開始  [B] 戻る";

	} else if (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY && activeTab == POKE_COLOSSEUM_TAB_SHOP) {
		/* Left Pane: All 9 BP Exchange Rows */
		DrawBox(&painter, 12, 50, 430, 362, 0xFFF7FBF8u, 0xFF1F6B58u, 2);
		for (unsigned s = 0; s < POKE_COLOSSEUM_SHOP_COUNT; ++s) {
			int ry = 56 + (int) s * 39;
			bool sel = (s == shopIdx);
			bool owned = (pkt->shopPurchasedMask & (1u << s)) != 0;
			bool afford = (pkt->battlePoints >= sColosseumShopMeta[s].costBp);

			DrawBox(&painter, 20, ry, 414, 35,
				sel ? 0xFFFFF4E8u : (owned ? 0xFFEDF4F0u : 0xFFFFFFFFu),
				sel ? 0xFFF06824u : 0xFFA7C7B7u, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, 20, ry, 4, 35, 0xFFF06824u, 0, 0);
			}

			DrawBox(&painter, 28, ry + 7, 54, 21, sColosseumShopMeta[s].catBg, 0, 0);
			DrawLabel(&painter, 7, 0xFFFFFFFFu, sColosseumShopMeta[s].catLabel, 55, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabel(&painter, 8, owned ? 0xFF60726Bu : 0xFF1A5E4Cu,
				sColosseumShopMeta[s].name, 90, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);

			if (owned) {
				DrawBox(&painter, 364, ry + 7, 62, 21, 0xFF2D8A6Bu, 0, 0);
				DrawLabel(&painter, 7, 0xFFFFFFFFu, "交換済み", 395, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
			} else {
				char costBuf[24];
				snprintf(costBuf, sizeof(costBuf), "%u BP", (unsigned) sColosseumShopMeta[s].costBp);
				DrawBox(&painter, 364, ry + 7, 62, 21,
					afford ? 0xFFF6C038u : 0xFFF2DDD9u,
					afford ? 0xFFC57B00u : 0xFFC83E32u, 1);
				DrawLabel(&painter, 8, afford ? 0xFF382400u : 0xFFA82C22u,
					costBuf, 395, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		/* Right Pane: Selected Shop Item Detail */
		const struct ColosseumShopUiMeta* sm = &sColosseumShopMeta[shopIdx];
		bool owned = (pkt->shopPurchasedMask & (1u << shopIdx)) != 0;
		bool afford = (pkt->battlePoints >= sm->costBp);

		DrawBox(&painter, 452, 50, 256, 362, 0xFFF7FBF8u, 0xFF1F6B58u, 2);
		DrawBox(&painter, 454, 52, 252, 34, 0xFFE3F1E8u, 0, 0);
		DrawLabel(&painter, 9, 0xFF1A5E4Cu, "BP交換カウンター", 580, 69, mALIGN_HCENTER | mALIGN_VCENTER);

		DrawBox(&painter, 464, 98, 66, 22, sm->catBg, 0, 0);
		DrawLabel(&painter, 8, 0xFFFFFFFFu, sm->catLabel, 497, 109, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabel(&painter, 10, 0xFF1A5E4Cu, sm->name, 464, 140, mALIGN_LEFT | mALIGN_VCENTER);

		DrawBox(&painter, 464, 162, 232, 92, 0xFFFFFFFFu, 0xFFA7C7B7u, 1);
		DrawLabel(&painter, 8, 0xFF343836u, sm->desc1, 474, 188, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFF343836u, sm->desc2, 474, 214, mALIGN_LEFT | mALIGN_VCENTER);

		char costDetail[48], curDetail[48];
		snprintf(costDetail, sizeof(costDetail), "必要BP:  %u BP", (unsigned) sm->costBp);
		snprintf(curDetail, sizeof(curDetail), "所持BP:  %u BP", (unsigned) pkt->battlePoints);
		DrawLabel(&painter, 9, 0xFF1A5E4Cu, costDetail, 474, 280, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 9, afford ? 0xFF2D8A6Bu : 0xFFC83E32u, curDetail, 474, 306, mALIGN_LEFT | mALIGN_VCENTER);

		DrawBox(&painter, 464, 344, 232, 46,
			owned ? 0xFF2D8A6Bu : (afford ? 0xFFF06824u : 0xFFB8C4BEu),
			owned ? 0xFF1F6B58u : (afford ? 0xFFC55010u : 0xFF8C9B95u), 1);
		DrawLabel(&painter, 9, 0xFFFFFFFFu,
			owned ? "交換済み" : (afford ? "A: BPで交換する" : "BPが不足しています"),
			580, 367, mALIGN_HCENTER | mALIGN_VCENTER);
		footerText = "[L/R] タブ切替  [上下] 景品選択  [A] BP交換  [B] コロシアム一覧へ戻る";

	} else if (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY) {
		/* Tab 3: Records & 5-Colosseum Clear Matrix */
		unsigned clearedCups = 0;
		for (unsigned c = 0; c < POKE_COLOSSEUM_CUP_COUNT; ++c) {
			if (pkt->cups[c].singlesClearRank > 0 || pkt->cups[c].doublesClearRank > 0) {
				clearedCups++;
			}
		}
		unsigned totalBattles = (unsigned) pkt->totalWins + (unsigned) pkt->totalLosses;
		unsigned winRate = (totalBattles > 0) ? ((unsigned) pkt->totalWins * 100u) / totalBattles : 0u;

		/* 4 Top KPI Cards */
		char kpiVals[4][48];
		snprintf(kpiVals[0], sizeof(kpiVals[0]), "%u勝 %u敗 (%u%%)", (unsigned) pkt->totalWins, (unsigned) pkt->totalLosses, winRate);
		snprintf(kpiVals[1], sizeof(kpiVals[1]), "%u 連勝", (unsigned) pkt->currentStreak);
		snprintf(kpiVals[2], sizeof(kpiVals[2]), "%u / 累計%u", (unsigned) pkt->battlePoints, (unsigned) pkt->lifetimeBp);
		snprintf(kpiVals[3], sizeof(kpiVals[3]), "%u / %u 制覇", clearedCups, (unsigned) POKE_COLOSSEUM_CUP_COUNT);
		static const char* const kpiTitles[4] = { "通算戦績", "現在の連勝", "所持 / 累計BP", "制覇コロシアム" };

		for (unsigned k = 0; k < 4u; ++k) {
			int kx = 12 + (int) k * 176;
			DrawBox(&painter, kx, 50, 168, 66, 0xFFF7FBF8u, 0xFF1F6B58u, 2);
			DrawLabel(&painter, 7, 0xFF60726Bu, kpiTitles[k], kx + 84, 68, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabel(&painter, 9, 0xFF1A5E4Cu, kpiVals[k], kx + 84, 94, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* 5-Colosseum Clear Matrix Table */
		DrawBox(&painter, 12, 124, 696, 288, 0xFFF7FBF8u, 0xFF1F6B58u, 2);
		DrawBox(&painter, 14, 126, 692, 28, 0xFF1F6B58u, 0, 0);
		DrawLabel(&painter, 8, 0xFFFFFFFFu, "コロシアム", 26, 140, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFFFFFFFFu, "シングル (6→3)", 280, 140, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFFFFFFFFu, "ダブル (6→4)", 430, 140, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFFFFFFFFu, "最高連勝", 560, 140, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFFFFFFFFu, "制覇数", 654, 140, mALIGN_HCENTER | mALIGN_VCENTER);

		for (unsigned c = 0; c < POKE_COLOSSEUM_CUP_COUNT; ++c) {
			int ry = 160 + (int) c * 49;
			bool sel = (c == cupIdx);
			const struct PoketopiaColosseumCupView* cv = &pkt->cups[c];
			DrawBox(&painter, 20, ry, 680, 43,
				sel ? 0xFFFFF4E8u : 0xFFFFFFFFu,
				sel ? 0xFFF06824u : 0xFFA7C7B7u, sel ? 2 : 1);

			DrawLabel(&painter, 9, cv->unlocked ? 0xFF1A5E4Cu : 0xFF7A8B84u,
				sColosseumCupMeta[c].name, 30, ry + 21, mALIGN_LEFT | mALIGN_VCENTER);

			DrawBox(&painter, 224, ry + 10, 112, 23,
				cv->singlesClearRank >= 2u ? 0xFFF6C038u : (cv->singlesClearRank == 1u ? 0xFF2D8A6Bu : 0xFFE9F0ECu),
				0xFFA7C7B7u, 1);
			DrawLabel(&painter, 8,
				cv->singlesClearRank >= 2u ? 0xFF382400u : (cv->singlesClearRank == 1u ? 0xFFFFFFFFu : 0xFF70827Bu),
				ColosseumClearRankLabel(cv->singlesClearRank), 280, ry + 21, mALIGN_HCENTER | mALIGN_VCENTER);

			DrawBox(&painter, 374, ry + 10, 112, 23,
				cv->doublesClearRank >= 2u ? 0xFFF6C038u : (cv->doublesClearRank == 1u ? 0xFF2D8A6Bu : 0xFFE9F0ECu),
				0xFFA7C7B7u, 1);
			DrawLabel(&painter, 8,
				cv->doublesClearRank >= 2u ? 0xFF382400u : (cv->doublesClearRank == 1u ? 0xFFFFFFFFu : 0xFF70827Bu),
				ColosseumClearRankLabel(cv->doublesClearRank), 430, ry + 21, mALIGN_HCENTER | mALIGN_VCENTER);

			char bestBuf[32], clrBuf[24];
			snprintf(bestBuf, sizeof(bestBuf), "S:%u / D:%u", (unsigned) cv->singlesBestWins, (unsigned) cv->doublesBestWins);
			snprintf(clrBuf, sizeof(clrBuf), "%u 回", (unsigned) cv->totalClears);
			DrawLabel(&painter, 8, 0xFF343836u, bestBuf, 560, ry + 21, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabel(&painter, 8, 0xFF1A5E4Cu, clrBuf, 654, ry + 21, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		footerText = "[L/R] タブ切替  [上下] 強調切替  [B] コロシアム一覧へ戻る";

	} else if (pkt->screenMode == POKE_COLOSSEUM_MODE_INTERMISSION) {
		/* 7-Battle Progress Rail */
		DrawBox(&painter, 12, 50, 696, 66, 0xFFF7FBF8u, 0xFF1F6B58u, 2);
		DrawBox(&painter, 56, 81, 608, 4, 0xFFC5DBD0u, 0, 0);
		for (unsigned b = 0; b < 7u; ++b) {
			int nx = 32 + (int) b * 96;
			bool done = (b < pkt->battleIndex);
			bool cur = (b == pkt->battleIndex);
			bool isFinal = (b == 6u);
			uint32_t bg = cur ? 0xFFF06824u : (done ? 0xFF2D8A6Bu : (isFinal ? 0xFFFFF4D1u : 0xFFE6EFE9u));
			uint32_t bd = cur ? 0xFFF6C038u : (done ? 0xFF1F6B58u : (isFinal ? 0xFFC57B00u : 0xFFA7C7B7u));
			uint32_t fg = (cur || done) ? 0xFFFFFFFFu : (isFinal ? 0xFF8C5400u : 0xFF60726Bu);

			DrawBox(&painter, nx, 60, 80, 44, bg, bd, cur ? 2 : 1);
			char nLabel[24];
			if (isFinal) {
				snprintf(nLabel, sizeof(nLabel), "FINAL 7");
			} else {
				snprintf(nLabel, sizeof(nLabel), "第%u戦", b + 1u);
			}
			DrawLabel(&painter, 8, fg, nLabel, nx + 40, 74, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabel(&painter, 7, fg, done ? "WIN" : (cur ? "NEXT" : (isFinal ? "LEADER" : "---")),
				nx + 40, 92, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Left Card: Player's Active 6-Pokemon Roster */
		DrawBox(&painter, 12, 124, 340, 288, 0xFFF7FBF8u, 0xFF1F6B58u, 2);
		DrawBox(&painter, 14, 126, 336, 48, 0xFFE3F1E8u, 0, 0);
		DrawLabel(&painter, 9, 0xFF1A5E4Cu, (const char*) pkt->teamLabelUtf8, 24, 142, mALIGN_LEFT | mALIGN_VCENTER);
		char runInfo[64];
		snprintf(runInfo, sizeof(runInfo), "%s / %s  獲得BP: +%u",
			pkt->selectedFormat ? "ダブル 6→4" : "シングル 6→3",
			pkt->selectedRank ? "マスター" : "スタンダード",
			(unsigned) pkt->bpEarnedInRun);
		DrawLabel(&painter, 8, 0xFF52665Eu, runInfo, 24, 162, mALIGN_LEFT | mALIGN_VCENTER);
		DrawColosseumMiniMonGrid(ext, &painter, pkt->previewTeam, pkt->previewCount,
			22, 182, 156, 68, 8, 8, true);

		/* Right Card: Upcoming Opponent + 6-Pokemon Roster (items hidden) */
		bool isLeader = (pkt->opponentIsLeader != 0 || pkt->battleIndex >= 6u);
		DrawBox(&painter, 368, 124, 340, 288, 0xFFF7FBF8u, isLeader ? 0xFFC57B00u : 0xFF1F6B58u, 2);
		DrawBox(&painter, 370, 126, 336, 48, isLeader ? 0xFFFFF2CCu : 0xFFE3F1E8u, 0, 0);
		char oppHdr[64];
		snprintf(oppHdr, sizeof(oppHdr), isLeader ? "★ リーダー: %s" : "対戦相手: %s",
			(const char*) pkt->opponentNameUtf8);
		DrawLabel(&painter, 10, isLeader ? 0xFF7A4400u : 0xFF1A5E4Cu, oppHdr, 380, 142, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFF52665Eu, (const char*) pkt->opponentThemeUtf8, 380, 162, mALIGN_LEFT | mALIGN_VCENTER);
		DrawColosseumMiniMonGrid(ext, &painter, pkt->oppPreview, pkt->oppPreviewCount,
			378, 182, 156, 68, 8, 8, false);

		footerText = pkt->retireConfirm
			? "[B] リタイア確定    [A / START] 取り消して戻る"
			: "[A / START] 選出画面へ進む    [B] 挑戦をリタイア";

	} else {
		/* Mode 2: Cup Result Screen */
		bool cleared = (pkt->runCleared != 0);
		DrawBox(&painter, 48, 56, 624, 354, 0xFFF7FBF8u, cleared ? 0xFFC57B00u : 0xFF1F6B58u, 2);
		DrawBox(&painter, 50, 58, 620, 56, cleared ? 0xFFF6C038u : 0xFF1F6B58u, 0, 0);
		DrawLabel(&painter, 12, cleared ? 0xFF382400u : 0xFFFFFFFFu,
			cleared ? "★ コロシアム制覇！おめでとう！ ★" : "チャレンジ終了",
			360, 78, mALIGN_HCENTER | mALIGN_VCENTER);

		char subLine[80];
		snprintf(subLine, sizeof(subLine), "%s  （%s / %s）",
			cupMeta->name,
			pkt->selectedFormat ? "ダブル 6→4" : "シングル 6→3",
			pkt->selectedRank ? "マスター" : "スタンダード");
		DrawLabel(&painter, 8, cleared ? 0xFF5C3800u : 0xFFEAF7EEu, subLine, 360, 100, mALIGN_HCENTER | mALIGN_VCENTER);

		/* 3 Summary Boxes */
		char statA[32], statB[32], statC[32];
		snprintf(statA, sizeof(statA), "%u / 7 勝", (unsigned) pkt->battlesWonInRun);
		snprintf(statB, sizeof(statB), "+%u BP", (unsigned) pkt->bpEarnedInRun);
		snprintf(statC, sizeof(statC), "%u BP", (unsigned) pkt->battlePoints);
		const char* sTitles[3] = { "今回戦績", "今回獲得BP", "現在の所持BP" };
		const char* sVals[3] = { statA, statB, statC };

		for (unsigned k = 0; k < 3u; ++k) {
			int bx = 72 + (int) k * 196;
			DrawBox(&painter, bx, 128, 184, 68, 0xFFFFFFFFu, 0xFFA7C7B7u, 1);
			DrawLabel(&painter, 8, 0xFF60726Bu, sTitles[k], bx + 92, 148, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabel(&painter, 11, 0xFF1A5E4Cu, sVals[k], bx + 92, 174, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Newly Unlocked Milestone Banners */
		if (pkt->newlyUnlockedMask != 0) {
			int ux = 72;
			if (pkt->newlyUnlockedMask & POKE_COLOSSEUM_NEW_MASTER) {
				DrawBox(&painter, ux, 208, 184, 30, 0xFFF6C038u, 0xFFC57B00u, 1);
				DrawLabel(&painter, 8, 0xFF382400u, "★ マスターランク解放！", ux + 92, 223, mALIGN_HCENTER | mALIGN_VCENTER);
				ux += 196;
			}
			if (pkt->newlyUnlockedMask & POKE_COLOSSEUM_NEW_CASTLE) {
				DrawBox(&painter, ux, 208, 184, 30, 0xFFF6C038u, 0xFFC57B00u, 1);
				DrawLabel(&painter, 8, 0xFF382400u, "★ キャッスル解放！", ux + 92, 223, mALIGN_HCENTER | mALIGN_VCENTER);
				ux += 196;
			}
			if (pkt->newlyUnlockedMask & POKE_COLOSSEUM_NEW_STARVIEW) {
				DrawBox(&painter, ux, 208, 184, 30, 0xFFF6C038u, 0xFFC57B00u, 1);
				DrawLabel(&painter, 8, 0xFF382400u, "★ スタービュー解放！", ux + 92, 223, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		/* Roster Strip of Your Challenge Team */
		DrawBox(&painter, 72, 250, 576, 144, 0xFFEFF7F1u, 0xFFA7C7B7u, 1);
		char rosterTitle[64];
		snprintf(rosterTitle, sizeof(rosterTitle), "使用構築: %s", (const char*) pkt->teamLabelUtf8);
		DrawLabel(&painter, 9, 0xFF1A5E4Cu, rosterTitle, 84, 270, mALIGN_LEFT | mALIGN_VCENTER);

		const struct PoketopiaAssetStore* store = ext->assets;
		const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
		for (unsigned m = 0; m < 6u; ++m) {
			int mx = 84 + (int) m * 92;
			int my = 290;
			DrawBox(&painter, mx, my, 84, 92, 0xFFFFFFFFu, 0xFFA7C7B7u, 1);
			if (m < pkt->previewCount && pkt->previewTeam[m].species != 0) {
				struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, pkt->previewTeam[m].species);
				if (icon) {
					mImageComposite(ext->canvas, icon, mx + (84 - (int) icon->width) / 2, my + 12);
				}
				char spBuf[32];
				const char* spName = LookupName(spTable, sSpeciesNamesFallback,
					sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
					pkt->previewTeam[m].species, spBuf, sizeof(spBuf), "MON");
				DrawLabel(&painter, 7, 0xFF1A5E4Cu, spName, mx + 42, my + 74, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		footerText = "[A / B / START] コロシアムロビーへ戻る";
	}

	/* Shared Toast Strip (y = 420..448) */
	if (pkt->statusUtf8[0] != '\0') {
		bool warn = (pkt->retireConfirm != 0);
		DrawBox(&painter, 12, 420, 696, 28,
			warn ? 0xFFFEECE9u : 0xFFE3F1E8u,
			warn ? 0xFFC83E32u : 0xFF62B48Bu, 1);
		DrawLabel(&painter, 8, warn ? 0xFFB02A20u : 0xFF1A5E4Cu,
			(const char*) pkt->statusUtf8, 24, 434, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Bottom Footer Guide Bar (y = 454..480) */
	DrawBox(&painter, 0, 454, POKE_EXT_WIDTH, 26, 0xFF1F6B58u, 0, 0);
	DrawBox(&painter, 0, 454, POKE_EXT_WIDTH, 1, 0xFF62B48Bu, 0, 0);
	DrawLabel(&painter, 8, 0xFFEAF7EEu, footerText, 16, 467, mALIGN_LEFT | mALIGN_VCENTER);
}

/* =========================================================================
 * HPT8 v1 720x480 HD Battle Command UI & Top-Left Surrender Dialog Renderer
 * ========================================================================= */

static const char* BattleUiStatusShort(uint8_t code, uint32_t* outBg) {
	switch (code) {
	case POKE_BATTLE_STATUS_SLP: *outBg = 0xFF6E7B8Bu; return "ねむり";
	case POKE_BATTLE_STATUS_PSN: *outBg = 0xFF9E44A1u; return "どく";
	case POKE_BATTLE_STATUS_TOX: *outBg = 0xFF7B2880u; return "もうどく";
	case POKE_BATTLE_STATUS_BRN: *outBg = 0xFFD9532Fu; return "やけど";
	case POKE_BATTLE_STATUS_PAR: *outBg = 0xFFC89B14u; return "まひ";
	case POKE_BATTLE_STATUS_FRZ: *outBg = 0xFF429FB8u; return "こおり";
	case POKE_BATTLE_STATUS_FRB: *outBg = 0xFF3B7BB8u; return "しもやけ";
	default: *outBg = 0u; return NULL;
	}
}

static uint16_t ResolveBattleUiSpriteSpecies(const struct PoketopiaBattleUiSlot* sv) {
	if (!sv || sv->species == 0) {
		return 0;
	}
	if ((sv->flags & POKE_BATTLE_MON_FLAG_OPPONENT) != 0 && sv->activeGimmick != 5u) {
		if (sv->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN) {
			return POKE_SPECIES_ARCEUS_NORMAL;
		}
		if (sv->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY) {
			return POKE_SPECIES_SILVALLY_NORMAL;
		}
	}
	return sv->species;
}

static const char* BattleUiGimmickLabel(uint8_t gimmick, uint8_t teraType, char* buf, size_t bufSize) {
	switch (gimmick) {
	case 1u: return "メガシンカ";
	case 2u: return "ウルトラバースト";
	case 3u: return "Zワザ";
	case 4u: return "ダイマックス";
	case 5u: {
		uint8_t tIdx = (teraType < 21u) ? teraType : 10u;
		snprintf(buf, bufSize, "テラス:%s", sTypes[tIdx].name);
		return buf;
	}
	default:
		return "なし";
	}
}

static const char* const sBattleUiWeatherShort[11] = {
	"", "あめ", "おおあめ", "豪雨", "はれ", "おおひでり",
	"すな", "あられ", "ゆき", "きり", "らんきりゅう"
};

static const uint32_t sBattleUiWeatherBg[11] = {
	0, 0xFF3A82E0u, 0xFF225CB0u, 0xFF225CB0u, 0xFFE06024u, 0xFFC43B14u,
	0xFFB8923Au, 0xFF4EB8C8u, 0xFF5DAFD4u, 0xFF7B8C9Eu, 0xFF3A9478u
};

static const char* const sBattleUiTerrainShort[5] = {
	"", "グラス", "ミスト", "エレキ", "サイコ"
};

static const uint32_t sBattleUiTerrainBg[5] = {
	0, 0xFF4CA844u, 0xFFD86EA8u, 0xFFD4A818u, 0xFFE04878u
};

/*
 * Advances per-frame 60fps HD healthbar interpolation, white-to-coral damage
 * trail bar decay, and smooth opacity dimming during active move animations.
 */
static void UpdateBattleHudAnimState(struct GBAPoketopiaExt* ext) {
	const struct PoketopiaBattleUiPacket* pkt = &ext->battleUiPacket;
	if (!ext->battleUiActive || !pkt->active || pkt->phase == POKE_BATTLE_UI_PHASE_NONE) {
		ext->hudLastVisibleMask = 0;
		ext->hudAnimAlpha = 1.0f;
		return;
	}

	ext->hudFrameCounter++;

	float targetAlpha = ((pkt->uiFlags & POKE_BATTLE_UI_FLAG_DOING_ANIM) != 0) ? 0.45f : 1.0f;
	float aDiff = targetAlpha - ext->hudAnimAlpha;
	if (aDiff > -0.01f && aDiff < 0.01f) {
		ext->hudAnimAlpha = targetAlpha;
	} else {
		ext->hudAnimAlpha += aDiff * 0.25f;
	}

	for (unsigned s = 0; s < 4u; ++s) {
		const struct PoketopiaBattleUiSlot* sv = &pkt->battlers[s];
		bool vis = ((pkt->slotHudVisibleMask & (1u << s)) != 0)
			&& ((sv->flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0)
			&& (sv->species != 0);
		bool wasVis = ((ext->hudLastVisibleMask & (1u << s)) != 0);
		float targetHp = (float) pkt->slotHpFrac[s] / 255.0f;
		if (targetHp < 0.0f) {
			targetHp = 0.0f;
		} else if (targetHp > 1.0f) {
			targetHp = 1.0f;
		}

		if (!vis) {
			continue;
		}

		if (!wasVis || ext->hudLastSpecies[s] != sv->species) {
			/* Instant snap on initial send-out or switch-in. */
			ext->hudDispHp[s] = targetHp;
			ext->hudTrailHp[s] = targetHp;
			ext->hudTrailHold[s] = 0;
			ext->hudLastSpecies[s] = sv->species;
			continue;
		}

		if (targetHp < ext->hudDispHp[s] - 0.001f) {
			if (ext->hudTrailHp[s] < ext->hudDispHp[s]) {
				ext->hudTrailHp[s] = ext->hudDispHp[s];
			}
			float diff = ext->hudDispHp[s] - targetHp;
			float step = diff * 0.28f;
			if (step < 0.014f) {
				step = 0.014f;
			}
			ext->hudDispHp[s] -= step;
			if (ext->hudDispHp[s] < targetHp) {
				ext->hudDispHp[s] = targetHp;
			}
			ext->hudTrailHold[s] = 12u;
		} else if (targetHp > ext->hudDispHp[s] + 0.001f) {
			float diff = targetHp - ext->hudDispHp[s];
			float step = diff * 0.22f;
			if (step < 0.012f) {
				step = 0.012f;
			}
			ext->hudDispHp[s] += step;
			if (ext->hudDispHp[s] > targetHp) {
				ext->hudDispHp[s] = targetHp;
			}
			ext->hudTrailHp[s] = ext->hudDispHp[s];
			ext->hudTrailHold[s] = 0;
		} else {
			ext->hudDispHp[s] = targetHp;
			if (ext->hudTrailHp[s] > ext->hudDispHp[s] + 0.001f) {
				if (ext->hudTrailHold[s] > 0) {
					ext->hudTrailHold[s]--;
				} else {
					float diff = ext->hudTrailHp[s] - ext->hudDispHp[s];
					float step = diff * 0.16f;
					if (step < 0.009f) {
						step = 0.009f;
					}
					ext->hudTrailHp[s] -= step;
					if (ext->hudTrailHp[s] < ext->hudDispHp[s]) {
						ext->hudTrailHp[s] = ext->hudDispHp[s];
					}
				}
			} else {
				ext->hudTrailHp[s] = ext->hudDispHp[s];
				ext->hudTrailHold[s] = 0;
			}
		}
	}

	ext->hudLastVisibleMask = pkt->slotHudVisibleMask;
}

/*
 * Draws one compact alpha-scaled flow pill (used by LIVE field strip, stat
 * stage chips, and side-condition micro-strips) without overflowing maxX.
 */
static bool TryDrawAlphaPill(
	struct GBAPoketopiaExt* ext, struct mPainter* p,
	int* ioX, int maxX, int y, int h, int pt, bool bold,
	uint32_t bg, uint32_t bd, uint32_t fg, const char* text, float alpha) {
	if (!text || !text[0]) {
		return false;
	}
	int tw = bold ? TextWidthPxBold(ext, p, pt, text) : TextWidthPx(p, pt, text);
	int pw = tw + 10;
	if (pw < 24) {
		pw = 24;
	}
	if (*ioX + pw > maxX) {
		return false;
	}
	DrawBox(p, *ioX, y, pw, h,
		ScaleColorAlpha(bg, alpha),
		bd ? ScaleColorAlpha(bd, alpha) : 0u,
		bd ? 1u : 0u);
	if (bold) {
		DrawLabelBold(ext, p, pt, ScaleColorAlpha(fg, alpha), text,
			*ioX + pw / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		DrawLabel(p, pt, ScaleColorAlpha(fg, alpha), text,
			*ioX + pw / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	}
	*ioX += pw + 4;
	return true;
}

/*
 * Draws a compact side-condition / entry-hazard micro-strip for Player (0) or
 * Opponent (1) strictly when at least one screen, Tailwind, or hazard is active.
 */
static void DrawBattleHdSideStrip(
	struct GBAPoketopiaExt* ext, struct mPainter* p,
	const struct PoketopiaBattleUiPacket* pkt,
	unsigned side, int x, int y, int w, float alpha) {
	if (side >= 2u) {
		return;
	}
	bool hasAny = (pkt->sideReflectTurns[side] > 0)
		|| (pkt->sideLightScreenTurns[side] > 0)
		|| (pkt->sideAuroraVeilTurns[side] > 0)
		|| (pkt->sideTailwindTurns[side] > 0)
		|| (pkt->sideHazardFlags[side] != 0)
		|| (pkt->sideSpikes[side] > 0)
		|| (pkt->sideToxicSpikes[side] > 0)
		|| (pkt->sideExtraFlags[side] != 0);
	if (!hasAny) {
		return;
	}

	int cx = x;
	int maxX = x + w;
	char buf[24];

	if (pkt->sideReflectTurns[side] > 0) {
		snprintf(buf, sizeof(buf), "リフ%u", (unsigned) pkt->sideReflectTurns[side]);
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFFD97706u, 0xFF1F2925u, 0xFFFFFFFFu, buf, alpha);
	}
	if (pkt->sideLightScreenTurns[side] > 0) {
		snprintf(buf, sizeof(buf), "壁%u", (unsigned) pkt->sideLightScreenTurns[side]);
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFF3A82E0u, 0xFF1F2925u, 0xFFFFFFFFu, buf, alpha);
	}
	if (pkt->sideAuroraVeilTurns[side] > 0) {
		snprintf(buf, sizeof(buf), "ベール%u", (unsigned) pkt->sideAuroraVeilTurns[side]);
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFF4EB8C8u, 0xFF1F2925u, 0xFFFFFFFFu, buf, alpha);
	}
	if (pkt->sideTailwindTurns[side] > 0) {
		snprintf(buf, sizeof(buf), "追風%u", (unsigned) pkt->sideTailwindTurns[side]);
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFF2EA372u, 0xFF1F2925u, 0xFFFFFFFFu, buf, alpha);
	}
	if (pkt->sideHazardFlags[side] & POKE_BATTLE_HAZARD_STEALTH_ROCK) {
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFF8D724Au, 0xFF1F2925u, 0xFFFFFFFFu, "ステロ", alpha);
	}
	if (pkt->sideSpikes[side] > 0) {
		snprintf(buf, sizeof(buf), "まき×%u", (unsigned) pkt->sideSpikes[side]);
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFF9C6B3Cu, 0xFF1F2925u, 0xFFFFFFFFu, buf, alpha);
	}
	if (pkt->sideToxicSpikes[side] > 0) {
		snprintf(buf, sizeof(buf), "どく×%u", (unsigned) pkt->sideToxicSpikes[side]);
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFF8A4496u, 0xFF1F2925u, 0xFFFFFFFFu, buf, alpha);
	}
	if (pkt->sideHazardFlags[side] & POKE_BATTLE_HAZARD_STICKY_WEB) {
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFF6B8A2Cu, 0xFF1F2925u, 0xFFFFFFFFu, "ねばねば", alpha);
	}
	if (pkt->sideHazardFlags[side] & POKE_BATTLE_HAZARD_STEELSURGE) {
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFF6A7B8Cu, 0xFF1F2925u, 0xFFFFFFFFu, "はがね", alpha);
	}
	if (pkt->sideExtraFlags[side] & POKE_BATTLE_SIDE_EXTRA_SAFEGUARD) {
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFF5FA87Eu, 0xFF1F2925u, 0xFFFFFFFFu, "神秘", alpha);
	}
	if (pkt->sideExtraFlags[side] & POKE_BATTLE_SIDE_EXTRA_MIST) {
		TryDrawAlphaPill(ext, p, &cx, maxX, y, 16, 6, true, 0xFF6C88A8u, 0xFF1F2925u, 0xFFFFFFFFu, "霧", alpha);
	}
}

/*
 * High-contrast public effectiveness labels for the dark obsidian Stadium right panel.
 */
static const char* BattleUiEffLabelStadium(uint8_t effCode, bool hidden, uint32_t* outColor) {
	if (hidden) {
		*outColor = 0xFFF6C038u;
		return "? 非公開";
	}
	switch (effCode) {
	case POKE_EFF_IMMUNE:
		*outColor = 0xFF94A3B8u;
		return "こうかなし (x0)";
	case POKE_EFF_QUARTER:
		*outColor = 0xFF7CB8FFu;
		return "いまひとつ (x1/4)";
	case POKE_EFF_HALF:
		*outColor = 0xFF7CB8FFu;
		return "いまひとつ (x1/2)";
	case POKE_EFF_NEUTRAL:
		*outColor = 0xFFD0DCEAu;
		return "等倍 (x1)";
	case POKE_EFF_SUPER:
		*outColor = 0xFFFF6E80u;
		return "こうかばつぐん";
	case POKE_EFF_QUAD:
		*outColor = 0xFFFF4D6Au;
		return "超ばつぐん (x4)";
	default:
		*outColor = 0xFF94A3B8u;
		return "---";
	}
}

/*
 * Computes horizontal corner inset for a pixel-crisp rounded rectangle of height h.
 */
static int RoundedCornerInset(int row, int h, int radius) {
	int d = (row < h - 1 - row) ? row : (h - 1 - row);
	if (radius >= 8) {
		static const int sR8[5] = { 8, 5, 3, 2, 1 };
		return (d < 5) ? sR8[d] : 0;
	}
	if (radius >= 6) {
		static const int sR6[4] = { 6, 3, 2, 1 };
		return (d < 4) ? sR6[d] : 0;
	}
	static const int sR4[3] = { 4, 2, 1 };
	return (d < 3) ? sR4[d] : 0;
}

/*
 * Draws a gap-free filled rounded rectangle using horizontal scanlines.
 */
static void DrawRoundedRectFill(struct mPainter* p, int x, int y, int w, int h, int radius, uint32_t fill) {
	if (w <= 0 || h <= 0) {
		return;
	}
	for (int row = 0; row < h; ++row) {
		int ins = RoundedCornerInset(row, h, radius);
		int rw = w - ins * 2;
		if (rw > 0) {
			DrawBox(p, x + ins, y + row, rw, 1, fill, 0, 0);
		}
	}
}

/*
 * Draws a gap-free rounded rectangle border of thickness bw around (x, y, w, h).
 */
static void DrawRoundedRectBorder(struct mPainter* p, int x, int y, int w, int h, int radius, uint32_t border, int bw) {
	if (w <= 0 || h <= 0 || bw <= 0) {
		return;
	}
	for (int row = 0; row < h; ++row) {
		int ins = RoundedCornerInset(row, h, radius);
		int rw = w - ins * 2;
		if (rw <= 0) {
			continue;
		}
		if (row < bw || row >= h - bw || rw <= bw * 2) {
			DrawBox(p, x + ins, y + row, rw, 1, border, 0, 0);
		} else {
			int nextIns = RoundedCornerInset(row + 1, h, radius);
			int prevIns = RoundedCornerInset(row - 1, h, radius);
			int step = 0;
			if (nextIns > ins && nextIns - ins > step) step = nextIns - ins;
			if (prevIns > ins && prevIns - ins > step) step = prevIns - ins;
			int sideW = (step > bw) ? step : bw;
			if (sideW * 2 >= rw) {
				DrawBox(p, x + ins, y + row, rw, 1, border, 0, 0);
			} else {
				DrawBox(p, x + ins, y + row, sideW, 1, border, 0, 0);
				DrawBox(p, x + w - ins - sideW, y + row, sideW, 1, border, 0, 0);
			}
		}
	}
}

/*
 * Blends ARGB color c toward pure white (255,255,255) by whitePct in [0, 100].
 */
static uint32_t TintColorTowardWhite(uint32_t argb, unsigned whitePct) {
	unsigned r = (argb >> 16) & 0xFFu;
	unsigned g = (argb >> 8) & 0xFFu;
	unsigned b = argb & 0xFFu;
	unsigned inv = 100u - whitePct;
	unsigned nr = (255u * whitePct + r * inv) / 100u;
	unsigned ng = (255u * whitePct + g * inv) / 100u;
	unsigned nb = (255u * whitePct + b * inv) / 100u;
	return 0xFF000000u | (nr << 16) | (ng << 8) | nb;
}

/*
 * Draws one 14x14 Pokeball status indicator (ALIVE / STATUS / FAINTED / EMPTY)
 * using Aseprite PNG sprites with a safe code-drawn circle fallback.
 */
static void DrawPartyBallIcon(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	uint8_t state, int x, int y, float alpha) {
	enum PoketopiaUiAssetId aid = POKE_UI_BALL_EMPTY;
	uint32_t topCol = 0xFF3A4459u;
	uint32_t botCol = 0xFF202632u;
	if (state == POKE_BALL_ALIVE) {
		aid = POKE_UI_BALL_ALIVE;
		topCol = 0xFFE62845u;
		botCol = 0xFFF3F6F9u;
	} else if (state == POKE_BALL_STATUS) {
		aid = POKE_UI_BALL_STATUS;
		topCol = 0xFFF59E0Bu;
		botCol = 0xFFFEF3C7u;
	} else if (state == POKE_BALL_FAINTED) {
		aid = POKE_UI_BALL_FAINTED;
		topCol = 0xFF525B6Bu;
		botCol = 0xFF3A414Eu;
	}

	struct mImage* img = LoadUiSprite(ext, aid);
	if (img) {
		CompositeImageAlpha(frameImg, img, x, y, alpha);
		return;
	}

	/* Safe code-drawn fallback when UI PNGs are unavailable. */
	DrawBox(p, x + 2, y + 1, 10, 12, ScaleColorAlpha(0xFF161A22u, alpha), 0, 0);
	DrawBox(p, x + 1, y + 2, 12, 10, ScaleColorAlpha(0xFF161A22u, alpha), 0, 0);
	if (state != POKE_BALL_EMPTY) {
		DrawBox(p, x + 3, y + 2, 8, 4, ScaleColorAlpha(topCol, alpha), 0, 0);
		DrawBox(p, x + 2, y + 3, 10, 3, ScaleColorAlpha(topCol, alpha), 0, 0);
		DrawBox(p, x + 2, y + 8, 10, 3, ScaleColorAlpha(botCol, alpha), 0, 0);
		DrawBox(p, x + 3, y + 8, 8, 4, ScaleColorAlpha(botCol, alpha), 0, 0);
		DrawBox(p, x + 6, y + 6, 2, 2, ScaleColorAlpha(0xFFFFFFFFu, alpha), 0, 0);
	} else {
		DrawBox(p, x + 3, y + 3, 8, 8, ScaleColorAlpha(0xFF2A3242u, alpha), 0, 0);
		DrawBox(p, x + 5, y + 5, 4, 4, ScaleColorAlpha(0xFF161A22u, alpha), 0, 0);
	}
}

/*
 * Draws a 6-slot Pokeball status row (15px stride, 89px total width).
 */
static void DrawPartyBallRow(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const uint8_t balls[6], int x, int y, float alpha) {
	for (unsigned i = 0; i < 6u; ++i) {
		DrawPartyBallIcon(ext, p, frameImg, balls[i], x + (int) i * 15, y, alpha);
	}
}

/*
 * Draws a 26x26 circular SwSh-style Type Icon using Aseprite PNG sprites,
 * falling back cleanly to a code-drawn circular badge if PNGs are missing.
 */
static void DrawCircularTypeIcon(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	uint8_t typeId, int x, int y) {
	uint8_t idx = (typeId >= 1u && typeId <= 20u) ? typeId : 10u;
	struct mImage* img = LoadUiSprite(ext, (enum PoketopiaUiAssetId) (POKE_UI_TYPE_BASE + (idx - 1u)));
	if (img) {
		mImageComposite(frameImg, img, x, y);
		return;
	}

	/* Safe code-drawn circular badge fallback. */
	uint32_t bg = sTypes[idx].bg;
	DrawRoundedRectFill(p, x, y, 26, 26, 8, 0xFF161A22u);
	DrawRoundedRectFill(p, x + 1, y + 1, 24, 24, 8, 0xFFFFFFFFu);
	DrawRoundedRectFill(p, x + 2, y + 2, 22, 22, 6, bg);
	char firstChar[8];
	size_t n = 0;
	const char* s = sTypes[idx].name;
	if (s && s[0]) {
		unsigned char c0 = (unsigned char) s[0];
		size_t clen = (c0 < 0x80u) ? 1u : ((c0 < 0xE0u) ? 2u : ((c0 < 0xF0u) ? 3u : 4u));
		while (n < clen && s[n] && n + 1u < sizeof(firstChar)) {
			firstChar[n] = s[n];
			n++;
		}
	}
	firstChar[n] = '\0';
	DrawLabelBold(ext, p, 8, 0xFFFFFFFFu, firstChar, x + 13, y + 13, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws a 24x16 Move Category Icon (Physical / Special / Status) from Aseprite
 * PNG sprites, falling back cleanly to DrawBattleCatMiniBadge() when missing.
 */
static void DrawCategoryIconSprite(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	uint8_t category, int x, int y) {
	enum PoketopiaUiAssetId aid = POKE_UI_CAT_STATUS;
	if (category == 1u) {
		aid = POKE_UI_CAT_PHYSICAL;
	} else if (category == 2u) {
		aid = POKE_UI_CAT_SPECIAL;
	}
	struct mImage* img = LoadUiSprite(ext, aid);
	if (img) {
		mImageComposite(frameImg, img, x, y);
		return;
	}
	DrawBattleCatMiniBadge(p, x, y, 24, 16, category);
}

/*
 * Draws a 24x24 Gimmick Icon (Mega / Z-Move / Dynamax / Terastal) from Aseprite
 * PNG sprites, falling back cleanly to a code-drawn geometric emblem if missing.
 */
static void DrawGimmickIconSprite(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	uint8_t gimmick, int x, int y) {
	enum PoketopiaUiAssetId aid = POKE_UI_GIMMICK_TERA;
	uint32_t fbCol = 0xFF4CE6FFu;
	const char* fbTxt = "T";
	if (gimmick == 1u) {
		aid = POKE_UI_GIMMICK_MEGA;
		fbCol = 0xFF6B5CE7u;
		fbTxt = "M";
	} else if (gimmick == 2u || gimmick == 3u) {
		aid = POKE_UI_GIMMICK_ZMOVE;
		fbCol = 0xFFF6C038u;
		fbTxt = (gimmick == 2u) ? "U" : "Z";
	} else if (gimmick == 4u) {
		aid = POKE_UI_GIMMICK_DYNAMAX;
		fbCol = 0xFFE62845u;
		fbTxt = "D";
	}

	struct mImage* img = LoadUiSprite(ext, aid);
	if (img) {
		mImageComposite(frameImg, img, x, y);
		return;
	}
	DrawRoundedRectFill(p, x + 1, y + 1, 22, 22, 8, 0xFF161A22u);
	DrawRoundedRectFill(p, x + 3, y + 3, 18, 18, 6, fbCol);
	DrawLabelBold(ext, p, 8, 0xFFFFFFFFu, fbTxt, x + 12, y + 12, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws a Sun/Moon-inspired Stadium action command button with 2-tone shading,
 * diagonal glossy sheen, Nano Banana RGBA emblem (with safe code fallback),
 * shortcut chip, and high-contrast gold focus ring.
 */
static void DrawStadiumActionButton(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int x, int y, int w, int h,
	const char* label, enum PoketopiaUiAssetId emblemId,
	uint32_t fillTop, uint32_t fillBot, uint32_t rimCol,
	bool focused, const char* chipTok, bool chipPressed, int labelPt) {
	/* Soft drop shadow */
	DrawRoundedRectFill(p, x + 2, y + 3, w, h, 8, 0xAA080A10u);

	/* 2-tone vertical fill clipped to rounded stadium silhouette */
	for (int row = 0; row < h; ++row) {
		int ins = RoundedCornerInset(row, h, 8);
		int rw = w - ins * 2;
		if (rw <= 0) {
			continue;
		}
		uint32_t rowCol = (row < h / 2) ? fillTop : fillBot;
		DrawBox(p, x + ins, y + row, rw, 1, rowCol, 0, 0);

		/* Diagonal stadium glossy white sheen bands */
		int s1L = (w - 92) - (row * 40) / ((h > 1) ? (h - 1) : 1);
		int s1R = s1L + 42;
		int clipL = ins + 2;
		int clipR = w - ins - 2;
		if (s1L < clipL) s1L = clipL;
		if (s1R > clipR) s1R = clipR;
		if (s1R > s1L && row >= 2 && row < h - 2) {
			DrawBox(p, x + s1L, y + row, s1R - s1L, 1, 0x24FFFFFFu, 0, 0);
		}
		int s2L = (w - 38) - (row * 40) / ((h > 1) ? (h - 1) : 1);
		int s2R = s2L + 14;
		if (s2L < clipL) s2L = clipL;
		if (s2R > clipR) s2R = clipR;
		if (s2R > s2L && row >= 2 && row < h - 2) {
			DrawBox(p, x + s2L, y + row, s2R - s2L, 1, 0x18FFFFFFu, 0, 0);
		}
	}

	/* Border & specular top rim */
	if (focused) {
		DrawRoundedRectBorder(p, x, y, w, h, 8, 0xFFF6C038u, 3);
		DrawRoundedRectBorder(p, x + 3, y + 3, w - 6, h - 6, 6, 0xDDFFFFFFu, 1);
	} else {
		DrawRoundedRectBorder(p, x, y, w, h, 8, 0xFF161A22u, 2);
		DrawBox(p, x + 8, y + 2, w - 16, 1, rimCol, 0, 0);
	}

	/* Nano Banana RGBA Emblem (or crisp code-drawn fallback if PNG missing) */
	struct mImage* emb = LoadUiSprite(ext, emblemId);
	if (emb) {
		int ex = x + w - (int) emb->width - ((w > 240) ? 14 : 10);
		int ey = y + (h - (int) emb->height) / 2;
		mImageComposite(frameImg, emb, ex, ey);
	} else {
		int eSize = (w > 240) ? 54 : 30;
		int ex = x + w - eSize - 14;
		int ey = y + (h - eSize) / 2;
		DrawRoundedRectFill(p, ex, ey, eSize, eSize, 8, 0x33161A22u);
		DrawRoundedRectBorder(p, ex, ey, eSize, eSize, 8, 0xAAFFFFFFu, 2);
		if (emblemId == POKE_UI_EMBLEM_FIGHT) {
			DrawBox(p, ex + 10, ey + eSize / 2 - 4, eSize - 20, 8, 0xFFF6C038u, 0, 0);
			DrawBox(p, ex + eSize / 2 - 4, ey + 10, 8, eSize - 20, 0xFFF6C038u, 0, 0);
		} else if (emblemId == POKE_UI_EMBLEM_POKEMON) {
			DrawBox(p, ex + 4, ey + eSize / 2 - 2, eSize - 8, 4, 0xFF161A22u, 0, 0);
			DrawBox(p, ex + eSize / 2 - 4, ey + eSize / 2 - 4, 8, 8, 0xFFFFFFFFu, 0xFF161A22u, 1);
		} else if (emblemId == POKE_UI_EMBLEM_BAG) {
			DrawBox(p, ex + 8, ey + 6, eSize - 16, 4, 0xFFFFFFFFu, 0, 0);
			DrawBox(p, ex + 12, ey + 14, 6, 6, 0xFF161A22u, 0, 0);
		} else {
			DrawPixelTriArrow(p, ex + eSize / 2 - 3, ey + eSize / 2, +1, 0xFFFFFFFFu);
			DrawPixelTriArrow(p, ex + eSize / 2 + 4, ey + eSize / 2, +1, 0xFFFFFFFFu);
		}
	}

	/* Shortcut & focus [A] chips positioned strictly clear of emblems */
	if (chipTok && chipTok[0]) {
		DrawUiButtonChip(p, x + 10, y + 14, chipTok,
			chipPressed ? POKE_UI_CHIP_PRESSED : POKE_UI_CHIP_DEFAULT, true);
	}
	if (focused) {
		int ax = (w > 240) ? (x + w - 26) : (x + ((chipTok && chipTok[0]) ? 30 : 10));
		DrawUiButtonChip(p, ax, y + 14, "A", POKE_UI_CHIP_PRESSED, true);
	}

	/* Bold white Japanese label with crisp dark drop shadow */
	int tx = x + ((w > 240) ? 26 : ((chipTok && chipTok[0]) ? 34 : 20));
	int cy = y + h / 2 + ((w <= 240 && chipTok && chipTok[0]) ? 3 : 0);
	if (focused) {
		DrawPixelTriArrow(p, tx - 10, cy, +1, 0xFFF6C038u);
		tx += 2;
	}
	DrawLabelBold(ext, p, labelPt, 0xC00E121Au, label, tx + 2, cy + 2, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelBold(ext, p, labelPt, 0xFFFFFFFFu, label, tx, cy, mALIGN_LEFT | mALIGN_VCENTER);
}

/*
 * Draws one SwSh-style 2-zone slanted-cut Move Card (248x53):
 *   Left ~72%:  Pale white-tinted type wash + Circular Type Icon + Bold auto-fit
 *               14-char-safe Move Name + Category Icon + subtle public eff badge
 *   Right ~28%: Jet-Black (#161A22) PP Cap (Dark Crimson #7F1D1D when PP 0) +
 *               Bold white X/Y (no "PP" prefix)
 */
static void DrawSwshMoveCard(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaBattleUiMove* mv, const char* mvName,
	int x, int y, bool focused,
	bool showSingleEff, uint8_t effCode, bool foeHidden) {
	const int w = 248;
	const int h = 53;

	if (!mv || mv->move == 0) {
		DrawRoundedRectFill(p, x, y, w, h, 8, 0xCC1E2430u);
		DrawRoundedRectBorder(p, x, y, w, h, 8, 0xFF3A4456u, 1);
		DrawLabel(p, 8, 0xFF6B778Cu, "---", x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		return;
	}

	uint8_t tIdx = (mv->type < 21u) ? mv->type : 10u;
	uint32_t tBg = sTypes[tIdx].bg;
	bool noPp = (mv->pp == 0u);
	uint32_t washCol = TintColorTowardWhite(tBg, focused ? 88u : (noPp ? 86u : 80u));
	uint32_t leftGlow = TintColorTowardWhite(tBg, 46u);
	uint32_t capBg = noPp ? 0xFF7F1D1Du : 0xFF161A22u;

	/* Subtle card drop shadow */
	DrawRoundedRectFill(p, x + 2, y + 2, w, h, 8, 0x88080A10u);

	/* 2-zone rounded pill fill split by '/' diagonal (top x=178 -> bottom x=164) */
	for (int row = 0; row < h; ++row) {
		int ins = RoundedCornerInset(row, h, 8);
		int lx = ins;
		int rx = w - 1 - ins;
		if (rx < lx) {
			continue;
		}
		int slashX = 178 - (row * 14) / (h - 1);
		/* Left type-tint accent strip behind circular icon (x=lx..22) */
		int glowEnd = (22 < slashX) ? 22 : slashX;
		if (glowEnd > lx) {
			DrawBox(p, x + lx, y + row, glowEnd - lx, 1, leftGlow, 0, 0);
		}
		/* Left pale type wash body */
		int bodyStart = (glowEnd > lx) ? glowEnd : lx;
		if (slashX > bodyStart) {
			DrawBox(p, x + bodyStart, y + row, slashX - bodyStart, 1, washCol, 0, 0);
		}
		/* Right Jet-Black / Dark-Crimson PP cap */
		if (rx >= slashX) {
			DrawBox(p, x + slashX, y + row, rx - slashX + 1, 1, capBg, 0, 0);
		}
	}

	/* Composite Aseprite slanted move card frame (or safe code border fallback) */
	struct mImage* frm = LoadUiSprite(ext, focused ? POKE_UI_MOVE_CARD_FOCUS : POKE_UI_MOVE_CARD_FRAME);
	if (frm) {
		mImageComposite(frameImg, frm, x, y);
	} else {
		DrawRoundedRectBorder(p, x, y, w, h, 8, focused ? 0xFFF06824u : 0xFF161A22u, focused ? 3 : 2);
		for (int row = 2; row < h - 2; ++row) {
			int slashX = 178 - (row * 14) / (h - 1);
			DrawBox(p, x + slashX, y + row, 1, 1, focused ? 0xFFF6C038u : 0xCCFFFFFFu, 0, 0);
		}
	}

	/* Left Circular Type Icon (26x26) */
	DrawCircularTypeIcon(ext, p, frameImg, mv->type, x + 7, y + 13);

	/* Line 1: Bold dark Move Name (auto-fit via TextWidthPxBold for 14-char JP moves) */
	int nameX = x + 38;
	int nameMaxW = 132;
	int namePt = 10;
	while (namePt > 6 && TextWidthPxBold(ext, p, namePt, mvName) > nameMaxW) {
		namePt--;
	}
	DrawLabelBold(ext, p, namePt, noPp ? 0xFF6B7784u : 0xFF161A22u,
		mvName, nameX, y + 16, mALIGN_LEFT | mALIGN_VCENTER);

	/* Line 2: Category Icon (24x16) + subtle public effectiveness badge (Singles only) */
	DrawCategoryIconSprite(ext, p, frameImg, mv->category, nameX, y + 30);

	if (showSingleEff && !foeHidden && effCode != POKE_EFF_NONE && effCode != POKE_EFF_NEUTRAL) {
		const char* eTxt = NULL;
		uint32_t eBg = 0xFF5A6572u;
		if (effCode == POKE_EFF_QUAD) {
			eTxt = "超ばつぐん";
			eBg = 0xFFD91E3Cu;
		} else if (effCode == POKE_EFF_SUPER) {
			eTxt = "ばつぐん";
			eBg = 0xFFE62845u;
		} else if (effCode == POKE_EFF_HALF || effCode == POKE_EFF_QUARTER) {
			eTxt = "いまひとつ";
			eBg = 0xFF3A72D0u;
		} else if (effCode == POKE_EFF_IMMUNE) {
			eTxt = "こうかなし";
			eBg = 0xFF586270u;
		}
		if (eTxt) {
			int ew = TextWidthPxBold(ext, p, 6, eTxt) + 10;
			if (nameX + 28 + ew <= x + 164) {
				DrawRoundedRectFill(p, nameX + 28, y + 31, ew, 14, 4, eBg);
				DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, eTxt,
					nameX + 28 + ew / 2, y + 38, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}
	}

	/* Right PP Cap: Bold White X/Y (NO "PP" prefix!) */
	char ppBuf[16];
	snprintf(ppBuf, sizeof(ppBuf), "%u/%u", (unsigned) mv->pp, (unsigned) mv->maxPp);
	uint32_t ppCol = 0xFFFFFFFFu;
	if (noPp) {
		ppCol = 0xFFFFC2C2u;
	} else if (mv->maxPp > 0u && mv->pp * 4u <= mv->maxPp) {
		ppCol = 0xFFF6C038u;
	}
	DrawLabelBold(ext, p, 11, ppCol, ppBuf, x + 210, y + 26, mALIGN_HCENTER | mALIGN_VCENTER);

	/* High-contrast left '>' focus cursor outside card left edge */
	if (focused) {
		DrawPixelTriArrow(p, x - 3, y + 26, +1, 0xFF161A22u);
		DrawPixelTriArrow(p, x - 4, y + 26, +1, 0xFFF6C038u);
	}
}

/*
 * Draws one Stadium-styled full-time HD healthbar plate (Player or Opponent)
 * using Aseprite PNG plates composited via CompositeImageAlpha() (naturally
 * fading to ~45% during gDoingBattleAnim), with safe code-drawn fallback.
 */
static void DrawBattleHdHealthbarPlate(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaBattleUiPacket* pkt,
	unsigned slot, int x, int y, int w, int h, float alpha) {
	if (slot >= 4u) {
		return;
	}
	const struct PoketopiaBattleUiSlot* sv = &pkt->battlers[slot];
	if ((pkt->slotHudVisibleMask & (1u << slot)) == 0
	 || (sv->flags & POKE_BATTLE_MON_FLAG_PRESENT) == 0
	 || sv->species == 0) {
		return;
	}

	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	bool isOpp = (slot >= 2u);
	bool isDouble = (h < 52);
	bool alive = ((sv->flags & POKE_BATTLE_MON_FLAG_ALIVE) != 0);
	bool acting = ((sv->flags & POKE_BATTLE_MON_FLAG_ACTING) != 0) && (pkt->phase != POKE_BATTLE_UI_PHASE_LIVE);
	bool done = (!isOpp && (pkt->slotActionDoneMask & (1u << slot)) != 0 && pkt->phase != POKE_BATTLE_UI_PHASE_LIVE);
	bool pinch = (alive && sv->hpPercent <= 20u);

	uint32_t stBg = 0;
	const char* stTxt = BattleUiStatusShort(sv->status1Code, &stBg);

	enum PoketopiaUiAssetId plateAid = isOpp
		? (isDouble ? POKE_UI_HP_OPP_DOUBLE : POKE_UI_HP_OPP_SINGLE)
		: (isDouble ? POKE_UI_HP_PLAYER_DOUBLE : POKE_UI_HP_PLAYER_SINGLE);
	struct mImage* plateImg = LoadUiSprite(ext, plateAid);

	if (plateImg) {
		CompositeImageAlpha(frameImg, plateImg, x, y, alpha);
	} else {
		/* Safe Stadium Scheme C code-drawn slanted plate fallback */
		int lSlant = isOpp ? 0 : -10;
		int rSlant = isOpp ? -10 : 0;
		uint32_t accentCol = isOpp ? 0xFFE62845u : 0xFF1E9E76u;
		DrawSlantedSlab(p, x + 2, y + 2, w, h - 2, lSlant, rSlant,
			ScaleColorAlpha(0x880B0E14u, alpha), 0, 0);
		DrawSlantedSlab(p, x, y, w, h - 2, lSlant, rSlant,
			ScaleColorAlpha(0xFFF6F9FCu, alpha),
			ScaleColorAlpha(0xFF161A22u, alpha),
			ScaleColorAlpha(0xFFFFFFFFu, alpha));
		if (isOpp) {
			DrawBox(p, x + 2, y + 2, 7, h - 6, ScaleColorAlpha(accentCol, alpha), 0, 0);
		} else {
			DrawBox(p, x + w - 9, y + 2, 7, h - 6, ScaleColorAlpha(accentCol, alpha), 0, 0);
		}
	}

	/* Dynamic state highlight overlay on the outer stadium accent stripe */
	if (acting) {
		if (!isOpp) {
			DrawBox(p, x + w - 9, y + 2, 7, h - 6, ScaleColorAlpha(0xFFF6C038u, alpha), 0, 0);
		}
	} else if (pinch) {
		int sx = isOpp ? (x + 2) : (x + w - 9);
		DrawBox(p, sx, y + 2, 7, h - 6, ScaleColorAlpha(0xFFE62845u, alpha), 0, 0);
	}

	int innerL = isOpp ? (x + 14) : (x + 18);
	int innerR = isOpp ? (x + w - 18) : (x + w - 14);

	/* Row 1: Bold Species + Gender + Shiny + Status/Gimmick/Done + Lv */
	int row1Y = y + (isDouble ? 14 : 16);
	char lvBuf[16];
	snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) sv->level);
	int rightCursor = innerR;
	int lvW = TextWidthPxBold(ext, p, 8, lvBuf);
	DrawLabelBold(ext, p, 8, ScaleColorAlpha(0xFF343C4Au, alpha), lvBuf,
		rightCursor, row1Y, mALIGN_RIGHT | mALIGN_VCENTER);
	rightCursor -= lvW + 5;

	if (done) {
		int dw = 22;
		DrawBox(p, rightCursor - dw, row1Y - 7, dw, 14,
			ScaleColorAlpha(0xFF1E9E76u, alpha),
			ScaleColorAlpha(0xFF161A22u, alpha), 1);
		DrawLabelBold(ext, p, 6, ScaleColorAlpha(0xFFFFFFFFu, alpha), "済",
			rightCursor - dw / 2, row1Y, mALIGN_HCENTER | mALIGN_VCENTER);
		rightCursor -= dw + 4;
	}

	if (sv->activeGimmick != 0) {
		char gLbl[16];
		uint32_t gBg = 0xFF6B5CE7u;
		uint32_t gFg = 0xFFFFFFFFu;
		if (sv->activeGimmick == 5u) {
			uint8_t tIdx = (sv->teraType < 21u) ? sv->teraType : 10u;
			snprintf(gLbl, sizeof(gLbl), "★T");
			gBg = sTypes[tIdx].bg;
		} else if (sv->activeGimmick == 1u) {
			snprintf(gLbl, sizeof(gLbl), "メガ");
			gBg = 0xFF6B5CE7u;
		} else if (sv->activeGimmick == 4u) {
			snprintf(gLbl, sizeof(gLbl), "ダイマ");
			gBg = 0xFFE62845u;
		} else {
			snprintf(gLbl, sizeof(gLbl), "UB");
			gBg = 0xFFF6C038u;
			gFg = 0xFF2B1900u;
		}
		int gw = TextWidthPxBold(ext, p, 6, gLbl) + 8;
		DrawBox(p, rightCursor - gw, row1Y - 7, gw, 14,
			ScaleColorAlpha(gBg, alpha),
			ScaleColorAlpha(0xFF161A22u, alpha), 1);
		DrawLabelBold(ext, p, 6, ScaleColorAlpha(gFg, alpha), gLbl,
			rightCursor - gw / 2, row1Y, mALIGN_HCENTER | mALIGN_VCENTER);
		rightCursor -= gw + 4;
	}

	if (stTxt || !alive) {
		const char* badgeStr = !alive ? "ひんし" : stTxt;
		uint32_t badgeBg = !alive ? 0xFF525B6Bu : stBg;
		int sw = TextWidthPxBold(ext, p, 6, badgeStr) + 8;
		DrawBox(p, rightCursor - sw, row1Y - 7, sw, 14,
			ScaleColorAlpha(badgeBg, alpha),
			ScaleColorAlpha(0xFF161A22u, alpha), 1);
		DrawLabelBold(ext, p, 6, ScaleColorAlpha(0xFFFFFFFFu, alpha), badgeStr,
			rightCursor - sw / 2, row1Y, mALIGN_HCENTER | mALIGN_VCENTER);
		rightCursor -= sw + 4;
	}

	/* Gender & Shiny space reservation */
	uint8_t gender = pkt->slotGender[slot];
	const char* gSym = (gender == 0u) ? "♂" : ((gender == 0xFEu) ? "♀" : NULL);
	uint32_t gCol = (gender == 0u) ? 0xFF2D74D6u : 0xFFD94A76u;
	bool shiny = ((sv->flags & POKE_BATTLE_MON_FLAG_SHINY) != 0);
	int suffixW = (gSym ? 12 : 0) + (shiny ? 12 : 0);

	char spBuf[32];
	const char* spName = LookupName(spTable, sSpeciesNamesFallback,
		sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
		sv->species, spBuf, sizeof(spBuf), "MON");
	int maxNameW = rightCursor - innerL - suffixW - 4;
	if (maxNameW < 40) {
		maxNameW = 40;
	}
	int namePt = 9;
	while (namePt > 6 && TextWidthPxBold(ext, p, namePt, spName) > maxNameW) {
		namePt--;
	}
	DrawLabelBold(ext, p, namePt, ScaleColorAlpha(0xFF161A22u, alpha), spName,
		innerL, row1Y, mALIGN_LEFT | mALIGN_VCENTER);
	int afterNameX = innerL + TextWidthPxBold(ext, p, namePt, spName) + 2;
	if (gSym && afterNameX + 10 <= rightCursor) {
		DrawLabelBold(ext, p, 8, ScaleColorAlpha(gCol, alpha), gSym,
			afterNameX, row1Y, mALIGN_LEFT | mALIGN_VCENTER);
		afterNameX += 11;
	}
	if (shiny && afterNameX + 10 <= rightCursor) {
		DrawLabelBold(ext, p, 7, ScaleColorAlpha(0xFFD9960Fu, alpha), "★",
			afterNameX, row1Y, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Row 2: Jet-Black HP Tag + 10px 60fps Animated Gauge w/ Trail Bar + Bold Numbers / % */
	int row2Y = y + h - (isDouble ? 15 : 18);
	DrawBox(p, innerL, row2Y - 6, 22, 12,
		ScaleColorAlpha(pinch ? 0xFFE62845u : 0xFF161A22u, alpha), 0, 0);
	DrawLabelBold(ext, p, 6, ScaleColorAlpha(pinch ? 0xFFFFFFFFu : 0xFFF6C038u, alpha), "HP",
		innerL + 11, row2Y, mALIGN_HCENTER | mALIGN_VCENTER);

	char hpText[24];
	if (!isOpp) {
		snprintf(hpText, sizeof(hpText), "%u/%u", (unsigned) sv->hp, (unsigned) sv->maxHp);
	} else {
		snprintf(hpText, sizeof(hpText), "%u%%", (unsigned) sv->hpPercent);
	}
	int hpTextReserve = isOpp ? 38 : 66;
	int barX = innerL + 26;
	int barW = innerR - barX - hpTextReserve;
	if (barW < 70) {
		barW = 70;
	}
	int barH = 10;
	int barY = row2Y - barH / 2;

	/* Dark obsidian track */
	DrawBox(p, barX, barY, barW, barH,
		ScaleColorAlpha(0xFF161A22u, alpha),
		ScaleColorAlpha(0xFF64748Bu, alpha), 1);

	int fillMax = barW - 2;
	float dispFrac = ext->hudDispHp[slot];
	float trailFrac = ext->hudTrailHp[slot];
	if (dispFrac < 0.0f) dispFrac = 0.0f;
	if (dispFrac > 1.0f) dispFrac = 1.0f;
	if (trailFrac < dispFrac) trailFrac = dispFrac;
	if (trailFrac > 1.0f) trailFrac = 1.0f;

	int dispW = (int) ((float) fillMax * dispFrac + 0.5f);
	if (dispFrac > 0.0f && dispW < 2) {
		dispW = 2;
	}
	int trailW = (int) ((float) fillMax * trailFrac + 0.5f);

	/* White-to-coral damage trail bar behind active HP fill */
	if (trailW > dispW) {
		uint32_t trailCol = (ext->hudTrailHold[slot] > 0) ? 0xFFFFE4DCu : 0xFFE86A58u;
		DrawBox(p, barX + 1 + dispW, barY + 1, trailW - dispW, barH - 2,
			ScaleColorAlpha(trailCol, alpha), 0, 0);
	}

	/* Active HP fill with 2px top highlight strip */
	if (dispW > 0) {
		uint32_t hpFill = (dispFrac > 0.50f) ? 0xFF1EB27Au
			: ((dispFrac > 0.20f) ? 0xFFEEAE18u : 0xFFE62845u);
		uint32_t hpHi = (dispFrac > 0.50f) ? 0xFF5CE0A8u
			: ((dispFrac > 0.20f) ? 0xFFFAD866u : 0xFFFF6E84u);
		DrawBox(p, barX + 1, barY + 1, dispW, barH - 2,
			ScaleColorAlpha(hpFill, alpha), 0, 0);
		DrawBox(p, barX + 1, barY + 1, dispW, 2,
			ScaleColorAlpha(hpHi, alpha), 0, 0);
	}

	/* Subtle 25% / 50% / 75% threshold tick hairlines */
	uint32_t tickCol = ScaleColorAlpha(0x8810141Cu, alpha);
	DrawBox(p, barX + 1 + (fillMax * 1) / 4, barY + 1, 1, barH - 2, tickCol, 0, 0);
	DrawBox(p, barX + 1 + (fillMax * 2) / 4, barY + 1, 1, barH - 2, tickCol, 0, 0);
	DrawBox(p, barX + 1 + (fillMax * 3) / 4, barY + 1, 1, barH - 2, tickCol, 0, 0);

	DrawLabelBold(ext, p, 8, ScaleColorAlpha(pinch ? 0xFFCC1F3Au : 0xFF161A22u, alpha),
		hpText, innerR, row2Y, mALIGN_RIGHT | mALIGN_VCENTER);

	/* Collapsible Row 3: Compact Public Stat-Stage Chips (drawn ONLY when non-zero) */
	static const char* const sStatShort[7] = { "攻", "防", "特攻", "特防", "素", "命", "回" };
	int sx = isOpp ? (x + 4) : (x + 8);
	int sMaxX = isOpp ? (x + w - 10) : (x + w - 4);
	int sy = y + h + 1;
	char stBuf[16];
	for (unsigned st = 0; st < 7u; ++st) {
		int8_t v = pkt->statStages[slot][st];
		if (v == 0) {
			continue;
		}
		snprintf(stBuf, sizeof(stBuf), "%s%+d", sStatShort[st], (int) v);
		uint32_t cBg = (v > 0) ? 0xFFE0F7EEu : 0xFFFFE5E9u;
		uint32_t cBd = (v > 0) ? 0xFF1E9E76u : 0xFFE62845u;
		uint32_t cFg = (v > 0) ? 0xFF116349u : 0xFFA81830u;
		TryDrawAlphaPill(ext, p, &sx, sMaxX, sy, 15, 6, true, cBg, cBd, cFg, stBuf, alpha);
	}
}

/*
 * Draws all visible HD healthbar plates and side-condition micro-strips cleanly
 * in pixel-locked positions that match both LIVE and Command phases (0px jump).
 */
static void DrawBattleHdHealthbars(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaBattleUiPacket* pkt) {
	float alpha = ext->hudAnimAlpha;
	bool isDoubles = (pkt->isDoubles != 0);

	if (isDoubles) {
		/* Opponent Top-Left Plates (y=30..144, strictly below y=0..26 top bar) */
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 2u, 8, 30, 290, 48, alpha);
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 3u, 8, 96, 290, 48, alpha);
		DrawBattleHdSideStrip(ext, p, pkt, 1u, 12, 162, 280, alpha);

		/* Player Bottom-Right Plates (y=196..310, strictly above y=336 dock/textbox) */
		DrawBattleHdSideStrip(ext, p, pkt, 0u, 428, 178, 280, alpha);
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 0u, 422, 196, 290, 48, alpha);
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 1u, 422, 262, 290, 48, alpha);
	} else {
		/* Singles Opponent Top-Left Plate */
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 2u, 8, 32, 294, 56, alpha);
		DrawBattleHdSideStrip(ext, p, pkt, 1u, 12, 108, 280, alpha);

		/* Singles Player Bottom-Right Plate */
		DrawBattleHdSideStrip(ext, p, pkt, 0u, 426, 236, 280, alpha);
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 0u, 418, 256, 294, 56, alpha);
	}
}

/*
 * Draws the slim floating top stadium pill strip during PHASE_LIVE
 * (Turn + 6-slot Pokeball indicators + field countdown pills, leaving sky open).
 */
static void DrawBattleLiveTopStrip(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaBattleUiPacket* pkt) {
	float alpha = ext->hudAnimAlpha;
	bool isWild = (pkt->isWild != 0);
	int fx = 10;
	int maxFx = POKE_EXT_WIDTH - 10;
	char buf[48];

	/* Turn pill */
	snprintf(buf, sizeof(buf), "%s  T%u",
		isWild ? "野生" : (pkt->isDoubles ? "ダブル" : "シングル"),
		(unsigned) (pkt->turnNumber > 0 ? pkt->turnNumber : 1u));
	TryDrawAlphaPill(ext, p, &fx, maxFx, 4, 20, 7, true, 0xDD161A22u, 0xFF64748Bu, 0xFFF3F6F9u, buf, alpha);

	/* Player 6-slot Pokeball tray */
	if (fx + 98 <= maxFx) {
		DrawBox(p, fx, 4, 98, 20,
			ScaleColorAlpha(0xDD141C22u, alpha),
			ScaleColorAlpha(0xFF1E9E76u, alpha), 1);
		DrawPartyBallRow(ext, p, frameImg, pkt->playerBallState, fx + 5, 7, alpha);
		fx += 102;
	}

	/* Opponent 6-slot Pokeball tray (strictly hidden in wild battles) */
	if (!isWild && fx + 120 <= maxFx) {
		DrawLabelBold(ext, p, 7, ScaleColorAlpha(0xFFF6C038u, alpha), "VS",
			fx + 9, 14, mALIGN_HCENTER | mALIGN_VCENTER);
		fx += 20;
		DrawBox(p, fx, 4, 98, 20,
			ScaleColorAlpha(0xDD1E141Au, alpha),
			ScaleColorAlpha(0xFFE62845u, alpha), 1);
		DrawPartyBallRow(ext, p, frameImg, pkt->oppBallState, fx + 5, 7, alpha);
		fx += 102;
	}

	if (pkt->weather > 0 && pkt->weather < 11u) {
		if (pkt->weatherTurns == 0xFFu || pkt->weatherTurns == 0) {
			snprintf(buf, sizeof(buf), "%s ∞", sBattleUiWeatherShort[pkt->weather]);
		} else {
			snprintf(buf, sizeof(buf), "%s %u", sBattleUiWeatherShort[pkt->weather], (unsigned) pkt->weatherTurns);
		}
		TryDrawAlphaPill(ext, p, &fx, maxFx, 4, 20, 7, true, sBattleUiWeatherBg[pkt->weather], 0xFF161A22u, 0xFFFFFFFFu, buf, alpha);
	}
	if (pkt->terrain > 0 && pkt->terrain < 5u) {
		if (pkt->terrainTurns == 0xFFu || pkt->terrainTurns == 0) {
			snprintf(buf, sizeof(buf), "%s ∞", sBattleUiTerrainShort[pkt->terrain]);
		} else {
			snprintf(buf, sizeof(buf), "%s %u", sBattleUiTerrainShort[pkt->terrain], (unsigned) pkt->terrainTurns);
		}
		TryDrawAlphaPill(ext, p, &fx, maxFx, 4, 20, 7, true, sBattleUiTerrainBg[pkt->terrain], 0xFF161A22u, 0xFFFFFFFFu, buf, alpha);
	}
	if (pkt->trickRoomTurns > 0) {
		if (pkt->trickRoomTurns == 0xFFu) {
			snprintf(buf, sizeof(buf), "トリル ∞");
		} else {
			snprintf(buf, sizeof(buf), "トリル %u", (unsigned) pkt->trickRoomTurns);
		}
		TryDrawAlphaPill(ext, p, &fx, maxFx, 4, 20, 7, true, 0xFF6A4CA8u, 0xFF161A22u, 0xFFFFFFFFu, buf, alpha);
	}
	if (pkt->gravityTurns > 0) {
		if (pkt->gravityTurns == 0xFFu) {
			snprintf(buf, sizeof(buf), "重力 ∞");
		} else {
			snprintf(buf, sizeof(buf), "重力 %u", (unsigned) pkt->gravityTurns);
		}
		TryDrawAlphaPill(ext, p, &fx, maxFx, 4, 20, 7, true, 0xFF4F5F9Au, 0xFF161A22u, 0xFFFFFFFFu, buf, alpha);
	}
}

static void DrawBattleUiOverlay(struct GBAPoketopiaExt* ext, mColor* out720x480, size_t outStride) {
	const struct PoketopiaBattleUiPacket* pkt = &ext->battleUiPacket;
	if (!ext->battleUiActive || !pkt->active || pkt->phase == POKE_BATTLE_UI_PHASE_NONE) {
		return;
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

	struct mImage frameImg = {
		.data = out720x480,
		.palette = NULL,
		.width = POKE_EXT_WIDTH,
		.height = POKE_EXT_HEIGHT,
		.stride = (unsigned) outStride,
		.depth = BYTES_PER_PIXEL,
		.palSize = 0,
		.format = mCOLOR_NATIVE,
	};
	struct mPainter painter;
	mPainterInit(&painter, &frameImg);
	painter.blend = true;
	painter.font = ext->font;

	/* Always composite full-time 60fps Stadium HD healthbar plates across LIVE & Command phases. */
	DrawBattleHdHealthbars(ext, &painter, &frameImg, pkt);

	if (pkt->phase == POKE_BATTLE_UI_PHASE_LIVE) {
		/* LIVE / non-input phase: hide bottom command dock so 3x GBA battle textbox shows cleanly. */
		DrawBattleLiveTopStrip(ext, &painter, &frameImg, pkt);
		return;
	}

	bool isWild = (pkt->isWild != 0);
	bool isDoubles = (pkt->isDoubles != 0);
	bool bagOn = (pkt->bagEnabled != 0);
	bool canForfeit = ((pkt->uiFlags & POKE_BATTLE_UI_FLAG_CAN_FORFEIT) != 0);
	bool surrPressed = ((ext->vkeys & POKE_EXT_VKEY_SURRENDER) != 0) || (pkt->surrenderHoldPct > 0);
	bool zlPressed = ((ext->vkeys & POKE_EXT_VKEY_ZL) != 0);
	bool yPressed = ((ext->vkeys & POKE_EXT_VKEY_Y) != 0);
	bool xPressed = ((ext->vkeys & POKE_EXT_VKEY_X) != 0);
	const char* surrenderVerb = isWild ? "逃げる" : "降参";

	/* =====================================================================
	 * 1. Top Stadium Bar (y=0..26, 27px; strictly clears y=30+ double plates)
	 *    Slanted obsidian slabs + 6-slot Pokeball rows + field countdown pills.
	 * ===================================================================== */
	struct mImage* topBarImg = LoadUiSprite(ext, POKE_UI_TOP_BAR_BG);
	if (topBarImg) {
		mImageComposite(&frameImg, topBarImg, 0, 0);
	} else {
		DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, 27, 0xFF161A22u, 0, 0);
		DrawBox(&painter, 0, 24, 360, 2, 0xFF1E9E76u, 0, 0);
		DrawBox(&painter, 360, 24, 360, 2, 0xFFE62845u, 0, 0);
		DrawBox(&painter, 352, 24, 16, 2, 0xFFF6C038u, 0, 0);
		DrawBox(&painter, 0, 26, POKE_EXT_WIDTH, 1, 0xFF0B0E14u, 0, 0);
	}

	if (canForfeit && pkt->surrenderHoldPct > 0) {
		uint8_t pct = (pkt->surrenderHoldPct <= 100u) ? pkt->surrenderHoldPct : 100u;
		DrawSlantedSlab(&painter, 0, 2, 420, 21, 0, -10, 0xFF161A22u, 0xFFF6C038u, 0xFF283040u);
		int fillW = (int) ((406u * pct) / 100u);
		DrawSlantedProgressFill(&painter, 0, 2, 420, 21, 0, -10, fillW, 0xFFE62845u);
		int chipW = DrawUiButtonChip(&painter, 10, 12, "L3/F", POKE_UI_CHIP_PRESSED, true);
		char holdBuf[64];
		snprintf(holdBuf, sizeof(holdBuf), "%s %u%%  %s",
			surrenderVerb, (unsigned) pct,
			(pkt->surrenderMode == 1u) ? "長押しで確定..." : "長押しで確認を開く...");
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, holdBuf, 10 + chipW + 8, 12, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		if (canForfeit) {
			DrawSlantedSlab(&painter, 0, 2, 138, 21, 0, -10, 0xFF161A22u, 0xFFE62845u, 0xFF262D3Bu);
			DrawBox(&painter, 0, 3, 4, 19, 0xFFE62845u, 0, 0);
			int chipW = DrawUiButtonChip(
				&painter, 8, 12, "L3/F",
				surrPressed ? POKE_UI_CHIP_PRESSED : POKE_UI_CHIP_DEFAULT, true);
			char chipBuf[24];
			if (pkt->surrenderMode == 0u) {
				snprintf(chipBuf, sizeof(chipBuf), "%s", surrenderVerb);
			} else {
				snprintf(chipBuf, sizeof(chipBuf), "%s(長押)", surrenderVerb);
			}
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, chipBuf, 8 + chipW + 5, 12, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Format & Turn Slanted Slab */
		char fmtBuf[48];
		snprintf(fmtBuf, sizeof(fmtBuf), "%s T%u",
			isDoubles ? "ダブル" : (isWild ? "野生" : "シングル"),
			(unsigned) (pkt->turnNumber > 0 ? pkt->turnNumber : 1u));
		DrawSlantedSlab(&painter, 140, 2, 86, 21, -10, -10, 0xFF1D2330u, 0xFF64748Bu, 0xFF2F384Cu);
		DrawLabelBold(ext, &painter, 7, 0xFFF3F6F9u, fmtBuf, 178, 12, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Player 6-Slot Pokeball Row */
		DrawSlantedSlab(&painter, 228, 2, 106, 21, -10, -10, 0xFF141E24u, 0xFF1E9E76u, 0xFF203038u);
		DrawPartyBallRow(ext, &painter, &frameImg, pkt->playerBallState, 232, 5, 1.0f);

		/* Opponent 6-Slot Pokeball Row (strictly hidden in wild battles) */
		int nextX = 338;
		if (!isWild) {
			DrawLabelBold(ext, &painter, 7, 0xFFF6C038u, "VS", 342, 12, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawSlantedSlab(&painter, 356, 2, 106, 21, -10, -10, 0xFF22161Cu, 0xFFE62845u, 0xFF332028u);
			DrawPartyBallRow(ext, &painter, &frameImg, pkt->oppBallState, 360, 5, 1.0f);
			nextX = 466;
		}

		/* Compact active weather / terrain / room pills inside remaining top bar space */
		int pillMaxX = 574;
		char fBuf[28];
		if (pkt->weather > 0 && pkt->weather < 11u) {
			if (pkt->weatherTurns == 0xFFu || pkt->weatherTurns == 0) {
				snprintf(fBuf, sizeof(fBuf), "%s∞", sBattleUiWeatherShort[pkt->weather]);
			} else {
				snprintf(fBuf, sizeof(fBuf), "%s%u", sBattleUiWeatherShort[pkt->weather], (unsigned) pkt->weatherTurns);
			}
			TryDrawAlphaPill(ext, &painter, &nextX, pillMaxX, 4, 17, 6, true,
				sBattleUiWeatherBg[pkt->weather], 0xFF161A22u, 0xFFFFFFFFu, fBuf, 1.0f);
		}
		if (pkt->terrain > 0 && pkt->terrain < 5u) {
			if (pkt->terrainTurns == 0xFFu || pkt->terrainTurns == 0) {
				snprintf(fBuf, sizeof(fBuf), "%s∞", sBattleUiTerrainShort[pkt->terrain]);
			} else {
				snprintf(fBuf, sizeof(fBuf), "%s%u", sBattleUiTerrainShort[pkt->terrain], (unsigned) pkt->terrainTurns);
			}
			TryDrawAlphaPill(ext, &painter, &nextX, pillMaxX, 4, 17, 6, true,
				sBattleUiTerrainBg[pkt->terrain], 0xFF161A22u, 0xFFFFFFFFu, fBuf, 1.0f);
		}
		if (pkt->trickRoomTurns > 0) {
			if (pkt->trickRoomTurns == 0xFFu) {
				snprintf(fBuf, sizeof(fBuf), "TR∞");
			} else {
				snprintf(fBuf, sizeof(fBuf), "TR%u", (unsigned) pkt->trickRoomTurns);
			}
			TryDrawAlphaPill(ext, &painter, &nextX, pillMaxX, 4, 17, 6, true,
				0xFF6A4CA8u, 0xFF161A22u, 0xFFFFFFFFu, fBuf, 1.0f);
		}
	}

	/* Top-Right Slanted [ZL] 場の状態 Slab */
	DrawSlantedSlab(&painter, 580, 2, 140, 21, -10, 0, 0xFF161A22u, 0xFF1E9E76u, 0xFF262D3Bu);
	{
		int zlW = DrawUiButtonChip(
			&painter, 592, 12, "ZL",
			zlPressed ? POKE_UI_CHIP_PRESSED : POKE_UI_CHIP_DEFAULT, true);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "場の状態", 592 + zlW + 6, 12, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* =====================================================================
	 * 2. Bottom Stadium Command Dock (y=336..479, 144px; pixel-locked)
	 *    Nano Banana carbon/light-beam texture + large Pokeball watermark.
	 * ===================================================================== */
	struct mImage* dockBgImg = LoadUiSprite(ext, POKE_UI_DOCK_BG);
	if (dockBgImg) {
		mImageComposite(&frameImg, dockBgImg, 0, 336);
	} else {
		/* Safe dark obsidian carbon fallback when dock_bg.png is missing */
		DrawBox(&painter, 0, 336, POKE_EXT_WIDTH, 120, 0xFF161A22u, 0, 0);
		for (int sy = 340; sy < 456; sy += 8) {
			DrawBox(&painter, 0, sy, POKE_EXT_WIDTH, 2, 0xFF1C222Eu, 0, 0);
		}
		DrawBox(&painter, 0, 336, POKE_EXT_WIDTH, 1, 0xFF465266u, 0, 0);
		DrawBox(&painter, 0, 337, 360, 1, 0xFF1E9E76u, 0, 0);
		DrawBox(&painter, 360, 337, 360, 1, 0xFFE62845u, 0, 0);
		DrawBox(&painter, 350, 337, 20, 1, 0xFFF6C038u, 0, 0);
	}

	/* Large semi-transparent geometric Pokeball watermark strictly clipped to dock */
	struct mImage* wmImg = LoadUiSprite(ext, POKE_UI_WATERMARK_BALL);
	if (wmImg) {
		CompositeImageAlphaClipped(&frameImg, wmImg, 286, 338, 0, 336, POKE_EXT_WIDTH, 120, 0.13f);
	}

	const char* footerText = "[十字] 選択  [A] 決定  [ZL] 場の状態";
	uint8_t actSlot = (pkt->actingSlot < 2u) ? pkt->actingSlot : 0u;
	const struct PoketopiaBattleUiSlot* actMon = &pkt->battlers[actSlot];

	if (pkt->phase == POKE_BATTLE_UI_PHASE_ACTION) {
		/*
		 * Sun/Moon-style Asymmetric Action Dock:
		 * - Duplicate HP bar, name, Lv, and redundant subtitles removed.
		 * - Held item (24x24 icon + name) and effective ability consolidated into
		 *   a sleek center-top context strip (x=236, y=340, w=210, h=53).
		 * - FIGHT right anchor (x=454, y=340, w=256, h=111) stays 100% FIXED across
		 *   Battle Mode, Normal Trainer Mode, and Normal Wild Mode.
		 */
		bool fFight = (pkt->actionCursor == 0u);
		bool fBag = (pkt->actionCursor == 1u);
		bool fMon = (pkt->actionCursor == 2u);
		bool fRun = (pkt->actionCursor == 3u);

		/* Center-Top Slim Acting Context Strip (Held Item + Ability only) */
		{
			int cx = 236, cy = 340, cw = 210, ch = 53;
			DrawRoundedRectFill(&painter, cx, cy, cw, ch, 6, 0xEE161A22u);
			DrawRoundedRectBorder(&painter, cx, cy, cw, ch, 6, 0xFF424E62u, 1);
			DrawBox(&painter, cx + 1, cy + 5, 3, ch - 10, 0xFF1E9E76u, 0, 0);

			int textX = cx + 10;
			if (actMon->heldItem != 0) {
				struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, actMon->heldItem);
				if (itemImg) {
					mImageComposite(&frameImg, itemImg, cx + 8, cy + 14);
					textX = cx + 36;
				}
			}
			char itemBuf[32], abBuf[32], line1[48], line2[48];
			const char* itemName = (actMon->heldItem != 0)
				? LookupName(itTable, sItemNamesFallback,
					sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
					actMon->heldItem, itemBuf, sizeof(itemBuf), "ITEM")
				: "なし";
			const char* abName = (pkt->actingAbility != 0)
				? LookupName(abTable, sAbilityNamesFallback,
					sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
					pkt->actingAbility, abBuf, sizeof(abBuf), "ABILITY")
				: "---";
			snprintf(line1, sizeof(line1), "持 %s", itemName);
			snprintf(line2, sizeof(line2), "特 %s", abName);
			int maxW = cx + cw - textX - 6;
			int pt1 = 8;
			while (pt1 > 6 && TextWidthPxBold(ext, &painter, pt1, line1) > maxW) {
				pt1--;
			}
			int pt2 = 8;
			while (pt2 > 6 && TextWidthPxBold(ext, &painter, pt2, line2) > maxW) {
				pt2--;
			}
			DrawLabelBold(ext, &painter, pt1, 0xFFF3F6F9u, line1, textX, cy + 16, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabelBold(ext, &painter, pt2, 0xFF5CE0B2u, line2, textX, cy + 37, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Top-Left: Emerald POKEMON ([Y] chip + 3D Pokeball emblem) */
		DrawStadiumActionButton(ext, &painter, &frameImg,
			10, 340, 218, 53,
			"ポケモン", POKE_UI_EMBLEM_POKEMON,
			0xFF1E9E76u, 0xFF12664Cu, 0xFF74E8C0u,
			fMon, "Y", yPressed, 13);

		/* Bottom-Left: Gold BAG ([X] chip + Satchel emblem; hidden in Battle Mode) */
		if (bagOn) {
			DrawStadiumActionButton(ext, &painter, &frameImg,
				10, 398, 218, 53,
				"バッグ", POKE_UI_EMBLEM_BAG,
				0xFFE6A81Eu, 0xFFB07210u, 0xFFFFE27Cu,
				fBag, "X", xPressed, 13);
		}

		/* Center-Bottom: Cobalt RUN (Dash emblem; Normal Wild battles only) */
		if (bagOn && isWild) {
			DrawStadiumActionButton(ext, &painter, &frameImg,
				236, 398, 210, 53,
				"逃げる", POKE_UI_EMBLEM_RUN,
				0xFF2B74E4u, 0xFF1A4AA8u, 0xFF84C2FFu,
				fRun, NULL, false, 13);
		} else if (pkt->canCancelPartner) {
			/* Doubles 2nd battler subtle back-to-partner cue in open bottom-center */
			DrawRoundedRectFill(&painter, 236, 418, 210, 30, 6, 0xCC161A22u);
			DrawRoundedRectBorder(&painter, 236, 418, 210, 30, 6, 0xFF424E62u, 1);
			DrawUiChipGuide(&painter, "[B] 1体目へ戻る", 244, 433, 438, 0xFFD0DCEAu, 7, mALIGN_HCENTER, NULL, NULL);
		}

		/* Right-Edge Fixed Anchor: Largest Crimson FIGHT (100% locked across ALL modes) */
		DrawStadiumActionButton(ext, &painter, &frameImg,
			454, 340, 256, 111,
			"戦う", POKE_UI_EMBLEM_FIGHT,
			0xFFE62845u, 0xFFA4142Cu, 0xFFFF8298u,
			fFight, NULL, false, 20);

		if (!bagOn) {
			footerText = pkt->canCancelPartner
				? (canForfeit
					? "[◀/▶] 選択  [A] 決定  [Y] ポケモン  [B] 1体目へ戻る  [ZL] 場の状態  [L3/F] 降参"
					: "[◀/▶] 選択  [A] 決定  [Y] ポケモン  [B] 1体目へ戻る  [ZL] 場の状態")
				: (canForfeit
					? (isWild
						? "[◀/▶] 選択  [A] 決定  [Y] ポケモン  [ZL] 場の状態  [L3/F] 逃げる"
						: "[◀/▶] 選択  [A] 決定  [Y] ポケモン  [ZL] 場の状態  [L3/F] 降参")
					: "[◀/▶] 選択  [A] 決定  [Y] ポケモン  [ZL] 場の状態");
		} else if (!isWild) {
			footerText = pkt->canCancelPartner
				? (canForfeit
					? "[十字] 選択  [A] 決定  [Y] 交代  [X] バッグ  [B] 1体目  [ZL] 場の状態  [L3/F] 降参"
					: "[十字] 選択  [A] 決定  [Y] 交代  [X] バッグ  [B] 1体目  [ZL] 場の状態")
				: (canForfeit
					? "[十字] 選択  [A] 決定  [Y] 交代  [X] バッグ  [ZL] 場の状態  [L3/F] 降参"
					: "[十字] 選択  [A] 決定  [Y] 交代  [X] バッグ  [ZL] 場の状態");
		} else {
			footerText = (pkt->uiFlags & POKE_BATTLE_UI_FLAG_LAST_BALL_OK)
				? "[十字] 選択  [A] 決定  [Y] 交代  [X] バッグ  [R] ボール  [ZL] 場の状態  [L3/F] 逃げる"
				: "[十字] 選択  [A] 決定  [Y] 交代  [X] バッグ  [ZL] 場の状態  [L3/F] 逃げる";
		}
	} else if (pkt->phase == POKE_BATTLE_UI_PHASE_MOVE) {
		/*
		 * SwSh-Style 2-Zone Slanted-Cut Move Cards in equal 2x2 grid:
		 *   x = 10 / 266, y = 340 / 398, each 248x53.
		 */
		bool opp0Hidden = (pkt->battlers[2].typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);
		for (unsigned m = 0; m < 4u; ++m) {
			const struct PoketopiaBattleUiMove* mv = &pkt->moves[m];
			int col = (int) (m & 1u);
			int row = (int) (m >> 1);
			int mx = 10 + col * 256;
			int my = 340 + row * 58;
			bool focused = (m == pkt->moveCursor);
			char mvBuf[48];
			const char* mvName = (mv->move != 0)
				? LookupName(mvTable, sMoveNamesFallback,
					sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
					mv->move, mvBuf, sizeof(mvBuf), "MOVE")
				: "---";
			DrawSwshMoveCard(ext, &painter, &frameImg, mv, mvName, mx, my, focused,
				!isDoubles, mv->effVsOpp0, opp0Hidden);
		}

		/* Right Stadium Panel: Multi-Gimmick Icon Tiles & Public Matchup (x=522..710, y=340..451) */
		int gx = 522, gy = 340, gw = 188, gh = 111;
		DrawRoundedRectFill(&painter, gx, gy, gw, gh, 6, 0xEE161A22u);
		DrawRoundedRectBorder(&painter, gx, gy, gw, gh, 6,
			pkt->gimmickArmed ? 0xFFF6C038u : 0xFF4A566Cu, 2);
		DrawBox(&painter, gx + 2, gy + 2, gw - 4, 21, 0xFF222A38u, 0, 0);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "ギミック / 相性", gx + 9, gy + 12, mALIGN_LEFT | mALIGN_VCENTER);

		uint8_t candList[5];
		unsigned candCount = 0;
		for (uint8_t g = 1u; g <= 5u; ++g) {
			if ((pkt->usableGimmickMask & (1u << g)) != 0) {
				candList[candCount++] = g;
			}
		}
		if (candCount == 0 && pkt->selectedGimmick >= 1u && pkt->selectedGimmick <= 5u) {
			candList[candCount++] = pkt->selectedGimmick;
		}
		if (candCount > 1u) {
			char cntBuf[16];
			snprintf(cntBuf, sizeof(cntBuf), "%u候補", candCount);
			DrawLabelBold(ext, &painter, 7, 0xFFF6C038u, cntBuf, gx + gw - 8, gy + 12, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		if (candCount == 0) {
			DrawRoundedRectFill(&painter, gx + 7, gy + 28, gw - 14, 34, 4, 0xFF1E2430u);
			DrawLabel(&painter, 7, 0xFF94A3B8u, "使用可能ギミック: なし", gx + gw / 2, gy + 45, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			int tileGap = 4;
			int availW = gw - 14 - (int) (candCount - 1u) * tileGap;
			int tileW = availW / (int) candCount;
			for (unsigned c = 0; c < candCount; ++c) {
				uint8_t g = candList[c];
				bool isSel = (g == pkt->selectedGimmick);
				bool isArmed = (isSel && pkt->gimmickArmed != 0);
				int px = gx + 7 + (int) c * (tileW + tileGap);
				int py = gy + 26;
				int ph = 42;
				uint32_t bg = isArmed ? 0xFFF6C038u : (isSel ? 0xFF2B3548u : 0xFF1D2330u);
				uint32_t bd = isArmed ? 0xFFF06824u : (isSel ? 0xFFF06824u : 0xFF4A566Cu);
				uint32_t fg = isArmed ? 0xFF201400u : (isSel ? 0xFFFFFFFFu : 0xFFB8C4D4u);
				DrawRoundedRectFill(&painter, px, py, tileW, ph, 4, bg);
				DrawRoundedRectBorder(&painter, px, py, tileW, ph, 4, bd, isSel ? 2 : 1);
				DrawGimmickIconSprite(ext, &painter, &frameImg, g, px + tileW / 2 - 12, py + 2);

				const char* shortG = "ギミック";
				if (g == 1u) shortG = "メガ";
				else if (g == 2u) shortG = "UB";
				else if (g == 3u) shortG = "Zワザ";
				else if (g == 4u) shortG = "ダイマ";
				else if (g == 5u) shortG = "テラス";
				char gDisp[24];
				snprintf(gDisp, sizeof(gDisp), "%s%s", isArmed ? "★" : "", shortG);
				DrawLabelBold(ext, &painter, (candCount >= 3u) ? 6 : 7, fg, gDisp,
					px + tileW / 2, py + 34, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		const struct PoketopiaBattleUiMove* fm = &pkt->moves[(pkt->moveCursor < 4u) ? pkt->moveCursor : 0u];
		bool opp0Present = ((pkt->battlers[2].flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0);
		bool opp1Present = (isDoubles && (pkt->battlers[3].flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0);
		if (opp0Present) {
			uint32_t ec = 0xFF94A3B8u;
			bool hidden = (pkt->battlers[2].typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);
			const char* el = BattleUiEffLabelStadium(fm->effVsOpp0, hidden, &ec);
			char line[48];
			snprintf(line, sizeof(line), "%s: %s", isDoubles ? "対 相手左" : "相性", el);
			DrawLabelBold(ext, &painter, 7, ec, line, gx + 9, gy + 79, mALIGN_LEFT | mALIGN_VCENTER);
		}
		if (opp1Present) {
			uint32_t ec = 0xFF94A3B8u;
			bool hidden = (pkt->battlers[3].typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);
			const char* el = BattleUiEffLabelStadium(fm->effVsOpp1, hidden, &ec);
			char line[48];
			snprintf(line, sizeof(line), "対 相手右: %s", el);
			DrawLabelBold(ext, &painter, 7, ec, line, gx + 9, gy + 97, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			static const char* const sTargetLabels[6] = {
				"対象: 単体  [L]詳細", "対象: 相手全体  [L]詳細", "対象: 全体  [L]詳細",
				"対象: 自分  [L]詳細", "対象: 味方/自分  [L]詳細", "対象: 場全体  [L]詳細"
			};
			uint8_t tc = (fm->targetClass < 6u) ? fm->targetClass : 0u;
			DrawLabel(&painter, 7, 0xFFB4C2D4u, sTargetLabels[tc], gx + 9, gy + 97, mALIGN_LEFT | mALIGN_VCENTER);
		}

		if (candCount > 1u) {
			footerText = "[十字] 技選択  [A] 決定  [B] 戻る  [START] ギミック  [R/SEL] 候補切替  [L] 技詳細  [ZL] 場の状態";
		} else if (candCount == 1u) {
			footerText = canForfeit
				? "[十字] 技選択  [A] 決定  [B] 戻る  [START] ギミック  [L] 技詳細  [ZL] 場の状態  [L3/F] 降参"
				: "[十字] 技選択  [A] 決定  [B] 戻る  [START] ギミック  [L] 技詳細  [ZL] 場の状態";
		} else {
			footerText = canForfeit
				? "[十字] 技選択  [A] 決定  [B] 戻る  [L] 技詳細  [ZL] 場の状態  [L3/F] 降参"
				: "[十字] 技選択  [A] 決定  [B] 戻る  [L] 技詳細  [ZL] 場の状態";
		}
	} else {
		/* Target Select Phase (TARGET_SINGLE / TARGET_MULTI / TARGET_ALL_FIELD) — Stadium Scheme C */
		const struct PoketopiaBattleUiMove* fm = &pkt->moves[(pkt->moveCursor < 4u) ? pkt->moveCursor : 0u];
		DrawRoundedRectFill(&painter, 10, 340, 224, 111, 6, 0xF5F6F9FCu);
		DrawRoundedRectBorder(&painter, 10, 340, 224, 111, 6, 0xFF161A22u, 2);

		char mvBuf[48];
		const char* mvName = LookupName(mvTable, sMoveNamesFallback,
			sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
			fm->move, mvBuf, sizeof(mvBuf), "MOVE");
		int tNamePt = 10;
		while (tNamePt > 7 && TextWidthPxBold(ext, &painter, tNamePt, mvName) > 176) {
			tNamePt--;
		}
		DrawCircularTypeIcon(ext, &painter, &frameImg, fm->type, 18, 354);
		DrawLabel(&painter, 7, 0xFF525E70u, "対象を選択", 50, 355, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, tNamePt, 0xFF161A22u, mvName, 50, 374, mALIGN_LEFT | mALIGN_VCENTER);
		DrawCategoryIconSprite(ext, &painter, &frameImg, fm->category, 18, 395);

		if (pkt->gimmickArmed && pkt->selectedGimmick >= 1u && pkt->selectedGimmick <= 5u) {
			char gTmp[24], gDisp[32];
			const char* gRaw = BattleUiGimmickLabel(pkt->selectedGimmick, pkt->actingTeraType, gTmp, sizeof(gTmp));
			snprintf(gDisp, sizeof(gDisp), "★%s", gRaw);
			DrawRoundedRectFill(&painter, 48, 393, 176, 20, 4, 0xFFF6C038u);
			DrawRoundedRectBorder(&painter, 48, 393, 176, 20, 4, 0xFFF06824u, 1);
			DrawLabelBold(ext, &painter, 7, 0xFF201400u, gDisp, 136, 403, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		DrawUiChipGuide(&painter, "[A] この対象へ攻撃", 18, 434, 226, 0xFF161A22u, 7, mALIGN_LEFT, NULL, NULL);

		/* 2x2 Field Target Map: Top=[2:OppL, 3:OppR], Bottom=[0:PlayerL, 1:PlayerR] */
		static const uint8_t sGridSlots[4] = { 2u, 3u, 0u, 1u };
		static const char* const sSlotTags[4] = { "相手左", "相手右", "自分左", "自分右" };
		for (unsigned idx = 0; idx < 4u; ++idx) {
			uint8_t sl = sGridSlots[idx];
			const struct PoketopiaBattleUiSlot* sv = &pkt->battlers[sl];
			int gx = 242 + (int) (idx & 1u) * 236;
			int gy = 340 + (int) (idx >> 1) * 58;
			int gw = 232;
			int gh = 53;
			bool targeted = ((pkt->targetMask & (1u << sl)) != 0);
			bool present = ((sv->flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0 && sv->species != 0);
			bool isOpp = (sl >= 2u);

			uint32_t cardFill = targeted ? 0xFFFFF8DFu : (present ? 0xFFF6F9FCu : 0xCC1E2430u);
			uint32_t cardBd = targeted ? 0xFFF06824u : (present ? 0xFF161A22u : 0xFF3A4456u);
			DrawRoundedRectFill(&painter, gx, gy, gw, gh, 6, cardFill);
			DrawRoundedRectBorder(&painter, gx, gy, gw, gh, 6, cardBd, targeted ? 3 : 2);
			if (present) {
				uint32_t stripe = targeted ? 0xFFF06824u : (isOpp ? 0xFFE62845u : 0xFF1E9E76u);
				DrawBox(&painter, gx + 3, gy + 4, 5, gh - 8, stripe, 0, 0);
			}

			if (!present) {
				DrawLabel(&painter, 7, 0xFF6B778Cu, sSlotTags[idx], gx + gw / 2, gy + gh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
				continue;
			}

			uint16_t spDisp = ResolveBattleUiSpriteSpecies(sv);
			struct mImage* iconImg = LoadCachedSprite(ext, POKE_SPRITE_ICON, spDisp);
			if (iconImg) {
				mImageComposite(&frameImg, iconImg, gx + 12, gy + 10);
			}
			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback,
				sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				sv->species, spBuf, sizeof(spBuf), "MON");
			DrawLabelBold(ext, &painter, 8, 0xFF161A22u, spName, gx + 48, gy + 18, mALIGN_LEFT | mALIGN_VCENTER);

			char sub[32];
			if (!isOpp) {
				snprintf(sub, sizeof(sub), "%s  HP %u/%u", sSlotTags[idx], (unsigned) sv->hp, (unsigned) sv->maxHp);
			} else {
				snprintf(sub, sizeof(sub), "%s  HP %u%%", sSlotTags[idx], (unsigned) sv->hpPercent);
			}
			DrawLabel(&painter, 7, 0xFF4A5568u, sub, gx + 48, gy + 36, mALIGN_LEFT | mALIGN_VCENTER);

			if (isOpp) {
				uint8_t eff = (sl == 2u) ? fm->effVsOpp0 : fm->effVsOpp1;
				bool hidden = (sv->typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);
				if (eff != POKE_EFF_NONE || hidden) {
					DrawBattleEffChip(&painter, gx + gw - 48, gy + 18, 42, 16, eff, hidden);
				}
			} else if (targeted) {
				DrawRoundedRectFill(&painter, gx + gw - 52, gy + 18, 46, 16, 4, 0xFFF06824u);
				DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "対象", gx + gw - 29, gy + 26, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		footerText = canForfeit
			? "[十字] 対象切替  [A] 攻撃確定  [B] 戻る  [ZL] 場の状態  [L3/F] 降参"
			: "[十字] 対象切替  [A] 攻撃確定  [B] 戻る  [ZL] 場の状態";
	}

	/* Dim bottom dock cleanly whenever input is temporarily blocked (anim / fade). */
	if ((pkt->uiFlags & (POKE_BATTLE_UI_FLAG_DOING_ANIM | POKE_BATTLE_UI_FLAG_FADING)) != 0) {
		DrawBox(&painter, 0, 336, POKE_EXT_WIDTH, 120, 0x8810141Cu, 0, 0);
	}

	/* Bottom Obsidian Stadium Footer Strip (y=456..479, 24px height for 16px unified chips) */
	DrawBox(&painter, 0, 456, POKE_EXT_WIDTH, 24, 0xFF12161Eu, 0, 0);
	DrawBox(&painter, 0, 456, POKE_EXT_WIDTH, 1, 0xFF3E4A5Eu, 0, 0);
	DrawUiChipGuide(
		&painter, footerText, 12, 468, POKE_EXT_WIDTH - 12,
		0xFFE2EAF4u, 7, mALIGN_LEFT,
		surrPressed ? "L3/F" : (zlPressed ? "ZL" : (yPressed ? "Y" : (xPressed ? "X" : NULL))),
		NULL);

	/* =====================================================================
	 * 3. Surrender Confirmation Dialog Modal (Fixed Left=YES / Right=NO)
	 *    - Initial cursor 0 (unselected): neither button highlighted, A disabled
	 *    - Cursor 1 (Left = はい): ONLY はい turns crimson warning (#E62845)!
	 *    - Cursor 2 (Right = いいえ): calm non-warning focus (NO warning color)
	 * ===================================================================== */
	if (canForfeit && pkt->surrenderDialogOpen != 0) {
		DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xB80B0E14u, 0, 0);

		int dx = 152, dy = 138, dw = 416, dh = 204;
		DrawRoundedRectFill(&painter, dx + 3, dy + 4, dw, dh, 8, 0xAA06080Cu);
		DrawRoundedRectFill(&painter, dx, dy, dw, dh, 8, 0xFFF3F6F9u);
		DrawRoundedRectBorder(&painter, dx, dy, dw, dh, 8, 0xFF161A22u, 3);
		DrawBox(&painter, dx + 3, dy + 3, dw - 6, 36, 0xFF161A22u, 0, 0);
		DrawSlantedSlab(&painter, dx + 3, dy + 3, 20, 36, 0, -8, 0xFFE62845u, 0, 0);
		DrawBox(&painter, dx + 3, dy + 39, dw - 6, 2, 0xFFE62845u, 0, 0);

		DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu,
			isWild ? "逃げる確認" : "降参の確認",
			dx + 30, dy + 21, mALIGN_LEFT | mALIGN_VCENTER);

		DrawLabelBold(ext, &painter, 12, 0xFF161A22u,
			isWild ? "野生のポケモンから逃げますか？" : "この対戦を降参しますか？",
			dx + dw / 2, dy + 72, mALIGN_HCENTER | mALIGN_VCENTER);

		const char* dlgFoot = "[◀] はい  [▶] いいえ  [B] キャンセル  [A] 無効";
		const char* dlgDisTok = "A";
		if (pkt->surrenderCursor == 1u) {
			DrawUiChipGuide(
				&painter,
				isWild ? "「はい」を選択中 —  [A] で逃げます" : "「はい」を選択中 —  [A] で降参を実行します",
				dx + 16, dy + 101, dx + dw - 16, 0xFFD91E3Cu, 8, mALIGN_HCENTER, NULL, NULL);
			dlgFoot = isWild
				? "[◀/▶] 切替  [A] 逃げる  [B] キャンセル"
				: "[◀/▶] 切替  [A] 降参する  [B] キャンセル";
			dlgDisTok = NULL;
		} else if (pkt->surrenderCursor == 2u) {
			DrawUiChipGuide(
				&painter,
				"「いいえ」を選択中 —  [A/B] で戻ります",
				dx + 16, dy + 101, dx + dw - 16, 0xFF1E9E76u, 8, mALIGN_HCENTER, NULL, NULL);
			dlgFoot = "[◀/▶] 切替  [A/B] キャンセル";
			dlgDisTok = NULL;
		} else {
			DrawLabel(&painter, 8, 0xFF525E70u,
				"左右キーで「はい」または「いいえ」を選んでください",
				dx + dw / 2, dy + 101, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		int yx = dx + 28, yy = dy + 122, bw = 168, bh = 46;
		int nx = dx + 220, ny = dy + 122;

		/* LEFT = はい (highlighted in crimson warning #E62845 ONLY when cursor == 1) */
		if (pkt->surrenderCursor == 1u) {
			DrawRoundedRectFill(&painter, yx, yy, bw, bh, 6, 0xFFE62845u);
			DrawRoundedRectBorder(&painter, yx, yy, bw, bh, 6, 0xFFF6C038u, 3);
			DrawLabelBold(ext, &painter, 12, 0xFFFFFFFFu, "▶ はい", yx + bw / 2, yy + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawRoundedRectFill(&painter, yx, yy, bw, bh, 6, 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, yx, yy, bw, bh, 6, 0xFF94A3B8u, 2);
			DrawLabelBold(ext, &painter, 12, 0xFF161A22u, "はい", yx + bw / 2, yy + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* RIGHT = いいえ (calm non-warning emerald focus when cursor == 2; NO warning color) */
		if (pkt->surrenderCursor == 2u) {
			DrawRoundedRectFill(&painter, nx, ny, bw, bh, 6, 0xFFE2F5EDu);
			DrawRoundedRectBorder(&painter, nx, ny, bw, bh, 6, 0xFF1E9E76u, 3);
			DrawLabelBold(ext, &painter, 12, 0xFF161A22u, "▶ いいえ", nx + bw / 2, ny + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawRoundedRectFill(&painter, nx, ny, bw, bh, 6, 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, nx, ny, bw, bh, 6, 0xFF94A3B8u, 2);
			DrawLabelBold(ext, &painter, 12, 0xFF161A22u, "いいえ", nx + bw / 2, ny + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		DrawBox(&painter, dx + 3, dy + dh - 28, dw - 6, 25, 0xFF222834u, 0, 0);
		DrawUiChipGuide(
			&painter, dlgFoot,
			dx + 12, dy + dh - 16, dx + dw - 12,
			0xFFE2EAF4u, 7, mALIGN_HCENTER, NULL, dlgDisTok);
	}
}

void GBAPoketopiaRenderFrame(struct GBA* gba, const mColor* native240x160, mColor* out720x480, size_t outStride) {
	if (!out720x480 || outStride < POKE_EXT_WIDTH) {
		return;
	}
	struct GBAPoketopiaExt* ext = &gba->poketopia;
	if (ext->overlayActive) {
		if (ext->dirty || ext->vkeys != ext->lastRenderedVkeys || !ext->canvas) {
			if (ext->activeScreen == POKE_EXT_CMD_TEAM_EDITOR_V1) {
				RenderTeamEditorOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_STATUS_EDITOR_V1) {
				RenderStatusEditorOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_MOVE_EDITOR_V1) {
				RenderMoveEditorOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_BATTLE_HUD_V1) {
				RenderBattleHudOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_COLOSSEUM_V1) {
				RenderColosseumOverlay(ext);
			} else {
				RenderTeamPreviewOverlay(ext);
			}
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

	if (ext->battleUiActive && ext->battleUiPacket.active && ext->battleUiPacket.phase != POKE_BATTLE_UI_PHASE_NONE) {
		UpdateBattleHudAnimState(ext);

		if (ext->battleUiPacket.phase == POKE_BATTLE_UI_PHASE_LIVE) {
			/* Exact 3x upscale of full 240x160 GBA frame (preserves GBA battle message box at y=336..479). */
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
			/* Composite full-time HD healthbar plates and slim top field strip (HPT6 suppressed). */
			DrawBattleUiOverlay(ext, out720x480, outStride);
			return;
		}

		/*
		 * Command phases (ACTION / MOVE / TARGET):
		 * Pixel-locked 3x upscale of GBA arena rows [0..111] -> outY [0..335]
		 * (zero vertical jump vs PHASE_LIVE!), with the 144px HD Command Dock at [336..479].
		 */
		for (unsigned srcY = 0u; srcY < 112u; ++srcY) {
			unsigned dstY = srcY * 3u;
			const mColor* srcRow = native240x160 + srcY * GBA_VIDEO_HORIZONTAL_PIXELS;
			mColor* dstRow0 = out720x480 + dstY * outStride;
			for (unsigned x = 0; x < GBA_VIDEO_HORIZONTAL_PIXELS; ++x) {
				mColor px = srcRow[x];
				dstRow0[x * 3u + 0u] = px;
				dstRow0[x * 3u + 1u] = px;
				dstRow0[x * 3u + 2u] = px;
			}
			memcpy(dstRow0 + outStride, dstRow0, POKE_EXT_WIDTH * sizeof(mColor));
			memcpy(dstRow0 + outStride * 2u, dstRow0, POKE_EXT_WIDTH * sizeof(mColor));
		}

		/* Composite HD healthbar plates, slanted top HUD bar, command dock, and optional modal. */
		DrawBattleUiOverlay(ext, out720x480, outStride);
		return;
	}

	ext->hudLastVisibleMask = 0;
	ext->hudAnimAlpha = 1.0f;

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

	/* Overlay Champions-style live Doubles opponent HP% badges when active. */
	DrawBattleLiveBadges(ext, out720x480, outStride, 0);
}
