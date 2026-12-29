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
#include <mgba/internal/gba/poketopia_ai_select.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/memory.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#if defined(__linux__)
#include <dirent.h>
#include <dlfcn.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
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
	POKE_SPRITE_BALL,
};

/*
 * Static catalog of authored Stadium UI PNG sprites (HPT8 Battle HUD +
 * HPT3/HPT4 Stadium Data Lab Editors) loaded lazily from <assetsDir>/ui/.
 * Every consumer falls back cleanly to code-drawn primitives when
 * LoadUiSprite() returns NULL.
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
	/* Stadium Data Lab Editor assets (HPT3 Status Editor & HPT4 Move Editor) */
	POKE_UI_EDITOR_BG,
	POKE_UI_EDITOR_HEADER_BG,
	POKE_UI_EDITOR_FOOTER_BG,
	POKE_UI_EDITOR_LEFT_CARD,
	POKE_UI_EDITOR_RIGHT_PANEL,
	POKE_UI_RADAR_HEX_BG,
	POKE_UI_MON_PEDESTAL,
	POKE_UI_MON_PEDESTAL_SM,
	POKE_UI_EMBLEM_STATUS,
	POKE_UI_EMBLEM_MOVES,
	POKE_UI_EDITOR_TAB_IDLE,
	POKE_UI_EDITOR_TAB_ACTIVE,
	POKE_UI_EDITOR_TAB_CAT_IDLE,
	POKE_UI_EDITOR_TAB_CAT_ACTIVE,
	POKE_UI_MOVE_SLOT_CARD,
	POKE_UI_MOVE_SLOT_FOCUS,
	POKE_UI_STAT_BAR_FRAME,
	POKE_UI_TOTAL_BAR_FRAME,
	POKE_UI_TAB_ICON_EV,
	POKE_UI_TAB_ICON_IV,
	POKE_UI_TAB_ICON_TRAITS,
	POKE_UI_TAB_ICON_GIMMICK,
	POKE_UI_ICON_LOCK,
	POKE_UI_ICON_SHINY,
	POKE_UI_ICON_HEART,
	POKE_UI_ICON_GENDER_M,
	POKE_UI_ICON_GENDER_F,
	/* Rich Battle HUD assets (HPT8 full-time HUD/dock + HPT5 [ZL] battle status) */
	POKE_UI_HPT5_BG,
	POKE_UI_BATTLE_DOCK_PLATE,
	POKE_UI_BATTLE_BTN_FIGHT,
	POKE_UI_BATTLE_BTN_POKEMON,
	POKE_UI_BATTLE_BTN_BAG,
	POKE_UI_BATTLE_BTN_RUN,
	POKE_UI_EMBLEM_BATTLE_HUD,
	POKE_UI_EMBLEM_SURRENDER,
	POKE_UI_BATTLE_TARGET_RETICLE,
	POKE_UI_HP_RICH_PLAYER_SINGLE,
	POKE_UI_HP_RICH_OPP_SINGLE,
	POKE_UI_HP_RICH_PLAYER_DOUBLE,
	POKE_UI_HP_RICH_OPP_DOUBLE,
	POKE_UI_BATTLE_TOP_BAR_RICH,
	POKE_UI_BATTLE_FOOTER_RICH,
	POKE_UI_BATTLE_CTX_STRIP,
	POKE_UI_BATTLE_GIMMICK_PANEL,
	POKE_UI_BATTLE_GIMMICK_HALO,
	POKE_UI_BATTLE_MOVE_CARD_RICH,
	POKE_UI_BATTLE_MOVE_CARD_FOCUS_RICH,
	POKE_UI_BATTLE_TARGET_CARD,
	POKE_UI_BATTLE_TARGET_CARD_FOCUS,
	POKE_UI_BATTLE_DIALOG_CHASSIS,
	POKE_UI_HPT5_HEADER_BG,
	POKE_UI_HPT5_FOOTER_BG,
	POKE_UI_HPT5_MON_CARD_PLAYER,
	POKE_UI_HPT5_MON_CARD_OPP,
	POKE_UI_HPT5_MON_CARD_FOCUS,
	POKE_UI_HPT5_DETAIL_PANEL,
	POKE_UI_STATUS_SLP,
	POKE_UI_STATUS_PSN,
	POKE_UI_STATUS_TOX,
	POKE_UI_STATUS_BRN,
	POKE_UI_STATUS_PAR,
	POKE_UI_STATUS_FRZ,
	POKE_UI_STATUS_FRB,
	POKE_UI_STATUS_FNT,
	POKE_UI_WEATHER_RAIN,
	POKE_UI_WEATHER_HEAVY_RAIN,
	POKE_UI_WEATHER_SUN,
	POKE_UI_WEATHER_HARSH_SUN,
	POKE_UI_WEATHER_SAND,
	POKE_UI_WEATHER_HAIL,
	POKE_UI_WEATHER_SNOW,
	POKE_UI_WEATHER_FOG,
	POKE_UI_WEATHER_WINDS,
	POKE_UI_TERRAIN_GRASS,
	POKE_UI_TERRAIN_MISTY,
	POKE_UI_TERRAIN_ELECTRIC,
	POKE_UI_TERRAIN_PSYCHIC,
	POKE_UI_FIELD_TRICKROOM,
	POKE_UI_FIELD_GRAVITY,
	POKE_UI_SIDE_REFLECT,
	POKE_UI_SIDE_LIGHTSCREEN,
	POKE_UI_SIDE_VEIL,
	POKE_UI_SIDE_TAILWIND,
	POKE_UI_SIDE_ROCK,
	POKE_UI_SIDE_SPIKES,
	POKE_UI_SIDE_TSPIKES,
	POKE_UI_SIDE_WEB,
	POKE_UI_SIDE_WARD,
	/* Dedicated 2-tier Home Hub artwork (4 linked full-screen BGs + 4 themed panels) */
	POKE_UI_HOME_BG_COLOSSEUM,
	POKE_UI_HOME_BG_PREP,
	POKE_UI_HOME_BG_QUEST,
	POKE_UI_HOME_BG_OTHER,
	POKE_UI_HOME_PANEL_COLOSSEUM,
	POKE_UI_HOME_PANEL_PREP,
	POKE_UI_HOME_PANEL_QUEST,
	POKE_UI_HOME_PANEL_OTHER,
	POKE_UI_EMBLEM_REPORT,
	POKE_UI_TRAINER_RED,
	POKE_UI_TRAINER_LEAF,
	POKE_UI_TYPE_BASE,
	POKE_UI_TYPE_SM_BASE = POKE_UI_TYPE_BASE + 20,
	POKE_UI_ASSET_COUNT = POKE_UI_TYPE_SM_BASE + 20,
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

/* Per-move UI override loaded from champions_moves.tsv or balance_moves.tsv. */
struct PoketopiaMoveOverrideMeta {
	uint8_t flags; /* Bitmask of POKE_BALANCE_MOVE_FLAG_* UI fields overridden */
	uint8_t type;  /* enum Type when POKE_BALANCE_MOVE_FLAG_TYPE is set */
	uint8_t power; /* Base power when POKE_BALANCE_MOVE_FLAG_POWER is set */
};

/* Concrete Champions-style move detail loaded from moves_detail.tsv. */
struct PoketopiaMoveDetailEntry {
	char* target;    /* UTF-8 target scope (e.g. "相手1体", "相手全体", "自分") */
	char* tags;      /* Pipe-delimited battle tags (e.g. "反動1/3|こおり解除") or NULL */
	char* effect;    /* Concrete Japanese battle effect with exact % probabilities */
	char* notes;     /* Optional pipe-delimited detailed rule bullets (failure/cancel/penetration) */
	uint8_t contact; /* 1 = 接触, 0 = 非接触, 2 = - (self/field status) */
	uint8_t valid;   /* 1 = populated from moves_detail.tsv */
};

struct PoketopiaMoveDetailTable {
	struct PoketopiaMoveDetailEntry* entries;
	size_t capacity;
};

/* Quest Japanese catalog loaded from quests_ja.tsv (single source of truth). */
#define POKE_QUEST_META_CAPACITY 128u
struct PoketopiaQuestMeta {
	uint8_t valid;
	uint8_t category;
	uint8_t prereq;
	uint16_t bp;
	uint32_t money;
	char* name;
	char* condition;
	char* rewardNote;
};

/* Relative species rank bands loaded from species_rank.tsv. */
#define POKE_SPECIES_RANK_CAPACITY    2048u
#define POKE_SPECIES_TIER_COUNT       16u
#define POKE_SPECIES_MACRO_TIER_COUNT 9u

struct PoketopiaSpeciesRank {
	uint8_t costQuarter; /* Quarter-point cost in [1..40] (0.25..10) */
	uint8_t tier;        /* Fine tier index 0..15 mapping to F..EX */
	uint8_t flags;       /* Bitmask mirroring ROM species rank flags */
	bool valid;          /* True once populated from a valid TSV row */
};

static const char* const sSpeciesTierLabels[POKE_SPECIES_TIER_COUNT] = {
	"F", "E-", "E+", "D-", "D+", "C-", "C+", "B-",
	"B+", "A-", "A+", "S-", "S+", "SS-", "SS+", "EX"
};

static const char* const sSpeciesMacroTierLabels[POKE_SPECIES_MACRO_TIER_COUNT] = {
	"F", "E", "D", "C", "B", "A", "S", "SS", "EX"
};

static const char* const sSpeciesMacroTierRanges[POKE_SPECIES_MACRO_TIER_COUNT] = {
	"0.25〜0.5", "0.75〜1.5", "1.75〜2.5", "2.75〜3.5", "3.75〜4.5",
	"4.75〜5.5", "5.75〜6.5", "6.75〜8", "8.25〜10"
};

/* Representative fine-tier palette index for each 9-bucket macro filter badge. */
static const uint8_t sSpeciesMacroToFineTier[POKE_SPECIES_MACRO_TIER_COUNT] = {
	0u, 2u, 4u, 6u, 8u, 10u, 12u, 14u, 15u
};

struct PoketopiaSpriteCacheEntry {
	enum PoketopiaSpriteKind kind;
	uint16_t id;
	bool valid;
	bool missing;
	uint64_t lastUsed;
	struct mImage* image;
};

#define POKE_BSTR_TABLE_CAP    768u
#define POKE_BSTR_VARIANT_CAP  128u
#define POKE_BSTR_CLASS_CAP    128u

struct PoketopiaBattleStringsTable {
	char* table[POKE_BSTR_TABLE_CAP];
	char* variants[POKE_BSTR_VARIANT_CAP];
	char* trainerClasses[POKE_BSTR_CLASS_CAP];
	bool loaded;
};

struct PoketopiaAssetStore {
	bool initialized;
	char assetsDir[512];
	struct PoketopiaNameTable speciesNames;
	struct PoketopiaNameTable itemNames;
	struct PoketopiaNameTable abilityNames;
	struct PoketopiaNameTable abilityDescs;
	struct PoketopiaNameTable moveNames;
	struct PoketopiaMoveMeta moveMeta[POKE_MOVE_META_CAPACITY];
	struct PoketopiaMoveOverrideMeta championsMoveMeta[POKE_MOVE_META_CAPACITY];
	struct PoketopiaMoveOverrideMeta balanceMoveMeta[POKE_MOVE_META_CAPACITY];
	struct PoketopiaMoveDetailTable moveDetails;
	struct PoketopiaMoveDetailTable championsMoveDetails;
	struct PoketopiaQuestMeta questMeta[POKE_QUEST_META_CAPACITY];
	struct PoketopiaSpeciesRank speciesRank[POKE_SPECIES_RANK_CAPACITY];
	bool speciesRankLoaded;
	struct PoketopiaBattleStringsTable battleStrings;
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
	{ 876, "レジェンドプレート" },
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
#elif defined(_WIN32)
	/* 2. Relative to running Windows executable (<exe_dir>/poketopia_assets or ../poketopia_assets) */
	char exePath[512];
	DWORD len = GetModuleFileNameA(NULL, exePath, (DWORD) (sizeof(exePath) - 1));
	if (len > 0 && len < sizeof(exePath) - 1) {
		exePath[len] = '\0';
		for (DWORD i = 0; i < len; ++i) {
			if (exePath[i] == '\\') {
				exePath[i] = '/';
			}
		}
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

/* Balance move override bit flags matching gen_balance.py CUSTOM_BALANCE_MOVE_FLAG_*. */
#define POKE_BALANCE_MOVE_FLAG_POWER (1u << 0)
#define POKE_BALANCE_MOVE_FLAG_TYPE  (1u << 3)

/*
 * Maps a pokeemerald TYPE_* symbol string to its sTypes[] index for balance_moves.tsv.
 *
 * Params:
 *   sym     - NUL-terminated type symbol (e.g. "TYPE_GRASS").
 *   outType - Destination receiving the resolved sTypes[] index on success.
 * Returns:
 *   true when sym matches a valid elemental type in TYPE_NORMAL..TYPE_FAIRY (or TYPE_STELLAR);
 *   false when sym or outType is NULL, empty, TYPE_NONE, TYPE_MYSTERY, or unrecognized.
 * Preconditions:
 *   sTypes[] indices mirror emerald-poketopia include/constants/pokemon.h (1..9, 11..20).
 * Postconditions:
 *   *outType is modified only when returning true, and never receives TYPE_NONE (0) or TYPE_MYSTERY (10).
 */
static bool ParseBalanceMoveTypeSymbol(const char* sym, uint8_t* outType) {
	static const struct {
		const char* name;
		uint8_t id;
	} kTypeSymbols[] = {
		{ "TYPE_NORMAL",   1u },
		{ "TYPE_FIGHTING", 2u },
		{ "TYPE_FLYING",   3u },
		{ "TYPE_POISON",   4u },
		{ "TYPE_GROUND",   5u },
		{ "TYPE_ROCK",     6u },
		{ "TYPE_BUG",      7u },
		{ "TYPE_GHOST",    8u },
		{ "TYPE_STEEL",    9u },
		/* Index 10 is TYPE_MYSTERY ("？？？"); intentionally excluded from balance move type overrides. */
		{ "TYPE_FIRE",     11u },
		{ "TYPE_WATER",    12u },
		{ "TYPE_GRASS",    13u },
		{ "TYPE_ELECTRIC", 14u },
		{ "TYPE_PSYCHIC",  15u },
		{ "TYPE_ICE",      16u },
		{ "TYPE_DRAGON",   17u },
		{ "TYPE_DARK",     18u },
		{ "TYPE_FAIRY",    19u },
		{ "TYPE_STELLAR",  20u },
	};
	/* Reject NULL pointers or empty tokens cleanly. */
	if (!sym || !sym[0] || !outType) {
		return false;
	}
	/* Match exact uppercase pokeemerald TYPE_* macro names emitted by gen_balance.py. */
	for (size_t i = 0u; i < sizeof(kTypeSymbols) / sizeof(kTypeSymbols[0]); ++i) {
		if (strcmp(sym, kTypeSymbols[i].name) == 0) {
			*outType = kTypeSymbols[i].id;
			return true;
		}
	}
	/* Unknown, TYPE_NONE, or TYPE_MYSTERY tokens keep vanilla move typing. */
	return false;
}

/*
 * Loads an optional move override TSV ("move_id\tmove\tpower\taccuracy\tpp\ttype\tpriority\tflags")
 * into outTable while leaving vanilla moveMeta untouched.
 *
 * Params:
 *   store    - Asset store already populated by LoadMoveMetaTsv().
 *   filename - TSV basename under store->assetsDir (e.g. "champions_moves.tsv", "balance_moves.tsv").
 *   outTable - Destination array of POKE_MOVE_META_CAPACITY override entries.
 * Preconditions:
 *   LoadMoveMetaTsv(store) has run so base vanilla moveMeta entries are populated.
 * Postconditions:
 *   Populates outTable[id] for rows overriding type (flag bit 3) or power (flag bit 0).
 *   When the TSV is absent, leaves outTable zeroed so rendering degrades silently to vanilla.
 */
static void LoadMoveOverrideMetaTsv(
	struct PoketopiaAssetStore* store,
	const char* filename,
	struct PoketopiaMoveOverrideMeta* outTable) {
	/* Guard against uninitialized store, empty asset directory, or NULL destination. */
	if (!store || !store->assetsDir[0] || !filename || !outTable) {
		return;
	}
	char path[640];
	snprintf(path, sizeof(path), "%s/%s", store->assetsDir, filename);
	FILE* f = fopen(path, "r");
	/* Absent override TSV is valid for vanilla asset packs; fall back silently. */
	if (!f) {
		return;
	}

	char line[256];
	while (fgets(line, sizeof(line), f)) {
		/* Strip trailing CR/LF before header and tab-column checks. */
		size_t len = strlen(line);
		while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r')) {
			line[--len] = '\0';
		}
		/* Skip blank lines, comments, and the header row. */
		if (len == 0u || line[0] == '#' || strncmp(line, "move_id\t", 8) == 0) {
			continue;
		}

		/* Split strictly on 7 tab delimiters to preserve empty optional columns. */
		char* cols[8];
		size_t colCount = 0u;
		char* cursor = line;
		while (colCount < 8u) {
			cols[colCount++] = cursor;
			char* tab = strchr(cursor, '\t');
			if (!tab) {
				break;
			}
			*tab = '\0';
			cursor = tab + 1;
		}
		if (colCount != 8u) {
			continue;
		}

		/* Parse decimal move_id and decimal override bitmask strictly. */
		char* idEnd = NULL;
		unsigned long id = strtoul(cols[0], &idEnd, 10);
		if (idEnd == cols[0] || *idEnd != '\0' || id == 0u || id >= POKE_MOVE_META_CAPACITY) {
			continue;
		}
		/* Require valid vanilla base metadata so damage category is preserved accurately. */
		if (!store->moveMeta[id].valid) {
			continue;
		}
		char* flagEnd = NULL;
		unsigned long flags = strtoul(cols[7], &flagEnd, 10);
		if (flagEnd == cols[7] || *flagEnd != '\0') {
			continue;
		}

		/* Record only UI-relevant flagged overrides (power and type) for clean layering. */
		struct PoketopiaMoveOverrideMeta eff = { 0 };
		if ((flags & POKE_BALANCE_MOVE_FLAG_POWER) != 0u) {
			char* powEnd = NULL;
			unsigned long power = strtoul(cols[2], &powEnd, 10);
			if (powEnd != cols[2] && *powEnd == '\0') {
				eff.power = (uint8_t) (power > 255u ? 255u : power);
				eff.flags |= POKE_BALANCE_MOVE_FLAG_POWER;
			}
		}
		if ((flags & POKE_BALANCE_MOVE_FLAG_TYPE) != 0u) {
			uint8_t parsedType = 0u;
			if (ParseBalanceMoveTypeSymbol(cols[5], &parsedType)) {
				eff.type = parsedType;
				eff.flags |= POKE_BALANCE_MOVE_FLAG_TYPE;
			}
		}
		if (eff.flags != 0u) {
			outTable[id] = eff;
		}
	}
	fclose(f);
}

/*
 * Resolves effective move metadata (type, category, power) for HD UI rendering,
 * layering optional champions_moves.tsv (POKE_BALANCE_MASK_CHAMPIONS) and
 * balance_moves.tsv (POKE_BALANCE_MASK_MOVES) on top of vanilla moveMeta.
 *
 * Params:
 *   ext             - Active Poketopia extension context owning the asset store.
 *   moveId          - Compiled ROM move ID.
 *   balanceModeMask - Active balance mode bitmask (bits 0..6).
 *   outMeta         - Destination receiving resolved move metadata on success.
 * Returns:
 *   true when valid move metadata exists for moveId; false if ext/assets/outMeta are NULL,
 *   moveId is out of range, or vanilla moveMeta[moveId] is invalid.
 * Preconditions:
 *   EnsureAssetsLoaded(ext) has been invoked before rendering.
 * Postconditions:
 *   On true, *outMeta matches exact vanilla moveMeta whenever both Champions and Balance
 *   Moves bits are clear or absent, guaranteeing 100% vanilla OFF parity.
 */
static bool ResolveEffectiveMoveMeta(
	const struct GBAPoketopiaExt* ext,
	uint16_t moveId,
	uint8_t balanceModeMask,
	struct PoketopiaMoveMeta* outMeta) {
	/* Reject missing pointers or out-of-range move IDs before indexing tables. */
	if (!ext || !ext->assets || !outMeta || moveId >= POKE_MOVE_META_CAPACITY) {
		return false;
	}
	const struct PoketopiaAssetStore* store = ext->assets;
	/* Require valid vanilla base metadata before exposing a move card entry. */
	if (!store->moveMeta[moveId].valid) {
		return false;
	}
	/* Layer Vanilla -> Champions Mode -> Balance Moves identically to ROM custom_balance.c. */
	struct PoketopiaMoveMeta resolved = store->moveMeta[moveId];
	if ((balanceModeMask & POKE_BALANCE_MASK_CHAMPIONS) != 0u) {
		const struct PoketopiaMoveOverrideMeta* ch = &store->championsMoveMeta[moveId];
		if ((ch->flags & POKE_BALANCE_MOVE_FLAG_POWER) != 0u) {
			resolved.power = ch->power;
		}
		if ((ch->flags & POKE_BALANCE_MOVE_FLAG_TYPE) != 0u) {
			resolved.type = ch->type;
		}
	}
	if ((balanceModeMask & POKE_BALANCE_MASK_MOVES) != 0u) {
		const struct PoketopiaMoveOverrideMeta* bal = &store->balanceMoveMeta[moveId];
		if ((bal->flags & POKE_BALANCE_MOVE_FLAG_POWER) != 0u) {
			resolved.power = bal->power;
		}
		if ((bal->flags & POKE_BALANCE_MOVE_FLAG_TYPE) != 0u) {
			resolved.type = bal->type;
		}
	}
	/* Return resolved vanilla, Champions, or balance-adjusted move metadata to the caller. */
	*outMeta = resolved;
	return true;
}

/*
 * Allocates a NUL-terminated copy of s[0..len), or returns NULL when empty or OOM.
 * Ownership transfers to the caller (released by FreeMoveDetailTable).
 */
static char* DupStringLen(const char* s, size_t len) {
	if (!s || len == 0) {
		return NULL;
	}
	char* out = malloc(len + 1u);
	if (!out) {
		return NULL;
	}
	memcpy(out, s, len);
	out[len] = '\0';
	return out;
}

/*
 * Releases all heap-owned strings and the entry array of a PoketopiaMoveDetailTable.
 */
static void FreeMoveDetailTable(struct PoketopiaMoveDetailTable* table) {
	if (!table || !table->entries) {
		return;
	}
	for (size_t i = 0; i < table->capacity; ++i) {
		free(table->entries[i].target);
		free(table->entries[i].tags);
		free(table->entries[i].effect);
		free(table->entries[i].notes);
	}
	free(table->entries);
	table->entries = NULL;
	table->capacity = 0;
}

/*
 * Loads a 6-column move-detail TSV ("<id>\t<target>\t<contact>\t<tags_pipe>\t<effect>[\t<notes_pipe>]")
 * from store->assetsDir/<filename> into `table`. Splits strictly on '\t' so empty tag or
 * notes columns never shift adjacent fields. Missing files leave `table` empty for safe fallback.
 */
static void LoadMoveDetailTsvFile(
	struct PoketopiaAssetStore* store,
	const char* filename,
	struct PoketopiaMoveDetailTable* table) {
	if (!store || !store->assetsDir[0] || !filename || !table) {
		return;
	}
	char path[640];
	snprintf(path, sizeof(path), "%s/%s", store->assetsDir, filename);
	FILE* f = fopen(path, "r");
	if (!f) {
		return;
	}

	char line[1536];
	while (fgets(line, sizeof(line), f)) {
		/* Locate the 4 required tab delimiters (plus optional 5th for notes_pipe). */
		char* tab1 = strchr(line, '\t');
		if (!tab1) {
			continue;
		}
		char* tab2 = strchr(tab1 + 1, '\t');
		if (!tab2) {
			continue;
		}
		char* tab3 = strchr(tab2 + 1, '\t');
		if (!tab3) {
			continue;
		}
		char* tab4 = strchr(tab3 + 1, '\t');
		if (!tab4) {
			continue;
		}
		char* tab5 = strchr(tab4 + 1, '\t');
		*tab1 = '\0';
		*tab2 = '\0';
		*tab3 = '\0';
		*tab4 = '\0';
		if (tab5) {
			*tab5 = '\0';
		}

		unsigned long id = strtoul(line, NULL, 10);
		if (id >= POKE_MOVE_META_CAPACITY) {
			continue;
		}

		const char* targetStr = tab1 + 1;
		unsigned long contactCode = strtoul(tab2 + 1, NULL, 10);
		const char* tagsStr = tab3 + 1;
		char* effectStr = tab4 + 1;
		size_t effectLen = strlen(effectStr);
		while (effectLen > 0 && (effectStr[effectLen - 1] == '\n' || effectStr[effectLen - 1] == '\r')) {
			effectStr[--effectLen] = '\0';
		}
		char* notesStr = tab5 ? (tab5 + 1) : NULL;
		size_t notesLen = notesStr ? strlen(notesStr) : 0u;
		while (notesLen > 0 && (notesStr[notesLen - 1] == '\n' || notesStr[notesLen - 1] == '\r')) {
			notesStr[--notesLen] = '\0';
		}

		if (id >= table->capacity) {
			size_t newCap = table->capacity ? table->capacity : 512u;
			while (newCap <= id) {
				newCap *= 2u;
			}
			struct PoketopiaMoveDetailEntry* grown = realloc(table->entries, newCap * sizeof(*grown));
			if (!grown) {
				break;
			}
			memset(grown + table->capacity, 0, (newCap - table->capacity) * sizeof(*grown));
			table->entries = grown;
			table->capacity = newCap;
		}

		struct PoketopiaMoveDetailEntry* ent = &table->entries[id];
		free(ent->target);
		free(ent->tags);
		free(ent->effect);
		free(ent->notes);
		ent->target = DupStringLen(targetStr, strlen(targetStr));
		ent->tags = DupStringLen(tagsStr, strlen(tagsStr));
		ent->effect = DupStringLen(effectStr, effectLen);
		ent->notes = DupStringLen(notesStr, notesLen);
		ent->contact = (contactCode <= 2ul) ? (uint8_t) contactCode : 2u;
		ent->valid = 1u;
	}
	fclose(f);
}

static void FreeQuestMetaTable(struct PoketopiaAssetStore* store) {
	if (!store) {
		return;
	}
	for (size_t i = 0; i < POKE_QUEST_META_CAPACITY; ++i) {
		free(store->questMeta[i].name);
		free(store->questMeta[i].condition);
		free(store->questMeta[i].rewardNote);
		memset(&store->questMeta[i], 0, sizeof(store->questMeta[i]));
	}
}

/*
 * Loads quests_ja.tsv ("id\tcategory\tprereq\tbp\tmoney\tname\tcondition\treward_note")
 * generated from emerald-poketopia/src/custom_quest.c into store->questMeta[].
 */
static void LoadQuestMetaTsv(struct PoketopiaAssetStore* store) {
	if (!store || !store->assetsDir[0]) {
		return;
	}
	char path[600];
	snprintf(path, sizeof(path), "%s/quests_ja.tsv", store->assetsDir);
	FILE* f = fopen(path, "r");
	if (!f) {
		return;
	}

	char line[1024];
	while (fgets(line, sizeof(line), f)) {
		size_t len = strlen(line);
		while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
			line[--len] = '\0';
		}
		if (len == 0 || line[0] < '0' || line[0] > '9') {
			continue;
		}
		char* cols[8] = {0};
		unsigned colIdx = 0;
		char* p = line;
		cols[colIdx++] = p;
		while (*p && colIdx < 8u) {
			if (*p == '\t') {
				*p = '\0';
				cols[colIdx++] = p + 1;
			}
			p++;
		}
		if (colIdx < 8u) {
			continue;
		}
		unsigned long id = strtoul(cols[0], NULL, 10);
		if (id >= POKE_QUEST_META_CAPACITY) {
			continue;
		}
		struct PoketopiaQuestMeta* ent = &store->questMeta[id];
		free(ent->name);
		free(ent->condition);
		free(ent->rewardNote);
		ent->category = (uint8_t) strtoul(cols[1], NULL, 10);
		ent->prereq = (uint8_t) strtoul(cols[2], NULL, 10);
		ent->bp = (uint16_t) strtoul(cols[3], NULL, 10);
		ent->money = (uint32_t) strtoul(cols[4], NULL, 10);
		ent->name = DupStringLen(cols[5], strlen(cols[5]));
		ent->condition = DupStringLen(cols[6], strlen(cols[6]));
		ent->rewardNote = DupStringLen(cols[7], strlen(cols[7]));
		ent->valid = 1u;
	}
	fclose(f);
}

static const struct PoketopiaQuestMeta* LookupQuestMeta(const struct PoketopiaAssetStore* store, uint8_t questId) {
	if (!store || questId >= POKE_QUEST_META_CAPACITY || !store->questMeta[questId].valid) {
		return NULL;
	}
	return &store->questMeta[questId];
}

static void FreeBattleStringsTable(struct PoketopiaAssetStore* store) {
	if (!store) {
		return;
	}
	struct PoketopiaBattleStringsTable* bt = &store->battleStrings;
	for (unsigned i = 0; i < POKE_BSTR_TABLE_CAP; ++i) {
		free(bt->table[i]);
		bt->table[i] = NULL;
	}
	for (unsigned i = 0; i < POKE_BSTR_VARIANT_CAP; ++i) {
		free(bt->variants[i]);
		bt->variants[i] = NULL;
	}
	for (unsigned i = 0; i < POKE_BSTR_CLASS_CAP; ++i) {
		free(bt->trainerClasses[i]);
		bt->trainerClasses[i] = NULL;
	}
	bt->loaded = false;
}

static void LoadBattleStringsTsv(struct PoketopiaAssetStore* store) {
	if (!store || !store->assetsDir[0]) {
		return;
	}
	char path[640];
	snprintf(path, sizeof(path), "%s/battle_strings_ja.tsv", store->assetsDir);
	FILE* f = fopen(path, "rb");
	if (!f) {
		return;
	}
	char line[512];
	while (fgets(line, sizeof(line), f)) {
		size_t len = strlen(line);
		while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
			line[--len] = '\0';
		}
		if (len < 2 || strcmp(line, "key\ttext") == 0) {
			continue;
		}
		char* tab = strchr(line, '\t');
		if (!tab) {
			continue;
		}
		*tab = '\0';
		const char* key = line;
		const char* text = tab + 1;
		char prefix = key[0];
		unsigned long idx = strtoul(key + 1, NULL, 10);
		if (prefix == 'S' && idx < POKE_BSTR_TABLE_CAP) {
			free(store->battleStrings.table[idx]);
			store->battleStrings.table[idx] = DupStringLen(text, strlen(text));
		} else if (prefix == 'V' && idx < POKE_BSTR_VARIANT_CAP) {
			free(store->battleStrings.variants[idx]);
			store->battleStrings.variants[idx] = DupStringLen(text, strlen(text));
		} else if (prefix == 'C' && idx < POKE_BSTR_CLASS_CAP) {
			free(store->battleStrings.trainerClasses[idx]);
			store->battleStrings.trainerClasses[idx] = DupStringLen(text, strlen(text));
		}
	}
	store->battleStrings.loaded = true;
	fclose(f);
}

/*
 * Maps a quarter-point cost [1..40] to its 16-level fine tier index [0..15],
 * mirroring ROM CustomSpeciesRank_TierFromCostQuarter().
 */
static uint8_t SpeciesRankTierFromCost(uint8_t costQuarter) {
	if (costQuarter <= 2u) return 0u;
	if (costQuarter <= 4u) return 1u;
	if (costQuarter <= 6u) return 2u;
	if (costQuarter <= 8u) return 3u;
	if (costQuarter <= 10u) return 4u;
	if (costQuarter <= 12u) return 5u;
	if (costQuarter <= 14u) return 6u;
	if (costQuarter <= 16u) return 7u;
	if (costQuarter <= 18u) return 8u;
	if (costQuarter <= 20u) return 9u;
	if (costQuarter <= 22u) return 10u;
	if (costQuarter <= 24u) return 11u;
	if (costQuarter <= 26u) return 12u;
	if (costQuarter <= 29u) return 13u;
	if (costQuarter <= 32u) return 14u;
	return 15u;
}

/*
 * Maps a species rank tier string (16-level "F".."EX", or legacy 9-level macro
 * labels as fallback) to its fine tier index in [0..15].
 * Returns false for NULL or unrecognized tier labels.
 */
static bool ParseSpeciesTierLabel(const char* label, uint8_t* outTier) {
	// Reject missing output storage or empty labels before scanning.
	if (!label || !label[0] || !outTier) {
		return false;
	}
	for (uint8_t i = 0; i < POKE_SPECIES_TIER_COUNT; ++i) {
		if (strcmp(label, sSpeciesTierLabels[i]) == 0) {
			*outTier = i;
			return true;
		}
	}
	// Accept legacy 9-tier TSV labels by mapping each macro label to its upper fine band.
	for (uint8_t i = 0; i < POKE_SPECIES_MACRO_TIER_COUNT; ++i) {
		if (strcmp(label, sSpeciesMacroTierLabels[i]) == 0) {
			*outTier = sSpeciesMacroToFineTier[i];
			return true;
		}
	}
	// Unknown label leaves outTier untouched.
	return false;
}

/*
 * Loads species_rank.tsv (first 5 columns: species_id, symbol, cost_quarter, tier, flags;
 * additional multi-rule breakdown columns are safely ignored) into store->speciesRank.
 * Missing files or malformed rows are skipped safely so callers fall back to omitting
 * rank badges instead of crashing.
 */
static void LoadSpeciesRankTsv(struct PoketopiaAssetStore* store) {
	// Skip loading when the asset store or directory path is uninitialized.
	if (!store || !store->assetsDir[0]) {
		return;
	}
	char path[640];
	snprintf(path, sizeof(path), "%s/species_rank.tsv", store->assetsDir);
	FILE* f = fopen(path, "rb");
	// Missing TSV is expected on stripped builds; keep speciesRankLoaded false.
	if (!f) {
		return;
	}
	unsigned loadedCount = 0;
	char line[512];
	while (fgets(line, sizeof(line), f)) {
		size_t len = strlen(line);
		while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
			line[--len] = '\0';
		}
		if (len == 0 || strncmp(line, "species_id\t", 11) == 0) {
			continue;
		}
		// Split first 5 tab-separated columns and null-terminate column 4 if extra columns follow.
		char* cols[5];
		cols[0] = line;
		unsigned colIdx = 1;
		for (char* p = line; *p != '\0'; ++p) {
			if (*p == '\t') {
				*p = '\0';
				if (colIdx < 5u) {
					cols[colIdx++] = p + 1;
				} else {
					break;
				}
			}
		}
		if (colIdx != 5u) {
			continue;
		}
		char* endId = NULL;
		char* endCost = NULL;
		char* endFlags = NULL;
		unsigned long speciesId = strtoul(cols[0], &endId, 10);
		unsigned long costQ = strtoul(cols[2], &endCost, 10);
		unsigned long flags = strtoul(cols[4], &endFlags, 10);
		uint8_t tier = 0;
		if (endId == cols[0] || *endId != '\0'
		 || endCost == cols[2] || *endCost != '\0'
		 || endFlags == cols[4] || *endFlags != '\0') {
			continue;
		}
		if (speciesId == 0u || speciesId >= POKE_SPECIES_RANK_CAPACITY
		 || costQ < 1u || costQ > 40u
		 || !ParseSpeciesTierLabel(cols[3], &tier)) {
			continue;
		}
		store->speciesRank[speciesId].costQuarter = (uint8_t) costQ;
		store->speciesRank[speciesId].tier = tier;
		store->speciesRank[speciesId].flags = (uint8_t) (flags & 0xFFu);
		store->speciesRank[speciesId].valid = true;
		loadedCount++;
	}
	fclose(f);
	// Mark loaded only when at least one validated species row was parsed.
	store->speciesRankLoaded = (loadedCount > 0u);
}

/*
 * Looks up relative rank metadata for a ROM species ID.
 * Returns NULL when the TSV was not loaded or the species ID is absent/out of range.
 */
static const struct PoketopiaSpeciesRank* LookupSpeciesRank(const struct PoketopiaAssetStore* store, uint16_t species) {
	// Guard against missing table, SPECIES_NONE, and out-of-range IDs.
	if (!store || !store->speciesRankLoaded || species == 0u || species >= POKE_SPECIES_RANK_CAPACITY) {
		return NULL;
	}
	if (!store->speciesRank[species].valid) {
		return NULL;
	}
	// Return borrowed pointer owned by store.
	return &store->speciesRank[species];
}

/*
 * Formats a quarter-point species cost (costQuarter / 4) as a concise decimal string
 * without trailing zeros (e.g. 20 -> "5", 22 -> "5.5", 21 -> "5.25", 1 -> "0.25").
 */
static void FormatCostQuarter(uint32_t costQuarter, char* dst, size_t dstSize) {
	// Do nothing if the caller passed no writable buffer.
	if (!dst || dstSize == 0u) {
		return;
	}
	unsigned whole = (unsigned) (costQuarter / 4u);
	unsigned rem = (unsigned) (costQuarter % 4u);
	if (rem == 0u) {
		snprintf(dst, dstSize, "%u", whole);
	} else if (rem == 2u) {
		snprintf(dst, dstSize, "%u.5", whole);
	} else if (rem == 1u) {
		snprintf(dst, dstSize, "%u.25", whole);
	} else {
		snprintf(dst, dstSize, "%u.75", whole);
	}
}

/*
 * Resolves the active move-detail entry for `moveId` under `balanceModeMask`.
 *
 * Params:
 *   store           - Loaded Poketopia asset store (may be NULL).
 *   moveId          - Compiled move ID to look up.
 *   balanceModeMask - Active balance/champions mode bitmask (bit 6 = Champions Mode).
 * Returns:
 *   Pointer to store->championsMoveDetails.entries[moveId] when Champions Mode is ON
 *   and an override exists; otherwise store->moveDetails.entries[moveId], or NULL if absent.
 */
static const struct PoketopiaMoveDetailEntry* ResolveEffectiveMoveDetail(
	const struct PoketopiaAssetStore* store,
	uint16_t moveId,
	uint8_t balanceModeMask) {
	if (!store) {
		return NULL;
	}
	if ((balanceModeMask & POKE_BALANCE_MASK_CHAMPIONS) != 0u
	 && store->championsMoveDetails.entries
	 && moveId < store->championsMoveDetails.capacity
	 && store->championsMoveDetails.entries[moveId].valid) {
		return &store->championsMoveDetails.entries[moveId];
	}
	if (store->moveDetails.entries
	 && moveId < store->moveDetails.capacity
	 && store->moveDetails.entries[moveId].valid) {
		return &store->moveDetails.entries[moveId];
	}
	return NULL;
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
		LoadNameTableTsv(&store->abilityDescs, store->assetsDir, "abilities_desc_ja.tsv");
		LoadNameTableTsv(&store->moveNames, store->assetsDir, "names_moves.tsv");
		LoadMoveMetaTsv(store);
		LoadMoveOverrideMetaTsv(store, "champions_moves.tsv", store->championsMoveMeta);
		LoadMoveOverrideMetaTsv(store, "balance_moves.tsv", store->balanceMoveMeta);
		LoadMoveDetailTsvFile(store, "moves_detail.tsv", &store->moveDetails);
		LoadMoveDetailTsvFile(store, "champions_moves_detail.tsv", &store->championsMoveDetails);
		LoadQuestMetaTsv(store);
		LoadBattleStringsTsv(store);
		LoadSpeciesRankTsv(store);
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
	FreeNameTable(&store->abilityDescs);
	FreeNameTable(&store->moveNames);
	FreeMoveDetailTable(&store->moveDetails);
	FreeMoveDetailTable(&store->championsMoveDetails);
	FreeQuestMetaTable(store);
	FreeBattleStringsTable(store);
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
	if ((unsigned) id >= (unsigned) POKE_UI_TYPE_SM_BASE) {
		unsigned typeNum = (unsigned) (id - POKE_UI_TYPE_SM_BASE) + 1u;
		snprintf(path, sizeof(path), "%s/ui/type_sm_%02u.png", store->assetsDir, typeNum);
	} else if ((unsigned) id >= (unsigned) POKE_UI_TYPE_BASE) {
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
			"editor_bg.png",
			"editor_header_bg.png",
			"editor_footer_bg.png",
			"editor_left_card.png",
			"editor_right_panel.png",
			"radar_hex_bg.png",
			"mon_pedestal.png",
			"mon_pedestal_sm.png",
			"emblem_status.png",
			"emblem_moves.png",
			"editor_tab_idle.png",
			"editor_tab_active.png",
			"editor_tab_cat_idle.png",
			"editor_tab_cat_active.png",
			"move_slot_card.png",
			"move_slot_focus.png",
			"stat_bar_frame.png",
			"total_bar_frame.png",
			"tab_icon_ev.png",
			"tab_icon_iv.png",
			"tab_icon_traits.png",
			"tab_icon_gimmick.png",
			"icon_lock.png",
			"icon_shiny.png",
			"icon_heart.png",
			"icon_gender_m.png",
			"icon_gender_f.png",
			"hpt5_bg.png",
			"battle_dock_plate.png",
			"battle_btn_fight.png",
			"battle_btn_pokemon.png",
			"battle_btn_bag.png",
			"battle_btn_run.png",
			"emblem_battle_hud.png",
			"emblem_surrender.png",
			"battle_target_reticle.png",
			"hp_plate_rich_player_single.png",
			"hp_plate_rich_opp_single.png",
			"hp_plate_rich_player_double.png",
			"hp_plate_rich_opp_double.png",
			"battle_top_bar_rich.png",
			"battle_footer_rich.png",
			"battle_ctx_strip.png",
			"battle_gimmick_panel.png",
			"battle_gimmick_halo.png",
			"battle_move_card_rich.png",
			"battle_move_card_focus_rich.png",
			"battle_target_card.png",
			"battle_target_card_focus.png",
			"battle_dialog_chassis.png",
			"hpt5_header_bg.png",
			"hpt5_footer_bg.png",
			"hpt5_mon_card_player.png",
			"hpt5_mon_card_opp.png",
			"hpt5_mon_card_focus.png",
			"hpt5_detail_panel.png",
			"status_slp.png",
			"status_psn.png",
			"status_tox.png",
			"status_brn.png",
			"status_par.png",
			"status_frz.png",
			"status_frb.png",
			"status_fnt.png",
			"weather_rain.png",
			"weather_heavy_rain.png",
			"weather_sun.png",
			"weather_harsh_sun.png",
			"weather_sand.png",
			"weather_hail.png",
			"weather_snow.png",
			"weather_fog.png",
			"weather_winds.png",
			"terrain_grass.png",
			"terrain_misty.png",
			"terrain_electric.png",
			"terrain_psychic.png",
			"field_trickroom.png",
			"field_gravity.png",
			"side_reflect.png",
			"side_lightscreen.png",
			"side_veil.png",
			"side_tailwind.png",
			"side_rock.png",
			"side_spikes.png",
			"side_tspikes.png",
			"side_web.png",
			"side_ward.png",
			"home_bg_colosseum.png",
			"home_bg_prep.png",
			"home_bg_quest.png",
			"home_bg_other.png",
			"home_panel_colosseum.png",
			"home_panel_prep.png",
			"home_panel_quest.png",
			"home_panel_other.png",
			"emblem_report.png",
			"trainer_red.png",
			"trainer_leaf.png",
		};
		_Static_assert(sizeof(sUiFilenames) / sizeof(sUiFilenames[0]) == POKE_UI_TYPE_BASE,
			"sUiFilenames must stay 1-to-1 with PoketopiaUiAssetId");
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
 * Fast direct-buffer rectangle fill/blend in physical canvas pixels (1440x960).
 * Uses direct 32-bit XBGR8 row fills for opaque rects (memcpy row duplication)
 * and fast fixed-point source-over blending for translucent panels/scrims.
 */
static void FillRectPhysFast(struct mImage* dst, int px, int py, int pw, int ph, uint32_t argb) {
	if (!dst || !dst->data || pw <= 0 || ph <= 0) {
		return;
	}
	uint32_t sa = (argb >> 24) & 0xFFu;
	if (sa == 0u) {
		return;
	}
	int x0 = (px < 0) ? 0 : px;
	int y0 = (py < 0) ? 0 : py;
	int x1 = px + pw;
	int y1 = py + ph;
	if (x1 > (int) dst->width) x1 = (int) dst->width;
	if (y1 > (int) dst->height) y1 = (int) dst->height;
	if (x0 >= x1 || y0 >= y1) {
		return;
	}
	int span = x1 - x0;

	if (dst->format == mCOLOR_XBGR8 && dst->depth == 4u) {
		uint32_t* base = (uint32_t*) dst->data;
		uint32_t sr = (argb >> 16) & 0xFFu;
		uint32_t sg = (argb >> 8) & 0xFFu;
		uint32_t sb = argb & 0xFFu;
		if (sa == 255u) {
			uint32_t native = 0xFF000000u | (sb << 16) | (sg << 8) | sr;
			uint32_t* firstRow = base + (size_t) y0 * dst->stride + x0;
			for (int i = 0; i < span; ++i) {
				firstRow[i] = native;
			}
			size_t rowBytes = (size_t) span * sizeof(uint32_t);
			for (int y = y0 + 1; y < y1; ++y) {
				memcpy(base + (size_t) y * dst->stride + x0, firstRow, rowBytes);
			}
		} else {
			uint32_t ia = 255u - sa;
			uint32_t srA = sr * sa;
			uint32_t sgA = sg * sa;
			uint32_t sbA = sb * sa;
			for (int y = y0; y < y1; ++y) {
				uint32_t* row = base + (size_t) y * dst->stride + x0;
				for (int i = 0; i < span; ++i) {
					uint32_t dp = row[i];
					uint32_t dr = dp & 0xFFu;
					uint32_t dg = (dp >> 8) & 0xFFu;
					uint32_t db = (dp >> 16) & 0xFFu;
					uint32_t or_ = (srA + dr * ia + 127u) / 255u;
					uint32_t og_ = (sgA + dg * ia + 127u) / 255u;
					uint32_t ob_ = (sbA + db * ia + 127u) / 255u;
					row[i] = 0xFF000000u | (ob_ << 16) | (og_ << 8) | or_;
				}
			}
		}
		return;
	}

	for (int y = y0; y < y1; ++y) {
		for (int x = x0; x < x1; ++x) {
			if (sa == 255u) {
				mImageSetPixel(dst, (unsigned) x, (unsigned) y, argb);
			} else {
				uint32_t dp = mImageGetPixel(dst, (unsigned) x, (unsigned) y);
				mImageSetPixel(dst, (unsigned) x, (unsigned) y, mColorMixARGB8(argb, dp));
			}
		}
	}
}

/*
 * Fast 2x integer sprite compositor mapping logical (logX, logY) onto the
 * 1440x960 physical canvas with optional global opacity alpha in [0, 1].
 */
static void BlitUiSpriteAlpha(struct mImage* dst, const struct mImage* src, int logX, int logY, float alpha) {
	if (!dst || !src || !dst->data || !src->data || alpha <= 0.001f) {
		return;
	}
	if (alpha > 1.0f) {
		alpha = 1.0f;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int px0 = logX * S;
	int py0 = logY * S;
	int dw = (int) dst->width;
	int dh = (int) dst->height;
	int sw = (int) src->width;
	int sh = (int) src->height;
	uint32_t aScale = (alpha >= 0.999f) ? 256u : (uint32_t) (alpha * 256.0f + 0.5f);

	int syStart = (py0 < 0) ? ((-py0) / S) : 0;
	int syEnd = (py0 + sh * S > dh) ? ((dh - py0 + S - 1) / S) : sh;
	int sxStart = (px0 < 0) ? ((-px0) / S) : 0;
	int sxEnd = (px0 + sw * S > dw) ? ((dw - px0 + S - 1) / S) : sw;
	if (syStart < 0) syStart = 0;
	if (sxStart < 0) sxStart = 0;
	if (syEnd > sh) syEnd = sh;
	if (sxEnd > sw) sxEnd = sw;
	if (syStart >= syEnd || sxStart >= sxEnd) {
		return;
	}

	if (dst->format == mCOLOR_XBGR8 && dst->depth == 4u) {
		uint32_t* dBase = (uint32_t*) dst->data;
		for (int sy = syStart; sy < syEnd; ++sy) {
			int ty = py0 + sy * S;
			for (int sx = sxStart; sx < sxEnd; ++sx) {
				uint32_t sp = mImageGetPixel(src, (unsigned) sx, (unsigned) sy);
				uint32_t sa = (sp >> 24) & 0xFFu;
				if (sa == 0u) {
					continue;
				}
				if (aScale < 256u) {
					sa = (sa * aScale) >> 8;
					if (sa == 0u) {
						continue;
					}
				}
				int tx = px0 + sx * S;
				uint32_t sr = (sp >> 16) & 0xFFu;
				uint32_t sg = (sp >> 8) & 0xFFu;
				uint32_t sb = sp & 0xFFu;
				if (sa == 255u) {
					uint32_t native = 0xFF000000u | (sb << 16) | (sg << 8) | sr;
					for (int oy = 0; oy < S; ++oy) {
						int yy = ty + oy;
						if (yy < 0 || yy >= dh) continue;
						uint32_t* row = dBase + (size_t) yy * dst->stride;
						for (int ox = 0; ox < S; ++ox) {
							int xx = tx + ox;
							if (xx >= 0 && xx < dw) row[xx] = native;
						}
					}
				} else {
					uint32_t ia = 255u - sa;
					uint32_t srA = sr * sa;
					uint32_t sgA = sg * sa;
					uint32_t sbA = sb * sa;
					for (int oy = 0; oy < S; ++oy) {
						int yy = ty + oy;
						if (yy < 0 || yy >= dh) continue;
						uint32_t* row = dBase + (size_t) yy * dst->stride;
						for (int ox = 0; ox < S; ++ox) {
							int xx = tx + ox;
							if (xx < 0 || xx >= dw) continue;
							uint32_t dp = row[xx];
							uint32_t dr = dp & 0xFFu;
							uint32_t dg = (dp >> 8) & 0xFFu;
							uint32_t db = (dp >> 16) & 0xFFu;
							uint32_t or_ = (srA + dr * ia + 127u) / 255u;
							uint32_t og_ = (sgA + dg * ia + 127u) / 255u;
							uint32_t ob_ = (sbA + db * ia + 127u) / 255u;
							row[xx] = 0xFF000000u | (ob_ << 16) | (og_ << 8) | or_;
						}
					}
				}
			}
		}
		return;
	}

	for (int sy = syStart; sy < syEnd; ++sy) {
		int ty = py0 + sy * S;
		for (int sx = sxStart; sx < sxEnd; ++sx) {
			uint32_t sp = mImageGetPixel(src, (unsigned) sx, (unsigned) sy);
			uint32_t sa = ((sp >> 24) * aScale) >> 8;
			if (sa == 0u) continue;
			if (sa > 255u) sa = 255u;
			uint32_t sc = (sa << 24) | (sp & 0x00FFFFFFu);
			int tx = px0 + sx * S;
			for (int oy = 0; oy < S; ++oy) {
				int yy = ty + oy;
				if (yy < 0 || yy >= dh) continue;
				for (int ox = 0; ox < S; ++ox) {
					int xx = tx + ox;
					if (xx < 0 || xx >= dw) continue;
					uint32_t dp = mImageGetPixel(dst, (unsigned) xx, (unsigned) yy);
					mImageSetPixel(dst, (unsigned) xx, (unsigned) yy, mColorMixARGB8(sc, dp));
				}
			}
		}
	}
}

static void BlitUiSprite(struct mImage* dst, const struct mImage* src, int logX, int logY) {
	BlitUiSpriteAlpha(dst, src, logX, logY, 1.0f);
}

/*
 * Alpha-composites src onto dst at logical (x, y) scaled by POKE_EXT_UI_SCALE
 * and global opacity alpha in [0, 1].
 */
static void CompositeImageAlpha(struct mImage* dst, const struct mImage* src, int x, int y, float alpha) {
	BlitUiSpriteAlpha(dst, src, x, y, alpha);
}

/*
 * Alpha-composites src onto dst at logical (x, y) while clipping strictly inside
 * logical [clipX, clipX + clipW) x [clipY, clipY + clipH) (used for dock watermarks).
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
	const int S = (int) POKE_EXT_UI_SCALE;
	int px = x * S;
	int py = y * S;
	int cX = clipX * S;
	int cY = clipY * S;
	int cW = clipW * S;
	int cH = clipH * S;
	int x0 = (px > cX) ? px : cX;
	int y0 = (py > cY) ? py : cY;
	int x1 = (px + (int) src->width * S < cX + cW) ? (px + (int) src->width * S) : (cX + cW);
	int y1 = (py + (int) src->height * S < cY + cH) ? (py + (int) src->height * S) : (cY + cH);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > (int) dst->width) x1 = (int) dst->width;
	if (y1 > (int) dst->height) y1 = (int) dst->height;
	if (x0 >= x1 || y0 >= y1) {
		return;
	}

	uint32_t aScale = (uint32_t) (alpha * 256.0f + 0.5f);
	for (int dy = y0; dy < y1; ++dy) {
		unsigned sy = (unsigned) ((dy - py) / S);
		for (int dx = x0; dx < x1; ++dx) {
			unsigned sx = (unsigned) ((dx - px) / S);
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

/*
 * Alpha-composites src scaled to logical (dstW x dstH) at logical (x, y) on dst
 * (rendered at POKE_EXT_UI_SCALE physical resolution) using premultiplied-alpha
 * bilinear filtering so transparent rims stay halo-free.
 */
static void CompositeImageScaledAlpha(
	struct mImage* dst, const struct mImage* src,
	int x, int y, int dstW, int dstH, float alpha) {
	if (!dst || !src || !dst->data || !src->data || dstW <= 0 || dstH <= 0 || alpha <= 0.001f) {
		return;
	}
	if ((int) src->width == dstW && (int) src->height == dstH) {
		BlitUiSpriteAlpha(dst, src, x, y, alpha);
		return;
	}
	if (alpha > 1.0f) {
		alpha = 1.0f;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int px = x * S;
	int py = y * S;
	int pDstW = dstW * S;
	int pDstH = dstH * S;
	int sw = (int) src->width;
	int sh = (int) src->height;
	if (sw <= 0 || sh <= 0) {
		return;
	}
	uint32_t aScale = (uint32_t) (alpha * 256.0f + 0.5f);
	for (int oy = 0; oy < pDstH; ++oy) {
		int dy = py + oy;
		if (dy < 0 || dy >= (int) dst->height) {
			continue;
		}
		float fy = ((float) oy + 0.5f) * (float) sh / (float) pDstH - 0.5f;
		int y0 = (int) fy;
		if (fy < 0.0f) { y0 = 0; fy = 0.0f; }
		int y1 = (y0 + 1 < sh) ? (y0 + 1) : (sh - 1);
		float wy = fy - (float) y0;
		if (wy < 0.0f) wy = 0.0f;
		if (wy > 1.0f) wy = 1.0f;

		for (int ox = 0; ox < pDstW; ++ox) {
			int dx = px + ox;
			if (dx < 0 || dx >= (int) dst->width) {
				continue;
			}
			float fx = ((float) ox + 0.5f) * (float) sw / (float) pDstW - 0.5f;
			int x0 = (int) fx;
			if (fx < 0.0f) { x0 = 0; fx = 0.0f; }
			int x1 = (x0 + 1 < sw) ? (x0 + 1) : (sw - 1);
			float wx = fx - (float) x0;
			if (wx < 0.0f) wx = 0.0f;
			if (wx > 1.0f) wx = 1.0f;

			uint32_t p00 = mImageGetPixel(src, (unsigned) x0, (unsigned) y0);
			uint32_t p10 = mImageGetPixel(src, (unsigned) x1, (unsigned) y0);
			uint32_t p01 = mImageGetPixel(src, (unsigned) x0, (unsigned) y1);
			uint32_t p11 = mImageGetPixel(src, (unsigned) x1, (unsigned) y1);

			float w00 = (1.0f - wx) * (1.0f - wy);
			float w10 = wx * (1.0f - wy);
			float w01 = (1.0f - wx) * wy;
			float w11 = wx * wy;

			float a00 = (float) ((p00 >> 24) & 0xFFu);
			float a10 = (float) ((p10 >> 24) & 0xFFu);
			float a01 = (float) ((p01 >> 24) & 0xFFu);
			float a11 = (float) ((p11 >> 24) & 0xFFu);
			float aSum = w00 * a00 + w10 * a10 + w01 * a01 + w11 * a11;
			if (aSum < 1.0f) {
				continue;
			}

			float rSum = w00 * a00 * (float) ((p00 >> 16) & 0xFFu)
				+ w10 * a10 * (float) ((p10 >> 16) & 0xFFu)
				+ w01 * a01 * (float) ((p01 >> 16) & 0xFFu)
				+ w11 * a11 * (float) ((p11 >> 16) & 0xFFu);
			float gSum = w00 * a00 * (float) ((p00 >> 8) & 0xFFu)
				+ w10 * a10 * (float) ((p10 >> 8) & 0xFFu)
				+ w01 * a01 * (float) ((p01 >> 8) & 0xFFu)
				+ w11 * a11 * (float) ((p11 >> 8) & 0xFFu);
			float bSum = w00 * a00 * (float) (p00 & 0xFFu)
				+ w10 * a10 * (float) (p10 & 0xFFu)
				+ w01 * a01 * (float) (p01 & 0xFFu)
				+ w11 * a11 * (float) (p11 & 0xFFu);

			uint32_t sa = ((uint32_t) (aSum + 0.5f) * aScale) >> 8;
			if (sa == 0) {
				continue;
			}
			if (sa > 255u) sa = 255u;
			uint32_t sr = (uint32_t) (rSum / aSum + 0.5f);
			uint32_t sg = (uint32_t) (gSum / aSum + 0.5f);
			uint32_t sb = (uint32_t) (bSum / aSum + 0.5f);
			if (sr > 255u) sr = 255u;
			if (sg > 255u) sg = 255u;
			if (sb > 255u) sb = 255u;

			uint32_t sc = (sa << 24) | (sr << 16) | (sg << 8) | sb;
			uint32_t dp = mImageGetPixel(dst, (unsigned) dx, (unsigned) dy);
			mImageSetPixel(dst, (unsigned) dx, (unsigned) dy, mColorMixARGB8(sc, dp));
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
	if (kind != POKE_SPRITE_HOLD && kind != POKE_SPRITE_BALL && id == 0) {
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
	case POKE_SPRITE_BALL:
		snprintf(path, sizeof(path), "%s/balls/%u.png", store->assetsDir, (unsigned) id);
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

static void WriteLE16(uint8_t* p, uint16_t v) {
	p[0] = (uint8_t) (v & 0xFFu);
	p[1] = (uint8_t) ((v >> 8) & 0xFFu);
}

static void WriteLE32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t) (v & 0xFFu);
	p[1] = (uint8_t) ((v >> 8) & 0xFFu);
	p[2] = (uint8_t) ((v >> 16) & 0xFFu);
	p[3] = (uint8_t) ((v >> 24) & 0xFFu);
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

/*
 * Snapshots and validates a 464-byte HPT3 v1 Status Editor packet from GBA EWRAM,
 * decoding balanceModeMask (0x0C0) and passiveAbility (0x0C2) at exact ABI offsets.
 *
 * Params:
 *   gba - Active GBA core providing EWRAM backing memory.
 *   ext - Extension context holding packetPtr and destination statusPacket.
 * Returns:
 *   true on valid HPT3 v1 packet; false on out-of-range pointer or header mismatch.
 * Preconditions:
 *   gba != NULL, ext != NULL, and gba->memory.wram is allocated.
 * Postconditions:
 *   On true, ext->statusPacket holds the decoded snapshot and validPacketsReceived++.
 * Edge cases:
 *   Clamps itemVisibleCount to POKE_EDITOR_ITEM_VISIBLE and NUL-terminates statusUtf8.
 */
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
	pkt->pendingBpCost = ReadLE16(raw + 0x0B0);
	pkt->playerBp = ReadLE16(raw + 0x0B2);
	pkt->rawBpCost = ReadLE16(raw + 0x0B4);
	pkt->draftDirty = raw[0x0B6];
	pkt->billingDialog = raw[0x0B7];
	pkt->billingCursor = raw[0x0B8];
	pkt->editFreeFlag = raw[0x0B9];
	pkt->statePendingBp = raw[0x0BA];
	pkt->movePendingBp = raw[0x0BB];
	pkt->dirtyScopeMask = raw[0x0BC];
	pkt->balanceModeMask = raw[0x0C0];
	ext->activeBalanceModeMask = (uint8_t) (pkt->balanceModeMask & 0x7Fu);
	pkt->passiveFlags = raw[0x0C1];
	pkt->passiveAbility = ReadLE16(raw + 0x0C2);
	pkt->passiveExp = raw[0x0C4];
	pkt->passiveExpReq = raw[0x0C5];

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
	pkt->detailOpen = raw[0x118];
	pkt->detailPage = raw[0x119];
	pkt->pendingBpCost = ReadLE16(raw + 0x11A);
	pkt->playerBp = ReadLE16(raw + 0x11C);
	pkt->rawBpCost = ReadLE16(raw + 0x11E);
	pkt->draftDirty = raw[0x120];
	pkt->billingDialog = raw[0x121];
	pkt->billingCursor = raw[0x122];
	pkt->editFreeFlag = raw[0x123];
	pkt->statePendingBp = raw[0x124];
	pkt->movePendingBp = raw[0x125];
	pkt->dirtyScopeMask = raw[0x126];
	pkt->balanceModeMask = raw[0x128];
	ext->activeBalanceModeMask = (uint8_t) (pkt->balanceModeMask & 0x7Fu);
	pkt->disallowedBonusMask = raw[0x129];

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 464-byte HPT5 v1 Battle Field HUD packet from
 * GBA EWRAM at explicit ABI offsets matching emerald-poketopia mgba_ext.h,
 * including balanceModeMask (0x14C) and battlerPassiveAbilities[4] (0x14E).
 *
 * Params:
 *   gba - Active GBA core providing EWRAM backing memory.
 *   ext - Extension context holding packetPtr and destination battleHudPacket.
 * Returns:
 *   true on valid HPT5 v1 packet; false on bounds or header mismatch.
 * Preconditions:
 *   gba != NULL, ext != NULL, and gba->memory.wram is allocated.
 * Postconditions:
 *   On true, ext->battleHudPacket is zero-initialized and populated at exact offsets.
 * Edge cases:
 *   Rejects pointers outside EWRAM or without 464 B remaining before EWRAM end.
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
	pkt->activePage = raw[0x01F];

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
	pkt->balanceModeMask = raw[0x14C];
	ext->activeBalanceModeMask = (uint8_t) (pkt->balanceModeMask & 0x7Fu);
	pkt->passiveEligibleMask = raw[0x14D];
	for (unsigned b = 0; b < 4u; ++b) {
		pkt->battlerPassiveAbilities[b] = ReadLE16(raw + 0x14Eu + b * 2u);
	}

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
	pkt->economyFlags = raw[0x036];
	pkt->passivePreviewFlags = raw[0x037];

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
	pkt->moneyEarnedInRun = ReadLE32(raw + 0x194u);
	pkt->lastBattleMoneyAwarded = ReadLE32(raw + 0x198u);
	pkt->bonusMoneyAwarded = ReadLE16(raw + 0x19Cu);
	pkt->bonusBpAwarded = ReadLE16(raw + 0x19Eu);
	pkt->specialBattleKind = raw[0x1A0u];
	pkt->resultActionCursor = raw[0x1A1u];
	pkt->resultActionCount = raw[0x1A2u];
	pkt->resultFlags = raw[0x1A3u];

	for (unsigned c = 0; c < POKE_COLOSSEUM_EXTRA_CUP_COUNT; ++c) {
		const uint8_t* p = raw + 0x1A4u + c * 12u;
		pkt->extraCups[c].unlocked = p[0];
		pkt->extraCups[c].masterUnlocked = p[1];
		pkt->extraCups[c].restrictedPolicy = p[2];
		pkt->extraCups[c].gimmickMask = p[3];
		pkt->extraCups[c].rentalOnly = p[4];
		pkt->extraCups[c].singlesClearRank = p[5];
		pkt->extraCups[c].doublesClearRank = p[6];
		pkt->extraCups[c].singlesBestWins = p[7];
		pkt->extraCups[c].doublesBestWins = p[8];
		pkt->extraCups[c].bpClearStd = p[9];
		pkt->extraCups[c].totalClears = ReadLE16(p + 10);
	}
	pkt->specialRuleMode = raw[0x1C8u];
	pkt->cauldronLevel = raw[0x1C9u];
	pkt->survivalHealsLeft = raw[0x1CAu];
	pkt->intermissionSubMode = raw[0x1CBu];
	pkt->intermissionSubCursor = raw[0x1CCu];
	pkt->tradeOppPickedSlot = raw[0x1CDu];
	pkt->survivalAliveMask = raw[0x1CEu];
	pkt->phaseCFlags = raw[0x1CFu];

	if (pkt->screenMode == POKE_COLOSSEUM_MODE_RESULT && pkt->runCleared != 0) {
		ext->uiPopFrames = 8u;
	}

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 464-byte HPT8 v1 Battle Command UI packet from GBA
 * EWRAM, including balanceModeMask (0x16C), actingPassiveAbility (0x16E), and
 * battlerPassiveAbilities[4] (0x170).
 *
 * Params:
 *   gba - Active GBA core providing EWRAM backing memory.
 *   ext - Extension context holding packetPtr and destination battleUiPacket.
 * Returns:
 *   true when an active HPT8 v1 packet was decoded; false on invalid header/bounds
 *   or when raw active == 0 (preserves prior snapshot as backdrop for HPT5).
 * Preconditions:
 *   gba != NULL, ext != NULL, and gba->memory.wram is allocated.
 * Postconditions:
 *   On true, ext->battleUiPacket holds the latest snapshot; on active == 0,
 *   ext->battleUiActive is cleared without wiping battleUiPacket.
 * Edge cases:
 *   NUL-terminates promptUtf8 unconditionally.
 */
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

	if (raw[0x00C] == 0) {
		/* Preserve last active HPT8 snapshot as translucent backdrop while HPT5 is open */
		ext->battleUiActive = false;
		ext->validPacketsReceived++;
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
		mv->effVsAlly = p[0x0F];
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
	pkt->onboardingTipId = raw[0x148u];
	pkt->battleBannerFlags = raw[0x149u];
	pkt->cauldronLevel = raw[0x14Au];
	pkt->moveDetailOpen = raw[0x14Bu];
	for (unsigned i = 0; i < 4u; ++i) {
		const uint8_t* pp = raw + 0x14Cu + i * 8u;
		pkt->popups[i].entryId = ReadLE16(pp + 0u);
		pkt->popups[i].kind = pp[2u];
		pkt->popups[i].state = pp[3u];
		pkt->popups[i].progress = pp[4u];
		pkt->popups[i].flags = pp[5u];
	}
	pkt->balanceModeMask = raw[0x16Cu];
	ext->activeBalanceModeMask = (uint8_t) (pkt->balanceModeMask & 0x7Fu);
	pkt->passiveEligibleMask = raw[0x16Du];
	pkt->actingPassiveAbility = ReadLE16(raw + 0x16Eu);
	for (unsigned i = 0; i < 4u; ++i) {
		pkt->battlerPassiveAbilities[i] = ReadLE16(raw + 0x170u + i * 2u);
	}

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 464-byte HPTA v1 Poketopia Scout packet from GBA EWRAM.
 */
static bool SnapshotScoutPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaScoutPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0);
	uint16_t version = ReadLE16(raw + 4);
	uint16_t screenId = ReadLE16(raw + 6);
	if (magic != POKE_EXT_SCOUT_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_SCOUT_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaScoutPacket* pkt = &ext->scoutPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008u);

	pkt->playerMoney = ReadLE32(raw + 0x00Cu);
	pkt->activeCost = ReadLE32(raw + 0x010u);
	pkt->baseCost = ReadLE32(raw + 0x014u);
	pkt->playerBp = ReadLE16(raw + 0x018u);
	pkt->freeSlots = ReadLE16(raw + 0x01Au);
	pkt->directTotal = ReadLE16(raw + 0x01Cu);
	pkt->directCursor = ReadLE16(raw + 0x01Eu);
	pkt->directScroll = ReadLE16(raw + 0x020u);
	pkt->resultSpecies = ReadLE16(raw + 0x022u);

	pkt->mode = raw[0x024u];
	pkt->phase = raw[0x025u];
	pkt->unlockedTier = raw[0x026u];
	pkt->selectedTier = raw[0x027u];
	pkt->masterBonusMask = raw[0x028u];
	pkt->freeFlags = raw[0x029u];
	pkt->sandboxUnlocked = raw[0x02Au];
	pkt->gachaCursor = raw[0x02Bu];
	pkt->confirmCursor = raw[0x02Cu];
	pkt->directSortMode = raw[0x02Du];
	pkt->directVisibleCount = raw[0x02Eu];
	pkt->resultRarity = raw[0x02Fu];
	pkt->resultDest = raw[0x030u];
	pkt->resultBoxId = raw[0x031u];
	pkt->resultBoxPos = raw[0x032u];
	pkt->statusCode = raw[0x033u];
	memcpy(pkt->activeWeights, raw + 0x034u, sizeof(pkt->activeWeights));

	for (unsigned i = 0; i < POKE_SCOUT_CANDIDATE_COUNT; ++i) {
		const uint8_t* p = raw + 0x038u + i * 16u;
		pkt->candidates[i].species = ReadLE16(p + 0);
		pkt->candidates[i].ability = ReadLE16(p + 2);
		pkt->candidates[i].heldItem = ReadLE16(p + 4);
		pkt->candidates[i].move0 = ReadLE16(p + 6);
		pkt->candidates[i].level = p[8];
		pkt->candidates[i].rarity = p[9];
		pkt->candidates[i].type1 = p[10];
		pkt->candidates[i].type2 = p[11];
		pkt->candidates[i].teraType = p[12];
		pkt->candidates[i].nature = p[13];
		pkt->candidates[i].isShiny = p[14];
		pkt->candidates[i].flags = p[15];
	}

	for (unsigned i = 0; i < POKE_SCOUT_DIRECT_VISIBLE; ++i) {
		const uint8_t* p = raw + 0x0C8u + i * 16u;
		pkt->directRows[i].price = ReadLE32(p + 0);
		pkt->directRows[i].species = ReadLE16(p + 4);
		pkt->directRows[i].ability = ReadLE16(p + 6);
		pkt->directRows[i].catalogIndex = ReadLE16(p + 8);
		pkt->directRows[i].rarity = p[10];
		pkt->directRows[i].requiredTier = p[11];
		pkt->directRows[i].type1 = p[12];
		pkt->directRows[i].type2 = p[13];
		pkt->directRows[i].unlocked = p[14];
		pkt->directRows[i].nature = p[15];
	}

	memcpy(pkt->statusUtf8, raw + 0x148u, sizeof(pkt->statusUtf8));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1u] = '\0';
	pkt->directRankFilter = raw[0x188u];
	pkt->balanceModeMask = raw[0x189u];
	ext->activeBalanceModeMask = (uint8_t) (pkt->balanceModeMask & 0x7Fu);

	ext->validPacketsReceived++;
	return true;
}

static_assert(offsetof(struct PoketopiaScoutPacket, directRankFilter) == 0x188u, "PoketopiaScoutPacket.directRankFilter offset must be 0x188");
static_assert(offsetof(struct PoketopiaScoutPacket, balanceModeMask) == 0x189u, "PoketopiaScoutPacket.balanceModeMask offset must be 0x189");

/*
 * Snapshots and validates a 464-byte HPTC v1 Poketopia Home Hub dashboard
 * packet from GBA EWRAM.
 */
static bool SnapshotHomePacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaHomePacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x000u);
	uint16_t version = ReadLE16(raw + 0x004u);
	uint16_t screenId = ReadLE16(raw + 0x006u);
	if (magic != POKE_EXT_HOME_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_HOME_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaHomePacket* pkt = &ext->homePacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008u);

	pkt->cursor = raw[0x00Cu];
	pkt->modalKind = raw[0x00Du];
	pkt->modalCursor = raw[0x00Eu];
	pkt->previewSource = raw[0x00Fu];
	pkt->previewCount = raw[0x010u];
	pkt->trainerGender = raw[0x011u];
	pkt->omniRingOwned = raw[0x012u];
	pkt->sandboxUnlocked = raw[0x013u];
	pkt->freeFlagsMask = raw[0x014u];
	pkt->cupsUnlockedMask = raw[0x015u];
	pkt->cupsClearedStdMask = raw[0x016u];
	pkt->cupsClearedMasterMask = raw[0x017u];
	pkt->scoutUnlockedTier = raw[0x018u];
	pkt->teamCountConfigured = raw[0x019u];
	pkt->playTimeMinutes = raw[0x01Au];
	pkt->statusCode = raw[0x01Bu];

	pkt->playerMoney = ReadLE32(raw + 0x01Cu);
	pkt->playerBp = ReadLE16(raw + 0x020u);
	pkt->totalWins = ReadLE16(raw + 0x022u);
	pkt->currentStreak = ReadLE16(raw + 0x024u);
	pkt->totalClears = ReadLE16(raw + 0x026u);
	pkt->pcMonCount = ReadLE16(raw + 0x028u);
	pkt->playTimeHours = ReadLE16(raw + 0x02Au);

	memcpy(pkt->trainerNameUtf8, raw + 0x02Cu, sizeof(pkt->trainerNameUtf8));
	pkt->trainerNameUtf8[sizeof(pkt->trainerNameUtf8) - 1u] = '\0';
	memcpy(pkt->statusUtf8, raw + 0x03Cu, sizeof(pkt->statusUtf8));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1u] = '\0';

	for (unsigned i = 0; i < 6u; ++i) {
		const uint8_t* p = raw + 0x07Cu + i * 12u;
		pkt->previewMons[i].species = ReadLE16(p + 0);
		pkt->previewMons[i].heldItem = ReadLE16(p + 2);
		pkt->previewMons[i].level = p[4];
		pkt->previewMons[i].type1 = p[5];
		pkt->previewMons[i].type2 = p[6];
		pkt->previewMons[i].teraType = p[7];
		pkt->previewMons[i].hpPercent = p[8];
		pkt->previewMons[i].status1Code = p[9];
		pkt->previewMons[i].isShiny = p[10];
		pkt->previewMons[i].reserved = p[11];
	}

	pkt->unlockedItemsMask = ReadLE16(raw + 0x0C4u);
	pkt->poketopiaRating = ReadLE16(raw + 0x0C6u);
	pkt->homeStage = raw[0x0C8u];
	pkt->goalCompletedMask = raw[0x0C9u];
	pkt->nextGoalId = raw[0x0CAu];
	pkt->poketopiaRankTier = raw[0x0CBu];
	pkt->animHintFlags = raw[0x0CCu];
	pkt->questCompletedCount = raw[0x0CDu];
	pkt->questActiveTotal = raw[0x0CEu];
	pkt->questClaimableCount = raw[0x0CFu];
	pkt->questCompletionPercent = raw[0x0D0u];
	pkt->questFeaturedId = raw[0x0D1u];
	pkt->questFeaturedState = raw[0x0D2u];
	pkt->pageMode = raw[0x0D3u];
	pkt->subCursor = raw[0x0D4u];
	pkt->trainingPickActive = raw[0x0D5u];
	pkt->trainingPickCursor = raw[0x0D6u];

	if (pkt->animHintFlags != 0) {
		ext->uiPopFrames = 8u;
	}

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 464-byte HPTE v1 Quest Board packet from GBA EWRAM.
 */
static bool SnapshotQuestUiPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaQuestUiPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x000u);
	uint16_t version = ReadLE16(raw + 0x004u);
	uint16_t screenId = ReadLE16(raw + 0x006u);
	if (magic != POKE_EXT_QUEST_UI_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_QUEST_UI_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaQuestUiPacket* pkt = &ext->questUiPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008u);

	pkt->playerMoney = ReadLE32(raw + 0x00Cu);
	pkt->lifetimeQuestBp = ReadLE32(raw + 0x010u);
	pkt->lifetimeQuestMoney = ReadLE32(raw + 0x014u);
	pkt->playerBp = ReadLE16(raw + 0x018u);
	pkt->lastClaimedBp = ReadLE16(raw + 0x01Au);
	pkt->lastClaimedMoney = ReadLE32(raw + 0x01Cu);

	pkt->tab = raw[0x020u];
	pkt->cursor = raw[0x021u];
	pkt->scrollOffset = raw[0x022u];
	pkt->visibleCount = raw[0x023u];
	if (pkt->visibleCount > POKE_QUEST_UI_VISIBLE_ROWS) {
		pkt->visibleCount = POKE_QUEST_UI_VISIBLE_ROWS;
	}
	pkt->filteredTotal = raw[0x024u];
	pkt->totalActiveQuests = raw[0x025u];
	pkt->totalCompleted = raw[0x026u];
	pkt->totalClaimable = raw[0x027u];
	pkt->completionPercent = raw[0x028u];
	pkt->pinnedQuestId = raw[0x029u];
	pkt->statusCode = raw[0x02Au];
	pkt->lastClaimedCount = raw[0x02Bu];
	for (unsigned i = 0; i < POKE_QUEST_UI_TAB_COUNT; ++i) {
		pkt->tabCounts[i] = raw[0x02Cu + i];
	}

	const uint8_t* fd = raw + 0x034u;
	pkt->focused.questId = fd[0x00u];
	pkt->focused.category = fd[0x01u];
	pkt->focused.state = fd[0x02u];
	pkt->focused.percent = fd[0x03u];
	pkt->focused.prereqQuestId = fd[0x04u];
	pkt->focused.prereqCompleted = fd[0x05u];
	pkt->focused.isPinned = fd[0x06u];
	pkt->focused.hasUnlockReward = fd[0x07u];
	pkt->focused.currentValue = ReadLE16(fd + 0x08u);
	pkt->focused.targetValue = ReadLE16(fd + 0x0Au);
	pkt->focused.rewardBp = ReadLE16(fd + 0x0Cu);
	pkt->focused.rewardMoneyHundred = ReadLE16(fd + 0x0Eu);
	pkt->focused.rewardUnlockBit = ReadLE32(fd + 0x10u);

	for (unsigned i = 0; i < POKE_QUEST_UI_VISIBLE_ROWS; ++i) {
		const uint8_t* rp = raw + 0x048u + i * 12u;
		pkt->rows[i].questId = rp[0x00u];
		pkt->rows[i].category = rp[0x01u];
		pkt->rows[i].state = rp[0x02u];
		pkt->rows[i].percent = rp[0x03u];
		pkt->rows[i].currentValue = ReadLE16(rp + 0x04u);
		pkt->rows[i].targetValue = ReadLE16(rp + 0x06u);
		pkt->rows[i].rewardBp = ReadLE16(rp + 0x08u);
		pkt->rows[i].isPinned = rp[0x0Au];
		pkt->rows[i].hasUnlock = rp[0x0Bu];
	}

	memcpy(pkt->statusUtf8, raw + 0x09Cu, sizeof(pkt->statusUtf8));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1u] = '\0';

	if (pkt->statusCode == POKE_QUEST_UI_STATUS_CLAIM) {
		ext->uiPopFrames = 8u;
	}

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots a 64-byte HPTF v1 non-blocking quest completion toast batch and
 * appends each newly completed quest to the 16-entry host cascade queue
 * without altering active modal overlay visibility or screenId.
 */
static bool SnapshotQuestToastPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaQuestToastPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x00u);
	uint16_t version = ReadLE16(raw + 0x04u);
	uint16_t screenId = ReadLE16(raw + 0x06u);
	uint8_t count = raw[0x0Au];
	if (magic != POKE_EXT_QUEST_TOAST_MAGIC || version != POKE_EXT_ABI_VERSION
	 || screenId != POKE_EXT_CMD_QUEST_TOAST_V1 || count == 0u || count > POKE_QUEST_TOAST_MAX) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaQuestToastPacket* pkt = &ext->questToastPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->batchSeq = ReadLE16(raw + 0x08u);
	pkt->count = count;
	pkt->totalClaimable = raw[0x0Bu];
	pkt->completedCount = ReadLE16(raw + 0x0Cu);
	pkt->totalActiveQuests = ReadLE16(raw + 0x0Eu);
	for (unsigned i = 0; i < count; ++i) {
		pkt->questIds[i] = raw[0x10u + i];
		pkt->categories[i] = raw[0x18u + i];
		pkt->rewardBp[i] = ReadLE16(raw + 0x20u + i * 2u);
		pkt->rewardMoneyHundred[i] = ReadLE16(raw + 0x30u + i * 2u);
	}

	if (pkt->batchSeq == 0u || pkt->batchSeq != ext->questToastLastBatchSeq) {
		ext->questToastLastBatchSeq = pkt->batchSeq;
		for (unsigned i = 0; i < count; ++i) {
			if (ext->questToastCount >= POKE_QUEST_TOAST_QUEUE_CAP) {
				ext->questToastHead = (uint8_t) ((ext->questToastHead + 1u) % POKE_QUEST_TOAST_QUEUE_CAP);
				ext->questToastCount--;
				ext->questToastTimer = 0;
			}
			struct PoketopiaQuestToastItem* dst = &ext->questToastQueue[ext->questToastTail];
			dst->questId = pkt->questIds[i];
			dst->category = pkt->categories[i];
			dst->rewardBp = pkt->rewardBp[i];
			dst->rewardMoneyHundred = pkt->rewardMoneyHundred[i];
			dst->chainIndex = (uint8_t) (i + 1u);
			dst->chainTotal = count;
			dst->totalClaimable = pkt->totalClaimable;
			dst->completedCount = pkt->completedCount;
			dst->totalActiveQuests = pkt->totalActiveQuests;
			ext->questToastTail = (uint8_t) ((ext->questToastTail + 1u) % POKE_QUEST_TOAST_QUEUE_CAP);
			ext->questToastCount++;
		}
	}

	ext->validPacketsReceived++;
	return true;
}

static void AppendUtf8Str(char* dst, size_t dstCap, size_t* ioPos, const char* src) {
	if (!dst || !ioPos || !src || *ioPos >= dstCap - 1u) {
		return;
	}
	while (*src && *ioPos + 1u < dstCap) {
		dst[(*ioPos)++] = *src++;
	}
	dst[*ioPos] = '\0';
}

static void FormatBattleMsgMon(
	const struct PoketopiaAssetStore* store,
	uint16_t species,
	uint8_t sideFlags,
	const uint8_t* nickUtf8,
	bool includePrefix,
	char* outBuf,
	size_t outCap) {
	size_t pos = 0;
	outBuf[0] = '\0';
	if (includePrefix && (sideFlags & POKE_BMSG_MON_IS_OPPONENT)) {
		if (sideFlags & POKE_BMSG_MON_IS_WILD) {
			AppendUtf8Str(outBuf, outCap, &pos, "野生の ");
		} else {
			AppendUtf8Str(outBuf, outCap, &pos, "相手の ");
		}
	}
	if ((sideFlags & POKE_BMSG_MON_HAS_CUSTOM_NICK) && nickUtf8 && nickUtf8[0]) {
		AppendUtf8Str(outBuf, outCap, &pos, (const char*) nickUtf8);
		return;
	}
	if (species > 0) {
		char fb[32];
		const char* name = LookupName(
			store ? &store->speciesNames : NULL,
			sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			species, fb, sizeof(fb), "ポケモン");
		AppendUtf8Str(outBuf, outCap, &pos, name);
	} else {
		AppendUtf8Str(outBuf, outCap, &pos, "ポケモン");
	}
}

static void FormatBattleMsgBuff(
	const struct PoketopiaAssetStore* store,
	const struct PoketopiaBattleMsgBuff* b,
	char* outBuf,
	size_t outCap) {
	static const char* const sStatJa[8] = {
		"HP", "攻撃", "防御", "素早さ", "特攻", "特防", "命中率", "回避率"
	};
	static const char* const sFlavorJa[5] = {
		"からい", "しぶい", "あまい", "にがい", "すっぱい"
	};
	static const char* const sStatusJa[7] = {
		"", "毒", "まひ", "眠り", "やけど", "氷", "しもやけ"
	};

	outBuf[0] = '\0';
	if (!b) {
		return;
	}
	char fb[32];
	switch (b->kind) {
	case POKE_BMSG_BUFF_STRING:
		if (store && b->val0 < POKE_BSTR_TABLE_CAP && store->battleStrings.table[b->val0]) {
			snprintf(outBuf, outCap, "%s", store->battleStrings.table[b->val0]);
		}
		break;
	case POKE_BMSG_BUFF_NUMBER:
		snprintf(outBuf, outCap, "%d", (int) b->numVal);
		break;
	case POKE_BMSG_BUFF_MOVE: {
		const char* mv = LookupName(store ? &store->moveNames : NULL, NULL, 0, b->val0, fb, sizeof(fb), "技");
		snprintf(outBuf, outCap, "%s", mv);
		break;
	}
	case POKE_BMSG_BUFF_TYPE: {
		const char* tp = (b->val0 < 21u) ? sTypes[b->val0].name : "ノーマル";
		snprintf(outBuf, outCap, "%s", tp);
		break;
	}
	case POKE_BMSG_BUFF_MON_PREFIX:
		FormatBattleMsgMon(store, b->val0, b->flags, b->textUtf8, true, outBuf, outCap);
		break;
	case POKE_BMSG_BUFF_MON_PLAIN:
		FormatBattleMsgMon(store, b->val0, b->flags, b->textUtf8, false, outBuf, outCap);
		break;
	case POKE_BMSG_BUFF_STAT:
		snprintf(outBuf, outCap, "%s", (b->val0 < 8u) ? sStatJa[b->val0] : "能力");
		break;
	case POKE_BMSG_BUFF_SPECIES: {
		const char* sp = LookupName(
			store ? &store->speciesNames : NULL,
			sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			b->val0, fb, sizeof(fb), "ポケモン");
		snprintf(outBuf, outCap, "%s", sp);
		break;
	}
	case POKE_BMSG_BUFF_FLAVOR:
		snprintf(outBuf, outCap, "%s", (b->val0 < 5u) ? sFlavorJa[b->val0] : "味");
		break;
	case POKE_BMSG_BUFF_ABILITY: {
		const char* ab = LookupName(
			store ? &store->abilityNames : NULL,
			sAbilityNamesFallback,
			sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
			b->val0, fb, sizeof(fb), "特性");
		snprintf(outBuf, outCap, "%s", ab);
		break;
	}
	case POKE_BMSG_BUFF_ITEM: {
		const char* it = LookupName(store ? &store->itemNames : NULL, NULL, 0, b->val0, fb, sizeof(fb), "道具");
		snprintf(outBuf, outCap, "%s", it);
		break;
	}
	case POKE_BMSG_BUFF_STATUS:
		snprintf(outBuf, outCap, "%s", (b->val0 < 7u) ? sStatusJa[b->val0] : "状態異常");
		break;
	case POKE_BMSG_BUFF_RAW_TEXT:
		if (b->textUtf8[0]) {
			snprintf(outBuf, outCap, "%s", (const char*) b->textUtf8);
		}
		break;
	default:
		break;
	}
}

static void FormatBattleMsgTrainer(
	const struct PoketopiaAssetStore* store,
	uint16_t classId,
	const uint8_t* nameUtf8,
	bool isColosseum,
	char* outBuf,
	size_t outCap) {
	outBuf[0] = '\0';
	const char* name = (nameUtf8 && nameUtf8[0]) ? (const char*) nameUtf8 : "トレーナー";
	if (isColosseum) {
		snprintf(outBuf, outCap, "%s", name);
		return;
	}
	const char* cls = (store && classId < POKE_BSTR_CLASS_CAP) ? store->battleStrings.trainerClasses[classId] : NULL;
	if (cls && cls[0]) {
		snprintf(outBuf, outCap, "%s %s", cls, name);
	} else {
		snprintf(outBuf, outCap, "%s", name);
	}
}

static void ExpandBattleMsgUtf8(
	const struct PoketopiaAssetStore* store,
	const struct PoketopiaBattleMsgPacket* pkt,
	char* outBuf,
	size_t outCap) {
	outBuf[0] = '\0';
	if (!pkt || outCap == 0) {
		return;
	}
	const char* tmpl = NULL;
	const struct PoketopiaBattleStringsTable* bt = (store && store->battleStrings.loaded) ? &store->battleStrings : NULL;

	if ((pkt->flags & POKE_BMSG_FLAG_FALLBACK_ONLY) != 0u || !bt) {
		snprintf(outBuf, outCap, "%s", (const char*) pkt->fallbackAscii);
		return;
	}

	if (pkt->stringId == 8u && (pkt->flags & POKE_BMSG_FLAG_IS_COLOSSEUM) != 0u) {
		snprintf(outBuf, outCap, "良い 勝負だった！ また 戦おう！");
		return;
	}

	if (pkt->subVariant > 0u && pkt->subVariant < POKE_BSTR_VARIANT_CAP && bt->variants[pkt->subVariant]) {
		tmpl = bt->variants[pkt->subVariant];
	} else if (pkt->effTier == POKE_BMSG_EFF_SUPER_4X) {
		if (pkt->stringId == 204u && bt->variants[101]) tmpl = bt->variants[101];
		else if (pkt->stringId == 714u && bt->variants[102]) tmpl = bt->variants[102];
		else if (pkt->stringId == 669u && bt->variants[103]) tmpl = bt->variants[103];
	} else if (pkt->effTier == POKE_BMSG_EFF_NVE_QUARTER) {
		if (pkt->stringId == 203u && bt->variants[104]) tmpl = bt->variants[104];
		else if (pkt->stringId == 713u && bt->variants[105]) tmpl = bt->variants[105];
		else if (pkt->stringId == 670u && bt->variants[106]) tmpl = bt->variants[106];
	}

	if (!tmpl && pkt->stringId < POKE_BSTR_TABLE_CAP && bt->table[pkt->stringId]) {
		tmpl = bt->table[pkt->stringId];
	}
	if (!tmpl || tmpl[0] == '\0') {
		snprintf(outBuf, outCap, "%s", (const char*) pkt->fallbackAscii);
		return;
	}

	size_t pos = 0;
	const char* p = tmpl;
	while (*p && pos + 1u < outCap) {
		if (*p == '{') {
			const char* end = strchr(p + 1, '}');
			if (end) {
				char tok[32];
				size_t tlen = (size_t) (end - (p + 1));
				if (tlen >= sizeof(tok)) {
					tlen = sizeof(tok) - 1u;
				}
				memcpy(tok, p + 1, tlen);
				tok[tlen] = '\0';

				char rep[160];
				rep[0] = '\0';
				char fb[32];

				if (strcmp(tok, "atk") == 0 && pkt->atkSlot < 4u) {
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[pkt->atkSlot];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, true, rep, sizeof(rep));
				} else if (strcmp(tok, "def") == 0 && pkt->defSlot < 4u) {
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[pkt->defSlot];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, true, rep, sizeof(rep));
				} else if (strcmp(tok, "defPlain") == 0 && pkt->defSlot < 4u) {
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[pkt->defSlot];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, false, rep, sizeof(rep));
				} else if (strcmp(tok, "eff") == 0 && pkt->effSlot < 4u) {
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[pkt->effSlot];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, true, rep, sizeof(rep));
				} else if (strcmp(tok, "scr") == 0 && pkt->scrSlot < 4u) {
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[pkt->scrSlot];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, true, rep, sizeof(rep));
				} else if (strcmp(tok, "atkPartner") == 0 && pkt->atkSlot < 4u) {
					uint8_t pSlot = pkt->atkSlot ^ 1u;
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[pSlot];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, false, rep, sizeof(rep));
				} else if (strcmp(tok, "scrPartner") == 0 && pkt->scrSlot < 4u) {
					uint8_t pSlot = pkt->scrSlot ^ 1u;
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[pSlot];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, false, rep, sizeof(rep));
				} else if (strcmp(tok, "pMon1") == 0) {
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[0];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, false, rep, sizeof(rep));
				} else if (strcmp(tok, "pMon2") == 0) {
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[1];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, false, rep, sizeof(rep));
				} else if (strcmp(tok, "oMon1") == 0) {
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[2];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, false, rep, sizeof(rep));
				} else if (strcmp(tok, "oMon2") == 0) {
					const struct PoketopiaBattleMsgMon* m = &pkt->battlers[3];
					FormatBattleMsgMon(store, m->species, m->sideFlags, m->nickUtf8, false, rep, sizeof(rep));
				} else if (strcmp(tok, "buff1") == 0) {
					FormatBattleMsgBuff(store, &pkt->buffs[0], rep, sizeof(rep));
				} else if (strcmp(tok, "buff2") == 0) {
					FormatBattleMsgBuff(store, &pkt->buffs[1], rep, sizeof(rep));
				} else if (strcmp(tok, "buff3") == 0) {
					FormatBattleMsgBuff(store, &pkt->buffs[2], rep, sizeof(rep));
				} else if (strcmp(tok, "move") == 0) {
					const char* mv = LookupName(&store->moveNames, NULL, 0, pkt->currentMove, fb, sizeof(fb), "技");
					snprintf(rep, sizeof(rep), "%s", mv);
				} else if (strcmp(tok, "lastMove") == 0) {
					const char* mv = LookupName(&store->moveNames, NULL, 0, pkt->lastMove, fb, sizeof(fb), "技");
					snprintf(rep, sizeof(rep), "%s", mv);
				} else if (strcmp(tok, "item") == 0) {
					const char* it = LookupName(&store->itemNames, NULL, 0, pkt->lastItem, fb, sizeof(fb), "道具");
					snprintf(rep, sizeof(rep), "%s", it);
				} else if (strcmp(tok, "lastAbility") == 0) {
					const char* ab = LookupName(&store->abilityNames, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->lastAbility, fb, sizeof(fb), "特性");
					snprintf(rep, sizeof(rep), "%s", ab);
				} else if (strcmp(tok, "atkAbility") == 0 && pkt->atkSlot < 4u) {
					const char* ab = LookupName(&store->abilityNames, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->battlerAbilities[pkt->atkSlot], fb, sizeof(fb), "特性");
					snprintf(rep, sizeof(rep), "%s", ab);
				} else if (strcmp(tok, "defAbility") == 0 && pkt->defSlot < 4u) {
					const char* ab = LookupName(&store->abilityNames, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->battlerAbilities[pkt->defSlot], fb, sizeof(fb), "特性");
					snprintf(rep, sizeof(rep), "%s", ab);
				} else if (strcmp(tok, "effAbility") == 0 && pkt->effSlot < 4u) {
					const char* ab = LookupName(&store->abilityNames, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->battlerAbilities[pkt->effSlot], fb, sizeof(fb), "特性");
					snprintf(rep, sizeof(rep), "%s", ab);
				} else if (strcmp(tok, "scrAbility") == 0 && pkt->scrSlot < 4u) {
					const char* ab = LookupName(&store->abilityNames, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->battlerAbilities[pkt->scrSlot], fb, sizeof(fb), "特性");
					snprintf(rep, sizeof(rep), "%s", ab);
				} else if (strcmp(tok, "moveType") == 0) {
					snprintf(rep, sizeof(rep), "%s", (pkt->moveType < 21u) ? sTypes[pkt->moveType].name : "ノーマル");
				} else if (strcmp(tok, "trainer1") == 0) {
					FormatBattleMsgTrainer(store, pkt->trainer1Class, pkt->trainer1Utf8, (pkt->flags & POKE_BMSG_FLAG_IS_COLOSSEUM) != 0u, rep, sizeof(rep));
				} else if (strcmp(tok, "trainer2") == 0) {
					FormatBattleMsgTrainer(store, pkt->trainer2Class, pkt->trainer2Utf8, false, rep, sizeof(rep));
				} else if (strcmp(tok, "partner") == 0) {
					snprintf(rep, sizeof(rep), "%s", pkt->trainer2Utf8[0] ? (const char*) pkt->trainer2Utf8 : "味方");
				} else if (strcmp(tok, "player") == 0) {
					snprintf(rep, sizeof(rep), "%s", pkt->playerUtf8[0] ? (const char*) pkt->playerUtf8 : "プレイヤー");
				} else if (strcmp(tok, "atkTeam") == 0) {
					snprintf(rep, sizeof(rep), "%s", (pkt->atkSlot >= 2u && pkt->atkSlot < 4u) ? "相手" : "味方");
				} else if (strcmp(tok, "defTeam") == 0) {
					snprintf(rep, sizeof(rep), "%s", (pkt->defSlot >= 2u && pkt->defSlot < 4u) ? "相手" : "味方");
				} else if (strcmp(tok, "effTeam") == 0) {
					snprintf(rep, sizeof(rep), "%s", (pkt->effSlot >= 2u && pkt->effSlot < 4u) ? "相手" : "味方");
				} else if (strcmp(tok, "fallback") == 0) {
					snprintf(rep, sizeof(rep), "%s", (const char*) pkt->fallbackAscii);
				}

				AppendUtf8Str(outBuf, outCap, &pos, rep);
				p = end + 1;
				continue;
			}
		}
		outBuf[pos++] = *p++;
		outBuf[pos] = '\0';
	}
}

/*
 * Snapshots a 464-byte HPTG non-modal battle message packet from EWRAM, expands
 * its Japanese template (with Champions 4x/0.25x overrides), and appends new
 * lines to the 32-entry battleLog ring buffer without altering activeScreen.
 */
static bool SnapshotBattleMsgPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaBattleMsgPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x000u);
	uint16_t version = ReadLE16(raw + 0x004u);
	uint16_t screenId = ReadLE16(raw + 0x006u);
	if (magic != POKE_EXT_BATTLE_MSG_MAGIC || version != POKE_EXT_ABI_VERSION
	 || screenId != POKE_EXT_CMD_BATTLE_MSG_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaBattleMsgPacket prev = ext->battleMsgPacket;
	bool wasActive = ext->battleMsgActive;

	struct PoketopiaBattleMsgPacket* pkt = &ext->battleMsgPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008u);
	pkt->visible = raw[0x00Cu];
	pkt->flags = raw[0x00Du];
	pkt->textSpeed = raw[0x00Eu];
	pkt->effTier = raw[0x00Fu];
	pkt->stringId = ReadLE16(raw + 0x010u);
	pkt->subVariant = ReadLE16(raw + 0x012u);
	pkt->atkSlot = raw[0x014u];
	pkt->defSlot = raw[0x015u];
	pkt->effSlot = raw[0x016u];
	pkt->scrSlot = raw[0x017u];
	pkt->msgSlot = raw[0x018u];
	pkt->moveType = raw[0x019u];
	pkt->currentMove = ReadLE16(raw + 0x01Au);
	pkt->lastMove = ReadLE16(raw + 0x01Cu);
	pkt->lastItem = ReadLE16(raw + 0x01Eu);
	pkt->lastAbility = ReadLE16(raw + 0x020u);
	for (unsigned i = 0; i < 4u; ++i) {
		pkt->battlerAbilities[i] = ReadLE16(raw + 0x022u + i * 2u);
	}
	pkt->trainer1Class = ReadLE16(raw + 0x02Au);
	pkt->trainer2Class = ReadLE16(raw + 0x02Cu);
	pkt->partnerClass = ReadLE16(raw + 0x02Eu);

	for (unsigned i = 0; i < 4u; ++i) {
		const uint8_t* m = raw + 0x030u + i * 24u;
		pkt->battlers[i].species = ReadLE16(m + 0u);
		pkt->battlers[i].sideFlags = m[2u];
		memcpy(pkt->battlers[i].nickUtf8, m + 4u, 20u);
		pkt->battlers[i].nickUtf8[19u] = '\0';
	}
	for (unsigned i = 0; i < 3u; ++i) {
		const uint8_t* b = raw + 0x090u + i * 32u;
		pkt->buffs[i].kind = b[0u];
		pkt->buffs[i].flags = b[1u];
		pkt->buffs[i].val0 = ReadLE16(b + 2u);
		pkt->buffs[i].numVal = (int32_t) ReadLE32(b + 4u);
		memcpy(pkt->buffs[i].textUtf8, b + 8u, 24u);
		pkt->buffs[i].textUtf8[23u] = '\0';
	}

	memcpy(pkt->trainer1Utf8, raw + 0x0F0u, 32u);
	pkt->trainer1Utf8[31u] = '\0';
	memcpy(pkt->trainer2Utf8, raw + 0x110u, 24u);
	pkt->trainer2Utf8[23u] = '\0';
	memcpy(pkt->playerUtf8, raw + 0x128u, 20u);
	pkt->playerUtf8[19u] = '\0';
	memcpy(pkt->fallbackAscii, raw + 0x13Cu, 136u);
	pkt->fallbackAscii[135u] = '\0';
	pkt->pageIndex = raw[0x1C4u];
	pkt->totalPages = raw[0x1C5u];

	ext->battleMsgActive = (pkt->visible != 0u);
	ext->battleMsgInBattle = ((pkt->flags & POKE_BMSG_FLAG_IN_BATTLE) != 0u);
	if (!ext->battleMsgActive && !ext->battleMsgInBattle) {
		ext->battleLogHead = 0;
		ext->battleLogCount = 0;
		ext->battleMsgRenderedUtf8[0] = '\0';
	} else if (ext->battleMsgActive) {
		EnsureAssetsLoaded(ext);
		char nextRendered[sizeof(ext->battleMsgRenderedUtf8)];
		ExpandBattleMsgUtf8(ext->assets, pkt, nextRendered, sizeof(nextRendered));

		/* Distinguish a genuinely new narration line from a WAITING_KEY status tick. */
		bool isWaitTickOnly = wasActive
			&& prev.visible != 0u
			&& prev.stringId == pkt->stringId
			&& prev.subVariant == pkt->subVariant
			&& strcmp(ext->battleMsgRenderedUtf8, nextRendered) == 0;

		if (!isWaitTickOnly) {
			snprintf(ext->battleMsgRenderedUtf8, sizeof(ext->battleMsgRenderedUtf8), "%s", nextRendered);
			/* Headless fast battle messaging finishes GBA text in 1 frame: reveal crisply immediately when FAST/INSTANT. */
			ext->battleMsgRevealChars = ((pkt->flags & POKE_BMSG_FLAG_INSTANT_SPEED) != 0u || pkt->textSpeed >= 2u) ? 0xFFFFu : 0u;
			ext->battleMsgFrameTick = 0u;

			if (nextRendered[0] != '\0') {
				uint8_t slot = ext->battleLogHead;
				snprintf(ext->battleLog[slot], sizeof(ext->battleLog[slot]), "%s", nextRendered);
				ext->battleLogHead = (uint8_t) ((slot + 1u) % POKE_BATTLE_LOG_CAP);
				if (ext->battleLogCount < POKE_BATTLE_LOG_CAP) {
					ext->battleLogCount++;
				}
			}
		}
	}

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 464-byte HPTD v1 HD Pokemon Box & Party Organizer
 * packet from GBA EWRAM.
 */
static bool SnapshotBoxUiPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaBoxUiPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x000u);
	uint16_t version = ReadLE16(raw + 0x004u);
	uint16_t screenId = ReadLE16(raw + 0x006u);
	if (magic != POKE_EXT_BOX_UI_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_BOX_UI_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaBoxUiPacket* pkt = &ext->boxUiPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008u);

	pkt->pane = raw[0x00Cu];
	pkt->boxId = raw[0x00Du];
	pkt->boxCursor = raw[0x00Eu];
	pkt->partyCursor = raw[0x00Fu];
	pkt->partyCount = raw[0x010u];
	pkt->boxCount = raw[0x011u];
	pkt->boxOccupiedCount = raw[0x012u];
	pkt->boxMatchCount = raw[0x013u];
	pkt->modalKind = raw[0x014u];
	pkt->modalCursor = raw[0x015u];
	pkt->holdingActive = raw[0x016u];
	pkt->holdingPane = raw[0x017u];
	pkt->holdingBoxId = raw[0x018u];
	pkt->holdingSlot = raw[0x019u];
	pkt->holdingSpecies = ReadLE16(raw + 0x01Au);
	pkt->filterType = raw[0x01Cu];
	pkt->filterAttr = raw[0x01Du];
	pkt->sortMode = raw[0x01Eu];
	pkt->statusCode = raw[0x01Fu];
	pkt->totalPcMons = ReadLE16(raw + 0x020u);
	pkt->totalMatchedMons = ReadLE16(raw + 0x022u);

	pkt->boxMatchMask = ReadLE16(raw + 0x024u);
	pkt->holdingHeldItem = ReadLE16(raw + 0x026u);
	memcpy(pkt->boxNameUtf8, raw + 0x028u, sizeof(pkt->boxNameUtf8));
	pkt->boxNameUtf8[sizeof(pkt->boxNameUtf8) - 1u] = '\0';
	memcpy(pkt->statusUtf8, raw + 0x038u, sizeof(pkt->statusUtf8));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1u] = '\0';

	for (unsigned i = 0; i < 6u; ++i) {
		const uint8_t* p = raw + 0x074u + i * 8u;
		pkt->partyCells[i].species = ReadLE16(p + 0);
		pkt->partyCells[i].heldItem = ReadLE16(p + 2);
		pkt->partyCells[i].level = p[4];
		pkt->partyCells[i].teamMask = p[5];
		pkt->partyCells[i].flags = p[6];
		pkt->partyCells[i].teraType = p[7];
	}

	for (unsigned i = 0; i < POKE_EDITOR_BOX_SLOTS; ++i) {
		const uint8_t* p = raw + 0x0A4u + i * 8u;
		pkt->boxCells[i].species = ReadLE16(p + 0);
		pkt->boxCells[i].heldItem = ReadLE16(p + 2);
		pkt->boxCells[i].level = p[4];
		pkt->boxCells[i].teamMask = p[5];
		pkt->boxCells[i].flags = p[6];
		pkt->boxCells[i].teraType = p[7];
	}

	{
		const uint8_t* f = raw + 0x194u;
		pkt->focusedMon.species = ReadLE16(f + 0);
		pkt->focusedMon.item = ReadLE16(f + 2);
		pkt->focusedMon.ability = ReadLE16(f + 4);
		for (unsigned m = 0; m < 4u; ++m) {
			pkt->focusedMon.moves[m] = ReadLE16(f + 6 + m * 2u);
		}
		pkt->focusedMon.level = f[14];
		pkt->focusedMon.teraType = f[15];
		pkt->focusedMon.type1 = f[16];
		pkt->focusedMon.type2 = f[17];
		pkt->focusedMon.typeDisplayPolicy = f[18];
		pkt->focusedMon.selectionOrder = f[19];
		for (unsigned s = 0; s < 6u; ++s) {
			pkt->focusedMon.stats[s] = ReadLE16(f + 20 + s * 2u);
		}
	}

	pkt->focusedNature = raw[0x1B4u];
	pkt->focusedGender = raw[0x1B5u];
	pkt->focusedBall = raw[0x1B6u];
	pkt->focusedTeamMask = raw[0x1B7u];
	pkt->focusedEvTotal = ReadLE16(raw + 0x1B8u);
	pkt->focusedFlags = raw[0x1BAu];
	pkt->focusedEvMode = raw[0x1BBu];
	pkt->assistCursor = raw[0x1BCu];
	pkt->sparringFormat = raw[0x1BDu];
	pkt->assistFlags = raw[0x1BEu];
	pkt->filterRank = raw[0x1BFu];
	pkt->balanceModeMask = raw[0x1C0u];
	ext->activeBalanceModeMask = (uint8_t) (pkt->balanceModeMask & 0x7Fu);

	ext->validPacketsReceived++;
	return true;
}

static_assert(offsetof(struct PoketopiaBoxUiPacket, filterRank) == 0x1BFu, "PoketopiaBoxUiPacket.filterRank offset must be 0x1BF");
static_assert(offsetof(struct PoketopiaBoxUiPacket, balanceModeMask) == 0x1C0u, "PoketopiaBoxUiPacket.balanceModeMask offset must be 0x1C0");

/* =========================================================================
 * Optional real-play diagnostic JSONL logger (enabled by POKE_PLAY_LOG_PATH)
 * ========================================================================= */

static uint32_t PlayLogFrame(const struct GBA* gba) {
	return gba ? gba->video.frameCounter : 0u;
}

static uint32_t PlayLogHashBytes(const uint8_t* s, size_t maxLen) {
	uint32_t h = 2166136261u;
	if (!s) {
		return h;
	}
	for (size_t i = 0; i < maxLen && s[i] != '\0'; ++i) {
		h ^= s[i];
		h *= 16777619u;
	}
	return h;
}

static void PlayLogFormatTimestamp(char* out, size_t outSize) {
	time_t now = time(NULL);
	struct tm tmBuf;
	memset(&tmBuf, 0, sizeof(tmBuf));
#if defined(_WIN32)
	localtime_s(&tmBuf, &now);
#else
	localtime_r(&now, &tmBuf);
#endif
	if (strftime(out, outSize, "%Y-%m-%dT%H:%M:%S", &tmBuf) == 0) {
		snprintf(out, outSize, "1970-01-01T00:00:00");
	}
}

static void PlayLogWriteJsonStr(FILE* f, const char* s) {
	fputc('"', f);
	if (s) {
		for (const unsigned char* p = (const unsigned char*) s; *p != '\0'; ++p) {
			unsigned char c = *p;
			if (c == '"') {
				fputs("\\\"", f);
			} else if (c == '\\') {
				fputs("\\\\", f);
			} else if (c == '\n') {
				fputs("\\n", f);
			} else if (c == '\r') {
				fputs("\\r", f);
			} else if (c == '\t') {
				fputs("\\t", f);
			} else if (c < 0x20u) {
				fprintf(f, "\\u%04x", (unsigned) c);
			} else {
				fputc((int) c, f);
			}
		}
	}
	fputc('"', f);
}

static const char* PlayLogScreenName(uint16_t screenId) {
	switch (screenId) {
	case POKE_EXT_CMD_HIDE:             return "HIDE";
	case POKE_EXT_CMD_TEAM_PREVIEW_V4:  return "HPT1_TEAM_PREVIEW";
	case POKE_EXT_CMD_TEAM_EDITOR_V1:   return "HPT2_TEAM_EDITOR";
	case POKE_EXT_CMD_STATUS_EDITOR_V1: return "HPT3_STATUS_EDITOR";
	case POKE_EXT_CMD_MOVE_EDITOR_V1:   return "HPT4_MOVE_EDITOR";
	case POKE_EXT_CMD_BATTLE_HUD_V1:    return "HPT5_BATTLE_HUD";
	case POKE_EXT_CMD_BATTLE_LIVE_V1:   return "HPT6_BATTLE_LIVE";
	case POKE_EXT_CMD_COLOSSEUM_V1:     return "HPT7_COLOSSEUM";
	case POKE_EXT_CMD_BATTLE_UI_V1:     return "HPT8_BATTLE_UI";
	case POKE_EXT_CMD_PARTY_UI_V1:      return "HPT9_PARTY_UI";
	case POKE_EXT_CMD_SCOUT_V1:         return "HPTA_SCOUT";
	case POKE_EXT_CMD_AI_SELECT_V1:     return "HPTB_AI_SELECT";
	case POKE_EXT_CMD_HOME_V1:          return "HPTC_HOME";
	case POKE_EXT_CMD_BOX_UI_V1:        return "HPTD_BOX_UI";
	case POKE_EXT_CMD_QUEST_UI_V1:      return "HPTE_QUEST_UI";
	case POKE_EXT_CMD_QUEST_TOAST_V1:   return "HPTF_QUEST_TOAST";
	case POKE_EXT_CMD_BATTLE_MSG_V1:    return "HPTG_BATTLE_MSG";
	case POKE_EXT_CMD_OPTION_MENU_V1:   return "HPTH_OPTION";
	case POKE_EXT_CMD_SUMMARY_UI_V1:    return "HPTI_SUMMARY";
	case POKE_EXT_CMD_PARTY_PICKER_V1:  return "HPTJ_PARTY_PICKER";
	case POKE_EXT_CMD_DIAG_EVENT_V1:    return "DIAG_EVENT";
	case POKE_EXT_CMD_POKEDEX_V1:       return "HPTK_POKEDEX";
	default:                            return "UNKNOWN";
	}
}

static const char* PlayLogCupName(uint8_t cupId) {
	static const char* const kCups[8] = {
		"gate", "sunset", "factory", "castle",
		"starview", "reverse", "survival", "neon",
	};
	return (cupId < 8u) ? kCups[cupId] : "unknown";
}

static const char* PlayLogEntrySourceName(uint8_t src) {
	switch (src) {
	case 0u: return "party";
	case 1u: return "battle_team";
	case 2u: return "rental";
	default: return "unknown";
	}
}

static const char* PlayLogRestrictedPolicyName(uint8_t pol) {
	switch (pol) {
	case 0u: return "UNLIMITED";
	case 1u: return "NONE";
	case 2u: return "MAX_2";
	case 3u: return "NO_MYTHICAL";
	default: return "UNKNOWN";
	}
}

static const char* PlayLogRuleViolationName(uint8_t viol) {
	switch (viol) {
	case 0u:    return "OK";
	case 1u:    return "INVALID_PARTY";
	case 2u:    return "TOO_FEW_MONS";
	case 3u:    return "TOO_MANY_MONS";
	case 4u:    return "EMPTY_OR_EGG_SLOT";
	case 5u:    return "DUPLICATE_ITEM";
	case 6u:    return "DUPLICATE_SPECIES";
	case 7u:    return "RESTRICTED_LIMIT";
	case 8u:    return "MYTHICAL_DISALLOWED";
	case 9u:    return "SPECIES_COST_EXCEEDED";
	case 10u:   return "COST_LIMIT_EXCEEDED";
	case 11u:   return "DISALLOWED_BONUS_MOVE";
	case 0xFEu: return "LOCKED_RENTAL";
	case 0xFFu: return "LOCKED_OR_PICK_MISMATCH";
	default:    return "UNKNOWN";
	}
}

static const char* PlayLogColosseumResultName(uint8_t res) {
	switch (res) {
	case 0u:  return "OK";
	case 1u:  return "INVALID_ARG";
	case 2u:  return "LOCKED_CUP";
	case 3u:  return "LOCKED_RANK";
	case 4u:  return "LOCKED_RENTAL";
	case 5u:  return "RENTAL_REQUIRED";
	case 6u:  return "RULE_VIOLATION";
	case 7u:  return "RUN_NOT_ACTIVE";
	case 8u:  return "INSUFFICIENT_BP";
	case 9u:  return "ALREADY_UNLOCKED";
	case 10u: return "OWN_PARTY_REQUIRED";
	default:  return "UNKNOWN";
	}
}

static const char* PlayLogBattleOutcomeName(uint8_t outcome) {
	switch (outcome) {
	case 1u:   return "WON";
	case 2u:   return "LOST";
	case 3u:   return "DREW";
	case 4u:   return "RAN";
	case 5u:   return "PLAYER_TELEPORTED";
	case 6u:   return "MON_FLED";
	case 7u:   return "CAUGHT";
	case 8u:   return "NO_SAFARI_BALLS";
	case 9u:   return "FORFEITED";
	case 10u:  return "MON_TELEPORTED";
	case 128u: return "LINK_BATTLE_RAN";
	default:   return "UNKNOWN";
	}
}

static const char* PlayLogColosseumModeName(uint8_t mode) {
	switch (mode) {
	case 0u: return "lobby";
	case 1u: return "intermission";
	case 2u: return "result";
	default: return "unknown";
	}
}

static void PlayLogResetTrackers(struct GBAPoketopiaExt* ext) {
	ext->lastLoggedScreen = POKE_EXT_CMD_HIDE;
	ext->lastLoggedBalanceMask = 0u;
	ext->lastLoggedBattleLive = false;
	ext->lastLoggedBattleUi = false;
	ext->lastLoggedSurrenderOpen = false;
	ext->lastLoggedBattleTurn = 0u;
	ext->lastLoggedPreviewPicked = 0xFFu;
	ext->lastLoggedPickerCategory = 0xFFu;
	ext->lastLoggedPickerStatusHash = 0u;
	memset(ext->lastLoggedColosseumSig, 0xFF, sizeof(ext->lastLoggedColosseumSig));
	ext->lastLoggedColosseumStatusHash = 0u;
}

/*
 * Lazily opens the JSONL play log file specified by POKE_PLAY_LOG_PATH once per
 * emulator lifetime. Returns NULL with zero I/O overhead when the env var is unset.
 */
static FILE* PlayLogEnsureOpen(struct GBAPoketopiaExt* ext) {
	if (!ext) {
		return NULL;
	}
	if (ext->playLogFile) {
		return (FILE*) ext->playLogFile;
	}
	if (ext->playLogChecked) {
		return NULL;
	}
	ext->playLogChecked = true;

	FILE* f = NULL;
	char utf8Path[1024];
	utf8Path[0] = '\0';

#if defined(_WIN32)
	const wchar_t* wpath = _wgetenv(L"POKE_PLAY_LOG_PATH");
	if (!wpath || wpath[0] == L'\0') {
		return NULL;
	}
	f = _wfopen(wpath, L"a");
	if (!f) {
		return NULL;
	}
	if (WideCharToMultiByte(CP_UTF8, 0, wpath, -1, utf8Path, (int) sizeof(utf8Path), NULL, NULL) <= 0) {
		utf8Path[0] = '\0';
	}
#else
	const char* path = getenv("POKE_PLAY_LOG_PATH");
	if (!path || path[0] == '\0') {
		return NULL;
	}
	f = fopen(path, "a");
	if (!f) {
		return NULL;
	}
	snprintf(utf8Path, sizeof(utf8Path), "%s", path);
#endif

	ext->playLogFile = f;
	if (!ext->playLogHeaderWritten) {
		char ts[32];
		PlayLogFormatTimestamp(ts, sizeof(ts));
		fprintf(f, "{\"ts\":\"%s\",\"frame\":0,\"level\":\"info\",\"event\":\"session_start\",\"abi\":%u,\"logPath\":",
			ts, (unsigned) POKE_EXT_ABI_VERSION);
		PlayLogWriteJsonStr(f, utf8Path);
		fputs("}\n", f);
		fflush(f);
		ext->playLogHeaderWritten = true;
	}
	return f;
}

static void PlayLogClose(struct GBAPoketopiaExt* ext) {
	if (!ext || !ext->playLogFile) {
		return;
	}
	FILE* f = (FILE*) ext->playLogFile;
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	fprintf(f, "{\"ts\":\"%s\",\"frame\":0,\"level\":\"info\",\"event\":\"session_end\",\"validPackets\":%u,\"invalidPackets\":%u}\n",
		ts, (unsigned) ext->validPacketsReceived, (unsigned) ext->invalidPacketsRejected);
	fflush(f);
	fclose(f);
	ext->playLogFile = NULL;
	ext->playLogChecked = false;
	ext->playLogHeaderWritten = false;
}

static void PlayLogSimpleEvent(const struct GBA* gba, struct GBAPoketopiaExt* ext, const char* level, const char* eventName) {
	FILE* f = PlayLogEnsureOpen(ext);
	if (!f) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"%s\",\"event\":\"%s\"}\n",
		ts, (unsigned) PlayLogFrame(gba), level, eventName);
	fflush(f);
}

static void PlayLogScreenChange(const struct GBA* gba, struct GBAPoketopiaExt* ext, uint16_t fromScreen, uint16_t toScreen) {
	FILE* f = PlayLogEnsureOpen(ext);
	ext->lastLoggedScreen = toScreen;
	if (!f) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"info\",\"event\":\"screen\",\"from\":\"%s\",\"to\":\"%s\",\"modeMask\":\"0x%02X\"}\n",
		ts, (unsigned) PlayLogFrame(gba), PlayLogScreenName(fromScreen), PlayLogScreenName(toScreen),
		(unsigned) ext->activeBalanceModeMask);
	fflush(f);
}

static void PlayLogBalanceMode(const struct GBA* gba, struct GBAPoketopiaExt* ext, uint8_t fromMask, uint8_t toMask) {
	FILE* f = PlayLogEnsureOpen(ext);
	ext->lastLoggedBalanceMask = toMask;
	if (!f) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"info\",\"event\":\"balance_mode\",\"from\":\"0x%02X\",\"to\":\"0x%02X\"}\n",
		ts, (unsigned) PlayLogFrame(gba), (unsigned) fromMask, (unsigned) toMask);
	fflush(f);
}

static void PlayLogPacketRejected(const struct GBA* gba, struct GBAPoketopiaExt* ext, uint16_t cmd) {
	FILE* f = PlayLogEnsureOpen(ext);
	if (!f) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"error\",\"event\":\"packet_rejected\",\"cmd\":\"0x%04X\",\"screen\":\"%s\",\"ptr\":\"0x%08X\",\"invalidTotal\":%u}\n",
		ts, (unsigned) PlayLogFrame(gba), (unsigned) cmd, PlayLogScreenName(cmd),
		(unsigned) ext->packetPtr, (unsigned) ext->invalidPacketsRejected);
	fflush(f);
}

static void PlayLogMaybeColosseum(const struct GBA* gba, struct GBAPoketopiaExt* ext) {
	const struct PoketopiaColosseumPacket* pkt = &ext->colosseumPacket;
	uint8_t sig[11] = {
		pkt->screenMode, pkt->activeTab, pkt->selectedCup, pkt->selectedFormat,
		pkt->selectedRank, pkt->entrySource, pkt->entryIndex, pkt->entryValid,
		pkt->entryViolation, pkt->battleIndex, pkt->cauldronLevel,
	};
	uint32_t statusHash = PlayLogHashBytes(pkt->statusUtf8, sizeof(pkt->statusUtf8));
	if (memcmp(sig, ext->lastLoggedColosseumSig, sizeof(sig)) == 0
		&& statusHash == ext->lastLoggedColosseumStatusHash) {
		return;
	}
	memcpy(ext->lastLoggedColosseumSig, sig, sizeof(sig));
	ext->lastLoggedColosseumStatusHash = statusHash;

	FILE* f = PlayLogEnsureOpen(ext);
	if (!f) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"info\",\"event\":\"colosseum_state\",\"mode\":\"%s\",\"tab\":%u,\"cup\":\"%s\",\"format\":\"%s\",\"rank\":\"%s\",\"entrySource\":\"%s\",\"entryIndex\":%u,\"entryValid\":%u,\"entryViolation\":\"%s\",\"battleIndex\":%u,\"cauldron\":%u,\"status\":",
		ts, (unsigned) PlayLogFrame(gba),
		PlayLogColosseumModeName(pkt->screenMode), (unsigned) pkt->activeTab,
		PlayLogCupName(pkt->selectedCup), pkt->selectedFormat ? "doubles" : "singles",
		pkt->selectedRank ? "master" : "standard",
		PlayLogEntrySourceName(pkt->entrySource), (unsigned) pkt->entryIndex,
		(unsigned) pkt->entryValid, PlayLogRuleViolationName(pkt->entryViolation),
		(unsigned) pkt->battleIndex, (unsigned) pkt->cauldronLevel);
	PlayLogWriteJsonStr(f, (const char*) pkt->statusUtf8);
	fputs("}\n", f);
	fflush(f);
}

static void PlayLogMaybeTeamPreview(const struct GBA* gba, struct GBAPoketopiaExt* ext, bool forceLog) {
	const struct PoketopiaExtPacket* pkt = &ext->packet;
	uint8_t pickedCount = 0u;
	uint8_t orderSlots[6] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
	for (uint8_t i = 0; i < 6u; ++i) {
		uint8_t ord = POKE_PREVIEW_ORDER(pkt->playerParty[i].selectionOrder);
		if (ord >= 1u && ord <= 6u) {
			orderSlots[ord - 1u] = i;
			pickedCount++;
		}
	}
	if (!forceLog && pickedCount == ext->lastLoggedPreviewPicked) {
		return;
	}
	ext->lastLoggedPreviewPicked = pickedCount;

	FILE* f = PlayLogEnsureOpen(ext);
	if (!f) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"info\",\"event\":\"team_preview\",\"pickedCount\":%u,\"pickCount\":%u,\"slots\":[",
		ts, (unsigned) PlayLogFrame(gba), (unsigned) pickedCount, (unsigned) pkt->pickCount);
	bool first = true;
	for (uint8_t o = 0; o < 6u; ++o) {
		if (orderSlots[o] < 6u) {
			fprintf(f, "%s%u", first ? "" : ",", (unsigned) orderSlots[o]);
			first = false;
		}
	}
	fputs("],\"species\":[", f);
	first = true;
	for (uint8_t o = 0; o < 6u; ++o) {
		if (orderSlots[o] < 6u) {
			fprintf(f, "%s%u", first ? "" : ",", (unsigned) pkt->playerParty[orderSlots[o]].species);
			first = false;
		}
	}
	fputs("]}\n", f);
	fflush(f);
}

static void PlayLogMaybePartyPicker(const struct GBA* gba, struct GBAPoketopiaExt* ext, bool forceLog) {
	const struct PoketopiaPartyPickerPacket* pkt = &ext->partyPickerPacket;
	uint32_t statusHash = PlayLogHashBytes(pkt->statusUtf8, sizeof(pkt->statusUtf8));
	bool hasNewStatus = (pkt->statusUtf8[0] != '\0' && statusHash != ext->lastLoggedPickerStatusHash);
	if (!forceLog && pkt->category == ext->lastLoggedPickerCategory && !hasNewStatus) {
		return;
	}
	ext->lastLoggedPickerCategory = pkt->category;
	ext->lastLoggedPickerStatusHash = statusHash;

	FILE* f = PlayLogEnsureOpen(ext);
	if (!f) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"%s\",\"event\":\"party_picker\",\"cup\":\"%s\",\"format\":\"%s\",\"category\":\"%s\",\"cursor\":%u,\"valid\":%u,\"violation\":\"%s\",\"status\":",
		ts, (unsigned) PlayLogFrame(gba),
		(hasNewStatus && !pkt->focusedValid) ? "warn" : "info",
		PlayLogCupName(pkt->cupId), pkt->format ? "doubles" : "singles",
		PlayLogEntrySourceName(pkt->category), (unsigned) pkt->listCursor,
		(unsigned) pkt->focusedValid, PlayLogRuleViolationName(pkt->focusedViolation));
	PlayLogWriteJsonStr(f, (const char*) pkt->statusUtf8);
	fputs("}\n", f);
	fflush(f);
}

static void PlayLogMaybeBattleLive(const struct GBA* gba, struct GBAPoketopiaExt* ext) {
	bool active = ext->liveHudActive;
	if (active == ext->lastLoggedBattleLive) {
		return;
	}
	ext->lastLoggedBattleLive = active;

	FILE* f = PlayLogEnsureOpen(ext);
	if (!f) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"info\",\"event\":\"battle_live\",\"active\":%u}\n",
		ts, (unsigned) PlayLogFrame(gba), active ? 1u : 0u);
	fflush(f);
}

static void PlayLogMaybeBattleUi(const struct GBA* gba, struct GBAPoketopiaExt* ext) {
	const struct PoketopiaBattleUiPacket* pkt = &ext->battleUiPacket;
	bool active = ext->battleUiActive;
	bool surrenderOpen = (pkt->surrenderDialogOpen != 0u);
	bool changed = (active != ext->lastLoggedBattleUi)
		|| (active && pkt->turnNumber != ext->lastLoggedBattleTurn)
		|| (active && surrenderOpen != ext->lastLoggedSurrenderOpen);
	if (!changed) {
		return;
	}
	ext->lastLoggedBattleUi = active;
	ext->lastLoggedBattleTurn = active ? pkt->turnNumber : 0u;
	ext->lastLoggedSurrenderOpen = active ? surrenderOpen : false;

	FILE* f = PlayLogEnsureOpen(ext);
	if (!f) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"info\",\"event\":\"battle_ui\",\"active\":%u,\"turn\":%u,\"doubles\":%u,\"playerAlive\":%u,\"surrenderDialog\":%u}\n",
		ts, (unsigned) PlayLogFrame(gba), active ? 1u : 0u, (unsigned) pkt->turnNumber,
		(unsigned) pkt->isDoubles, (unsigned) pkt->playerAliveCount, surrenderOpen ? 1u : 0u);
	fflush(f);
}

static void PlayLogAiSelectRpc(const struct GBA* gba, struct GBAPoketopiaExt* ext, bool ok, const uint8_t* raw) {
	FILE* f = PlayLogEnsureOpen(ext);
	if (!f || !raw) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	uint8_t status = raw[0x012u];
	uint8_t outCount = raw[0x013u];
	if (outCount > 6u) {
		outCount = 6u;
	}
	fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"%s\",\"event\":\"ai_select_rpc\",\"ok\":%u,\"status\":%u,\"format\":\"%s\",\"pickCount\":%u,\"outCount\":%u,\"ctx\":%u,\"seed\":%u,\"rank\":%u,\"variants\":%u,\"decoyMask\":%u,\"indices\":[",
		ts, (unsigned) PlayLogFrame(gba), ok ? "info" : "warn",
		ok ? 1u : 0u, (unsigned) status, raw[0x00Cu] ? "doubles" : "singles",
		(unsigned) raw[0x00Fu], (unsigned) outCount,
		(unsigned) raw[0x02Fu], (unsigned) ReadLE32(raw + 0x128u),
		(unsigned) raw[0x12Cu], (unsigned) raw[0x12Du], (unsigned) raw[0x130u]);
	for (uint8_t i = 0; i < outCount; ++i) {
		fprintf(f, "%s%u", (i == 0u) ? "" : ",", (unsigned) raw[0x014u + i]);
	}
	fputs("]}\n", f);
	fflush(f);
}

static void PlayLogDiagEvent(const struct GBA* gba, struct GBAPoketopiaExt* ext) {
	FILE* f = PlayLogEnsureOpen(ext);
	if (!f) {
		return;
	}
	char ts[32];
	PlayLogFormatTimestamp(ts, sizeof(ts));
	uint8_t eventId = (uint8_t) (ext->diagArg0 & 0xFFu);
	uint8_t detail = (uint8_t) ((ext->diagArg0 >> 8) & 0xFFu);
	uint16_t arg1 = ext->diagArg1;

	switch (eventId) {
	case POKE_DIAG_EVENT_PREVIEW_START_REJECTED:
		fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"warn\",\"event\":\"diag_preview_start_rejected\",\"reason\":\"%s\",\"reasonCode\":%u,\"selectedCount\":%u,\"pickCount\":%u,\"restrictedPolicy\":\"%s\"}\n",
			ts, (unsigned) PlayLogFrame(gba),
			(detail == 0xFFu) ? "PICK_COUNT_MISMATCH" : PlayLogRuleViolationName(detail),
			(unsigned) detail, (unsigned) (arg1 & 0xFu),
			(unsigned) ((arg1 >> 4) & 0xFu),
			PlayLogRestrictedPolicyName((uint8_t) ((arg1 >> 8) & 0xFu)));
		break;
	case POKE_DIAG_EVENT_PREVIEW_CONFIRMED:
		fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"info\",\"event\":\"diag_preview_confirmed\",\"count\":%u,\"slots\":[%u,%u,%u,%u],\"restrictedPolicy\":\"%s\"}\n",
			ts, (unsigned) PlayLogFrame(gba), (unsigned) detail,
			(unsigned) (arg1 & 7u), (unsigned) ((arg1 >> 3) & 7u),
			(unsigned) ((arg1 >> 6) & 7u), (unsigned) ((arg1 >> 9) & 7u),
			PlayLogRestrictedPolicyName((uint8_t) ((arg1 >> 12) & 0xFu)));
		break;
	case POKE_DIAG_EVENT_COLOSSEUM_START_REJECTED:
		fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"warn\",\"event\":\"diag_colosseum_start_rejected\",\"err\":\"%s\",\"errCode\":%u,\"cup\":\"%s\",\"entrySource\":\"%s\",\"entryIndex\":%u,\"ruleViolation\":\"%s\"}\n",
			ts, (unsigned) PlayLogFrame(gba),
			PlayLogColosseumResultName(detail), (unsigned) detail,
			PlayLogCupName((uint8_t) (arg1 & 0xFu)),
			PlayLogEntrySourceName((uint8_t) ((arg1 >> 4) & 3u)),
			(unsigned) ((arg1 >> 6) & 0xFu),
			PlayLogRuleViolationName((uint8_t) ((arg1 >> 10) & 0x3Fu)));
		break;
	case POKE_DIAG_EVENT_COLOSSEUM_RUN_START:
		fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"info\",\"event\":\"diag_colosseum_run_start\",\"cup\":\"%s\",\"format\":\"%s\",\"rank\":\"%s\",\"entrySource\":\"%s\",\"entryIndex\":%u,\"cauldron\":%u,\"gimmickMask\":\"0x%02X\"}\n",
			ts, (unsigned) PlayLogFrame(gba),
			PlayLogCupName((uint8_t) (detail & 0xFu)),
			((detail >> 4) & 1u) ? "doubles" : "singles",
			((detail >> 5) & 1u) ? "master" : "standard",
			PlayLogEntrySourceName((uint8_t) ((detail >> 6) & 3u)),
			(unsigned) (arg1 & 0xFu), (unsigned) ((arg1 >> 4) & 0xFu),
			(unsigned) ((arg1 >> 8) & 0xFFu));
		break;
	case POKE_DIAG_EVENT_COLOSSEUM_BATTLE_RESULT:
		fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"info\",\"event\":\"diag_colosseum_battle_result\",\"outcome\":\"%s\",\"outcomeCode\":%u,\"battleIndex\":%u,\"cup\":\"%s\",\"wins\":%u,\"cleared\":%u,\"failed\":%u}\n",
			ts, (unsigned) PlayLogFrame(gba),
			PlayLogBattleOutcomeName(detail), (unsigned) detail,
			(unsigned) (arg1 & 0xFu), PlayLogCupName((uint8_t) ((arg1 >> 4) & 0xFu)),
			(unsigned) ((arg1 >> 8) & 0xFu), (unsigned) ((arg1 >> 12) & 1u),
			(unsigned) ((arg1 >> 13) & 1u));
		break;
	case POKE_DIAG_EVENT_PARTY_PICKER_REJECTED:
		fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"warn\",\"event\":\"diag_party_picker_rejected\",\"violation\":\"%s\",\"violationCode\":%u,\"cup\":\"%s\",\"category\":\"%s\",\"cursor\":%u}\n",
			ts, (unsigned) PlayLogFrame(gba),
			PlayLogRuleViolationName(detail), (unsigned) detail,
			PlayLogCupName((uint8_t) (arg1 & 0xFu)),
			PlayLogEntrySourceName((uint8_t) ((arg1 >> 4) & 3u)),
			(unsigned) ((arg1 >> 6) & 0xFu));
		break;
	case POKE_DIAG_EVENT_COLOSSEUM_PREVIEW_INIT_FAIL:
		fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"error\",\"event\":\"diag_preview_init_fail\",\"reasonCode\":%u,\"cup\":\"%s\",\"format\":\"%s\",\"entrySource\":\"%s\",\"entryIndex\":%u}\n",
			ts, (unsigned) PlayLogFrame(gba), (unsigned) detail,
			PlayLogCupName((uint8_t) (arg1 & 0xFu)),
			((arg1 >> 4) & 1u) ? "doubles" : "singles",
			PlayLogEntrySourceName((uint8_t) ((arg1 >> 5) & 3u)),
			(unsigned) ((arg1 >> 7) & 0xFu));
		break;
	default:
		fprintf(f, "{\"ts\":\"%s\",\"frame\":%u,\"level\":\"info\",\"event\":\"diag_unknown\",\"eventId\":%u,\"detail\":%u,\"arg1\":\"0x%04X\"}\n",
			ts, (unsigned) PlayLogFrame(gba), (unsigned) eventId, (unsigned) detail, (unsigned) arg1);
		break;
	}
	fflush(f);
}

void GBAPoketopiaInit(struct GBAPoketopiaExt* ext) {
	memset(ext, 0, sizeof(*ext));
	ext->hudAnimAlpha = 1.0f;
	PlayLogResetTrackers(ext);
}

void GBAPoketopiaReset(struct GBAPoketopiaExt* ext) {
	if (ext->playLogFile) {
		FILE* f = (FILE*) ext->playLogFile;
		char ts[32];
		PlayLogFormatTimestamp(ts, sizeof(ts));
		fprintf(f, "{\"ts\":\"%s\",\"frame\":0,\"level\":\"info\",\"event\":\"reset\",\"validPackets\":%u,\"invalidPackets\":%u}\n",
			ts, (unsigned) ext->validPacketsReceived, (unsigned) ext->invalidPacketsRejected);
		fflush(f);
	}
	ext->probed = false;
	ext->overlayActive = false;
	ext->liveHudActive = false;
	ext->battleUiActive = false;
	ext->battleMsgActive = false;
	ext->battleMsgInBattle = false;
	ext->battleMsgRevealChars = 0;
	ext->battleMsgFrameTick = 0;
	ext->battleLogHead = 0;
	ext->battleLogCount = 0;
	ext->battleMsgRenderedUtf8[0] = '\0';
	memset(&ext->battleMsgPacket, 0, sizeof(ext->battleMsgPacket));
	ext->dirty = true;
	ext->lastCmd = POKE_EXT_CMD_HIDE;
	ext->activeScreen = POKE_EXT_CMD_HIDE;
	ext->seq = 0;
	ext->packetPtr = 0;
	ext->vkeys = 0;
	ext->lastRenderedVkeys = 0;
	ext->activeBalanceModeMask = 0u;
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
	memset(&ext->partyUiPacket, 0, sizeof(ext->partyUiPacket));
	memset(&ext->scoutPacket, 0, sizeof(ext->scoutPacket));
	memset(&ext->homePacket, 0, sizeof(ext->homePacket));
	memset(&ext->boxUiPacket, 0, sizeof(ext->boxUiPacket));
	memset(&ext->questUiPacket, 0, sizeof(ext->questUiPacket));
	memset(&ext->questToastPacket, 0, sizeof(ext->questToastPacket));
	memset(ext->questToastQueue, 0, sizeof(ext->questToastQueue));
	ext->questToastHead = 0;
	ext->questToastTail = 0;
	ext->questToastCount = 0;
	ext->questToastTimer = 0;
	ext->questToastLastBatchSeq = 0;
	memset(ext->hudDispHp, 0, sizeof(ext->hudDispHp));
	memset(ext->hudTrailHp, 0, sizeof(ext->hudTrailHp));
	memset(ext->hudTrailHold, 0, sizeof(ext->hudTrailHold));
	memset(ext->hudLastSpecies, 0, sizeof(ext->hudLastSpecies));
	ext->hudLastVisibleMask = 0;
	ext->hudAnimAlpha = 1.0f;
	ext->hudFrameCounter = 0;
	ext->modalCacheValid = false;
	ext->modalCacheKey = 0;
	ext->diagArg0 = 0;
	ext->diagArg1 = 0;
	PlayLogResetTrackers(ext);
}

void GBAPoketopiaDeinit(struct GBAPoketopiaExt* ext) {
	PlayLogClose(ext);
	if (ext->aiSelectDb) {
		PoketopiaAiDbDeinit(ext->aiSelectDb);
		free(ext->aiSelectDb);
		ext->aiSelectDb = NULL;
	}
	ext->aiSelectDbChecked = false;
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
	if (ext->modalCanvas) {
		mImageDestroy(ext->modalCanvas);
		ext->modalCanvas = NULL;
	}
	ext->modalCacheValid = false;
	ext->fontChecked = false;
}

/*
 * Snapshots and validates a 464-byte HPT9 v1 HD Party Screen packet from GBA
 * EWRAM, including focus.passiveAbility (0x0E0), oppTracker[i].passiveAbility,
 * balanceModeMask (0x15C), and partyPassiveAbilities[6] (0x15E).
 *
 * Params:
 *   gba - Active GBA core providing EWRAM backing memory.
 *   ext - Extension context holding packetPtr and destination partyUiPacket.
 * Returns:
 *   true on valid HPT9 v1 packet; false on bounds or header mismatch.
 * Preconditions:
 *   gba != NULL, ext != NULL, and gba->memory.wram is allocated.
 * Postconditions:
 *   On true, ext->partyUiPacket holds the decoded snapshot and validPacketsReceived++.
 * Edge cases:
 *   Clamps partyCount and oppTrackerCount to 6 and actionCount to 8.
 */
static bool SnapshotPartyUiPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t addr = ext->packetPtr;
	if (addr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = addr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaPartyUiPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}
	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;

	uint32_t magic = ReadLE32(raw + 0x000);
	uint16_t version = ReadLE16(raw + 0x004);
	uint16_t screenId = ReadLE16(raw + 0x006);
	if (magic != POKE_EXT_PARTY_UI_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_PARTY_UI_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaPartyUiPacket* pkt = &ext->partyUiPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008);

	pkt->active = raw[0x00C];
	pkt->mode = raw[0x00D];
	pkt->subState = raw[0x00E];
	pkt->partyCount = raw[0x00F];
	if (pkt->partyCount > 6u) {
		pkt->partyCount = 6u;
	}
	pkt->cursorSlot = raw[0x010];
	pkt->reorderSrcSlot = raw[0x011];
	pkt->activeFieldMask = raw[0x012];
	pkt->activeFieldSlotLeft = raw[0x013];
	pkt->activeFieldSlotRight = raw[0x014];
	pkt->isDoubles = raw[0x015];
	pkt->isWild = raw[0x016];
	pkt->oppTrackerMode = raw[0x017];
	pkt->oppTrackerCount = raw[0x018];
	if (pkt->oppTrackerCount > 6u) {
		pkt->oppTrackerCount = 6u;
	}
	pkt->activeOppSlots[0] = raw[0x019];
	pkt->activeOppSlots[1] = raw[0x01A];
	pkt->actionCount = raw[0x01B];
	if (pkt->actionCount > 8u) {
		pkt->actionCount = 8u;
	}
	pkt->actionCursor = raw[0x01C];
	pkt->flags = raw[0x01D];
	pkt->messageId = raw[0x01E];
	pkt->headerReserved = raw[0x01F];

	for (unsigned i = 0; i < 6u; ++i) {
		const uint8_t* s = raw + 0x020u + i * 20u;
		struct PoketopiaPartySlot* d = &pkt->partySlots[i];
		d->species = ReadLE16(s + 0x00);
		d->heldItem = ReadLE16(s + 0x02);
		d->hp = ReadLE16(s + 0x04);
		d->maxHp = ReadLE16(s + 0x06);
		d->level = s[0x08];
		d->gender = s[0x09];
		d->type1 = s[0x0A];
		d->type2 = s[0x0B];
		d->statusAilment = s[0x0C];
		d->pokeball = s[0x0D];
		d->slotFlags = s[0x0E];
		d->teraType = s[0x0F];
		d->hpPercent = s[0x10];
	}

	{
		const uint8_t* f = raw + 0x098u;
		struct PoketopiaPartyFocusDetail* d = &pkt->focus;
		d->species = ReadLE16(f + 0x00);
		d->ability = ReadLE16(f + 0x02);
		d->heldItem = ReadLE16(f + 0x04);
		for (unsigned m = 0; m < 4u; ++m) {
			d->moves[m] = ReadLE16(f + 0x06u + m * 2u);
			d->movePp[m] = f[0x0Eu + m];
			d->moveMaxPp[m] = f[0x12u + m];
			d->moveTypes[m] = f[0x16u + m];
			d->moveCategories[m] = f[0x1Au + m];
			d->moveEffVsOpp[m] = f[0x1Eu + m];
			d->movePower[m] = ReadLE16(f + 0x3Cu + m * 2u);
		}
		for (unsigned st = 0; st < 6u; ++st) {
			d->stats[st] = ReadLE16(f + 0x22u + st * 2u);
			d->evs[st] = f[0x2Eu + st];
		}
		d->nature = f[0x34];
		d->originalNature = f[0x35];
		d->teraType = f[0x36];
		d->isEgg = f[0x37];
		d->isShiny = f[0x38];
		d->gender = f[0x39];
		d->pokeball = f[0x3A];
		d->friendship = f[0x3B];
		d->personality = ReadLE32(f + 0x44);
		d->passiveAbility = ReadLE16(f + 0x48u);
		d->passiveExp = f[0x4Au];
		d->passiveExpReq = f[0x4Bu];
		d->passiveFlags = f[0x4Cu];
	}

	for (unsigned i = 0; i < 6u; ++i) {
		const uint8_t* o = raw + 0x0F8u + i * 12u;
		struct PoketopiaPartyOppSlot* d = &pkt->oppTracker[i];
		d->species = ReadLE16(o + 0x00);
		d->state = o[0x02];
		d->type1 = o[0x03];
		d->type2 = o[0x04];
		d->typeDisplayPolicy = o[0x05];
		d->revealFlags = o[0x06];
		d->teraType = o[0x07];
		d->hpFrac = o[0x08];
		d->statusAilment = o[0x09];
		d->passiveAbility = ReadLE16(o + 0x0Au);
	}

	for (unsigned i = 0; i < 8u; ++i) {
		pkt->actionIds[i] = raw[0x140u + i];
		pkt->actionMoveIds[i] = ReadLE16(raw + 0x148u + i * 2u);
	}
	pkt->bannerItemId = ReadLE16(raw + 0x158u);
	pkt->bannerSpeciesId = ReadLE16(raw + 0x15Au);
	pkt->balanceModeMask = raw[0x15Cu];
	ext->activeBalanceModeMask = (uint8_t) (pkt->balanceModeMask & 0x7Fu);
	pkt->partyPassiveUnlockedMask = raw[0x15Du];
	for (unsigned i = 0; i < 6u; ++i) {
		pkt->partyPassiveAbilities[i] = ReadLE16(raw + 0x15Eu + i * 2u);
	}

	ext->validPacketsReceived++;
	return true;
}

/*
 * Lazily loads the host AI team-selection metadata TSVs on first HPTB RPC call.
 * Uses the same asset directory lookup (POKE_HD_ASSETS / executable-relative /
 * compile-time default) as the HD UI renderer.
 */
static struct PoketopiaAiDatabase* EnsureAiSelectDb(struct GBAPoketopiaExt* ext) {
	if (ext->aiSelectDbChecked) {
		return ext->aiSelectDb;
	}
	ext->aiSelectDbChecked = true;

	char assetsDir[512];
	ResolveAssetsDir(assetsDir, sizeof(assetsDir));
	if (!assetsDir[0]) {
		return NULL;
	}

	struct PoketopiaAiDatabase* db = calloc(1, sizeof(*db));
	if (!db) {
		return NULL;
	}
	if (!PoketopiaAiDbInit(db, assetsDir, true)) {
		PoketopiaAiDbDeinit(db);
		free(db);
		return NULL;
	}
	ext->aiSelectDb = db;
	return ext->aiSelectDb;
}

/*
 * Executes synchronous HPTB v1 AI team-selection RPC directly against EWRAM.
 * Reads request inputs from ext->packetPtr and writes outStatus..outPlansEvaluated
 * back into the same EWRAM packet without disturbing overlayActive or activeScreen.
 */
static bool HandleAiTeamSelectRpc(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaAiSelectPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	uint8_t* raw = (uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x000u);
	uint16_t version = ReadLE16(raw + 0x004u);
	if (magic != POKE_EXT_AI_SELECT_MAGIC || version != POKE_EXT_ABI_VERSION) {
		ext->invalidPacketsRejected++;
		return false;
	}

	/* Default failure status before executing host engine. */
	raw[0x012u] = POKE_AI_SELECT_STATUS_ERR_INVALID;
	raw[0x013u] = 0u;
	raw[0x02Eu] = 0u;
	raw[0x12Cu] = 0u;
	raw[0x12Du] = 0u;

	struct PoketopiaAiDatabase* db = EnsureAiSelectDb(ext);
	if (!db || !db->loaded) {
		raw[0x012u] = POKE_AI_SELECT_STATUS_ERR_NO_DB;
		ext->validPacketsReceived++;
		return false;
	}

	struct PoketopiaAiSelectRequest req;
	memset(&req, 0, sizeof(req));
	req.format = raw[0x00Cu];
	req.selfCount = raw[0x00Du];
	req.oppCount = raw[0x00Eu];
	req.pickCount = raw[0x00Fu];
	req.hintCoreMask = raw[0x010u];
	req.aceReserveLast = raw[0x011u];
	req.allowedGimmickMask = raw[0x01Au];
	req.balanceModeMask = raw[0x01Bu];
	req.selectionContext = raw[0x02Fu];
	req.selectionSeed = ReadLE32(raw + 0x128u);
	req.selfPassiveEligibleMask = raw[0x12Eu];
	req.oppPassiveEligibleMask = raw[0x12Fu];
	req.selfDecoyMask = raw[0x130u];

	for (uint8_t i = 0; i < POKE_AI_MAX_PARTY; ++i) {
		const uint8_t* sb = raw + 0x030u + (size_t) i * 32u;
		struct PoketopiaAiMonFull* sm = &req.selfParty[i];
		sm->species = ReadLE16(sb + 0x00u);
		sm->item = ReadLE16(sb + 0x02u);
		sm->ability = ReadLE16(sb + 0x04u);
		for (int m = 0; m < 4; ++m) {
			sm->moves[m] = ReadLE16(sb + 0x06u + (size_t) m * 2u);
		}
		sm->teraType = sb[0x0Eu];
		sm->level = sb[0x0Fu];
		sm->type1 = sb[0x10u];
		sm->type2 = sb[0x11u];
		for (int st = 0; st < 6; ++st) {
			sm->stats[st] = ReadLE16(sb + 0x12u + (size_t) st * 2u);
		}
		sm->gimmickFlags = sb[0x1Eu];

		const uint8_t* ob = raw + 0x0F0u + (size_t) i * 8u;
		struct PoketopiaAiMonPublic* om = &req.oppParty[i];
		om->species = ReadLE16(ob + 0x00u);
		om->type1 = ob[0x02u];
		om->type2 = ob[0x03u];
		om->typeDisplayPolicy = ob[0x04u];
		om->level = ob[0x05u];
	}

	struct PoketopiaAiSelectResult res;
	if (!PoketopiaAiSelectTeam(db, &req, &res) || !res.ok || res.outCount == 0u) {
		raw[0x012u] = POKE_AI_SELECT_STATUS_ERR_INVALID;
		ext->validPacketsReceived++;
		PlayLogAiSelectRpc(gba, ext, false, raw);
		return false;
	}

	raw[0x012u] = POKE_AI_SELECT_STATUS_OK;
	raw[0x013u] = res.outCount;
	for (uint8_t i = 0; i < POKE_AI_MAX_PARTY; ++i) {
		raw[0x014u + i] = (i < res.outCount) ? res.outIndices[i] : 0u;
	}
	WriteLE32(raw + 0x01Cu, res.detectedSelfComboMask);
	WriteLE32(raw + 0x020u, res.detectedOppComboMask);
	WriteLE32(raw + 0x024u, (uint32_t) res.topSelfPlans[0].finalScore);
	WriteLE32(raw + 0x028u, (uint32_t) res.topSelfPlans[0].worstCaseScore);
	WriteLE16(raw + 0x02Cu, res.totalSelfPlansEvaluated);
	raw[0x02Eu] = POKE_EXT_AI_EXT_FLAG_GIMMICK_PLAN;
	raw[0x120u] = res.gimmickPlan.recMegaSlot;
	raw[0x121u] = res.gimmickPlan.recDmaxSlot;
	raw[0x122u] = res.gimmickPlan.recTeraSlot;
	raw[0x123u] = res.gimmickPlan.recZSlot;
	raw[0x124u] = res.gimmickPlan.recTeraIntent;
	raw[0x125u] = res.gimmickPlan.oppPrimaryMegaIdx;
	raw[0x126u] = res.gimmickPlan.oppPrimaryDmaxIdx;
	raw[0x127u] = res.gimmickPlan.oppPrimaryTeraIdx;
	raw[0x12Cu] = res.selectedVariantRank;
	raw[0x12Du] = res.variantCandidateCount;

	ext->validPacketsReceived++;
	PlayLogAiSelectRpc(gba, ext, true, raw);
	return true;
}

static bool SnapshotOptionPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	if (!gba || !gba->memory.wram) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM || ptr >= GBA_BASE_EWRAM + GBA_SIZE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaOptionPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x000u);
	uint16_t version = ReadLE16(raw + 0x004u);
	uint16_t screenId = ReadLE16(raw + 0x006u);
	if (magic != POKE_EXT_OPTION_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_OPTION_MENU_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaOptionPacket* pkt = &ext->optionPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008u);
	pkt->category = raw[0x00Cu];
	pkt->cursor = raw[0x00Du];
	pkt->scrollOffset = raw[0x00Eu];
	pkt->itemCount = raw[0x00Fu];
	if (pkt->itemCount > POKE_OPTION_MAX_ITEMS) {
		pkt->itemCount = POKE_OPTION_MAX_ITEMS;
	}
	pkt->visibleRows = raw[0x010u];
	if (pkt->visibleRows == 0 || pkt->visibleRows > POKE_OPTION_HD_VISIBLE_ROWS) {
		pkt->visibleRows = POKE_OPTION_HD_VISIBLE_ROWS;
	}
	pkt->windowFrameType = raw[0x011u];
	pkt->flags = raw[0x012u];
	memcpy(pkt->entryIds, raw + 0x014u, POKE_OPTION_MAX_ITEMS);
	memcpy(pkt->choices, raw + 0x034u, POKE_OPTION_MAX_ITEMS);
	memcpy(pkt->choiceCounts, raw + 0x054u, POKE_OPTION_MAX_ITEMS);
	memcpy(pkt->categories, raw + 0x074u, POKE_OPTION_MAX_ITEMS);

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 464-byte HPTI v1 HD Pokemon Summary packet from GBA
 * EWRAM, including speciesCostQuarter (0x0E8), balanceModeMask (0x0E9), and
 * passiveAbility (0x0EA).
 *
 * Params:
 *   gba - Active GBA core providing EWRAM backing memory.
 *   ext - Extension context holding packetPtr and destination summaryPacket.
 * Returns:
 *   true on valid HPTI v1 packet; false on bounds or header mismatch.
 * Preconditions:
 *   gba != NULL, ext != NULL, and gba->memory.wram is allocated.
 * Postconditions:
 *   On true, ext->summaryPacket holds the decoded snapshot and validPacketsReceived++.
 * Edge cases:
 *   NUL-terminates nicknameUtf8, otNameUtf8, and statusUtf8 unconditionally.
 */
static bool SnapshotSummaryPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	if (!gba || !gba->memory.wram) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM || ptr >= GBA_BASE_EWRAM + GBA_SIZE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaSummaryPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x000u);
	uint16_t version = ReadLE16(raw + 0x004u);
	uint16_t screenId = ReadLE16(raw + 0x006u);
	if (magic != POKE_EXT_SUMMARY_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_SUMMARY_UI_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaSummaryPacket* pkt = &ext->summaryPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008u);

	pkt->mode = raw[0x00Cu];
	pkt->page = raw[0x00Du];
	pkt->monIndex = raw[0x00Eu];
	pkt->monCount = raw[0x00Fu];
	pkt->monOrdinal = raw[0x010u];
	pkt->moveCursor = raw[0x011u];
	pkt->swapSrcSlot = raw[0x012u];
	pkt->flags = raw[0x013u];

	pkt->species = ReadLE16(raw + 0x014u);
	pkt->heldItem = ReadLE16(raw + 0x016u);
	pkt->abilityId = ReadLE16(raw + 0x018u);
	pkt->hp = ReadLE16(raw + 0x01Au);
	pkt->maxHp = ReadLE16(raw + 0x01Cu);
	pkt->dexNum = ReadLE16(raw + 0x01Eu);

	pkt->personality = ReadLE32(raw + 0x020u);
	pkt->otId = ReadLE32(raw + 0x024u);
	pkt->experience = ReadLE32(raw + 0x028u);
	pkt->expToNextLevel = ReadLE32(raw + 0x02Cu);

	pkt->level = raw[0x030u];
	pkt->gender = raw[0x031u];
	pkt->pokeball = raw[0x032u];
	pkt->type1 = raw[0x033u];
	pkt->type2 = raw[0x034u];
	pkt->teraType = raw[0x035u];
	pkt->effectiveNature = raw[0x036u];
	pkt->birthNature = raw[0x037u];
	pkt->abilitySlot = raw[0x038u];
	pkt->friendship = raw[0x039u];
	pkt->dynamaxLevel = raw[0x03Au];
	pkt->statusAilment = raw[0x03Bu];
	pkt->metLevel = raw[0x03Cu];
	pkt->metLocation = raw[0x03Du];
	pkt->moveCount = raw[0x03Eu];
	pkt->speciesRankTier = raw[0x03Fu];

	for (unsigned s = 0; s < 6u; ++s) {
		pkt->stats[s] = ReadLE16(raw + 0x040u + s * 2u);
		pkt->evs[s] = raw[0x04Cu + s];
		pkt->ivs[s] = raw[0x052u + s];
		pkt->baseStats[s] = raw[0x058u + s];
	}
	pkt->evTotal = ReadLE16(raw + 0x05Eu);

	for (unsigned m = 0; m < 4u; ++m) {
		const uint8_t* mp = raw + 0x060u + m * 8u;
		pkt->moves[m].moveId = ReadLE16(mp + 0x00u);
		pkt->moves[m].pp = mp[0x02u];
		pkt->moves[m].maxPp = mp[0x03u];
		pkt->moves[m].moveType = mp[0x04u];
		pkt->moves[m].category = mp[0x05u];
		pkt->moves[m].power = mp[0x06u];
		pkt->moves[m].accuracy = mp[0x07u];
	}

	memcpy(pkt->nicknameUtf8, raw + 0x080u, sizeof(pkt->nicknameUtf8));
	pkt->nicknameUtf8[sizeof(pkt->nicknameUtf8) - 1u] = '\0';
	memcpy(pkt->otNameUtf8, raw + 0x098u, sizeof(pkt->otNameUtf8));
	pkt->otNameUtf8[sizeof(pkt->otNameUtf8) - 1u] = '\0';
	memcpy(pkt->statusUtf8, raw + 0x0A8u, sizeof(pkt->statusUtf8));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1u] = '\0';
	pkt->speciesCostQuarter = raw[0x0E8u];
	pkt->balanceModeMask = raw[0x0E9u];
	ext->activeBalanceModeMask = (uint8_t) (pkt->balanceModeMask & 0x7Fu);
	pkt->passiveAbility = ReadLE16(raw + 0x0EAu);
	pkt->passiveExp = raw[0x0ECu];
	pkt->passiveExpReq = raw[0x0EDu];
	pkt->passiveFlags = raw[0x0EEu];

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 464-byte HPTJ v1 Colosseum Party Picker packet from
 * guest EWRAM into ext->partyPickerPacket.
 *
 * Params:
 *   gba - Active GBA core providing EWRAM backing memory.
 *   ext - Extension context holding packetPtr and destination partyPickerPacket.
 * Returns:
 *   true on valid HPTJ v1 packet; false on bounds or header mismatch.
 * Preconditions:
 *   gba != NULL, ext != NULL, and gba->memory.wram is allocated.
 * Postconditions:
 *   On true, ext->partyPickerPacket holds the decoded snapshot and validPacketsReceived++.
 */
static bool SnapshotPartyPickerPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	if (!gba || !gba->memory.wram) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM || ptr >= GBA_BASE_EWRAM + GBA_SIZE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaPartyPickerPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x000u);
	uint16_t version = ReadLE16(raw + 0x004u);
	uint16_t screenId = ReadLE16(raw + 0x006u);
	if (magic != POKE_EXT_PARTY_PICKER_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_PARTY_PICKER_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	struct PoketopiaPartyPickerPacket* pkt = &ext->partyPickerPacket;
	memset(pkt, 0, sizeof(*pkt));
	pkt->magic = magic;
	pkt->version = version;
	pkt->screenId = screenId;
	pkt->sequence = ReadLE32(raw + 0x008u);

	pkt->cupId = raw[0x00Cu];
	pkt->format = raw[0x00Du];
	pkt->category = raw[0x00Eu];
	pkt->listCursor = raw[0x00Fu];
	pkt->rowCount = raw[0x010u];
	pkt->activeSource = raw[0x011u];
	pkt->activeIndex = raw[0x012u];
	pkt->flags = raw[0x013u];

	pkt->focusedValid = raw[0x014u];
	pkt->focusedViolation = raw[0x015u];
	pkt->focusedMonCount = raw[0x016u];
	pkt->focusedItemCount = raw[0x017u];
	pkt->teamConfiguredCount = raw[0x018u];
	pkt->rentalUsableCount = raw[0x019u];
	pkt->partyMonCount = raw[0x01Au];
	pkt->teamsUnlocked = raw[0x01Bu];

	pkt->battlePoints = ReadLE16(raw + 0x01Cu);
	pkt->totalCostQuarter = ReadLE16(raw + 0x01Eu);

	for (unsigned r = 0; r < POKE_PICKER_MAX_ROWS; ++r) {
		const uint8_t* rp = raw + 0x020u + r * 16u;
		for (unsigned m = 0; m < 6u; ++m) {
			pkt->rows[r].species[m] = ReadLE16(rp + m * 2u);
		}
		pkt->rows[r].monCount = rp[0x0Cu];
		pkt->rows[r].rowFlags = rp[0x0Du];
		pkt->rows[r].ruleTierOrViolation = rp[0x0Eu];
		pkt->rows[r].bpCostOrItemCount = rp[0x0Fu];
	}

	for (unsigned m = 0; m < 6u; ++m) {
		const uint8_t* mp = raw + 0x0A0u + m * 12u;
		pkt->focusedMons[m].species = ReadLE16(mp + 0x00u);
		pkt->focusedMons[m].heldItem = ReadLE16(mp + 0x02u);
		pkt->focusedMons[m].type1 = mp[0x04u];
		pkt->focusedMons[m].type2 = mp[0x05u];
		pkt->focusedMons[m].teraType = mp[0x06u];
		pkt->focusedMons[m].level = mp[0x07u];
		pkt->focusedMons[m].gimmickFlags = mp[0x08u];
		pkt->focusedMons[m].speciesCostQuarter = mp[0x09u];
		pkt->focusedMons[m].abilityId = ReadLE16(mp + 0x0Au);
	}

	memcpy(pkt->focusedTitleUtf8, raw + 0x0E8u, sizeof(pkt->focusedTitleUtf8));
	pkt->focusedTitleUtf8[sizeof(pkt->focusedTitleUtf8) - 1u] = '\0';
	memcpy(pkt->conceptUtf8, raw + 0x118u, sizeof(pkt->conceptUtf8));
	pkt->conceptUtf8[sizeof(pkt->conceptUtf8) - 1u] = '\0';
	memcpy(pkt->statusUtf8, raw + 0x178u, sizeof(pkt->statusUtf8));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1u] = '\0';

	ext->validPacketsReceived++;
	return true;
}

/*
 * Snapshots and validates a 464-byte HPTK v1 Unified Poketopia Pokedex packet
 * from GBA EWRAM into ext->pokedexPacket.
 *
 * Params:
 *   gba - Active GBA core instance with valid wram backing buffer.
 *   ext - Extension context holding packetPtr and destination pokedexPacket.
 * Returns:
 *   true on valid HPTK v1 packet; false on bounds or header mismatch.
 */
static bool SnapshotPokedexPacketFromEwram(struct GBA* gba, struct GBAPoketopiaExt* ext) {
	if (!gba || !gba->memory.wram) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t ptr = ext->packetPtr;
	if (ptr < GBA_BASE_EWRAM || ptr >= GBA_BASE_EWRAM + GBA_SIZE_EWRAM) {
		ext->invalidPacketsRejected++;
		return false;
	}
	uint32_t offset = ptr - GBA_BASE_EWRAM;
	if (offset > GBA_SIZE_EWRAM - sizeof(struct PoketopiaPokedexPacket)) {
		ext->invalidPacketsRejected++;
		return false;
	}

	const uint8_t* raw = (const uint8_t*) gba->memory.wram + offset;
	uint32_t magic = ReadLE32(raw + 0x000u);
	uint16_t version = ReadLE16(raw + 0x004u);
	uint16_t screenId = ReadLE16(raw + 0x006u);
	if (magic != POKE_EXT_POKEDEX_MAGIC || version != POKE_EXT_ABI_VERSION || screenId != POKE_EXT_CMD_POKEDEX_V1) {
		ext->invalidPacketsRejected++;
		return false;
	}

	/* Little-endian host ABI matches ROM 464-byte layout verified by static_assert. */
	struct PoketopiaPokedexPacket* pkt = &ext->pokedexPacket;
	memcpy(pkt, raw, sizeof(*pkt));
	pkt->statusUtf8[sizeof(pkt->statusUtf8) - 1u] = '\0';

	ext->validPacketsReceived++;
	return true;
}

void GBAPoketopiaIOWrite16(struct GBA* gba, uint32_t address, uint16_t value) {
	struct GBAPoketopiaExt* ext = &gba->poketopia;
	switch (address) {
	case POKE_EXT_REG_CTRL: {
		uint32_t prevInvalid = ext->invalidPacketsRejected;
		uint16_t prevScreen = ext->activeScreen;
		if (value == POKE_EXT_PROBE_MAGIC) {
			bool wasProbed = ext->probed;
			ext->probed = true;
			if (!wasProbed) {
				PlayLogSimpleEvent(gba, ext, "info", "probe_ack");
			}
		} else if (value == POKE_EXT_CMD_DIAG_EVENT_V1) {
			/* Lightweight structured diagnostic event from ROM: never alters overlay state. */
			PlayLogDiagEvent(gba, ext);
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
				PlayLogMaybeTeamPreview(gba, ext, prevScreen != POKE_EXT_CMD_TEAM_PREVIEW_V4);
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
				PlayLogMaybeBattleLive(gba, ext);
			}
		} else if (value == POKE_EXT_CMD_COLOSSEUM_V1) {
			ext->lastCmd = value;
			if (SnapshotColosseumPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_COLOSSEUM_V1;
				ext->overlayActive = true;
				ext->dirty = true;
				PlayLogMaybeColosseum(gba, ext);
			}
		} else if (value == POKE_EXT_CMD_BATTLE_UI_V1) {
			ext->lastCmd = value;
			if (SnapshotBattleUiPacketFromEwram(gba, ext)) {
				ext->battleUiActive = (ext->battleUiPacket.active != 0);
				PlayLogMaybeBattleUi(gba, ext);
			}
		} else if (value == POKE_EXT_CMD_PARTY_UI_V1) {
			ext->lastCmd = value;
			if (SnapshotPartyUiPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_PARTY_UI_V1;
				ext->overlayActive = (ext->partyUiPacket.active != 0);
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_SCOUT_V1) {
			ext->lastCmd = value;
			if (SnapshotScoutPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_SCOUT_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_AI_SELECT_V1) {
			/* Pure compute RPC: never alters activeScreen or overlayActive. */
			HandleAiTeamSelectRpc(gba, ext);
		} else if (value == POKE_EXT_CMD_HOME_V1) {
			ext->lastCmd = value;
			if (SnapshotHomePacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_HOME_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_BOX_UI_V1) {
			ext->lastCmd = value;
			if (SnapshotBoxUiPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_BOX_UI_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_QUEST_UI_V1) {
			ext->lastCmd = value;
			if (SnapshotQuestUiPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_QUEST_UI_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_QUEST_TOAST_V1) {
			/* Non-blocking top-right notification queue: never alters overlayActive/activeScreen. */
			SnapshotQuestToastPacketFromEwram(gba, ext);
		} else if (value == POKE_EXT_CMD_BATTLE_MSG_V1) {
			/* Non-modal bottom battle narration overlay: never alters overlayActive/activeScreen. */
			SnapshotBattleMsgPacketFromEwram(gba, ext);
		} else if (value == POKE_EXT_CMD_OPTION_MENU_V1) {
			ext->lastCmd = value;
			if (SnapshotOptionPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_OPTION_MENU_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_SUMMARY_UI_V1) {
			ext->lastCmd = value;
			if (SnapshotSummaryPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_SUMMARY_UI_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else if (value == POKE_EXT_CMD_PARTY_PICKER_V1) {
			ext->lastCmd = value;
			if (SnapshotPartyPickerPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_PARTY_PICKER_V1;
				ext->overlayActive = true;
				ext->dirty = true;
				PlayLogMaybePartyPicker(gba, ext, prevScreen != POKE_EXT_CMD_PARTY_PICKER_V1);
			}
		} else if (value == POKE_EXT_CMD_POKEDEX_V1) {
			ext->lastCmd = value;
			if (SnapshotPokedexPacketFromEwram(gba, ext)) {
				ext->activeScreen = POKE_EXT_CMD_POKEDEX_V1;
				ext->overlayActive = true;
				ext->dirty = true;
			}
		} else {
			ext->lastCmd = value;
		}
		if (ext->invalidPacketsRejected > prevInvalid) {
			PlayLogPacketRejected(gba, ext, value);
		}
		if (ext->activeScreen != ext->lastLoggedScreen) {
			PlayLogScreenChange(gba, ext, ext->lastLoggedScreen, ext->activeScreen);
		}
		break;
	}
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
	case POKE_EXT_REG_MODE: {
		/* Sync live Champions/Balance/Bonus/Passive mode bitmask (bits 0..6) and mark canvas dirty on change. */
		uint8_t nextMask = (uint8_t) (value & 0x7Fu);
		if (ext->activeBalanceModeMask != nextMask) {
			uint8_t prevMask = ext->activeBalanceModeMask;
			ext->activeBalanceModeMask = nextMask;
			ext->dirty = true;
			PlayLogBalanceMode(gba, ext, prevMask, nextMask);
		}
		break;
	}
	case POKE_EXT_REG_DIAG0:
		ext->diagArg0 = value;
		break;
	case POKE_EXT_REG_DIAG1:
		ext->diagArg1 = value;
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
	case POKE_EXT_REG_MODE:
		return (uint16_t) ext->activeBalanceModeMask;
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
#if defined(_WIN32)
			/* FreeType's FT_New_Face uses ANSI fopen() on Windows; retry UTF-8 path via ACP / 8.3 short path. */
			wchar_t wpath[512];
			int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, (int) (sizeof(wpath) / sizeof(wpath[0])));
			if (wlen > 0) {
				wchar_t shortW[512];
				DWORD slen = GetShortPathNameW(wpath, shortW, (DWORD) (sizeof(shortW) / sizeof(shortW[0])));
				const wchar_t* srcW = (slen > 0 && slen < sizeof(shortW) / sizeof(shortW[0])) ? shortW : wpath;
				char acpPath[512];
				if (WideCharToMultiByte(CP_ACP, 0, srcW, -1, acpPath, (int) sizeof(acpPath), NULL, NULL) > 0) {
					font = mFontOpen(acpPath);
					if (font) {
						return font;
					}
				}
			}
#endif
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
			"YuGothB.ttc",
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
			"YuGothM.ttc",
			"YuGothR.ttc",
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
	const int S = (int) POKE_EXT_UI_SCALE;
	int px = x * S;
	int py = y * S;
	int pw = w * S;
	int ph = h * S;
	if (pw <= 0 || ph <= 0 || !p || !p->backing) {
		return;
	}
	if (fill != 0u) {
		FillRectPhysFast(p->backing, px, py, pw, ph, fill);
	}
	if (strokeW > 0u && stroke != 0u) {
		int bw = (int) (strokeW * POKE_EXT_UI_SCALE);
		if (bw * 2 >= pw || bw * 2 >= ph) {
			FillRectPhysFast(p->backing, px, py, pw, ph, stroke);
		} else {
			FillRectPhysFast(p->backing, px, py, pw, bw, stroke);
			FillRectPhysFast(p->backing, px, py + ph - bw, pw, bw, stroke);
			FillRectPhysFast(p->backing, px, py + bw, bw, ph - bw * 2, stroke);
			FillRectPhysFast(p->backing, px + pw - bw, py + bw, bw, ph - bw * 2, stroke);
		}
	}
}

static void DrawLabel(struct mPainter* p, int pt, uint32_t color, const char* text, int x, int y, enum mAlignment align) {
#ifdef USE_FREETYPE
	if (!p->font || !text || !text[0]) {
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	mFontSetSize(p->font, ((unsigned) pt * POKE_EXT_UI_SCALE) << mFONT_FRACT_BITS);
	p->fill = true;
	p->fillColor = color;
	p->strokeWidth = 0;
	mPainterDrawText(p, text, x * S, y * S, align);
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
 * Draws bold UTF-8 text with a crisp 8-direction dark contour and subtle drop
 * shadow so frameless XY-style floating battle labels stay readable over both
 * bright white and dark battle arenas while fading cleanly with alpha.
 */
static void DrawLabelBoldOutlined(
	struct GBAPoketopiaExt* ext, struct mPainter* p, int pt,
	uint32_t fgColor, uint32_t outlineColor, float alpha,
	const char* text, int x, int y, enum mAlignment align) {
	if (!text || !text[0] || alpha <= 0.01f) {
		return;
	}
	/* Attenuate multi-pass outline alpha during LIVE fade to prevent over-darkening */
	float outAlpha = (alpha < 0.99f) ? (alpha * alpha) : alpha;
	uint32_t shadowCol = ScaleColorAlpha(0x99060910u, outAlpha);
	uint32_t rimCol = ScaleColorAlpha(outlineColor, outAlpha);
	DrawLabelBold(ext, p, pt, shadowCol, text, x + 1, y + 2, align);
	DrawLabelBold(ext, p, pt, shadowCol, text, x, y + 2, align);
	static const int8_t sOffsets[8][2] = {
		{ -1, -1 }, { 0, -1 }, { 1, -1 },
		{ -1,  0 },            { 1,  0 },
		{ -1,  1 }, { 0,  1 }, { 1,  1 },
	};
	for (unsigned i = 0; i < 8u; ++i) {
		DrawLabelBold(ext, p, pt, rimCol, text, x + sOffsets[i][0], y + sOffsets[i][1], align);
	}
	DrawLabelBold(ext, p, pt, ScaleColorAlpha(fgColor, alpha), text, x, y, align);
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
	mFontSetSize(f, ((unsigned) pt * POKE_EXT_UI_SCALE) << mFONT_FRACT_BITS);
	mFontRunMetrics(f, text, &metrics);
	return ((metrics.width >> 6) + (int) POKE_EXT_UI_SCALE - 1) / (int) POKE_EXT_UI_SCALE;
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
 * Shared HD UI components: text metrics, type/category/gimmick sprites,
 * unified high-contrast button chips, slanted contrast slabs, and move cards.
 * ---------------------------------------------------------------------------
 */

static void DrawBattleCatMiniBadge(struct mPainter* p, int x, int y, int w, int h, uint8_t category);
static void DrawRoundedRectFill(struct mPainter* p, int x, int y, int w, int h, int radius, uint32_t fill);
static void DrawRoundedRectBorder(struct mPainter* p, int x, int y, int w, int h, int radius, uint32_t border, int bw);
static uint32_t TintColorTowardWhite(uint32_t argb, unsigned whitePct);
static void DrawPartyBallIcon(struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg, uint8_t state, int x, int y, float alpha);
static void DrawPartyBallRow(struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg, const uint8_t balls[6], int x, int y, float alpha);
static void CompositeSpriteTrimmedCentered(struct mImage* dst, const struct mImage* src, int cx, int cy, int scale, float alpha, bool desaturate);
static void DrawUiChipGuide(struct mPainter* p, const char* spec, int x, int cy, int maxRight, uint32_t textColor, int basePt, enum mAlignment align, const char* pressedToken, const char* disabledToken);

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
	mFontSetSize(p->font, ((unsigned) pt * POKE_EXT_UI_SCALE) << mFONT_FRACT_BITS);
	mFontRunMetrics(p->font, text, &metrics);
	return ((metrics.width >> 6) + (int) POKE_EXT_UI_SCALE - 1) / (int) POKE_EXT_UI_SCALE;
#else
	(void) p;
	return text ? (int) strlen(text) * pt / 2 : 0;
#endif
}

/*
 * Draws a circular type icon scaled cleanly to (size x size) from Aseprite PNGs,
 * falling back cleanly to a code-drawn circular badge if PNGs are missing.
 */
static void DrawCircularTypeIconSized(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	uint8_t typeId, int x, int y, int size) {
	uint8_t idx = (typeId >= 1u && typeId <= 20u) ? typeId : 10u;
	struct mImage* img = LoadUiSprite(ext, (enum PoketopiaUiAssetId) (POKE_UI_TYPE_BASE + (idx - 1u)));
	if (img) {
		CompositeImageScaledAlpha(frameImg, img, x, y, size, size, 1.0f);
		return;
	}
	int rad = (size >= 22) ? 8 : ((size >= 16) ? 6 : 4);
	DrawRoundedRectFill(p, x, y, size, size, rad, 0xFF161A22u);
	DrawRoundedRectFill(p, x + 1, y + 1, size - 2, size - 2, rad, 0xFFFFFFFFu);
	DrawRoundedRectFill(p, x + 2, y + 2, size - 4, size - 4, (rad > 4) ? (rad - 2) : 4, sTypes[idx].bg);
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
	DrawLabelBold(ext, p, (size >= 22) ? 8 : 6, 0xFFFFFFFFu, firstChar, x + size / 2, y + size / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws a move category icon (Physical / Special / Status) scaled cleanly to
 * (w x h) from Aseprite PNGs, falling back to DrawBattleCatMiniBadge() when missing.
 */
static void DrawCategoryIconSized(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	uint8_t category, int x, int y, int w, int h) {
	enum PoketopiaUiAssetId aid = POKE_UI_CAT_STATUS;
	if (category == 1u) {
		aid = POKE_UI_CAT_PHYSICAL;
	} else if (category == 2u) {
		aid = POKE_UI_CAT_SPECIAL;
	}
	struct mImage* img = LoadUiSprite(ext, aid);
	if (img) {
		CompositeImageScaledAlpha(frameImg, img, x, y, w, h, 1.0f);
		return;
	}
	DrawBattleCatMiniBadge(p, x, y, w, h, category);
}

/*
 * Draws a gimmick icon (Mega / Z-Move / Dynamax / Terastal) scaled cleanly to
 * (size x size) from Aseprite PNGs, falling back to a code-drawn disc when missing.
 */
static void DrawGimmickIconSized(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	uint8_t gimmick, int x, int y, int size) {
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
		CompositeImageScaledAlpha(frameImg, img, x, y, size, size, 1.0f);
		return;
	}
	DrawRoundedRectFill(p, x, y, size, size, 6, 0xFF161A22u);
	DrawRoundedRectFill(p, x + 2, y + 2, size - 4, size - 4, 4, fbCol);
	DrawLabelBold(ext, p, (size >= 20) ? 8 : 6, 0xFFFFFFFFu, fbTxt, x + size / 2, y + size / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws a compact type badge with an embedded circular Aseprite type icon on
 * the left and Bold white type text on the right (safe code fallback if PNG missing).
 */
static void DrawTypeBadgeWithIcon(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int x, int y, int w, int h, uint8_t typeId, const char* overrideText, uint32_t overrideBg) {
	uint8_t idx = (typeId >= 1u && typeId <= 20u) ? typeId : 10u;
	const char* label = overrideText ? overrideText : sTypes[idx].name;
	uint32_t bg = overrideText ? overrideBg : sTypes[idx].bg;
	DrawRoundedRectFill(p, x, y, w, h, 4, bg);
	DrawRoundedRectBorder(p, x, y, w, h, 4, 0xFF161A22u, 1);

	int iconSz = (h >= 18) ? 14 : 12;
	int ix = x + 2;
	int iy = y + (h - iconSz) / 2;
	DrawCircularTypeIconSized(ext, p, frameImg, idx, ix, iy, iconSz);

	int tx0 = x + iconSz + 3;
	int twMax = (x + w - 2) - tx0;
	int pt = 7;
	if (TextWidthPxBold(ext, p, pt, label) > twMax) {
		pt = 6;
	}
	DrawLabelBold(ext, p, pt, 0xFFFFFFFFu, label, tx0 + twMax / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws the Scheme C Stadium full-screen backdrop (obsidian slate + contrast
 * stripes + large semi-transparent Pokeball watermark + top obsidian header bar
 * with dual crimson/emerald stadium hairline trim) for HPT1 / HPT5 / HPT7.
 */
static void DrawStadiumScreenBackdrop(struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg) {
	DrawBox(p, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF1B212Du, 0, 0);
	for (int sy = 42; sy < 454; sy += 16) {
		DrawBox(p, 0, sy, POKE_EXT_WIDTH, 8, 0xFF161C26u, 0, 0);
	}
	struct mImage* wm = LoadUiSprite(ext, POKE_UI_WATERMARK_BALL);
	if (wm) {
		CompositeImageAlphaClipped(frameImg, wm, 280, 170, 0, 42, POKE_EXT_WIDTH, 412, 0.14f);
	}
	/* Top obsidian Stadium header bar (720x42) with emerald/crimson dual trim */
	DrawBox(p, 0, 0, POKE_EXT_WIDTH, 42, 0xFF161A22u, 0, 0);
	DrawBox(p, 0, 0, 6, 42, 0xFFE62845u, 0, 0);
	DrawBox(p, 0, 40, POKE_EXT_WIDTH / 2, 2, 0xFF1E9E76u, 0, 0);
	DrawBox(p, POKE_EXT_WIDTH / 2, 40, POKE_EXT_WIDTH / 2, 2, 0xFFE62845u, 0, 0);
}

/* Draws the Emerald-palette 26px footer strip using unified high-contrast button chips (HPT2/HPT3/HPT4). */
static void DrawFooterGuide(struct mPainter* p, const char* spec) {
	DrawBox(p, 0, 454, POKE_EXT_WIDTH, 26, 0xFF1F6B58u, 0, 0);
	DrawBox(p, 0, 454, POKE_EXT_WIDTH, 1, 0xFF62B48Bu, 0, 0);
	DrawUiChipGuide(p, spec, 14, 467, POKE_EXT_WIDTH - 10, 0xFFEAF7EEu, 8, mALIGN_LEFT, NULL, NULL);
}

/* Draws the Scheme C Stadium 26px obsidian footer strip using unified button chips (HPT1/HPT5/HPT7). */
static void DrawStadiumFooterGuide(struct mPainter* p, const char* spec) {
	DrawBox(p, 0, 454, POKE_EXT_WIDTH, 26, 0xFF161A22u, 0, 0);
	DrawBox(p, 0, 454, POKE_EXT_WIDTH / 2, 1, 0xFF1E9E76u, 0, 0);
	DrawBox(p, POKE_EXT_WIDTH / 2, 454, POKE_EXT_WIDTH / 2, 1, 0xFFE62845u, 0, 0);
	DrawUiChipGuide(p, spec, 14, 467, POKE_EXT_WIDTH - 10, 0xFFE5ECF4u, 8, mALIGN_LEFT, NULL, NULL);
}

/*
 * Draws a base-only type badge ("<type>(基本)") with embedded circular type icon.
 */
static void DrawBaseOnlyTypeBadge(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int x, int y, int w, int h, uint8_t typeId) {
	uint8_t idx = (typeId < 21u) ? typeId : 1u;
	char label[32];
	snprintf(label, sizeof(label), "%s(基本)", sTypes[idx].name);
	DrawTypeBadgeWithIcon(ext, p, frameImg, x, y, w, h, idx, label, sTypes[idx].bg);
}

/*
 * Draws one move card shared by HPT1 (Stadium) / HPT2 (Emerald) detail bands:
 * circular type icon, Bold auto-fit move name, and Aseprite category icon.
 *
 * Params:
 *   hidden       - TRUE draws a concealed "???" card (opponent side).
 *   stadiumTheme - TRUE uses Scheme C pale-type tint + obsidian border; FALSE keeps Emerald surface.
 */
static void DrawMoveCard(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int x, int y, int w, int h, uint16_t moveId, const char* name, bool hidden, bool stadiumTheme) {
	struct PoketopiaMoveMeta effMeta;
	const struct PoketopiaMoveMeta* meta = ResolveEffectiveMoveMeta(
		ext, moveId, ext ? ext->activeBalanceModeMask : 0u, &effMeta)
		? &effMeta : NULL;
	bool empty = (moveId == 0);

	if (hidden || empty) {
		uint32_t bg = stadiumTheme ? 0xFFE6EBF2u : 0xFFF1F6F3u;
		uint32_t bd = stadiumTheme ? 0xFF9AA8BCu : 0xFF9ABBA8u;
		DrawRoundedRectFill(p, x, y, w, h, 4, bg);
		DrawRoundedRectBorder(p, x, y, w, h, 4, bd, 1);
		DrawLabel(p, 8, 0xFF7A8C82u, hidden ? "???" : "---", x + 12, y + h / 2, mALIGN_LEFT | mALIGN_VCENTER);
		return;
	}

	uint8_t tIdx = (meta && meta->type < 21u) ? meta->type : 10u;
	uint32_t cardBg = (stadiumTheme && meta) ? TintColorTowardWhite(sTypes[tIdx].bg, 84u) : 0xFFFFFFFFu;
	uint32_t cardBd = stadiumTheme ? 0xFF2B3448u : 0xFF9ABBA8u;
	DrawRoundedRectFill(p, x, y, w, h, 4, cardBg);
	DrawRoundedRectBorder(p, x, y, w, h, 4, cardBd, 1);

	int nameX = x + 10;
	int nameMaxW = w - 18;
	if (meta) {
		if (!stadiumTheme) {
			DrawBox(p, x + 1, y + 3, 4, h - 6, sTypes[tIdx].bg, 0, 0);
		}
		int iconSz = 20;
		int ix = x + (stadiumTheme ? 6 : 8);
		DrawCircularTypeIconSized(ext, p, frameImg, tIdx, ix, y + (h - iconSz) / 2, iconSz);
		DrawCategoryIconSized(ext, p, frameImg, meta->category, x + w - 28, y + (h - 16) / 2, 24, 16);
		nameX = ix + iconSz + 5;
		nameMaxW = (x + w - 32) - nameX;
	}

	int pt = 8;
	while (pt > 6 && TextWidthPxBold(ext, p, pt, name) > nameMaxW) {
		pt--;
	}
	DrawLabelBold(ext, p, pt, stadiumTheme ? 0xFF161A22u : 0xFF28302Du, name, nameX, y + h / 2, mALIGN_LEFT | mALIGN_VCENTER);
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
	POKE_UI_CHIP_ARROW_LR = 3,  /* Left/Right directional arrow chip: ◀/▶ / 左右 */
	POKE_UI_CHIP_ARROW_L = 4,   /* Single left arrow chip: ◀ / 左 */
	POKE_UI_CHIP_ARROW_R = 5,   /* Single right arrow chip: ▶ / 右 */
	POKE_UI_CHIP_DPAD = 6,      /* Four-way directional cross chip: 十字 */
	POKE_UI_CHIP_ARROW_UD = 7,  /* Up/Down directional chip: 上下 */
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
	if (w <= 0 || h <= 0 || !p || !p->backing) {
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int px = x * S, py = y * S, pw = w * S, ph = h * S;
	int pL = leftSlant * S, pR = rightSlant * S;
	int denom = (ph > 1) ? (ph - 1) : 1;
	for (int row = 0; row < ph; ++row) {
		int lOff = (pL * row) / denom;
		int rOff = (pR * row) / denom;
		int rx0 = px + lOff;
		int rx1 = px + pw + rOff;
		int rw = rx1 - rx0;
		if (rw <= 0) {
			continue;
		}
		if (border != 0 && (row < S || row >= ph - S || rw <= 4 * S)) {
			FillRectPhysFast(p->backing, rx0, py + row, rw, 1, border);
			continue;
		}
		if (border != 0) {
			int lbw = ((leftSlant != 0) ? 2 : 1) * S;
			int rbw = ((rightSlant != 0) ? 2 : 1) * S;
			if (lbw + rbw >= rw) {
				FillRectPhysFast(p->backing, rx0, py + row, rw, 1, border);
				continue;
			}
			FillRectPhysFast(p->backing, rx0, py + row, lbw, 1, border);
			FillRectPhysFast(p->backing, rx1 - rbw, py + row, rbw, 1, border);
			uint32_t rowFill = (row >= S && row < 2 * S && topHilite != 0) ? topHilite : fill;
			FillRectPhysFast(p->backing, rx0 + lbw, py + row, rw - lbw - rbw, 1, rowFill);
		} else {
			uint32_t rowFill = (row < S && topHilite != 0) ? topHilite : fill;
			FillRectPhysFast(p->backing, rx0, py + row, rw, 1, rowFill);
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
	if (w <= 4 || h <= 4 || fillW <= 0 || !p || !p->backing) {
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int px = x * S, py = y * S, pw = w * S, ph = h * S;
	int pL = leftSlant * S, pR = rightSlant * S, pFillW = fillW * S;
	int denom = (ph > 1) ? (ph - 1) : 1;
	for (int row = 2 * S; row < ph - 2 * S; ++row) {
		int lOff = (pL * row) / denom;
		int rOff = (pR * row) / denom;
		int ix0 = px + lOff + ((leftSlant != 0) ? 3 : 2) * S;
		int ix1 = px + pw + rOff - ((rightSlant != 0) ? 3 : 2) * S;
		int endX = ix0 + pFillW;
		if (endX > ix1) {
			endX = ix1;
		}
		if (endX > ix0) {
			FillRectPhysFast(p->backing, ix0, py + row, endX - ix0, 1, fillColor);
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
	if (!strcmp(token, "上下")) {
		return POKE_UI_CHIP_ARROW_UD;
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

	if (shape == POKE_UI_CHIP_ARROW_UD) {
		if (draw) {
			int by = cy + yShift;
			if (shadow) {
				DrawBox(p, x + 4, by - 7, 8, 17, POKE_UICHIP_SHADOW, 0, 0);
				DrawBox(p, x,     by - 3, 16, 8, POKE_UICHIP_SHADOW, 0, 0);
			}
			DrawBox(p, x + 4, by - 8, 8, 16, rim, 0, 0);
			DrawBox(p, x,     by - 4, 16, 8, rim, 0, 0);
			DrawBox(p, x + 5, by - 7, 6, 14, fill, 0, 0);
			DrawBox(p, x + 1, by - 3, 14, 6, fill, 0, 0);
			uint32_t pipCol = (state == POKE_UI_CHIP_DISABLED) ? ink : 0xFFF6C038u;
			DrawBox(p, x + 7, by - 6, 2, 3, pipCol, 0, 0);
			DrawBox(p, x + 7, by + 3, 2, 3, pipCol, 0, 0);
			DrawBox(p, x + 7, by - 1, 2, 2, topB, 0, 0);
		}
		return 16;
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

#define POKE_UIGUIDE_MAX_SEGMENTS 32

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
			if (!strcmp(group, "L3/F") || !strcmp(group, "R3/G") || !strcmp(group, "◀/▶")) {
				out[count].isChip = true;
				out[count].joinedPrev = false;
				snprintf(out[count].text, sizeof(out[count].text), "%s", group);
				count++;
			} else {
				char* tok = group;
				bool firstInGroup = true;
				while (tok && *tok && count < POKE_UIGUIDE_MAX_SEGMENTS) {
					char* slash = strchr(tok, '/');
					char* dot = strstr(tok, "・");
					char* sep = slash;
					size_t sepLen = 1u;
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
						out[count].isChip = true;
						out[count].joinedPrev = !firstInGroup;
						snprintf(out[count].text, sizeof(out[count].text), "%s", tok);
						count++;
						firstInGroup = false;
					}
					tok = sep ? (sep + sepLen) : NULL;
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

static void DrawLabelBoldFit(
	struct GBAPoketopiaExt* ext, struct mPainter* p,
	int maxPt, int minPt, int maxW,
	uint32_t color, const char* text, int x, int y, enum mAlignment align);

/*
 * Formats passive unlock status or EXP progress for HPT3 / HPT9 / HPTI strips.
 *
 * Params:
 *   flags       - POKE_PASSIVE_FLAG_* bitmask (bit 2 indicates EXP metadata present).
 *   exp         - Current species passive EXP [0..63].
 *   req         - Required species passive EXP [4..60].
 *   out         - Output UTF-8 buffer (always NUL-terminated when cap > 0).
 *   cap         - Size of out in bytes.
 *   outUnlocked - Receives true when passive is unlocked/all-unlocked or legacy metadata absent.
 */
static void FormatPassiveProgressTag(uint8_t flags,
                                     uint8_t exp,
                                     uint8_t req,
                                     char* out,
                                     size_t cap,
                                     bool* outUnlocked) {
	if (out && cap > 0u) {
		out[0] = '\0';
	}
	if ((flags & POKE_PASSIVE_FLAG_HAS_EXP_META) == 0u) {
		if (outUnlocked) *outUnlocked = true;
		return;
	}
	if ((flags & POKE_PASSIVE_FLAG_ALL_UNLOCKED) != 0u) {
		if (outUnlocked) *outUnlocked = true;
		if (out && cap > 0u) snprintf(out, cap, "全解放");
		return;
	}
	if ((flags & POKE_PASSIVE_FLAG_UNLOCKED) != 0u) {
		if (outUnlocked) *outUnlocked = true;
		if (out && cap > 0u) snprintf(out, cap, "解放済");
		return;
	}
	if (outUnlocked) *outUnlocked = false;
	if (out && cap > 0u) {
		unsigned dispExp = (exp > req && req > 0u) ? (unsigned) req : (unsigned) exp;
		snprintf(out, cap, "EXP %u/%u", dispExp, (unsigned) req);
	}
}

static void RenderTeamPreviewOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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
		if (pkt->playerParty[i].species != 0 && POKE_PREVIEW_ORDER(pkt->playerParty[i].selectionOrder) > 0u) {
			pickedCount++;
		}
	}

	/* Scheme C Stadium Backdrop (obsidian header, dark slate, Pokeball watermark, dual trim) */
	DrawStadiumScreenBackdrop(ext, &painter, ext->canvas);
	const char* title = (pkt->titleUtf8[0] != 0) ? (const char*) pkt->titleUtf8 : "ポケトピア対戦施設  選出画面";
	DrawLabelBold(ext, &painter, 12, 0xFFFFFFFFu, title, 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* Slanted Stadium selection progress slab with [START] chip when ready */
	bool ready = (pickedCount >= pickTarget);
	DrawSlantedSlab(&painter, 470, 7, 238, 26, -8, 0,
		ready ? 0xFFF6C038u : 0xFF222834u,
		ready ? 0xFFC57B00u : 0xFF475569u,
		ready ? 0xFFFFE58Au : 0xFF333D52u);
	if (ready) {
		char readySpec[64];
		snprintf(readySpec, sizeof(readySpec), "選出完了(%u/%u) [START] 決定", pickedCount, pickTarget);
		DrawUiChipGuide(&painter, readySpec, 478, 20, 702, 0xFF161A22u, 8, mALIGN_HCENTER, "START", NULL);
	} else {
		char statusPill[48];
		snprintf(statusPill, sizeof(statusPill), "選出中  %u / %u体", pickedCount, pickTarget);
		DrawLabelBold(ext, &painter, 9, 0xFFE5ECF4u, statusPill, 589, 20, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Stadium Side Column Headers: Poketopia Emerald (Player) vs Stadium Crimson (Opponent) */
	char leftHeader[64];
	char rightHeader[64];
	snprintf(leftHeader, sizeof(leftHeader), "自分チーム（%u体 → %u体選出）", playerActiveCount, pickTarget);
	snprintf(rightHeader, sizeof(rightHeader), "相手チーム（%u体・公開ルール適用）", oppActiveCount);

	DrawSlantedSlab(&painter, 12, 47, 342, 20, 0, -6, 0xFF1E9E76u, 0xFF116A4Eu, 0xFF3AC496u);
	DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, leftHeader, 20, 57, mALIGN_LEFT | mALIGN_VCENTER);
	for (unsigned b = 0; b < 6u; ++b) {
		uint8_t bs = (b < playerActiveCount) ? ((POKE_PREVIEW_ORDER(pkt->playerParty[b].selectionOrder) > 0u) ? POKE_BALL_STATUS : POKE_BALL_ALIVE) : POKE_BALL_EMPTY;
		DrawPartyBallIcon(ext, &painter, ext->canvas, bs, 250 + (int) b * 15, 50, 1.0f);
	}

	DrawSlantedSlab(&painter, 366, 47, 342, 20, 6, 0, 0xFFE62845u, 0xFF9E182Eu, 0xFFFF5C75u);
	DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, rightHeader, 378, 57, mALIGN_LEFT | mALIGN_VCENTER);
	for (unsigned b = 0; b < 6u; ++b) {
		uint8_t bs = (b < oppActiveCount) ? POKE_BALL_ALIVE : POKE_BALL_EMPTY;
		DrawPartyBallIcon(ext, &painter, ext->canvas, bs, 610 + (int) b * 15, 50, 1.0f);
	}

	struct mImage* holdIcon = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);

	/* 6-vs-6 Horizontal Stadium cards (y=70..310) on crisp white / cool-light surfaces */
	for (int side = 0; side < 2; ++side) {
		const struct PoketopiaPreviewMon* party = (side == 0) ? pkt->playerParty : pkt->opponentParty;
		int baseX = (side == 0) ? 12 : 366;
		for (int i = 0; i < 6; ++i) {
			const struct PoketopiaPreviewMon* mon = &party[i];
			int y = 70 + i * 40;
			bool empty = (mon->species == 0);
			bool focused = (pkt->focusSide == (uint8_t) side && pkt->focusSlot == (uint8_t) i);
			uint8_t selOrd = POKE_PREVIEW_ORDER(mon->selectionOrder);
			bool picked = (side == 0 && selOrd > 0u);
			bool hasPas = ((mon->selectionOrder & POKE_PREVIEW_PASSIVE_FLAG) != 0u);

			if (empty) {
				DrawRoundedRectFill(&painter, baseX, y, 342, 36, 4, 0xFF232A38u);
				DrawRoundedRectBorder(&painter, baseX, y, 342, 36, 4, focused ? 0xFFF06824u : 0xFF3A455Cu, focused ? 2 : 1);
				continue;
			}

			uint32_t bg = focused
				? 0xFFFFFFFFu
				: (picked ? 0xFFFFF8DFu : (side == 0 ? 0xFFF3F7F5u : 0xFFFAF3F5u));
			uint32_t border = focused
				? 0xFFF06824u
				: (picked ? 0xFFF6C038u : (side == 0 ? 0xFF2E3B4Eu : 0xFF4A2E38u));
			DrawRoundedRectFill(&painter, baseX, y, 342, 36, 4, bg);
			DrawRoundedRectBorder(&painter, baseX, y, 342, 36, 4, border, focused ? 2 : 1);
			if (focused) {
				DrawBox(&painter, baseX + 1, y + 2, 4, 32, 0xFFF06824u, 0, 0);
			} else if (picked) {
				DrawBox(&painter, baseX + 1, y + 2, 4, 32, 0xFFF6C038u, 0, 0);
			}

			int iconX = baseX + 8;
			if (side == 0) {
				/* Selection order badge: Stadium Gold when picked, obsidian muted when unselected */
				if (picked) {
					char ordBuf[8];
					snprintf(ordBuf, sizeof(ordBuf), "%u", (unsigned) selOrd);
					DrawRoundedRectFill(&painter, baseX + 7, y + 7, 20, 22, 4, 0xFFF6C038u);
					DrawRoundedRectBorder(&painter, baseX + 7, y + 7, 20, 22, 4, 0xFFC57B00u, 1);
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, ordBuf, baseX + 17, y + 18, mALIGN_HCENTER | mALIGN_VCENTER);
				} else {
					DrawRoundedRectFill(&painter, baseX + 7, y + 7, 20, 22, 4, 0xFFE2E8F0u);
					DrawRoundedRectBorder(&painter, baseX + 7, y + 7, 20, 22, 4, 0xFFB6C2D2u, 1);
					DrawLabel(&painter, 8, 0xFF64748Bu, "-", baseX + 17, y + 18, mALIGN_HCENTER | mALIGN_VCENTER);
				}
				iconX = baseX + 30;
			}

			/* Real 32x32 1x Pokemon party icon */
			uint16_t spriteSp = ResolveDisplaySpriteSpecies(mon, side == 1);
			struct mImage* iconImg = LoadCachedSprite(ext, POKE_SPRITE_ICON, spriteSp);
			if (iconImg) {
				BlitUiSprite(ext->canvas, iconImg, iconX, y + 2);
			}

			int textX = iconX + 36;
			uint32_t nameColor = (focused || picked || side == 1) ? 0xFF161A22u : 0xFF334155u;
			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), mon->species, spBuf, sizeof(spBuf), "MON");
			int nameMaxW = (side == 0) ? (hasPas ? 88 : 120) : (hasPas ? 118 : 154);
			DrawLabelBoldFit(ext, &painter, 8, 6, nameMaxW, nameColor, spName, textX, y + 12, mALIGN_LEFT | mALIGN_VCENTER);
			if (hasPas) {
				int pasX = (side == 0) ? (baseX + 158) : (baseX + 168);
				DrawRoundedRectFill(&painter, pasX, y + 5, 30, 13, 3, 0xFF1D4ED8u);
				DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "PAS", pasX + 15, y + 11, mALIGN_HCENTER | mALIGN_VCENTER);
			}

			char subBuf[64];
			if (side == 0) {
				char itBuf[32];
				const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), mon->item, itBuf, sizeof(itBuf), "ITEM");
				snprintf(subBuf, sizeof(subBuf), "Lv.%u  %s", (unsigned) mon->level, itName);
			} else {
				snprintf(subBuf, sizeof(subBuf), "Lv.%u", (unsigned) mon->level);
			}
			DrawLabel(&painter, 7, 0xFF526074u, subBuf, textX, y + 26, mALIGN_LEFT | mALIGN_VCENTER);

			/* Type badges with circular Aseprite icons respecting TypeDisplayPolicy */
			uint8_t monPol = POKE_PREVIEW_POLICY(mon->typeDisplayPolicy);
			if (monPol == POKE_TYPE_DISPLAY_HIDDEN) {
				DrawTypeBadgeWithIcon(ext, &painter, ext->canvas, baseX + 214, y + 9, 120, 18, 10, "タイプ非公開", 0xFF525D6Eu);
			} else if (monPol == POKE_TYPE_DISPLAY_BASE_ONLY) {
				DrawBaseOnlyTypeBadge(ext, &painter, ext->canvas, baseX + 230, y + 9, 104, 18, mon->type1);
			} else {
				int bw = 64;
				int badgeRightX = (side == 0) ? (baseX + 258) : (baseX + 272);
				int badgeLeftX = badgeRightX - (bw + 3);
				if (mon->type2 != 0 && mon->type2 != mon->type1) {
					DrawTypeBadgeWithIcon(ext, &painter, ext->canvas, badgeLeftX, y + 9, bw, 18, mon->type1, NULL, 0);
					DrawTypeBadgeWithIcon(ext, &painter, ext->canvas, badgeRightX, y + 9, bw, 18, mon->type2, NULL, 0);
				} else {
					DrawTypeBadgeWithIcon(ext, &painter, ext->canvas, badgeRightX, y + 9, bw, 18, mon->type1, NULL, 0);
				}
			}

			/* 8x8 1x held-item indicator at player row right edge (never overlapping Pokemon icon) */
			if (side == 0 && mon->item != 0 && holdIcon) {
				BlitUiSprite(ext->canvas, holdIcon, baseX + 326, y + 14);
			}
		}
	}

	/* Bottom Detail Band (y=316..450): Crisp white Stadium surface with side accent trim */
	uint8_t fSide = (pkt->focusSide <= 1u) ? pkt->focusSide : 0u;
	uint8_t fSlot = (pkt->focusSlot < 6u) ? pkt->focusSlot : 0u;
	const struct PoketopiaPreviewMon* focusMon = (fSide == 0) ? &pkt->playerParty[fSlot] : &pkt->opponentParty[fSlot];

	DrawRoundedRectFill(&painter, 12, 316, 696, 134, 6, 0xFFF8FAFCu);
	DrawRoundedRectBorder(&painter, 12, 316, 696, 134, 6, 0xFF161A22u, 2);
	DrawBox(&painter, 16, 318, 688, 3, (fSide == 0) ? 0xFF1E9E76u : 0xFFE62845u, 0, 0);

	if (focusMon->species == 0) {
		DrawLabel(&painter, 10, 0xFF64748Bu, "空スロット", 28, 382, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		/* 64x64 1x front sprite recessed cool stadium frame */
		DrawRoundedRectFill(&painter, 20, 338, 72, 72, 6, 0xFFE8EEF5u);
		DrawRoundedRectBorder(&painter, 20, 338, 72, 72, 6, 0xFFB6C4D6u, 1);
		uint16_t frontSp = ResolveDisplaySpriteSpecies(focusMon, fSide == 1);
		struct mImage* frontImg = LoadCachedSprite(ext, POKE_SPRITE_FRONT, frontSp);
		if (frontImg) {
			int fx = 20 + (72 - (int) frontImg->width) / 2;
			int fy = 338 + (72 - (int) frontImg->height) / 2;
			BlitUiSprite(ext->canvas, frontImg, fx, fy);
		}

		/* Left detail metadata */
		char fSpBuf[32], fItBuf[32], fAbBuf[32], lineBuf[96];
		const char* fSpName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), focusMon->species, fSpBuf, sizeof(fSpBuf), "MON");
		const char* fItName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), focusMon->item, fItBuf, sizeof(fItBuf), "ITEM");
		const char* fAbName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), focusMon->ability, fAbBuf, sizeof(fAbBuf), "AB");

		DrawLabelBold(ext, &painter, 11, 0xFF161A22u, fSpName, 102, 336, mALIGN_LEFT | mALIGN_VCENTER);
		snprintf(lineBuf, sizeof(lineBuf), "Lv.%u  (%s)", (unsigned) focusMon->level, fSide == 0 ? "自分" : "相手");
		DrawLabel(&painter, 8, (fSide == 0) ? 0xFF1E9E76u : 0xFFE62845u, lineBuf, 102, 355, mALIGN_LEFT | mALIGN_VCENTER);
		if ((focusMon->selectionOrder & POKE_PREVIEW_PASSIVE_FLAG) != 0u) {
			DrawRoundedRectFill(&painter, 206, 347, 56, 16, 3, 0xFF1D4ED8u);
			DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "PAS有効", 234, 355, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		if (fSide == 0) {
			/* Real 24x24 1x held-item icon + Bold item name */
			if (focusMon->item != 0) {
				struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, focusMon->item);
				if (itemImg) {
					BlitUiSprite(ext->canvas, itemImg, 100, 368);
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, fItName, 128, 380, mALIGN_LEFT | mALIGN_VCENTER);
				} else {
					snprintf(lineBuf, sizeof(lineBuf), "もちもの: %s", fItName);
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, lineBuf, 102, 380, mALIGN_LEFT | mALIGN_VCENTER);
				}
			} else {
				DrawLabel(&painter, 9, 0xFF64748Bu, "もちもの: なし", 102, 380, mALIGN_LEFT | mALIGN_VCENTER);
			}

			snprintf(lineBuf, sizeof(lineBuf), "とくせい: %s", fAbName);
			DrawLabel(&painter, 8, 0xFF334155u, lineBuf, 102, 404, mALIGN_LEFT | mALIGN_VCENTER);

			uint8_t teraIdx = (focusMon->teraType < 21u) ? focusMon->teraType : 10u;
			DrawGimmickIconSized(ext, &painter, ext->canvas, 5u, 100, 417, 18);
			DrawLabelBold(ext, &painter, 8, 0xFF161A22u, "テラス:", 122, 426, mALIGN_LEFT | mALIGN_VCENTER);
			DrawTypeBadgeWithIcon(ext, &painter, ext->canvas, 166, 417, 74, 18, teraIdx, NULL, 0);
		} else {
			uint8_t focusPol = POKE_PREVIEW_POLICY(focusMon->typeDisplayPolicy);
			const char* polText = (focusPol == POKE_TYPE_DISPLAY_HIDDEN)
				? "公開方針: タイプ非公開（アルセウス）"
				: (focusPol == POKE_TYPE_DISPLAY_BASE_ONLY)
					? "公開方針: 基本タイプのみ（シルヴァディ）"
					: "公開方針: 実タイプ公開";
			DrawLabelBold(ext, &painter, 8, 0xFFB81D36u, polText, 102, 384, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabel(&painter, 8, 0xFF526074u, "持ち物・技・能力は対戦開始まで非公開", 102, 408, mALIGN_LEFT | mALIGN_VCENTER);
			if ((focusMon->selectionOrder & POKE_PREVIEW_PASSIVE_FLAG) != 0u) {
				DrawRoundedRectFill(&painter, 102, 422, 204, 18, 4, 0xFFEFF6FFu);
				DrawRoundedRectBorder(&painter, 102, 422, 204, 18, 4, 0xFF2563EBu, 1);
				DrawLabelBoldFit(ext, &painter, 7, 5, 196, 0xFF1D4ED8u, "パッシブ発動対象（特性名は対戦中公開）", 107, 431, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}

		/* Right detail tabs: [L] Moves vs [R] Stats using unified chips */
		bool isMoves = (pkt->detailTab == POKE_DETAIL_TAB_MOVES);
		DrawRoundedRectFill(&painter, 314, 325, 118, 22, 4, isMoves ? 0xFF161A22u : 0xFFE2E8F0u);
		DrawRoundedRectBorder(&painter, 314, 325, 118, 22, 4, isMoves ? 0xFF1E9E76u : 0xFF94A3B8u, 1);
		DrawUiChipGuide(&painter, "[L] 技リスト", 322, 336, 428, isMoves ? 0xFFFFFFFFu : 0xFF475569u, 8, mALIGN_HCENTER, isMoves ? "L" : NULL, NULL);

		DrawRoundedRectFill(&painter, 438, 325, 118, 22, 4, !isMoves ? 0xFF161A22u : 0xFFE2E8F0u);
		DrawRoundedRectBorder(&painter, 438, 325, 118, 22, 4, !isMoves ? 0xFF1E9E76u : 0xFF94A3B8u, 1);
		DrawUiChipGuide(&painter, "[R] 能力値", 446, 336, 552, !isMoves ? 0xFFFFFFFFu : 0xFF475569u, 8, mALIGN_HCENTER, !isMoves ? "R" : NULL, NULL);

		if (isMoves) {
			for (int m = 0; m < 4; ++m) {
				int col = m % 2;
				int row = m / 2;
				int mx = 314 + col * 194;
				int my = 355 + row * 42;
				char mvBuf[32];
				const char* mvName = (fSide == 0)
					? LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), focusMon->moves[m], mvBuf, sizeof(mvBuf), "MOVE")
					: "???";
				DrawMoveCard(ext, &painter, ext->canvas, mx, my, 186, 34, (fSide == 0) ? focusMon->moves[m] : 0u, mvName, fSide != 0, true);
			}
		} else {
			static const char* sStatLabels[6] = { "HP", "こうげき", "ぼうぎょ", "とくこう", "とくぼう", "すばやさ" };
			uint8_t natUp = (fSide == 0) ? POKE_PREVIEW_NATURE_UP(focusMon->typeDisplayPolicy) : 0u;
			uint8_t natDown = (fSide == 0) ? POKE_PREVIEW_NATURE_DOWN(focusMon->typeDisplayPolicy) : 0u;
			for (int s = 0; s < 6; ++s) {
				int col = s / 3;
				int row = s % 3;
				int sx = 314 + col * 194;
				int sy = 357 + row * 28;
				uint16_t val = (fSide == 0) ? focusMon->stats[s] : 0;
				bool isUp = (s > 0 && natUp == (uint8_t) s);
				bool isDown = (s > 0 && natDown == (uint8_t) s);
				uint32_t lblColor = isUp ? 0xFFD92B42u : (isDown ? 0xFF2563EBu : 0xFF334155u);
				uint32_t valColor = isUp ? 0xFFD92B42u : (isDown ? 0xFF2563EBu : 0xFF161A22u);
				char lblBuf[24];
				snprintf(lblBuf, sizeof(lblBuf), "%s%s", sStatLabels[s], isUp ? "↑" : (isDown ? "↓" : ""));
				DrawLabel(&painter, 8, lblColor, lblBuf, sx, sy + 10, mALIGN_LEFT | mALIGN_VCENTER);
				DrawBox(&painter, sx + 62, sy + 4, 88, 12, 0xFFE2E8F0u, 0xFF94A3B8u, 1);
				int barW = (int) ((val * 86u) / 250u);
				if (barW > 86) barW = 86;
				if (barW > 0) {
					DrawBox(&painter, sx + 63, sy + 5, barW, 10, (s == 5) ? 0xFFF06824u : 0xFF1E9E76u, 0, 0);
				}
				char valBuf[16];
				if (fSide == 0) {
					snprintf(valBuf, sizeof(valBuf), "%u", (unsigned) val);
				} else {
					snprintf(valBuf, sizeof(valBuf), "???");
				}
				DrawLabelBold(ext, &painter, 8, valColor, valBuf, sx + 156, sy + 10, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}
	}

	/* Stadium Obsidian Footer with unified high-contrast chips (y=454..480) */
	DrawStadiumFooterGuide(&painter, "[十字] カーソル  [A] 選出  [B] 戻す  [L/R・X] 技/能力  [Y] 並替  [START] 決定");
}

/* Forward declarations for helpers defined after RenderTeamEditorOverlay. */
static void DrawRankCostBadge(
	struct GBAPoketopiaExt* ext, struct mPainter* p,
	int x, int y, int w, int h,
	const struct PoketopiaSpeciesRank* rk, bool showCost);

static void RenderTeamEditorOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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
	DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu, "バトルチーム編成", 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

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
		if (sel) {
			DrawLabelBold(ext, &painter, 8, fg, tabBuf, tx + 27, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawLabel(&painter, 8, fg, tabBuf, tx + 27, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		}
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
	DrawLabelBold(ext, &painter, 8, ruleFg, ruleBuf, 613, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Left Pane: Active Team 6 Slots (x=12..300, y=47..316) */
	uint32_t teamCostQ = 0;
	for (unsigned i = 0; i < 6u; ++i) {
		if (pkt->teamSlots[i].species != 0) {
			const struct PoketopiaSpeciesRank* trk = LookupSpeciesRank(store, pkt->teamSlots[i].species);
			if (trk) {
				teamCostQ += trk->costQuarter;
			}
		}
	}
	char teamHdr[64];
	if (swapping) {
		snprintf(teamHdr, sizeof(teamHdr), "並替中: 枠%u → 移動先を選択", (unsigned) pkt->swapSourceSlot + 1u);
	} else {
		snprintf(teamHdr, sizeof(teamHdr), "チーム %u（%u/6体）", (unsigned) activeTeam + 1u, (unsigned) pkt->teamCounts[activeTeam]);
	}
	DrawBox(&painter, 12, 47, 288, 20, swapping ? 0xFFD97706u : (inTeam ? 0xFF217A63u : 0xFF2B6F5Cu), 0xFF155343u, 1);
	// Bound left header to clear totCostHdr (x=196..294) when not swapping.
	DrawLabelBoldFit(ext, &painter, 8, 6, swapping ? 270 : 168, 0xFFFFFFFFu, teamHdr, 20, 57, mALIGN_LEFT | mALIGN_VCENTER);
	if (!swapping && store && store->speciesRankLoaded && teamCostQ > 0u) {
		char costBuf[16], totCostHdr[32];
		FormatCostQuarter(teamCostQ, costBuf, sizeof(costBuf));
		snprintf(totCostHdr, sizeof(totCostHdr), "計コスト %s", costBuf);
		DrawLabelBoldFit(ext, &painter, 8, 6, 98, 0xFFFFE57Au, totCostHdr, 294, 57, mALIGN_RIGHT | mALIGN_VCENTER);
	}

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
			BlitUiSprite(ext->canvas, iconImg, 40, y + 2);
		}

		char spBuf[32], itBuf[32], subBuf[64];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), slot->species, spBuf, sizeof(spBuf), "MON");
		const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), slot->effectiveItem, itBuf, sizeof(itBuf), "ITEM");
		const struct PoketopiaSpeciesRank* slotRk = LookupSpeciesRank(store, slot->species);
		DrawLabelBoldFit(ext, &painter, 8, 6, 100, 0xFF242D29u, spName, 76, y + 12, mALIGN_LEFT | mALIGN_VCENTER);
		if (slotRk) {
			DrawRankCostBadge(ext, &painter, 180, y + 4, 46, 15, slotRk, true);
		}
		snprintf(subBuf, sizeof(subBuf), "Lv.%u  %s", (unsigned) slot->level, itName);
		DrawLabel(&painter, 7, slot->overrideItem != 0 ? 0xFF0E746Au : 0xFF607067u, subBuf, 76, y + 26, mALIGN_LEFT | mALIGN_VCENTER);

		if (slot->overrideItem != 0) {
			DrawBox(&painter, 230, y + 10, 34, 17, 0xFF20948Bu, 0xFF126B64u, 1);
			DrawLabel(&painter, 7, 0xFFFFFFFFu, "上書", 247, y + 18, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		if (slot->effectiveItem != 0) {
			struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, slot->effectiveItem);
			if (itemImg) {
				BlitUiSprite(ext->canvas, itemImg, 270, y + 6);
			} else if (holdIcon) {
				BlitUiSprite(ext->canvas, holdIcon, 282, y + 14);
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
					BlitUiSprite(ext->canvas, itemImg, cx + 10, cy + 10);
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
				BlitUiSprite(ext->canvas, iconImg, cx + 15, cy + 3);
			}
			if (cell->heldItem != 0 && holdIcon) {
				BlitUiSprite(ext->canvas, holdIcon, cx + 51, cy + 4);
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
			BlitUiSprite(ext->canvas, frontImg, fx, fy);
		}

		char fSpBuf[32], fItBuf[32], fAbBuf[32], lineBuf[96];
		const char* fSpName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), fMon->species, fSpBuf, sizeof(fSpBuf), "MON");
		const char* fItName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), fMon->item, fItBuf, sizeof(fItBuf), "ITEM");
		const char* fAbName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), fMon->ability, fAbBuf, sizeof(fAbBuf), "AB");

		const struct PoketopiaSpeciesRank* fRk = LookupSpeciesRank(store, fMon->species);
		DrawLabelBoldFit(ext, &painter, 11, 8, 118, 0xFF1A5E4Cu, fSpName, 102, 338, mALIGN_LEFT | mALIGN_VCENTER);
		if (fRk) {
			DrawRankCostBadge(ext, &painter, 224, 330, 82, 17, fRk, true);
		}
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
				BlitUiSprite(ext->canvas, itemImg, 100, 371);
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
		DrawGimmickIconSized(ext, &painter, ext->canvas, 5u, 102, 421, 16);
		DrawLabel(&painter, 8, 0xFF1F6B58u, "テラス", 121, 429, mALIGN_LEFT | mALIGN_VCENTER);
		DrawTypeBadgeWithIcon(ext, &painter, ext->canvas, 162, 420, 76, 18, teraIdx, NULL, 0);

		/* 2x2 Japanese moves grid on right of detail panel (Emerald surfaces + Aseprite icons) */
		for (int m = 0; m < 4; ++m) {
			int col = m % 2;
			int row = m / 2;
			int mx = 314 + col * 194;
			int my = 358 + row * 40;
			char mvBuf[32];
			const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), fMon->moves[m], mvBuf, sizeof(mvBuf), "MOVE");
			DrawMoveCard(ext, &painter, ext->canvas, mx, my, 186, 33, fMon->moves[m], mvName, false, false);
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

/* Forward declarations of shared Stadium drawing helpers defined later in this TU. */
static void DrawCircularTypeIcon(struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg, uint8_t typeId, int x, int y);
static void DrawCategoryIconSprite(struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg, uint8_t category, int x, int y);
static void DrawGimmickIconSprite(struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg, uint8_t gimmick, int x, int y);

/*
 * Draws UTF-8 text in Bold, shrinking from maxPt down to minPt until the pixel
 * advance fits within maxW (guarantees zero clipping on long JP species/items/moves).
 */
static void DrawLabelBoldFit(
	struct GBAPoketopiaExt* ext, struct mPainter* p,
	int maxPt, int minPt, int maxW,
	uint32_t color, const char* text, int x, int y, enum mAlignment align) {
	int pt = maxPt;
	while (pt > minPt && TextWidthPxBold(ext, p, pt, text) > maxW) {
		pt--;
	}
	DrawLabelBold(ext, p, pt, color, text, x, y, align);
}

struct TierBadgePalette {
	uint32_t bg;
	uint32_t fg;
	uint32_t bd;
};

/* WCAG AA / CVD-safe 16-level fine tier palette (F..EX). */
static const struct TierBadgePalette sTierPal[POKE_SPECIES_TIER_COUNT] = {
	{ 0xFF475569u, 0xFFFFFFFFu, 0xFF1E293Bu }, /*  0: F   */
	{ 0xFF5B6B82u, 0xFFFFFFFFu, 0xFF334155u }, /*  1: E-  */
	{ 0xFF4B5A70u, 0xFFFFFFFFu, 0xFF1E293Bu }, /*  2: E+  */
	{ 0xFF0F766Eu, 0xFFFFFFFFu, 0xFF134E4Au }, /*  3: D-  */
	{ 0xFF0D5C56u, 0xFFFFFFFFu, 0xFF063A36u }, /*  4: D+  */
	{ 0xFF2563EBu, 0xFFFFFFFFu, 0xFF1E3A8Au }, /*  5: C-  */
	{ 0xFF1D4ED8u, 0xFFFFFFFFu, 0xFF172554u }, /*  6: C+  */
	{ 0xFF047857u, 0xFFFFFFFFu, 0xFF064E3Bu }, /*  7: B-  */
	{ 0xFF065F46u, 0xFFFFFFFFu, 0xFF022C22u }, /*  8: B+  */
	{ 0xFFB45309u, 0xFFFFFFFFu, 0xFF78350Fu }, /*  9: A-  */
	{ 0xFF92400Eu, 0xFFFFFFFFu, 0xFF451A03u }, /* 10: A+  */
	{ 0xFFC2410Cu, 0xFFFFFFFFu, 0xFF7C2D12u }, /* 11: S-  */
	{ 0xFF9A3412u, 0xFFFFFFFFu, 0xFF431407u }, /* 12: S+  */
	{ 0xFF991B1Bu, 0xFFFEF08Au, 0xFFF6C038u }, /* 13: SS- */
	{ 0xFF7F1D1Du, 0xFFFDE047u, 0xFFFACC15u }, /* 14: SS+ */
	{ 0xFF111827u, 0xFFFACC15u, 0xFFFACC15u }, /* 15: EX  */
};

/*
 * Draws a WCAG AA / CVD-safe species rank badge (and optional quarter-point cost).
 * SS-, SS+, and EX tiers use a thicker gold border when height allows so top tiers
 * stay distinguishable in grayscale as well as full color. Skips silently when rk is NULL.
 */
static void DrawRankCostBadge(
	struct GBAPoketopiaExt* ext, struct mPainter* p,
	int x, int y, int w, int h,
	const struct PoketopiaSpeciesRank* rk, bool showCost) {
	// Skip silently when TSV is missing, species is unknown, or bounds are degenerate.
	if (!ext || !p || !rk || !rk->valid || rk->tier >= POKE_SPECIES_TIER_COUNT || w <= 0 || h <= 0) {
		return;
	}
	const struct TierBadgePalette* pal = &sTierPal[rk->tier];
	int bw = (rk->tier >= 13u && h >= 14) ? 2 : 1;
	int rad = (h >= 14) ? 3 : 2;
	DrawRoundedRectFill(p, x, y, w, h, rad, pal->bg);
	DrawRoundedRectBorder(p, x, y, w, h, rad, pal->bd, bw);

	// Compose explicit tier text (and optional decimal cost) with fit-to-width scaling.
	char label[24];
	const char* tierLbl = sSpeciesTierLabels[rk->tier];
	if (showCost) {
		char costBuf[12];
		FormatCostQuarter(rk->costQuarter, costBuf, sizeof(costBuf));
		snprintf(label, sizeof(label), "%s %s", tierLbl, costBuf);
	} else {
		snprintf(label, sizeof(label), "%s", tierLbl);
	}
	int maxPt = (h < 13) ? 6 : ((h >= 17) ? 8 : 7);
	int maxW = (h < 13) ? (w - 2) : (w - 4 - bw);
	if (maxW < 4) {
		maxW = 4;
	}
	DrawLabelBoldFit(ext, p, maxPt, 5, maxW, pal->fg, label, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws a 9-bucket macro rank filter badge ("F".."EX") using its representative
 * fine-tier palette for Box filter modals.
 */
static void DrawMacroRankBadge(
	struct GBAPoketopiaExt* ext, struct mPainter* p,
	int x, int y, int w, int h, uint8_t macroIdx) {
	if (!ext || !p || macroIdx >= POKE_SPECIES_MACRO_TIER_COUNT || w <= 0 || h <= 0) {
		return;
	}
	uint8_t fineIdx = sSpeciesMacroToFineTier[macroIdx];
	const struct TierBadgePalette* pal = &sTierPal[fineIdx];
	int bw = (macroIdx >= 7u && h >= 14) ? 2 : 1;
	int rad = (h >= 14) ? 3 : 2;
	DrawRoundedRectFill(p, x, y, w, h, rad, pal->bg);
	DrawRoundedRectBorder(p, x, y, w, h, rad, pal->bd, bw);
	int maxPt = (h < 13) ? 6 : ((h >= 17) ? 8 : 7);
	int maxW = (h < 13) ? (w - 2) : (w - 4 - bw);
	if (maxW < 4) {
		maxW = 4;
	}
	DrawLabelBoldFit(ext, p, maxPt, 5, maxW, pal->fg,
		sSpeciesMacroTierLabels[macroIdx], x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws compact, high-contrast, CVD-safe mode indicator pills ("BAL", "BONUS",
 * and/or "PAS") for CustomBalance_GetActiveModeMask() without overlapping
 * neighbor header elements. Draws nothing when no visible mask group is active
 * so vanilla visuals remain completely unchanged.
 *
 * Params:
 *   ext             - Extension context holding Bold/Regular FreeType fonts.
 *   p               - Initialized mPainter targeting the active 720x480 frame.
 *   balanceModeMask - Bitmask of POKE_BALANCE_MASK_* bits from the ROM packet.
 *   x               - Left edge when rightAlign is false, or right edge when true.
 *   y               - Top pixel coordinate of the pill row.
 *   h               - Pill height in pixels (recommended 14..22).
 *   maxW            - Maximum horizontal pixel budget available for the pills.
 *   rightAlign      - When true, lays out "[BAL] [BONUS] [PAS]" flush right against x.
 *   alpha           - Opacity multiplier in [0.0f, 1.0f] (1.0f for modal UI).
 * Returns:
 *   Total horizontal pixel width consumed (including inter-pill gaps), or 0 if
 *   no pill was drawn due to inactive mask, invalid args, or insufficient maxW.
 * Preconditions:
 *   ext != NULL and p != NULL when drawing is expected.
 * Postconditions:
 *   All drawn pixels remain strictly inside [x, x + maxW] (left-aligned) or
 *   [x - maxW, x] (right-aligned) and [y, y + h].
 */
static int DrawBalanceModePills(
	struct GBAPoketopiaExt* ext, struct mPainter* p,
	uint8_t balanceModeMask, int x, int y, int h, int maxW,
	bool rightAlign, float alpha) {
	bool showBal = ((balanceModeMask & POKE_BALANCE_MASK_BALANCE_ALL) != 0u);
	bool showBonus = ((balanceModeMask & POKE_BALANCE_MASK_BONUS_MOVES) != 0u);
	bool showPas = ((balanceModeMask & POKE_BALANCE_MASK_PASSIVE) != 0u);
	// Leave vanilla headers untouched when no visible balance mode is active.
	if (!ext || !p || (!showBal && !showBonus && !showPas) || h <= 0 || maxW <= 0 || alpha <= 0.0f) {
		return 0;
	}

	int pt = 6;
	int gap = (h >= 16) ? 3 : 2;
	int balW = showBal ? (TextWidthPxBold(ext, p, pt, "BAL") + 10) : 0;
	int bonusW = showBonus ? (TextWidthPxBold(ext, p, pt, "BONUS") + 10) : 0;
	int pasW = showPas ? (TextWidthPxBold(ext, p, pt, "PAS") + 10) : 0;
	if (showBal && balW < 26) {
		balW = 26;
	}
	if (showBonus && bonusW < 38) {
		bonusW = 38;
	}
	if (showPas && pasW < 26) {
		pasW = 26;
	}

	// Step down to 5pt with 2px inter-pill gap so all 3 pills fit within 80px headers.
	int pillCount = (showBal ? 1 : 0) + (showBonus ? 1 : 0) + (showPas ? 1 : 0);
	int totalW = balW + bonusW + pasW + ((pillCount > 1) ? ((pillCount - 1) * gap) : 0);
	if (totalW > maxW) {
		pt = 5;
		gap = 2;
		balW = showBal ? (TextWidthPxBold(ext, p, pt, "BAL") + 6) : 0;
		bonusW = showBonus ? (TextWidthPxBold(ext, p, pt, "BONUS") + 6) : 0;
		pasW = showPas ? (TextWidthPxBold(ext, p, pt, "PAS") + 6) : 0;
		if (showBal && balW < 22) {
			balW = 22;
		}
		if (showBonus && bonusW < 32) {
			bonusW = 32;
		}
		if (showPas && pasW < 22) {
			pasW = 22;
		}
		totalW = balW + bonusW + pasW + ((pillCount > 1) ? ((pillCount - 1) * gap) : 0);
		// Tighten horizontal padding by 2px if fonts slightly exceed the exact 80px 3-pill budget.
		if (totalW > maxW && pillCount == 3 && maxW >= 80) {
			balW = 22;
			bonusW = 32;
			pasW = 22;
			totalW = balW + bonusW + pasW + 2 * gap;
		}
	}

	// Drop lowest-priority pills gracefully if maxW is too tight even at 5pt.
	if (totalW > maxW) {
		if (showBal && showPas && (balW + pasW + gap <= maxW)) {
			showBonus = false;
			bonusW = 0;
			totalW = balW + pasW + gap;
		} else if (showBal && showBonus && (balW + bonusW + gap <= maxW)) {
			showPas = false;
			pasW = 0;
			totalW = balW + bonusW + gap;
		} else if (showBonus && showPas && (bonusW + pasW + gap <= maxW)) {
			showBal = false;
			balW = 0;
			totalW = bonusW + pasW + gap;
		} else if (showBal && balW <= maxW) {
			showBonus = false;
			showPas = false;
			bonusW = 0;
			pasW = 0;
			totalW = balW;
		} else if (showPas && pasW <= maxW) {
			showBal = false;
			showBonus = false;
			balW = 0;
			bonusW = 0;
			totalW = pasW;
		} else if (showBonus && bonusW <= maxW) {
			showBal = false;
			showPas = false;
			balW = 0;
			pasW = 0;
			totalW = bonusW;
		} else {
			return 0;
		}
	}

	// Lay out left-to-right order [BAL] [BONUS] [PAS] regardless of alignment edge.
	int curX = rightAlign ? (x - totalW) : x;
	int rad = (h >= 16) ? 4 : 3;
	if (showBal) {
		DrawRoundedRectFill(p, curX, y, balW, h, rad, ScaleColorAlpha(0xFF0F766Eu, alpha));
		DrawRoundedRectBorder(p, curX, y, balW, h, rad, ScaleColorAlpha(0xFFF6C038u, alpha), 1);
		DrawLabelBoldFit(ext, p, pt, 5, (balW > 4) ? (balW - 4) : 4,
			ScaleColorAlpha(0xFFFFFFFFu, alpha), "BAL",
			curX + balW / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		curX += balW + gap;
	}
	if (showBonus) {
		DrawRoundedRectFill(p, curX, y, bonusW, h, rad, ScaleColorAlpha(0xFF5B21B6u, alpha));
		DrawRoundedRectBorder(p, curX, y, bonusW, h, rad, ScaleColorAlpha(0xFFFBBF24u, alpha), 1);
		DrawLabelBoldFit(ext, p, pt, 5, (bonusW > 4) ? (bonusW - 4) : 4,
			ScaleColorAlpha(0xFFFFFFFFu, alpha), "BONUS",
			curX + bonusW / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		curX += bonusW + gap;
	}
	if (showPas) {
		// Cobalt palette (>7:1 WCAG AAA white text, CVD-distinct from emerald BAL and purple BONUS).
		DrawRoundedRectFill(p, curX, y, pasW, h, rad, ScaleColorAlpha(0xFF1D4ED8u, alpha));
		DrawRoundedRectBorder(p, curX, y, pasW, h, rad, ScaleColorAlpha(0xFF93C5FDu, alpha), 1);
		DrawLabelBoldFit(ext, p, pt, 5, (pasW > 4) ? (pasW - 4) : 4,
			ScaleColorAlpha(0xFFFFFFFFu, alpha), "PAS",
			curX + pasW / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	}
	// Exact horizontal span occupied by the rendered pill(s) and internal gaps.
	return totalW;
}

/*
 * Draws UTF-8 text in Regular, shrinking from maxPt down to minPt until it fits maxW.
 */
static void DrawLabelFit(
	struct mPainter* p,
	int maxPt, int minPt, int maxW,
	uint32_t color, const char* text, int x, int y, enum mAlignment align) {
	int pt = maxPt;
	while (pt > minPt && TextWidthPx(p, pt, text) > maxW) {
		pt--;
	}
	DrawLabel(p, pt, color, text, x, y, align);
}

/*
 * Draws a compact 18x18 circular type badge from Aseprite PNG sprites, falling
 * back cleanly to a code-drawn disc when UI PNGs are unavailable.
 */
static void DrawEditorSmallTypeIcon(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	uint8_t typeId, int x, int y) {
	uint8_t idx = (typeId >= 1u && typeId <= 20u) ? typeId : 10u;
	struct mImage* img = LoadUiSprite(ext, (enum PoketopiaUiAssetId) (POKE_UI_TYPE_SM_BASE + (idx - 1u)));
	if (img) {
		BlitUiSprite(frameImg, img, x, y);
		return;
	}
	DrawRoundedRectFill(p, x, y, 18, 18, 6, 0xFF161A22u);
	DrawRoundedRectFill(p, x + 1, y + 1, 16, 16, 6, 0xFFFFFFFFu);
	DrawRoundedRectFill(p, x + 2, y + 2, 14, 14, 5, sTypes[idx].bg);
}

/*
 * Draws a Stadium rounded type capsule (height 20px) embedding the 18x18
 * circular type icon on the left and auto-fitted Bold Japanese type text.
 */
static void DrawEditorTypeCapsule(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int x, int y, int w, uint8_t typeId) {
	uint8_t idx = (typeId >= 1u && typeId <= 20u) ? typeId : 10u;
	DrawRoundedRectFill(p, x, y, w, 20, 8, sTypes[idx].bg);
	DrawRoundedRectBorder(p, x, y, w, 20, 8, 0xFF161A22u, 1);
	DrawEditorSmallTypeIcon(ext, p, frameImg, idx, x + 1, y + 1);
	DrawLabelBoldFit(ext, p, 7, 5, w - 24, 0xFFFFFFFFu, sTypes[idx].name, x + 20 + (w - 22) / 2, y + 10, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws an authored 14x14 Stadium micro-icon (lock, shiny, heart, gender) with
 * a minimal code-drawn fallback when PNG assets are absent.
 */
static void DrawEditorMicroIcon(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	enum PoketopiaUiAssetId aid, int x, int y, uint32_t fallbackBg, const char* fallbackText) {
	struct mImage* img = LoadUiSprite(ext, aid);
	if (img) {
		BlitUiSprite(frameImg, img, x, y);
		return;
	}
	DrawRoundedRectFill(p, x, y, 14, 14, 4, fallbackBg);
	DrawRoundedRectBorder(p, x, y, 14, 14, 4, 0xFF161A22u, 1);
	if (fallbackText && fallbackText[0]) {
		DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, fallbackText, x + 7, y + 7, mALIGN_HCENTER | mALIGN_VCENTER);
	}
}

/*
 * Draws the dark obsidian Stadium lock badge ("固定中") with golden padlock icon.
 */
static void DrawEditorLockedPill(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int x, int y, int w, int h) {
	DrawRoundedRectFill(p, x, y, w, h, 4, 0xFF1B2230u);
	DrawRoundedRectBorder(p, x, y, w, h, 4, 0xFF64748Bu, 1);
	DrawEditorMicroIcon(ext, p, frameImg, POKE_UI_ICON_LOCK, x + 4, y + (h - 14) / 2, 0xFFC57B00u, "L");
	DrawLabelBold(ext, p, 7, 0xFFF6C038u, "固定中", x + 20 + (w - 22) / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws a Stadium Data Lab beveled meter track (stat_bar_frame or total_bar_frame)
 * and its glossy inner fill bar. Falls back cleanly to code-drawn bevels if PNGs
 * are missing.
 */
static void DrawEditorMeterBar(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	enum PoketopiaUiAssetId trackAsset, int x, int y, int w, int h,
	uint32_t value, uint32_t maxValue, uint32_t fillCol) {
	struct mImage* track = LoadUiSprite(ext, trackAsset);
	if (track && (int) track->width == w && (int) track->height == h) {
		BlitUiSprite(frameImg, track, x, y);
	} else {
		DrawRoundedRectFill(p, x, y, w, h, 3, 0xFF1E2635u);
		DrawRoundedRectBorder(p, x, y, w, h, 3, 0xFF161A22u, 1);
		for (int q = 1; q <= 3; ++q) {
			int tx = x + 2 + ((w - 4) * q) / 4;
			DrawBox(p, tx, y + 2, 1, h - 4, 0xFF47566Eu, 0, 0);
		}
	}
	int innerW = w - 4;
	int innerH = h - 4;
	if (maxValue == 0u || innerW <= 0 || innerH <= 0) {
		return;
	}
	int bw = (int) (((uint64_t) value * (uint64_t) innerW) / maxValue);
	if (bw > innerW) {
		bw = innerW;
	}
	if (bw > 0) {
		DrawBox(p, x + 2, y + 2, bw, innerH, fillCol, 0, 0);
		/* 1px top specular highlight along active bar */
		DrawBox(p, x + 2, y + 2, bw, 1, TintColorTowardWhite(fillCol, 45u), 0, 0);
	}
}

/*
 * Computes the +10% nature-boosted real stat for a given EV/ability-point value
 * using the exact integer formula in emerald-poketopia's CustomStateEditor_CalcStat
 * + ModifyStatByNature so 11n (+2 jump) breakpoints match ROM stats 1:1.
 */
static uint32_t CalcEditorNatureBoostedStat(
	uint8_t baseStat, uint8_t iv, uint32_t ev, uint8_t level, bool isChampions) {
	uint32_t raw;
	if (isChampions) {
		uint32_t pts = (ev > 32u) ? 32u : ev;
		raw = (((2u * (uint32_t) baseStat + (uint32_t) iv) * (uint32_t) level) / 100u) + 5u + pts;
	} else {
		raw = (((2u * (uint32_t) baseStat + (uint32_t) iv + (ev / 4u)) * (uint32_t) level) / 100u) + 5u;
	}
	return (raw * 110u) / 100u;
}

/*
 * Returns true when investing ability point / EV step `ev` into a +10% nature-
 * boosted stat yields a +2 real-stat jump (an exact 11n efficiency breakpoint).
 */
static bool IsEditor11nJumpPoint(
	uint8_t baseStat, uint8_t iv, uint32_t ev, uint8_t level, bool isChampions) {
	if (ev == 0u || baseStat == 0u || level == 0u) {
		return false;
	}
	uint32_t step = isChampions ? 1u : 4u;
	if (!isChampions && (ev % 4u) != 0u) {
		return false;
	}
	if (ev < step) {
		return false;
	}
	uint32_t cur = CalcEditorNatureBoostedStat(baseStat, iv, ev, level, isChampions);
	uint32_t prev = CalcEditorNatureBoostedStat(baseStat, iv, ev - step, level, isChampions);
	return (cur >= prev + 2u);
}

/*
 * Draws an HPT3 ability-point / EV gauge with Pokemon Champions-style 11n (+2)
 * nature breakpoint cells, top chevron markers, and exact point numbers on
 * +10% boosted stats. In Champions 0..32 mode every point aligns pixel-exact to
 * a 4px grid (32 * 4 = 128px inside the 136px frame). Sets *outAt11n when the
 * current value lands directly on an 11n (+2) breakpoint.
 */
static void DrawEditorAbilityMeterBar(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int x, int y, int w, int h,
	uint32_t value, uint32_t maxValue, uint32_t fillCol,
	bool isNatureUp, bool isChampions, uint8_t baseStat, uint8_t iv, uint8_t level,
	bool* outAt11n) {
	if (outAt11n) {
		*outAt11n = false;
	}

	if (isChampions && maxValue == 32u && w == 136) {
		/* Draw empty track frame first, then fill on an exact 4px-per-point grid. */
		DrawEditorMeterBar(ext, p, frameImg, POKE_UI_STAT_BAR_FRAME, x, y, w, h, 0u, maxValue, fillCol);
		int gridX = x + 4;
		int innerH = h - 4;
		uint32_t clamped = (value > 32u) ? 32u : value;
		if (clamped > 0u) {
			int bw = (int) (clamped * 4u);
			DrawBox(p, gridX, y + 2, bw, innerH, fillCol, 0, 0);
			DrawBox(p, gridX, y + 2, bw, 1, TintColorTowardWhite(fillCol, 45u), 0, 0);
		}
		/* Subtle quarter ticks at 8 / 16 / 24 pts aligned to the exact 4px grid. */
		for (int q = 1; q <= 3; ++q) {
			int qx = gridX + q * 32;
			DrawBox(p, qx, y + 2, 1, innerH, 0xFF161A22u, 0, 0);
		}
		if (!isNatureUp || baseStat == 0u || level == 0u) {
			return;
		}
		for (uint32_t pt = 1u; pt <= 32u; ++pt) {
			if (!IsEditor11nJumpPoint(baseStat, iv, pt, level, true)) {
				continue;
			}
			int cellX = gridX + (int) (pt - 1u) * 4;
			int cx = cellX + 2;
			bool reached = (clamped >= pt);
			bool exact = (clamped == pt);

			if (exact && outAt11n) {
				*outAt11n = true;
			}

			/* Highlighted 11n (+2) bonus cell inside the bar (Champions-style). */
			uint32_t cellCol = exact ? 0xFFFF3358u : (reached ? 0xFFE62845u : 0xFF6B2336u);
			uint32_t hiCol = exact ? 0xFFFFD6DFu : (reached ? 0xFFFF9BB0u : 0xFFFF6B86u);
			DrawBox(p, cellX, y + 2, 4, innerH, cellCol, 0, 0);
			DrawBox(p, cellX, y + 2, 4, 2, hiCol, 0, 0);
			DrawBox(p, cellX, y + 1, 1, h - 2, exact ? 0xFFFFFFFFu : 0xFFFFB4C2u, 0, 0);
			DrawBox(p, cellX + 3, y + 1, 1, h - 2, exact ? 0xFFFFFFFFu : 0xFFFFB4C2u, 0, 0);

			/* Downward pointer chevron directly above the 11n breakpoint. */
			uint32_t mkCol = exact ? 0xFFF06824u : (reached ? 0xFFE62845u : 0xFFBE184Bu);
			DrawBox(p, cx - 3, y - 5, 6, 1, mkCol, 0, 0);
			DrawBox(p, cx - 2, y - 4, 4, 1, mkCol, 0, 0);
			DrawBox(p, cx - 1, y - 3, 2, 1, mkCol, 0, 0);
			DrawBox(p, cx,     y - 2, 1, 1, mkCol, 0, 0);

			/* Exact ability-point label underneath (40px apart -> zero collision). */
			char ptBuf[8];
			snprintf(ptBuf, sizeof(ptBuf), "%u", (unsigned) pt);
			DrawLabelBold(ext, p, 6,
				exact ? 0xFFF06824u : (reached ? 0xFFD92344u : 0xFF9F1239u),
				ptBuf, cx, y + h + 6, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		return;
	}

	DrawEditorMeterBar(ext, p, frameImg, POKE_UI_STAT_BAR_FRAME, x, y, w, h, value, maxValue, fillCol);
	if (!isNatureUp || maxValue == 0u || baseStat == 0u || level == 0u) {
		return;
	}

	/* Vanilla 0..252 EV mode: mark every +2 jump tick (step 4). */
	int innerW = w - 4;
	uint32_t alignedVal = (value / 4u) * 4u;
	if (alignedVal > 0u && IsEditor11nJumpPoint(baseStat, iv, alignedVal, level, false) && outAt11n) {
		*outAt11n = true;
	}
	for (uint32_t ev = 4u; ev <= maxValue; ev += 4u) {
		if (!IsEditor11nJumpPoint(baseStat, iv, ev, level, false)) {
			continue;
		}
		int tx = x + 2 + (int) ((ev * (uint32_t) innerW) / maxValue);
		if (tx >= x + w - 2) {
			tx = x + w - 3;
		}
		bool reached = (value >= ev);
		uint32_t mkCol = reached ? 0xFFE62845u : 0xFFFF6B86u;
		DrawBox(p, tx - 1, y + 2, 2, h - 4, mkCol, 0, 0);
		DrawBox(p, tx - 1, y - 3, 3, 2, mkCol, 0, 0);
	}
}

/*
 * Renders the shared Stadium Data Lab background, header bar, footer bar,
 * chamfered left/right chassis cards, and subtle Pokeball watermark for HPT3/HPT4.
 */
static void DrawEditorStadiumFrame(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	enum PoketopiaUiAssetId emblemId, const char* title) {
	struct mImage* bgImg = LoadUiSprite(ext, POKE_UI_EDITOR_BG);
	if (bgImg) {
		BlitUiSprite(frameImg, bgImg, 0, 0);
	} else {
		DrawBox(p, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF151B25u, 0, 0);
		for (int sy = 42; sy < 454; sy += 16) {
			DrawBox(p, 0, sy, POKE_EXT_WIDTH, 8, 0xFF19212Eu, 0, 0);
		}
	}

	/* Top Stadium Header (720x42) */
	struct mImage* hdrImg = LoadUiSprite(ext, POKE_UI_EDITOR_HEADER_BG);
	if (hdrImg) {
		BlitUiSprite(frameImg, hdrImg, 0, 0);
	} else {
		DrawBox(p, 0, 0, POKE_EXT_WIDTH, 42, 0xFF161C27u, 0, 0);
		DrawBox(p, 0, 0, 6, 39, 0xFF1E9E76u, 0, 0);
		DrawBox(p, 0, 39, 480, 2, 0xFF1E9E76u, 0, 0);
		DrawBox(p, 480, 39, 14, 2, 0xFFF6C038u, 0, 0);
		DrawBox(p, 494, 39, 226, 2, 0xFF2E8A70u, 0, 0);
		DrawBox(p, 0, 41, POKE_EXT_WIDTH, 1, 0xFF0B0E14u, 0, 0);
	}

	struct mImage* emb = LoadUiSprite(ext, emblemId);
	if (emb) {
		BlitUiSprite(frameImg, emb, 12, 7);
	} else {
		DrawRoundedRectFill(p, 14, 9, 24, 24, 5, (emblemId == POKE_UI_EMBLEM_MOVES) ? 0xFFE62845u : 0xFF1E9E76u);
		DrawRoundedRectBorder(p, 14, 9, 24, 24, 5, 0xFFF6C038u, 2);
	}
	DrawLabelBold(ext, p, 11, 0xFFFFFFFFu, title, 46, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* Left Summary Card Chassis (296x398 at x=10, y=48) */
	struct mImage* leftCard = LoadUiSprite(ext, POKE_UI_EDITOR_LEFT_CARD);
	if (leftCard) {
		BlitUiSprite(frameImg, leftCard, 10, 48);
	} else {
		DrawRoundedRectFill(p, 10, 48, 294, 396, 6, 0xFFF7FAFCu);
		DrawRoundedRectBorder(p, 10, 48, 294, 396, 6, 0xFF161A22u, 2);
		DrawBox(p, 12, 50, 290, 3, 0xFF1E9E76u, 0, 0);
	}

	/* Right Editor Panel Chassis (402x366 at x=310, y=80) */
	struct mImage* rightCard = LoadUiSprite(ext, POKE_UI_EDITOR_RIGHT_PANEL);
	if (rightCard) {
		BlitUiSprite(frameImg, rightCard, 310, 80);
	} else {
		DrawRoundedRectFill(p, 310, 80, 400, 364, 6, 0xFFF7FAFCu);
		DrawRoundedRectBorder(p, 310, 80, 400, 364, 6, 0xFF161A22u, 2);
		DrawBox(p, 312, 82, 396, 3, 0xFF1E9E76u, 0, 0);
	}

	/* Subtle corner Pokeball watermark clipped strictly inside Right Panel */
	struct mImage* wm = LoadUiSprite(ext, POKE_UI_WATERMARK_BALL);
	if (wm) {
		CompositeImageAlphaClipped(frameImg, wm, 588, 316, 313, 85, 394, 356, 0.055f);
	}

	/* Bottom Stadium Footer Strip (720x26 at y=454) */
	struct mImage* ftrImg = LoadUiSprite(ext, POKE_UI_EDITOR_FOOTER_BG);
	if (ftrImg) {
		BlitUiSprite(frameImg, ftrImg, 0, 454);
	} else {
		DrawBox(p, 0, 454, POKE_EXT_WIDTH, 26, 0xFF151B25u, 0, 0);
		DrawBox(p, 0, 454, POKE_EXT_WIDTH, 1, 0xFF0B0E14u, 0, 0);
		DrawBox(p, 0, 455, 520, 1, 0xFF1E9E76u, 0, 0);
		DrawBox(p, 520, 455, 16, 1, 0xFFF6C038u, 0, 0);
	}
}

/*
 * Alpha-blends a single ARGB8 pixel onto dst safely inside canvas bounds.
 */
static void BlendImagePixelArgb(struct mImage* dst, int x, int y, uint32_t argb) {
	if (!dst || !dst->data || x < 0 || y < 0 || x >= (int) dst->width || y >= (int) dst->height) {
		return;
	}
	uint32_t alpha = (argb >> 24) & 0xFFu;
	if (alpha == 0u) {
		return;
	}
	if (alpha == 255u) {
		mImageSetPixel(dst, (unsigned) x, (unsigned) y, argb);
		return;
	}
	uint32_t dp = mImageGetPixel(dst, (unsigned) x, (unsigned) y);
	mImageSetPixel(dst, (unsigned) x, (unsigned) y, mColorMixARGB8(argb, dp));
}

/*
 * Scanline even-odd alpha fill for an arbitrary 6-vertex polygon (handles both
 * convex stat profiles and concave 2-stat EV spikes cleanly without artifacts).
 */
static void FillPolygon6Alpha(
	struct mImage* dst, const float xs[6], const float ys[6], uint32_t fillArgb) {
	if (!dst || !dst->data) {
		return;
	}
	const float S = (float) POKE_EXT_UI_SCALE;
	float sxs[6], sys[6];
	for (int i = 0; i < 6; ++i) {
		sxs[i] = xs[i] * S;
		sys[i] = ys[i] * S;
	}
	float minYf = sys[0];
	float maxYf = sys[0];
	for (int i = 1; i < 6; ++i) {
		if (sys[i] < minYf) minYf = sys[i];
		if (sys[i] > maxYf) maxYf = sys[i];
	}
	int y0 = (int) minYf;
	int y1 = (int) (maxYf + 1.0f);
	if (y0 < 0) y0 = 0;
	if (y1 >= (int) dst->height) y1 = (int) dst->height - 1;

	for (int py = y0; py <= y1; ++py) {
		float sy = (float) py + 0.5f;
		float nodes[6];
		int n = 0;
		for (int i = 0; i < 6; ++i) {
			int j = (i + 1) % 6;
			float yi = sys[i];
			float yj = sys[j];
			if ((yi <= sy && yj > sy) || (yj <= sy && yi > sy)) {
				float t = (sy - yi) / (yj - yi);
				nodes[n++] = sxs[i] + t * (sxs[j] - sxs[i]);
			}
		}
		/* Insertion sort <= 6 intersections ascending. */
		for (int i = 1; i < n; ++i) {
			float key = nodes[i];
			int k = i - 1;
			while (k >= 0 && nodes[k] > key) {
				nodes[k + 1] = nodes[k];
				k--;
			}
			nodes[k + 1] = key;
		}
		for (int i = 0; i + 1 < n; i += 2) {
			int xStart = (int) (nodes[i] + 0.5f);
			int xEnd = (int) (nodes[i + 1] - 0.5f);
			if (xStart < 0) xStart = 0;
			if (xEnd >= (int) dst->width) xEnd = (int) dst->width - 1;
			for (int px = xStart; px <= xEnd; ++px) {
				BlendImagePixelArgb(dst, px, py, fillArgb);
			}
		}
	}
}

/*
 * Draws a crisp thick line segment directly on dst (scaled to 1440x960 physical space).
 */
static void DrawThickSegmentArgb(
	struct mImage* dst, float x0, float y0, float x1, float y1, uint32_t argb, bool thick) {
	const float S = (float) POKE_EXT_UI_SCALE;
	float sx0 = x0 * S, sy0 = y0 * S, sx1 = x1 * S, sy1 = y1 * S;
	float dx = sx1 - sx0;
	float dy = sy1 - sy0;
	float adx = (dx < 0.0f) ? -dx : dx;
	float ady = (dy < 0.0f) ? -dy : dy;
	int steps = (int) ((adx > ady ? adx : ady) + 1.0f);
	if (steps < 1) {
		steps = 1;
	}
	int rad = thick ? (int) POKE_EXT_UI_SCALE : ((int) POKE_EXT_UI_SCALE - 1);
	for (int s = 0; s <= steps; ++s) {
		float t = (float) s / (float) steps;
		int px = (int) (sx0 + dx * t + 0.5f);
		int py = (int) (sy0 + dy * t + 0.5f);
		for (int oy = 0; oy <= rad; ++oy) {
			for (int ox = 0; ox <= rad; ++ox) {
				BlendImagePixelArgb(dst, px + ox, py + oy, argb);
			}
		}
	}
}

/*
 * Draws a filled disc with optional outer ring onto dst for radar vertex nodes.
 */
static void DrawRadarVertexDot(
	struct mImage* dst, int cx, int cy, int r, uint32_t fillArgb, uint32_t rimArgb) {
	const int S = (int) POKE_EXT_UI_SCALE;
	int pcx = cx * S, pcy = cy * S, pr = r * S;
	int rOut2 = (pr + S) * (pr + S);
	int rIn2 = pr * pr;
	for (int dy = -pr - S; dy <= pr + S; ++dy) {
		for (int dx = -pr - S; dx <= pr + S; ++dx) {
			int d2 = dx * dx + dy * dy;
			if (d2 <= rIn2) {
				BlendImagePixelArgb(dst, pcx + dx, pcy + dy, fillArgb);
			} else if (rimArgb != 0u && d2 <= rOut2) {
				BlendImagePixelArgb(dst, pcx + dx, pcy + dy, rimArgb);
			}
		}
	}
}

/*
 * Draws the HPT3 Hexagonal 6-Stat Radar Chart centered at (cx, cy) over the
 * Aseprite dark-glass radar_hex_bg sprite (with full geometric fallback),
 * overlaying the Emerald real-stat polygon, Gold ability-point/EV polygon,
 * focused-row glowing node, and all 6 labeled stat readouts.
 *
 * Preconditions:
 *   pkt != NULL, natVis != NULL, ext->canvas valid (720x480).
 * Vertex clockwise order matches standard Pokemon summary screens:
 *   Top = HP(0), TR = Atk(1), BR = Def(2), Bot = Spe(5), BL = SpD(4), TL = SpA(3).
 */
/*
 * Draws the HPT3 hexagonal 6-stat radar stage (real stats + EV/ability points).
 *
 * Params:
 *   ext             - Extension context for fonts and UI sprites.
 *   p               - Active painter on frameImg.
 *   frameImg        - Target 720x480 canvas image.
 *   pkt             - HPT3 packet carrying stats, baseStats, evs, level, evMode.
 *   natVis          - Effective nature visual metadata for up/down coloring.
 *   evMaxPerStat    - Per-stat cap (32 Champions or 252 Vanilla).
 *   focusStat       - Highlighted stat index [0..5], or -1 when unfocused.
 *   cx, cy          - Hexagon center pixel coordinates.
 *   compactVertical - When true (passive strip active), tightens top HP and bottom
 *                     Speed label offsets by 4px to preserve 4px clearances above
 *                     and below the visible hexagon (bbox cy-70..cy+70).
 * Preconditions:
 *   ext != NULL, p != NULL, frameImg != NULL, pkt != NULL, natVis != NULL.
 * Postconditions:
 *   Renders hexagon backdrop, polygons, dots, 6 labeled readouts, and legend.
 */
static void DrawEditorHexStatRadar(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaStatusEditorPacket* pkt,
	const struct NatureVisual* natVis,
	uint16_t evMaxPerStat, int focusStat, int cx, int cy, bool compactVertical) {
	/* Unit vectors for a vertex-up regular hexagon (exact constants, zero libm). */
	static const float sHexUx[6] = {  0.0000000f,  0.8660254f,  0.8660254f,  0.0000000f, -0.8660254f, -0.8660254f };
	static const float sHexUy[6] = { -1.0000000f, -0.5000000f,  0.5000000f,  1.0000000f,  0.5000000f, -0.5000000f };
	static const uint8_t sHexStatIdx[6] = { 0u, 1u, 2u, 5u, 4u, 3u };
	static const char* const sShortName[6] = { "HP", "攻撃", "防御", "特攻", "特防", "素早" };

	const float R = 64.0f;
	struct mImage* hexBg = LoadUiSprite(ext, POKE_UI_RADAR_HEX_BG);
	if (hexBg) {
		BlitUiSprite(frameImg, hexBg, cx - (int) hexBg->width / 2, cy - (int) hexBg->height / 2);
	} else {
		/* Safe code-drawn dark-glass hexagon fallback when radar_hex_bg.png is missing. */
		float bgX[6], bgY[6], midX[6], midY[6];
		for (int k = 0; k < 6; ++k) {
			bgX[k] = (float) cx + (R + 3.0f) * sHexUx[k];
			bgY[k] = (float) cy + (R + 3.0f) * sHexUy[k];
			midX[k] = (float) cx + (R * 0.5f) * sHexUx[k];
			midY[k] = (float) cy + (R * 0.5f) * sHexUy[k];
		}
		FillPolygon6Alpha(frameImg, bgX, bgY, 0xF4161D29u);
		for (int k = 0; k < 6; ++k) {
			int n = (k + 1) % 6;
			DrawThickSegmentArgb(frameImg, bgX[k], bgY[k], bgX[n], bgY[n], 0xFF1E9E76u, true);
			DrawThickSegmentArgb(frameImg, midX[k], midY[k], midX[n], midY[n], 0xCC2B7A63u, false);
			DrawThickSegmentArgb(frameImg, (float) cx, (float) cy, bgX[k], bgY[k], 0xAA2D3B50u, false);
		}
	}

	float maxScale = (pkt->level > 60u) ? 450.0f : 250.0f;
	float statX[6], statY[6], evX[6], evY[6];
	bool anyEv = false;
	for (int k = 0; k < 6; ++k) {
		uint8_t s = sHexStatIdx[k];
		float frac = (float) pkt->stats[s] / maxScale;
		if (frac < 0.16f) frac = 0.16f;
		if (frac > 1.00f) frac = 1.00f;
		statX[k] = (float) cx + R * frac * sHexUx[k];
		statY[k] = (float) cy + R * frac * sHexUy[k];

		float evFrac = 0.06f; /* Keep thin 2-stat spreads visible as crisp golden wedges. */
		if (pkt->evs[s] > 0u && evMaxPerStat > 0u) {
			anyEv = true;
			evFrac = (float) pkt->evs[s] / (float) evMaxPerStat;
			if (evFrac < 0.15f) evFrac = 0.15f;
			if (evFrac > 1.00f) evFrac = 1.00f;
		}
		evX[k] = (float) cx + R * evFrac * sHexUx[k];
		evY[k] = (float) cy + R * evFrac * sHexUy[k];
	}

	/* 1. Emerald Real-Stat Polygon */
	FillPolygon6Alpha(frameImg, statX, statY, 0x741E9E76u);
	for (int k = 0; k < 6; ++k) {
		int n = (k + 1) % 6;
		DrawThickSegmentArgb(frameImg, statX[k], statY[k], statX[n], statY[n], 0xFF4AD4A6u, true);
	}

	/* 2. Gold Ability-Point / EV Spread Polygon */
	if (anyEv) {
		FillPolygon6Alpha(frameImg, evX, evY, 0x7CF6C038u);
		for (int k = 0; k < 6; ++k) {
			int n = (k + 1) % 6;
			DrawThickSegmentArgb(frameImg, evX[k], evY[k], evX[n], evY[n], 0xFFF6C038u, true);
		}
	}

	/* 3. Vertex Dots & Glowing Focused Stat Marker */
	for (int k = 0; k < 6; ++k) {
		uint8_t s = sHexStatIdx[k];
		int vx = (int) (statX[k] + 0.5f);
		int vy = (int) (statY[k] + 0.5f);
		if ((int) s == focusStat) {
			DrawRadarVertexDot(frameImg, vx, vy, 4, 0xFFF06824u, 0xFFFFFFFFu);
		} else if (pkt->evs[s] > 0u) {
			DrawRadarVertexDot(frameImg, vx, vy, 3, 0xFFF6C038u, 0xFF161A22u);
		} else {
			DrawRadarVertexDot(frameImg, vx, vy, 2, 0xFF4AD4A6u, 0xFF161A22u);
		}
	}

	/* 4. Six Labeled Stat Readouts (Top=HP, Bot=Spe, Left=SpA/SpD, Right=Atk/Def) */
	char topLine[32], subLine[32], valLine[16];
	for (int s = 0; s < 6; ++s) {
		bool isUp = (s > 0 && natVis->upStat == (uint8_t) s);
		bool isDown = (s > 0 && natVis->downStat == (uint8_t) s);
		bool focused = (s == focusStat);
		uint32_t nameCol = isUp ? 0xFF991B1Bu : (isDown ? 0xFF1D4ED8u : 0xFF161A22u);
		uint32_t subCol = (pkt->evs[s] > 0u) ? 0xFF157A5Au : 0xFF64748Bu;
		const char* arr = isUp ? "▲" : (isDown ? "▼" : "");

		if (s == 0 || s == 5) {
			// Tighten top/bottom label offsets in compact mode so passive strip and EV bar stay 4px+ clear.
			int topOff = compactVertical ? 98 : 103;
			int botOff = compactVertical ? 74 : 78;
			int boxH = compactVertical ? 24 : 25;
			int by = (s == 0) ? (cy - topOff) : (cy + botOff);
			int bw = (s == 0) ? 114 : 122;
			int bx = cx - bw / 2;
			if (focused) {
				DrawRoundedRectFill(p, bx, by, bw, boxH, 4, 0xFFFFF4D6u);
				DrawRoundedRectBorder(p, bx, by, bw, boxH, 4, 0xFFF06824u, 2);
			}
			snprintf(topLine, sizeof(topLine), "%s%s  %u", sShortName[s], arr, (unsigned) pkt->stats[s]);
			if (pkt->evs[s] > 0u) {
				snprintf(subLine, sizeof(subLine), "種%u / +%u", (unsigned) pkt->baseStats[s], (unsigned) pkt->evs[s]);
			} else {
				snprintf(subLine, sizeof(subLine), "種%u / 0", (unsigned) pkt->baseStats[s]);
			}
			DrawLabelBold(ext, p, 8, nameCol, topLine, cx, by + 8, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabel(p, 6, subCol, subLine, cx, by + (compactVertical ? 18 : 19), mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			bool isRight = (s == 1 || s == 2);
			int sy = (s == 1 || s == 3) ? (cy - 34) : (cy + 34);
			int bx = isRight ? (cx + 66) : (cx - 136);
			int bw = 70;
			if (focused) {
				DrawRoundedRectFill(p, bx, sy - 20, bw, 40, 4, 0xFFFFF4D6u);
				DrawRoundedRectBorder(p, bx, sy - 20, bw, 40, 4, 0xFFF06824u, 2);
			}
			int tx = isRight ? (bx + 4) : (bx + bw - 4);
			enum mAlignment align = isRight ? (mALIGN_LEFT | mALIGN_VCENTER) : (mALIGN_RIGHT | mALIGN_VCENTER);
			snprintf(topLine, sizeof(topLine), "%s%s", sShortName[s], arr);
			snprintf(valLine, sizeof(valLine), "%u", (unsigned) pkt->stats[s]);
			if (pkt->evs[s] > 0u) {
				snprintf(subLine, sizeof(subLine), "+%u(種%u)", (unsigned) pkt->evs[s], (unsigned) pkt->baseStats[s]);
			} else {
				snprintf(subLine, sizeof(subLine), "0(種%u)", (unsigned) pkt->baseStats[s]);
			}
			DrawLabelBold(ext, p, 7, nameCol, topLine, tx, sy - 11, align);
			DrawLabelBold(ext, p, 10, 0xFF161A22u, valLine, tx, sy + 2, align);
			DrawLabel(p, 6, subCol, subLine, tx, sy + 14, align);
		}
	}

	/* Compact bottom-corner legend for Emerald Real Stat vs Gold Ability Point polygon */
	int legY = cy + (compactVertical ? 86 : 89);
	DrawBox(p, 20, legY, 8, 8, 0xFF1E9E76u, 0xFF161A22u, 1);
	DrawLabel(p, 6, 0xFF475569u, "実数", 31, legY + 4, mALIGN_LEFT | mALIGN_VCENTER);
	DrawBox(p, 240, legY, 8, 8, 0xFFF6C038u, 0xFF161A22u, 1);
	DrawLabel(p, 6, 0xFF475569u, (pkt->evMode == 0u) ? "能力Pt" : "努力値", 251, legY + 4, mALIGN_LEFT | mALIGN_VCENTER);
}

/*
 * Draws one Stadium Data Lab slanted tab button (either 98x28 4-tab or 130x28 3-tab)
 * with optional 14x14 icon and auto-contrast Bold text.
 */
static void DrawEditorTabButton(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int x, int y, int w, bool selected, bool wideCat,
	enum PoketopiaUiAssetId iconId, bool hasIcon, const char* label) {
	enum PoketopiaUiAssetId bgId = wideCat
		? (selected ? POKE_UI_EDITOR_TAB_CAT_ACTIVE : POKE_UI_EDITOR_TAB_CAT_IDLE)
		: (selected ? POKE_UI_EDITOR_TAB_ACTIVE : POKE_UI_EDITOR_TAB_IDLE);
	struct mImage* tabImg = LoadUiSprite(ext, bgId);
	if (tabImg) {
		BlitUiSprite(frameImg, tabImg, x, y);
	} else {
		DrawSlantedSlab(p, x, y, w, 28, 7, -7,
			selected ? 0xFFF6C038u : 0xFF202836u,
			selected ? 0xFFF06824u : 0xFF1E9E76u,
			selected ? 0xFFFFE07Au : 0xFF364258u);
	}
	uint32_t fg = selected ? 0xFF161A22u : 0xFFE2E8F0u;
	if (hasIcon) {
		struct mImage* ic = LoadUiSprite(ext, iconId);
		if (ic) {
			int ix = x + 10;
			int iy = y + (28 - (int) ic->height) / 2;
			BlitUiSprite(frameImg, ic, ix, iy);
			int tx = ix + (int) ic->width + 4;
			int avail = (x + w - 8) - tx;
			DrawLabelBoldFit(ext, p, 8, 6, (avail > 16) ? avail : 16, fg, label, tx, y + 14, mALIGN_LEFT | mALIGN_VCENTER);
			return;
		}
	}
	DrawLabelBoldFit(ext, p, 8, 6, w - 16, fg, label, x + w / 2, y + 14, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Renders the 720x480 HD Status Editor (HPT3 v1) in the unified Poketopia
 * Stadium Data Lab visual language (Scheme C: Obsidian/White/Emerald/Gold,
 * holographic Pokemon pedestal, 6-stat hexagonal radar chart, 28 real ROM Poke
 * Ball sprites, circular type & gimmick sprites, 2-weight Japanese typography,
 * and unified high-contrast button chips).
 */
/*
 * Renders the compact live diff-BP cost & balance pill in the HPT3/HPT4 header.
 * Distinguishes combined (Status + Move) draft totals from single-screen edits.
 */
static void DrawEditorBpPill(struct GBAPoketopiaExt* ext, struct mPainter* painter,
	int x, int y, int w, int h,
	uint16_t pendingBpCost, uint16_t playerBp, uint8_t draftDirty,
	uint8_t editFreeFlag, uint8_t dirtyScopeMask) {
	char buf[40];
	uint32_t bg = 0xFF1B2230u;
	uint32_t border = 0xFFF6C038u;
	uint32_t fg = 0xFFFDE68Au;
	bool bothDirty = ((dirtyScopeMask & (POKE_EDITOR_DIRTY_STATE | POKE_EDITOR_DIRTY_MOVE))
		== (POKE_EDITOR_DIRTY_STATE | POKE_EDITOR_DIRTY_MOVE));

	if (draftDirty != 0 && pendingBpCost > playerBp) {
		bg = 0xFF450A0Au;
		border = 0xFFEF4444u;
		fg = 0xFFFECACAu;
		snprintf(buf, sizeof(buf), "不足 -%uBP / %u", (unsigned) pendingBpCost, (unsigned) playerBp);
	} else if (draftDirty != 0 && pendingBpCost > 0u) {
		bg = 0xFFF6C038u;
		border = 0xFFC57B00u;
		fg = 0xFF161A22u;
		snprintf(buf, sizeof(buf), "%s -%uBP / %u",
			bothDirty ? "合算" : "変更", (unsigned) pendingBpCost, (unsigned) playerBp);
	} else if (draftDirty != 0) {
		bg = 0xFF1E9E76u;
		border = 0xFF6EE7B7u;
		fg = 0xFFFFFFFFu;
		if (editFreeFlag != 0) {
			snprintf(buf, sizeof(buf), "%s 無料 / %uBP",
				bothDirty ? "合算" : "変更", (unsigned) playerBp);
		} else {
			snprintf(buf, sizeof(buf), "%s 0BP / %u",
				bothDirty ? "合算" : "変更", (unsigned) playerBp);
		}
	} else if (editFreeFlag != 0) {
		snprintf(buf, sizeof(buf), "BP:%u (無料)", (unsigned) playerBp);
	} else {
		snprintf(buf, sizeof(buf), "所持 %u BP", (unsigned) playerBp);
	}

	DrawRoundedRectFill(painter, x, y, w, h, 5, bg);
	DrawRoundedRectBorder(painter, x, y, w, h, 5, border, 1);
	DrawLabelBoldFit(ext, painter, 7, 5, w - 8, fg, buf, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Renders the unified commit / discard / continue-editing BP billing modal
 * above HPT3 or HPT4, including per-category breakdown when both status and
 * move changes are pending in the shared draft session.
 */
static void DrawEditorBillingModal(struct GBAPoketopiaExt* ext, struct mPainter* painter,
	const char* defaultTitle, uint16_t pendingBpCost, uint16_t rawBpCost,
	uint16_t playerBp, uint8_t billingCursor, uint8_t editFreeFlag,
	uint8_t statePendingBp, uint8_t movePendingBp, uint8_t dirtyScopeMask, bool isMoveScreen) {
	bool shortBp = (pendingBpCost > playerBp);
	bool hasState = (dirtyScopeMask & POKE_EDITOR_DIRTY_STATE) != 0;
	bool hasMove = (dirtyScopeMask & POKE_EDITOR_DIRTY_MOVE) != 0;
	bool stateFree = (dirtyScopeMask & POKE_EDITOR_FREE_STATE) != 0;
	bool moveFree = (dirtyScopeMask & POKE_EDITOR_FREE_MOVE) != 0;
	bool bothDirty = hasState && hasMove;
	uint8_t cur = (billingCursor < 3u) ? billingCursor : 0u;
	const char* title = bothDirty
		? "ポケモン変更のまとめ確認"
		: (hasState ? "ステータス変更の確認" : (hasMove ? "わざ変更の確認" : defaultTitle));
	int dx = 104, dy = 106, dw = 512, dh = 260;

	DrawBox(painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0x9C0D121Cu, 0, 0);
	DrawRoundedRectFill(painter, dx, dy, dw, dh, 8, 0xFFF8FAFCu);
	DrawRoundedRectBorder(painter, dx, dy, dw, dh, 8, shortBp ? 0xFFDC2626u : 0xFF1F6B58u, 3);

	/* Modal Header */
	DrawBox(painter, dx + 3, dy + 3, dw - 6, 38, shortBp ? 0xFFB91C1Cu : 0xFF1F6B58u, 0, 0);
	DrawLabelBold(ext, painter, 11, 0xFFFFFFFFu, title, dx + dw / 2, dy + 22, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Cost & Balance Summary Card */
	DrawRoundedRectFill(painter, dx + 18, dy + 50, dw - 36, 94, 6, shortBp ? 0xFFFEF2F2u : 0xFFEFF7F1u);
	DrawRoundedRectBorder(painter, dx + 18, dy + 50, dw - 36, 94, 6, shortBp ? 0xFFFCA5A5u : 0xFF62B48Bu, 1);

	char line1[96], line2[96], line3[96];
	if (bothDirty) {
		if (editFreeFlag != 0) {
			snprintf(line1, sizeof(line1), "内訳：能力・性格・わざ すべて無料（通常 %u BP）", (unsigned) rawBpCost);
		} else if (stateFree && !moveFree) {
			snprintf(line1, sizeof(line1), "内訳：能力・性格 無料 ＋ わざ %u BP ＝ 合計 %u BP",
				(unsigned) movePendingBp, (unsigned) pendingBpCost);
		} else if (!stateFree && moveFree) {
			snprintf(line1, sizeof(line1), "内訳：能力・性格 %u BP ＋ わざ 無料 ＝ 合計 %u BP",
				(unsigned) statePendingBp, (unsigned) pendingBpCost);
		} else {
			snprintf(line1, sizeof(line1), "内訳：能力・性格 %u BP ＋ わざ %u BP ＝ 合計 %u BP",
				(unsigned) statePendingBp, (unsigned) movePendingBp, (unsigned) pendingBpCost);
		}
		if (shortBp) {
			snprintf(line2, sizeof(line2), "所持 %u BP  ／  BP不足（あと %u BP 必要）",
				(unsigned) playerBp, (unsigned) (pendingBpCost - playerBp));
		} else {
			snprintf(line2, sizeof(line2), "所持 %u BP   →   確定後の残り：%u BP",
				(unsigned) playerBp, (unsigned) (playerBp - pendingBpCost));
		}
	} else if (editFreeFlag != 0) {
		snprintf(line1, sizeof(line1), "変更コスト：0 BP（無料設定中 / 通常 %u BP）", (unsigned) rawBpCost);
		snprintf(line2, sizeof(line2), "所持 BP：%u BP   →   確定後：%u BP", (unsigned) playerBp, (unsigned) playerBp);
	} else if (shortBp) {
		snprintf(line1, sizeof(line1), "必要 BP：%u BP   /   所持 BP：%u BP", (unsigned) pendingBpCost, (unsigned) playerBp);
		snprintf(line2, sizeof(line2), "BPが不足しています（あと %u BP 必要）", (unsigned) (pendingBpCost - playerBp));
	} else {
		snprintf(line1, sizeof(line1), "必要 BP：%u BP   /   所持 BP：%u BP", (unsigned) pendingBpCost, (unsigned) playerBp);
		snprintf(line2, sizeof(line2), "確定後の残り BP：%u BP", (unsigned) (playerBp - pendingBpCost));
	}

	if (shortBp) {
		snprintf(line3, sizeof(line3), "※編集内容は保持されます（[ZL]/[ZR]で能力・わざを調整可能）");
	} else if (bothDirty) {
		snprintf(line3, sizeof(line3), "能力・性格とわざの変更をまとめて1回で確定します");
	} else if (isMoveScreen) {
		snprintf(line3, sizeof(line3), "※[ZL]で能力・性格も編集し、まとめて確定できます");
	} else {
		snprintf(line3, sizeof(line3), "※[ZR]でわざも編集し、まとめて確定できます");
	}

	DrawLabelBoldFit(ext, painter, 9, 6, dw - 52, 0xFF161A22u, line1, dx + dw / 2, dy + 70, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabelBoldFit(ext, painter, 9, 6, dw - 52, shortBp ? 0xFFB91C1Cu : 0xFF1F6B58u, line2, dx + dw / 2, dy + 98, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabelFit(painter, 7, 5, dw - 52, shortBp ? 0xFF991B1Bu : 0xFF475569u, line3, dx + dw / 2, dy + 126, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Three Action Buttons: [0] Commit, [1] Discard, [2] Continue */
	char commitLabel[44];
	const char* commitWord = bothDirty ? "まとめ確定" : "確定";
	if (editFreeFlag != 0) {
		snprintf(commitLabel, sizeof(commitLabel), "%s%s (無料)", (cur == 0) ? "▶ " : "", commitWord);
	} else if (pendingBpCost == 0u) {
		snprintf(commitLabel, sizeof(commitLabel), "%s%s (0 BP)", (cur == 0) ? "▶ " : "", commitWord);
	} else {
		snprintf(commitLabel, sizeof(commitLabel), "%s%s (-%u BP)", (cur == 0) ? "▶ " : "", commitWord, (unsigned) pendingBpCost);
	}
	const char* btnLabels[3] = {
		commitLabel,
		(cur == 1) ? "▶ 破棄 (0 BP)" : "破棄 (0 BP)",
		(cur == 2) ? "▶ 編集を続ける" : "編集を続ける",
	};
	int by = dy + 158, bw = 152, bh = 44;
	for (unsigned b = 0; b < 3u; ++b) {
		int bx = dx + 16 + (int) b * (bw + 12);
		bool sel = (cur == b);
		uint32_t fill = 0xFFFFFFFFu;
		uint32_t bdr = 0xFF94A3B8u;
		uint32_t txt = 0xFF161A22u;
		if (b == 0 && shortBp) {
			fill = sel ? 0xFFFEE2E2u : 0xFFF8FAFCu;
			bdr = sel ? 0xFFDC2626u : 0xFFFCA5A5u;
			txt = 0xFFB91C1Cu;
		} else if (sel) {
			fill = (b == 0) ? 0xFF1E9E76u : ((b == 1) ? 0xFFB91C1Cu : 0xFFE2F5EDu);
			bdr = (b == 2) ? 0xFF1E9E76u : 0xFFF6C038u;
			txt = (b == 2) ? 0xFF0E5A42u : 0xFFFFFFFFu;
		}
		DrawRoundedRectFill(painter, bx, by, bw, bh, 6, fill);
		DrawRoundedRectBorder(painter, bx, by, bw, bh, 6, bdr, sel ? 3 : 2);
		DrawLabelBoldFit(ext, painter, 9, 6, bw - 10, txt, btnLabels[b], bx + bw / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Modal Footer Guide */
	DrawBox(painter, dx + 3, dy + dh - 30, dw - 6, 27, 0xFF222834u, 0, 0);
	DrawUiChipGuide(painter, "[◀/▶] 切替  [A] 決定  [B] 編集へ戻る",
		dx + 12, dy + dh - 17, dx + dw - 12, 0xFFE2EAF4u, 7, mALIGN_HCENTER, NULL, NULL);
}

/*
 * Renders the 720x480 HD Status Editor (HPT3 v1) into ext->canvas, including
 * BAL/BONUS/PAS header pills and a cobalt Passive Ability strip above the compact
 * hexagonal stat radar when pkt->passiveAbility != 0.
 *
 * Params:
 *   ext - Extension context containing statusPacket, fonts, assets, and canvas.
 * Returns:
 *   None (void).
 * Preconditions:
 *   ext != NULL and ext->statusPacket contains a validated HPT3 packet.
 * Postconditions:
 *   ext->canvas holds the rendered 720x480 frame; vanilla coordinates stay exact
 *   when passiveAbility == 0 and no balance mode pills are active.
 * Edge cases:
 *   Returns cleanly without drawing if canvas allocation fails; renders an empty
 *   placeholder message when pkt->species == 0.
 */
static void RenderStatusEditorOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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
	bool inItemPicker = (pkt->itemPickerActive != 0);

	static const char* const sStatLabels[6] = { "HP", "こうげき", "ぼうぎょ", "とくこう", "とくぼう", "すばやさ" };
	static const char* const sStatShort[6] = { "HP", "攻撃", "防御", "特攻", "特防", "素早" };

	/* Shared Stadium Data Lab Backdrop, Header, Left/Right Chassis, & Footer */
	DrawEditorStadiumFrame(ext, &painter, ext->canvas, POKE_UI_EMBLEM_STATUS, "ステータス編集");

	/* Header Target Container & Rule Mode Pills (compact layout when BAL/BONUS/PAS pills are active). */
	bool hasBalPills = ((pkt->balanceModeMask & POKE_BALANCE_MASK_VISIBLE_PILLS) != 0u);
	char targetPill[48];
	if (pkt->sourceKind == POKE_STATUS_SOURCE_BOX) {
		snprintf(targetPill, sizeof(targetPill), "B%02u-%02u (%u/%u体)",
			(unsigned) pkt->sourceBoxId + 1u, (unsigned) pkt->sourceSlot + 1u,
			(unsigned) pkt->targetOrdinal, (unsigned) pkt->targetTotal);
	} else {
		snprintf(targetPill, sizeof(targetPill), "手持ち 枠%u (%u/%u体)",
			(unsigned) pkt->sourceSlot + 1u,
			(unsigned) pkt->targetOrdinal, (unsigned) pkt->targetTotal);
	}
	int tgtX = hasBalPills ? 160 : 162;
	int tgtW = hasBalPills ? 104 : 132;
	int modeX = hasBalPills ? 267 : 298;
	int modeW = hasBalPills ? 85 : 112;
	int ivX = hasBalPills ? 355 : 414;
	int ivW = hasBalPills ? 58 : 72;
	int lvX = hasBalPills ? 416 : 490;
	int lvW = hasBalPills ? 58 : 70;

	DrawRoundedRectFill(&painter, tgtX, 8, tgtW, 26, 5, 0xFF1B2230u);
	DrawRoundedRectBorder(&painter, tgtX, 8, tgtW, 26, 5, 0xFF1E9E76u, 1);
	DrawLabelBoldFit(ext, &painter, 7, 5, tgtW - 8, 0xFFEAF7EEu, targetPill, tgtX + tgtW / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawRoundedRectFill(&painter, modeX, 8, modeW, 26, 5, 0xFF1B2230u);
	DrawRoundedRectBorder(&painter, modeX, 8, modeW, 26, 5, 0xFF4AD4A6u, 1);
	DrawLabelBoldFit(ext, &painter, 7, 5, modeW - 8, 0xFFE2E8F0u,
		isChampions ? "能力Pt (0〜32)" : "バニラEV",
		modeX + modeW / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawRoundedRectFill(&painter, ivX, 8, ivW, 26, 5, ivLocked ? 0xFF1B2230u : 0xFFF6C038u);
	DrawRoundedRectBorder(&painter, ivX, 8, ivW, 26, 5, ivLocked ? 0xFF5A677Du : 0xFFC57B00u, 1);
	DrawLabelBoldFit(ext, &painter, 7, 5, ivW - 6, ivLocked ? 0xFFCBD5E1u : 0xFF161A22u,
		ivLocked ? "IV 31固定" : "IV 自由", ivX + ivW / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawRoundedRectFill(&painter, lvX, 8, lvW, 26, 5, lvLocked ? 0xFF1B2230u : 0xFFF6C038u);
	DrawRoundedRectBorder(&painter, lvX, 8, lvW, 26, 5, lvLocked ? 0xFF5A677Du : 0xFFC57B00u, 1);
	DrawLabelBoldFit(ext, &painter, 7, 5, lvW - 6, lvLocked ? 0xFFCBD5E1u : 0xFF161A22u,
		lvLocked ? "Lv 50固定" : "Lv 自由", lvX + lvW / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	if (hasBalPills) {
		DrawBalanceModePills(ext, &painter, pkt->balanceModeMask, 560, 12, 18, 82, true, 1.0f);
	}

	DrawEditorBpPill(ext, &painter, 564, 8, 146, 26,
		pkt->pendingBpCost, pkt->playerBp, pkt->draftDirty, pkt->editFreeFlag, pkt->dirtyScopeMask);

	/* =====================================================================
	 * Left Pane: Holographic Pedestal, Identity, Real Ball/Item, & Hex Radar
	 * ===================================================================== */
	if (pkt->species == 0) {
		DrawLabelBold(ext, &painter, 10, 0xFF64748Bu, "対象のポケモンがいません", 158, 248, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		/* Holographic Stadium Pedestal (96x96) + 1x Front Sprite (64x64) */
		struct mImage* pedImg = LoadUiSprite(ext, POKE_UI_MON_PEDESTAL);
		if (pedImg) {
			BlitUiSprite(ext->canvas, pedImg, 16, 56);
		} else {
			DrawRoundedRectFill(&painter, 22, 62, 82, 82, 10, 0xFF1B2230u);
			DrawRoundedRectBorder(&painter, 22, 62, 82, 82, 10, 0xFF1E9E76u, 2);
		}
		struct mImage* frontImg = LoadCachedSprite(ext, POKE_SPRITE_FRONT, pkt->species);
		if (frontImg) {
			int fx = 16 + (96 - (int) frontImg->width) / 2;
			int fy = 56 + 10 + (64 - (int) frontImg->height) / 2;
			BlitUiSprite(ext->canvas, frontImg, fx, fy);
		}
		if (pkt->isShiny) {
			DrawEditorMicroIcon(ext, &painter, ext->canvas, POKE_UI_ICON_SHINY, 94, 60, 0xFFF6C038u, "*");
		}
		const struct PoketopiaSpeciesRank* stRk = LookupSpeciesRank(store, pkt->species);
		if (stRk) {
			DrawRankCostBadge(ext, &painter, 20, 136, 88, 15, stRk, true);
		}

		/* Species Name + Gender Disc Badge */
		char spBuf[32], itBuf[32], abBuf[32];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), pkt->species, spBuf, sizeof(spBuf), "MON");
		const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), pkt->heldItem, itBuf, sizeof(itBuf), "ITEM");
		const char* abName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->ability, abBuf, sizeof(abBuf), "AB");

		bool hasGender = (pkt->gender == 0x00u || pkt->gender == 0xFEu);
		DrawLabelBoldFit(ext, &painter, 11, 8, hasGender ? 160 : 178, 0xFF161A22u, spName, 116, 68, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->gender == 0x00u) {
			DrawEditorMicroIcon(ext, &painter, ext->canvas, POKE_UI_ICON_GENDER_M, 282, 61, 0xFF2F7CF6u, "M");
		} else if (pkt->gender == 0xFEu) {
			DrawEditorMicroIcon(ext, &painter, ext->canvas, POKE_UI_ICON_GENDER_F, 282, 61, 0xFFE84C78u, "F");
		}

		/* Level Obsidian Pill + Dual Compact Circular Type Capsules */
		char lvBuf[16];
		snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) pkt->level);
		DrawRoundedRectFill(&painter, 116, 81, 46, 20, 4, 0xFF161A22u);
		DrawRoundedRectBorder(&painter, 116, 81, 46, 20, 4, 0xFF3A4559u, 1);
		DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, lvBuf, 139, 91, mALIGN_HCENTER | mALIGN_VCENTER);

		if (pkt->type2 != 0 && pkt->type2 != pkt->type1) {
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, 166, 81, 64, pkt->type1);
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, 233, 81, 64, pkt->type2);
		} else {
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, 166, 81, 78, pkt->type1);
		}

		/* Tera Icon + Tera Type Capsule + Nature Pill */
		uint8_t teraIdx = (pkt->teraType >= 1u && pkt->teraType <= 20u) ? pkt->teraType : 10u;
		DrawGimmickIconSprite(ext, &painter, ext->canvas, 5u, 115, 103);
		DrawEditorTypeCapsule(ext, &painter, ext->canvas, 141, 105, 76, teraIdx);
		DrawRoundedRectFill(&painter, 221, 105, 76, 20, 4, (natIdx != origNatIdx) ? 0xFFFFF8DFu : 0xFFF1F5F9u);
		DrawRoundedRectBorder(&painter, 221, 105, 76, 20, 4, (natIdx != origNatIdx) ? 0xFFD97706u : 0xFF94A3B8u, 1);
		DrawLabelBoldFit(ext, &painter, 8, 6, 70, 0xFF161A22u, natVis->name, 259, 115, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Ability Slot Badge + Bold Ability Name */
		const char* slotTag = (pkt->abilitySlot == 2u) ? "夢" : ((pkt->abilitySlot == 1u) ? "2" : "1");
		DrawRoundedRectFill(&painter, 116, 130, 22, 16, 3, (pkt->abilitySlot == 2u) ? 0xFFF6C038u : 0xFF1E9E76u);
		DrawRoundedRectBorder(&painter, 116, 130, 22, 16, 3, (pkt->abilitySlot == 2u) ? 0xFFC57B00u : 0xFF116349u, 1);
		DrawLabelBold(ext, &painter, 7, (pkt->abilitySlot == 2u) ? 0xFF161A22u : 0xFFFFFFFFu, slotTag, 127, 138, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, &painter, 8, 6, 152, 0xFF1E293Bu, abName, 143, 138, mALIGN_LEFT | mALIGN_VCENTER);

		/* Recessed Equipment / Real Poke Ball / Friendship Strip.
		 * Slightly tighten height (28px at y=153) when passive strip is active so radar and EV gauge stay overlap-free. */
		bool hasPassive = (pkt->passiveAbility != 0u);
		int eqY = hasPassive ? 153 : 154;
		int eqH = hasPassive ? 28 : 30;
		int eqMidY = eqY + eqH / 2;
		DrawRoundedRectFill(&painter, 18, eqY, 278, eqH, 5, 0xFFE8EEF5u);
		DrawRoundedRectBorder(&painter, 18, eqY, 278, eqH, 5, 0xFFB8C4D4u, 1);

		if (pkt->heldItem != 0) {
			struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, pkt->heldItem);
			if (itemImg) {
				BlitUiSprite(ext->canvas, itemImg, 22, eqY + (eqH - 24) / 2);
			}
			DrawLabelBoldFit(ext, &painter, 7, 6, 100, 0xFF1E293Bu, itName, 48, eqMidY, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabel(&painter, 7, 0xFF64748Bu, "もちものなし", 26, eqMidY, mALIGN_LEFT | mALIGN_VCENTER);
		}

		uint8_t ballId = (pkt->ball < 28u) ? pkt->ball : 1u;
		const char* ballName = sBallNames[ballId];
		struct mImage* ballImg = LoadCachedSprite(ext, POKE_SPRITE_BALL, ballId);
		if (ballImg) {
			BlitUiSprite(ext->canvas, ballImg, 152, eqY + (eqH - 16) / 2);
		} else {
			DrawRoundedRectFill(&painter, 153, eqY + (eqH - 14) / 2, 14, 14, 6, 0xFFE62845u);
			DrawRoundedRectBorder(&painter, 153, eqY + (eqH - 14) / 2, 14, 14, 6, 0xFF161A22u, 1);
		}
		/* Auto-fit full Japanese Poke Ball name cleanly between ball icon and heart icon */
		DrawLabelFit(&painter, 7, 5, 76, 0xFF334155u, ballName, 171, eqMidY, mALIGN_LEFT | mALIGN_VCENTER);

		DrawEditorMicroIcon(ext, &painter, ext->canvas, POKE_UI_ICON_HEART, 251, eqY + (eqH - 14) / 2, 0xFFE84C78u, "H");
		char frNum[8];
		snprintf(frNum, sizeof(frNum), "%u", (unsigned) pkt->friendship);
		DrawLabelBold(ext, &painter, 7, 0xFFBE184Bu, frNum, 290, eqMidY, mALIGN_RIGHT | mALIGN_VCENTER);

		/* Cobalt/Slate Passive Ability Strip with EXP Unlock Status (y=184..202) */
		if (hasPassive) {
			char pasBuf[32], progBuf[24];
			bool pasUnlocked = true;
			const char* pasName = LookupName(abTable, sAbilityNamesFallback,
				sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
				pkt->passiveAbility, pasBuf, sizeof(pasBuf), "AB");
			FormatPassiveProgressTag(pkt->passiveFlags, pkt->passiveExp, pkt->passiveExpReq,
				progBuf, sizeof(progBuf), &pasUnlocked);
			uint32_t sBg = pasUnlocked ? 0xFFEFF6FFu : 0xFFF1F5F9u;
			uint32_t sBd = pasUnlocked ? 0xFF2563EBu : 0xFF94A3B8u;
			uint32_t bBg = pasUnlocked ? 0xFF1D4ED8u : 0xFF64748Bu;
			uint32_t nFg = pasUnlocked ? 0xFF1E3A8Au : 0xFF475569u;
			DrawRoundedRectFill(&painter, 18, 184, 278, 18, 4, sBg);
			DrawRoundedRectBorder(&painter, 18, 184, 278, 18, 4, sBd, 1);
			DrawRoundedRectFill(&painter, 22, 186, 50, 14, 3, bBg);
			DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, pasUnlocked ? "パッシブ" : "未解放", 47, 193, mALIGN_HCENTER | mALIGN_VCENTER);
			int nameW = (progBuf[0] != '\0') ? 140 : 212;
			DrawLabelBoldFit(ext, &painter, 7, 6, nameW, nFg, pasName, 78, 193, mALIGN_LEFT | mALIGN_VCENTER);
			if (progBuf[0] != '\0') {
				uint32_t pBg = pasUnlocked ? 0xFF1E9E76u : 0xFF475569u;
				DrawRoundedRectFill(&painter, 224, 186, 68, 14, 3, pBg);
				DrawLabelBoldFit(ext, &painter, 6, 5, 64, 0xFFFFFFFFu, progBuf, 258, 193, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		/* Hexagonal 6-Stat Radar Stage (cy=304 compact when passive strip shown, else vanilla cy=294) */
		int linkedStat = (!inItemPicker && (activeTab == POKE_STATUS_TAB_EV || activeTab == POKE_STATUS_TAB_IV_LV) && pkt->cursorRow < 6u)
			? (int) pkt->cursorRow
			: -1;
		DrawEditorHexStatRadar(ext, &painter, ext->canvas, pkt, natVis, evMaxPerStat, linkedStat,
			158, hasPassive ? 304 : 294, hasPassive);

		/* Total Ability Point / EV Stadium Gauge at bottom of Left Pane */
		int totLblY = hasPassive ? 415 : 413;
		int totBarY = hasPassive ? 426 : 424;
		bool totalMaxed = (pkt->evTotal >= evMaxTotal);
		DrawLabelBold(ext, &painter, 8, 0xFF161A22u, isChampions ? "合計能力ポイント" : "合計努力値 (EV)", 22, totLblY, mALIGN_LEFT | mALIGN_VCENTER);
		char totBuf[24];
		snprintf(totBuf, sizeof(totBuf), "%u / %u", (unsigned) pkt->evTotal, (unsigned) evMaxTotal);
		DrawLabelBold(ext, &painter, 9, totalMaxed ? 0xFFD97706u : 0xFF1E9E76u, totBuf, 292, totLblY, mALIGN_RIGHT | mALIGN_VCENTER);
		DrawEditorMeterBar(ext, &painter, ext->canvas, POKE_UI_TOTAL_BAR_FRAME, 22, totBarY, 268, 12,
			pkt->evTotal, evMaxTotal, totalMaxed ? 0xFFF6C038u : 0xFF1E9E76u);
	}

	/* =====================================================================
	 * Right Pane: Slanted Stadium Tabs (or Held Item Picker) + Editable Rows
	 * ===================================================================== */
	if (inItemPicker) {
		static const char* const sItemCatTabs[POKE_ITEM_CAT_COUNT] = {
			"すべて",
			"対戦道具",
			"きのみ",
		};
		uint8_t activeCat = (pkt->itemCategory < POKE_ITEM_CAT_COUNT) ? pkt->itemCategory : 0u;
		for (unsigned c = 0; c < POKE_ITEM_CAT_COUNT; ++c) {
			DrawEditorTabButton(ext, &painter, ext->canvas,
				310 + (int) c * 135, 48, 130, (c == activeCat), true,
				POKE_UI_TAB_ICON_EV, false, sItemCatTabs[c]);
		}

		char subLeft[64], subRight[64], curItBuf[32];
		const char* curItName = (pkt->heldItem != 0)
			? LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), pkt->heldItem, curItBuf, sizeof(curItBuf), "ITEM")
			: "なし";
		snprintf(subLeft, sizeof(subLeft), "もちもの選択  %u / %u 件",
			pkt->itemTotalCount > 0 ? (unsigned) pkt->itemCursor + 1u : 0u,
			(unsigned) pkt->itemTotalCount);
		snprintf(subRight, sizeof(subRight), "現在: %s", curItName);
		DrawRoundedRectFill(&painter, 320, 88, 382, 22, 4, 0xFF1B2230u);
		DrawRoundedRectBorder(&painter, 320, 88, 382, 22, 4, 0xFF334155u, 1);
		DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, subLeft, 328, 99, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelFit(&painter, 7, 6, 190, 0xFFF6C038u, subRight, 694, 99, mALIGN_RIGHT | mALIGN_VCENTER);

		/* 2x5 Held Item Grid with real 24x24 item icons */
		for (unsigned k = 0; k < POKE_EDITOR_ITEM_VISIBLE; ++k) {
			int col = (int) (k % 2u);
			int row = (int) (k / 2u);
			int cx = 320 + col * 194;
			int cy = 117 + row * 55;
			if (k >= pkt->itemVisibleCount) {
				DrawRoundedRectFill(&painter, cx, cy, 188, 49, 5, 0xFFE6ECF2u);
				DrawRoundedRectBorder(&painter, cx, cy, 188, 49, 5, 0xFFCBD5E1u, 1);
				continue;
			}
			uint16_t absIdx = (uint16_t) (pkt->itemScrollOffset + k);
			bool sel = (absIdx == pkt->itemCursor);
			uint16_t itemId = pkt->visibleItems[k];
			bool equipped = (itemId != 0 && itemId == pkt->heldItem);

			DrawRoundedRectFill(&painter, cx, cy, 188, 49, 5,
				sel ? 0xFFFFFFFFu : (equipped ? 0xFFE6F7F0u : 0xFFF3F6FAu));
			DrawRoundedRectBorder(&painter, cx, cy, 188, 49, 5,
				sel ? 0xFFF06824u : (equipped ? 0xFF1E9E76u : 0xFFCBD5E1u),
				sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, cx, cy + 2, 5, 45, 0xFFF06824u, 0, 0);
			}
			if (itemId == 0) {
				DrawLabelBold(ext, &painter, 8, sel ? 0xFFD92344u : 0xFF475569u, "もちものを外す（なし）", cx + 14, cy + 24, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, itemId);
				if (itemImg) {
					BlitUiSprite(ext->canvas, itemImg, cx + 10, cy + 12);
				}
				char itNameBuf[32];
				const char* nm = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), itemId, itNameBuf, sizeof(itNameBuf), "ITEM");
				DrawLabelBoldFit(ext, &painter, 8, 6, 138, sel ? 0xFF161A22u : 0xFF1E293Bu, nm, cx + 40, cy + (equipped ? 17 : 24), mALIGN_LEFT | mALIGN_VCENTER);
				if (equipped) {
					DrawRoundedRectFill(&painter, cx + 40, cy + 29, 44, 15, 3, 0xFF1E9E76u);
					DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "装備中", cx + 62, cy + 36, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			}
		}
	} else {
		const char* tabNames[POKE_STATUS_TAB_COUNT] = {
			isChampions ? "能力Pt" : "努力値",
			"個体・Lv",
			"特性・性格",
			"ギミック",
		};
		static const enum PoketopiaUiAssetId sTabIcons[POKE_STATUS_TAB_COUNT] = {
			POKE_UI_TAB_ICON_EV,
			POKE_UI_TAB_ICON_IV,
			POKE_UI_TAB_ICON_TRAITS,
			POKE_UI_TAB_ICON_GIMMICK,
		};
		for (unsigned t = 0; t < POKE_STATUS_TAB_COUNT; ++t) {
			DrawEditorTabButton(ext, &painter, ext->canvas,
				310 + (int) t * 100, 48, 98, (t == activeTab), false,
				sTabIcons[t], true, tabNames[t]);
		}

		/* Panel Context Subheader (Obsidian Stadium Bar, y=88..110) */
		char subLeft[64], subRight[64];
		subLeft[0] = '\0';
		subRight[0] = '\0';
		if (activeTab == POKE_STATUS_TAB_EV) {
			uint8_t pIdx = (pkt->presetIndex < 6u) ? pkt->presetIndex : 0u;
			snprintf(subLeft, sizeof(subLeft), "各能力 0〜%u  合計 %u / %u", (unsigned) evMaxPerStat, (unsigned) pkt->evTotal, (unsigned) evMaxTotal);
			snprintf(subRight, sizeof(subRight), "%s", sPresetLabels[pIdx]);
		} else if (activeTab == POKE_STATUS_TAB_IV_LV) {
			snprintf(subLeft, sizeof(subLeft), "%s", ivLocked ? "個体値31固定中（Xで6V統一）" : "個体値 0〜31 自由編集");
			snprintf(subRight, sizeof(subRight), lvLocked ? "Lv50固定中" : "上限 Lv.%u", (unsigned) pkt->maxEditableLevel);
		} else if (activeTab == POKE_STATUS_TAB_TRAITS) {
			snprintf(subLeft, sizeof(subLeft), "性格・特性・性別・ボール・もちもの");
			snprintf(subRight, sizeof(subRight), (natIdx != origNatIdx) ? "ミント補正中" : "本来の性格");
		} else {
			snprintf(subLeft, sizeof(subLeft), "テラス・ダイマックス・キョダイ・なつき度");
			snprintf(subRight, sizeof(subRight), "Bで確定時に反映");
		}
		DrawRoundedRectFill(&painter, 320, 88, 382, 22, 4, 0xFF1B2230u);
		DrawRoundedRectBorder(&painter, 320, 88, 382, 22, 4, 0xFF334155u, 1);
		DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, subLeft, 328, 99, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 7, (activeTab == POKE_STATUS_TAB_EV) ? 0xFFF6C038u : 0xFF4AD4A6u, subRight, 694, 99, mALIGN_RIGHT | mALIGN_VCENTER);

		if (activeTab == POKE_STATUS_TAB_EV) {
			for (unsigned r = 0; r < 6; ++r) {
				int ry = 117 + (int) r * 46;
				bool focused = (pkt->cursorRow == r);
				bool isUp = (r > 0 && natVis->upStat == (uint8_t) r);
				bool isDown = (r > 0 && natVis->downStat == (uint8_t) r);
				bool atCap = (pkt->evs[r] >= evMaxPerStat);

				DrawRoundedRectFill(&painter, 320, ry, 382, 40, 5, focused ? 0xFFFFFFFFu : 0xFFF3F6FAu);
				DrawRoundedRectBorder(&painter, 320, ry, 382, 40, 5, focused ? 0xFFF06824u : 0xFFCBD5E1u, focused ? 2 : 1);
				if (focused) {
					DrawBox(&painter, 320, ry + 2, 5, 36, 0xFFF06824u, 0, 0);
				}

				char lbl[24];
				snprintf(lbl, sizeof(lbl), "%s%s", sStatLabels[r], isUp ? "▲" : (isDown ? "▼" : ""));
				DrawLabelBold(ext, &painter, 9, isUp ? 0xFF991B1Bu : (isDown ? 0xFF1D4ED8u : 0xFF161A22u), lbl, 334, ry + 20, mALIGN_LEFT | mALIGN_VCENTER);

				bool at11n = false;
				DrawEditorAbilityMeterBar(ext, &painter, ext->canvas, 418, isUp ? (ry + 11) : (ry + 13), 136, 14,
					pkt->evs[r], evMaxPerStat, atCap ? 0xFFF6C038u : 0xFF1E9E76u,
					isUp, isChampions, pkt->baseStats[r], pkt->ivs[r], pkt->level, &at11n);

				char evText[24];
				snprintf(evText, sizeof(evText), "◀ %u ▶", (unsigned) pkt->evs[r]);
				DrawLabelBold(ext, &painter, 9, focused ? 0xFFF06824u : 0xFF161A22u, evText, 598, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);

				char statText[24];
				snprintf(statText, sizeof(statText), "実数 %u", (unsigned) pkt->stats[r]);
				if (at11n) {
					DrawLabelBold(ext, &painter, 8, 0xFFD92344u, statText, 692, ry + 13, mALIGN_RIGHT | mALIGN_VCENTER);
					DrawRoundedRectFill(&painter, 642, ry + 23, 50, 13, 3, 0xFFE62845u);
					DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "11n +2", 667, ry + 29, mALIGN_HCENTER | mALIGN_VCENTER);
				} else {
					DrawLabelBold(ext, &painter, 8, 0xFF475569u, statText, 692, ry + 20, mALIGN_RIGHT | mALIGN_VCENTER);
				}
			}
		} else if (activeTab == POKE_STATUS_TAB_IV_LV) {
			for (unsigned r = 0; r < 7; ++r) {
				int ry = 117 + (int) r * 40;
				bool focused = (pkt->cursorRow == r);
				bool isLevelRow = (r == 6);
				bool rowLocked = isLevelRow ? lvLocked : ivLocked;

				DrawRoundedRectFill(&painter, 320, ry, 382, 35, 5,
					focused ? 0xFFFFFFFFu : (isLevelRow ? 0xFFEAF0F6u : 0xFFF3F6FAu));
				DrawRoundedRectBorder(&painter, 320, ry, 382, 35, 5,
					focused ? 0xFFF06824u : 0xFFCBD5E1u, focused ? 2 : 1);
				if (focused) {
					DrawBox(&painter, 320, ry + 2, 5, 31, 0xFFF06824u, 0, 0);
				}

				if (!isLevelRow) {
					char lbl[32];
					snprintf(lbl, sizeof(lbl), "%s 個体値", sStatLabels[r]);
					DrawLabelBold(ext, &painter, 8, 0xFF161A22u, lbl, 334, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);

					DrawEditorMeterBar(ext, &painter, ext->canvas, POKE_UI_STAT_BAR_FRAME, 434, ry + 12, 98, 12,
						pkt->ivs[r], 31u, (pkt->ivs[r] == 31u) ? 0xFFF6C038u : 0xFF1E9E76u);

					if (rowLocked) {
						char ivBuf[16];
						snprintf(ivBuf, sizeof(ivBuf), "%u / 31", (unsigned) pkt->ivs[r]);
						DrawLabelBold(ext, &painter, 8, 0xFF475569u, ivBuf, 606, ry + 17, mALIGN_RIGHT | mALIGN_VCENTER);
						DrawEditorLockedPill(ext, &painter, ext->canvas, 616, ry + 7, 76, 20);
					} else {
						char ivBuf[24];
						snprintf(ivBuf, sizeof(ivBuf), "◀ %2u / 31 ▶", (unsigned) pkt->ivs[r]);
						DrawLabelBold(ext, &painter, 9, focused ? 0xFFF06824u : 0xFF161A22u, ivBuf, 692, ry + 17, mALIGN_RIGHT | mALIGN_VCENTER);
					}
				} else {
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, "レベル", 334, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);
					char capBuf[32];
					snprintf(capBuf, sizeof(capBuf), "上限 Lv.%u", (unsigned) pkt->maxEditableLevel);
					DrawLabel(&painter, 8, 0xFF64748Bu, capBuf, 434, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);

					if (rowLocked) {
						char lvText[16];
						snprintf(lvText, sizeof(lvText), "Lv.%u", (unsigned) pkt->level);
						DrawLabelBold(ext, &painter, 9, 0xFF475569u, lvText, 606, ry + 17, mALIGN_RIGHT | mALIGN_VCENTER);
						DrawEditorLockedPill(ext, &painter, ext->canvas, 616, ry + 7, 76, 20);
					} else {
						char lvText[24];
						snprintf(lvText, sizeof(lvText), "◀ Lv.%u ▶", (unsigned) pkt->level);
						DrawLabelBold(ext, &painter, 9, focused ? 0xFFF06824u : 0xFF161A22u, lvText, 692, ry + 17, mALIGN_RIGHT | mALIGN_VCENTER);
					}
				}
			}
		} else if (activeTab == POKE_STATUS_TAB_TRAITS) {
			for (unsigned r = 0; r < 5; ++r) {
				int ry = 117 + (int) r * 56;
				bool focused = (pkt->cursorRow == r);

				DrawRoundedRectFill(&painter, 320, ry, 382, 51, 5, focused ? 0xFFFFFFFFu : 0xFFF3F6FAu);
				DrawRoundedRectBorder(&painter, 320, ry, 382, 51, 5, focused ? 0xFFF06824u : 0xFFCBD5E1u, focused ? 2 : 1);
				if (focused) {
					DrawBox(&painter, 320, ry + 2, 5, 47, 0xFFF06824u, 0, 0);
				}

				if (r == 0) {
					DrawLabelBold(ext, &painter, 8, 0xFF475569u, "性格（ミント補正）", 334, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
					char valBuf[32];
					snprintf(valBuf, sizeof(valBuf), "◀ %s ▶", natVis->name);
					DrawLabelBold(ext, &painter, 10, focused ? 0xFFF06824u : 0xFF161A22u, valBuf, 692, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);

					if (natVis->upStat != 0 && natVis->downStat != 0) {
						char upBuf[16], dnBuf[16];
						snprintf(upBuf, sizeof(upBuf), "%s▲", sStatShort[natVis->upStat]);
						snprintf(dnBuf, sizeof(dnBuf), "%s▼", sStatShort[natVis->downStat]);
						DrawRoundedRectFill(&painter, 334, ry + 29, 44, 16, 3, 0xFFFFF1F3u);
						DrawRoundedRectBorder(&painter, 334, ry + 29, 44, 16, 3, 0xFFE62845u, 1);
						DrawLabelBold(ext, &painter, 7, 0xFFD92344u, upBuf, 356, ry + 37, mALIGN_HCENTER | mALIGN_VCENTER);
						DrawRoundedRectFill(&painter, 384, ry + 29, 44, 16, 3, 0xFFEEF5FFu);
						DrawRoundedRectBorder(&painter, 384, ry + 29, 44, 16, 3, 0xFF2F7CF6u, 1);
						DrawLabelBold(ext, &painter, 7, 0xFF2468D4u, dnBuf, 406, ry + 37, mALIGN_HCENTER | mALIGN_VCENTER);
						if (natIdx != origNatIdx) {
							DrawLabel(&painter, 7, 0xFFD97706u, "ミント適用中", 436, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
						}
					} else {
						DrawLabel(&painter, 7, 0xFF475569u, (natIdx != origNatIdx) ? "能力補正なし（ミント適用中）" : "能力補正なし", 334, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
					}
					if (natIdx != origNatIdx) {
						char origBuf[48];
						snprintf(origBuf, sizeof(origBuf), "本来: %s", sNatures[origNatIdx].name);
						DrawLabel(&painter, 7, 0xFF64748Bu, origBuf, 692, ry + 37, mALIGN_RIGHT | mALIGN_VCENTER);
					}
				} else if (r == 1) {
					const char* slotName = (pkt->abilitySlot == 2u) ? "隠れ特性(夢)" : ((pkt->abilitySlot == 1u) ? "通常特性 2" : "通常特性 1");
					char abBuf[32], valBuf[48];
					const char* abName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->ability, abBuf, sizeof(abBuf), "AB");
					DrawLabelBold(ext, &painter, 8, 0xFF475569u, "特性", 334, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
					DrawRoundedRectFill(&painter, 376, ry + 7, 78, 18, 4, pkt->abilitySlot == 2u ? 0xFFF6C038u : 0xFF1E9E76u);
					DrawLabelBold(ext, &painter, 7, pkt->abilitySlot == 2u ? 0xFF161A22u : 0xFFFFFFFFu, slotName, 415, ry + 16, mALIGN_HCENTER | mALIGN_VCENTER);

					snprintf(valBuf, sizeof(valBuf), "◀ %s ▶", abName);
					DrawLabelBoldFit(ext, &painter, 10, 7, 232, focused ? 0xFFF06824u : 0xFF161A22u, valBuf, 692, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);

					char candBuf[96], a0[24], a1[24], a2[24];
					const char* n0 = pkt->speciesAbilities[0] ? LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->speciesAbilities[0], a0, sizeof(a0), "AB") : "-";
					const char* n1 = pkt->speciesAbilities[1] ? LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->speciesAbilities[1], a1, sizeof(a1), "AB") : "-";
					const char* n2 = pkt->speciesAbilities[2] ? LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), pkt->speciesAbilities[2], a2, sizeof(a2), "AB") : "-";
					snprintf(candBuf, sizeof(candBuf), "候補: %s / %s / 夢:%s", n0, n1, n2);
					DrawLabelFit(&painter, 7, 6, 356, 0xFF64748Bu, candBuf, 334, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
				} else if (r == 2) {
					DrawLabelBold(ext, &painter, 8, 0xFF475569u, "性別", 334, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
					if (pkt->genderLocked) {
						const char* gText = (pkt->gender == 0x00u) ? "♂ オスのみ" : ((pkt->gender == 0xFEu) ? "♀ メスのみ" : "性別不明");
						DrawLabelBold(ext, &painter, 9, 0xFF475569u, gText, 606, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);
						DrawEditorLockedPill(ext, &painter, ext->canvas, 616, ry + 6, 76, 20);
						DrawLabel(&painter, 7, 0xFF64748Bu, "性別固定種・性別不明種のため変更不可", 334, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
					} else {
						bool isMale = (pkt->gender == 0x00u);
						DrawEditorMicroIcon(ext, &painter, ext->canvas,
							isMale ? POKE_UI_ICON_GENDER_M : POKE_UI_ICON_GENDER_F,
							576, ry + 9, isMale ? 0xFF2F7CF6u : 0xFFE84C78u, isMale ? "M" : "F");
						DrawLabelBold(ext, &painter, 10, isMale ? 0xFF2468D4u : 0xFFD83B68u,
							isMale ? "◀ オス ▶" : "◀ メス ▶", 692, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);
						DrawLabel(&painter, 7, 0xFF64748Bu, "色違い・隠れ性格・テラスタイプを保持したまま切替", 334, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
					}
				} else if (r == 3) {
					uint8_t bId = (pkt->ball < 28u) ? pkt->ball : 1u;
					const char* bName = sBallNames[bId];
					char valBuf[48];
					snprintf(valBuf, sizeof(valBuf), "◀ %s ▶", bName);
					DrawLabelBold(ext, &painter, 8, 0xFF475569u, "ボール", 334, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
					struct mImage* bImg = LoadCachedSprite(ext, POKE_SPRITE_BALL, bId);
					if (bImg) {
						BlitUiSprite(ext->canvas, bImg, 404, ry + 8);
					}
					DrawLabelBoldFit(ext, &painter, 10, 7, 260, focused ? 0xFFF06824u : 0xFF161A22u, valBuf, 692, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);
					DrawLabel(&painter, 7, 0xFF64748Bu, "モンスターボール〜プレシャスボール（28種・Xで初期化）", 334, ry + 37, mALIGN_LEFT | mALIGN_VCENTER);
				} else {
					char itBuf[32];
					const char* itName = (pkt->heldItem != 0)
						? LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), pkt->heldItem, itBuf, sizeof(itBuf), "ITEM")
						: "なし";
					DrawLabelBold(ext, &painter, 8, 0xFF475569u, "もちもの", 334, ry + 16, mALIGN_LEFT | mALIGN_VCENTER);
					if (pkt->heldItem != 0) {
						struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, pkt->heldItem);
						if (itemImg) {
							BlitUiSprite(ext->canvas, itemImg, 404, ry + 4);
						}
					}
					DrawLabelBoldFit(ext, &painter, 10, 7, 250,
						focused ? 0xFFF06824u : (pkt->heldItem != 0 ? 0xFF161A22u : 0xFF64748Bu),
						itName, 692, ry + 16, mALIGN_RIGHT | mALIGN_VCENTER);
					DrawUiChipGuide(&painter, "[A/左右/ZL] 所持品一覧から選択  [X] 外す", 334, ry + 38, 692, 0xFF475569u, 7, mALIGN_LEFT, NULL, NULL);
				}
			}
		} else {
			/* Tab 3: GIMMICK (Tera Type, Dynamax Lv 0/10, Gigantamax, Friendship) */
			for (unsigned r = 0; r < 4; ++r) {
				int ry = 118 + (int) r * 68;
				bool focused = (pkt->cursorRow == r);

				DrawRoundedRectFill(&painter, 320, ry, 382, 60, 5, focused ? 0xFFFFFFFFu : 0xFFF3F6FAu);
				DrawRoundedRectBorder(&painter, 320, ry, 382, 60, 5, focused ? 0xFFF06824u : 0xFFCBD5E1u, focused ? 2 : 1);
				if (focused) {
					DrawBox(&painter, 320, ry + 2, 5, 56, 0xFFF06824u, 0, 0);
				}

				if (r == 0) {
					uint8_t teraIdx = (pkt->teraType >= 1u && pkt->teraType <= 20u) ? pkt->teraType : 10u;
					DrawGimmickIconSprite(ext, &painter, ext->canvas, 5u, 332, ry + 8);
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, "テラスタイプ", 362, ry + 20, mALIGN_LEFT | mALIGN_VCENTER);
					if (pkt->teraLocked) {
						DrawEditorTypeCapsule(ext, &painter, ext->canvas, 530, ry + 10, 76, teraIdx);
						DrawEditorLockedPill(ext, &painter, ext->canvas, 614, ry + 10, 76, 20);
						DrawLabel(&painter, 7, 0xFF64748Bu, "種族固有の強制テラスタイプのため変更不可", 334, ry + 45, mALIGN_LEFT | mALIGN_VCENTER);
					} else {
						DrawLabelBold(ext, &painter, 9, focused ? 0xFFF06824u : 0xFF64748Bu, "◀", 574, ry + 20, mALIGN_RIGHT | mALIGN_VCENTER);
						DrawEditorTypeCapsule(ext, &painter, ext->canvas, 582, ry + 10, 86, teraIdx);
						DrawLabelBold(ext, &painter, 9, focused ? 0xFFF06824u : 0xFF64748Bu, "▶", 674, ry + 20, mALIGN_LEFT | mALIGN_VCENTER);
						DrawLabel(&painter, 7, 0xFF64748Bu, "標準18タイプから選択（Xで基本タイプへ戻す）", 334, ry + 45, mALIGN_LEFT | mALIGN_VCENTER);
					}
				} else if (r == 1) {
					bool dMax = (pkt->dynamaxLevel >= 10u);
					DrawGimmickIconSprite(ext, &painter, ext->canvas, 4u, 332, ry + 8);
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, "ダイマックスLv", 362, ry + 20, mALIGN_LEFT | mALIGN_VCENTER);
					DrawRoundedRectFill(&painter, 526, ry + 9, 76, 22, 4, !dMax ? 0xFF1E9E76u : 0xFFE2E8F0u);
					DrawRoundedRectBorder(&painter, 526, ry + 9, 76, 22, 4, !dMax ? 0xFF116349u : 0xFF94A3B8u, 1);
					DrawLabelBold(ext, &painter, 7, !dMax ? 0xFFFFFFFFu : 0xFF64748Bu, "0 (OFF)", 564, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
					DrawRoundedRectFill(&painter, 610, ry + 9, 80, 22, 4, dMax ? 0xFFF6C038u : 0xFFE2E8F0u);
					DrawRoundedRectBorder(&painter, 610, ry + 9, 80, 22, 4, dMax ? 0xFFC57B00u : 0xFF94A3B8u, 1);
					DrawLabelBold(ext, &painter, 7, dMax ? 0xFF161A22u : 0xFF64748Bu, "10 (MAX)", 650, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
					DrawLabel(&painter, 7, 0xFF64748Bu, "0 または 10 の2値切替（X/START でも即切替）", 334, ry + 45, mALIGN_LEFT | mALIGN_VCENTER);
				} else if (r == 2) {
					bool gMax = (pkt->gmaxFactor != 0);
					DrawGimmickIconSprite(ext, &painter, ext->canvas, 4u, 332, ry + 8);
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, "キョダイマックス", 362, ry + 20, mALIGN_LEFT | mALIGN_VCENTER);
					DrawRoundedRectFill(&painter, 526, ry + 9, 76, 22, 4, !gMax ? 0xFF1E9E76u : 0xFFE2E8F0u);
					DrawRoundedRectBorder(&painter, 526, ry + 9, 76, 22, 4, !gMax ? 0xFF116349u : 0xFF94A3B8u, 1);
					DrawLabelBold(ext, &painter, 7, !gMax ? 0xFFFFFFFFu : 0xFF64748Bu, "OFF", 564, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
					DrawRoundedRectFill(&painter, 610, ry + 9, 80, 22, 4, gMax ? 0xFFF6C038u : 0xFFE2E8F0u);
					DrawRoundedRectBorder(&painter, 610, ry + 9, 80, 22, 4, gMax ? 0xFFC57B00u : 0xFF94A3B8u, 1);
					DrawLabelBold(ext, &painter, 7, gMax ? 0xFF161A22u : 0xFF64748Bu, "ON", 650, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
					DrawLabel(&painter, 7, 0xFF64748Bu, "キョダイマックス個体の有効 / 無効を切替", 334, ry + 45, mALIGN_LEFT | mALIGN_VCENTER);
				} else {
					DrawEditorMicroIcon(ext, &painter, ext->canvas, POKE_UI_ICON_HEART, 336, ry + 13, 0xFFE84C78u, "H");
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, "なつき度", 358, ry + 20, mALIGN_LEFT | mALIGN_VCENTER);
					DrawEditorMeterBar(ext, &painter, ext->canvas, POKE_UI_STAT_BAR_FRAME, 438, ry + 13, 136, 14,
						pkt->friendship, 255u, (pkt->friendship == 255u) ? 0xFFF6C038u : 0xFFE84C78u);
					char frBuf[24];
					snprintf(frBuf, sizeof(frBuf), "◀ %u / 255 ▶", (unsigned) pkt->friendship);
					DrawLabelBold(ext, &painter, 8, focused ? 0xFFF06824u : 0xFF161A22u, frBuf, 692, ry + 20, mALIGN_RIGHT | mALIGN_VCENTER);
					DrawLabel(&painter, 7, 0xFF64748Bu, "おんがえし(255) / やつあたり(0) 対応（Xで 0↔255）", 334, ry + 45, mALIGN_LEFT | mALIGN_VCENTER);
				}
			}
		}
	}

	/* Status / Contextual Hint Strip (x=320..702, y=410..436) */
	if (pkt->statusUtf8[0] != 0) {
		bool isWarn = (pkt->statusCode != 0);
		DrawRoundedRectFill(&painter, 320, 410, 382, 26, 4, isWarn ? 0xFFFFF4CCu : 0xFFE3F7EEu);
		DrawRoundedRectBorder(&painter, 320, 410, 382, 26, 4, isWarn ? 0xFFD97706u : 0xFF1E9E76u, 1);
		DrawLabelBoldFit(ext, &painter, 8, 6, 364, isWarn ? 0xFF6B3E00u : 0xFF0E5A42u, (const char*) pkt->statusUtf8, 330, 423, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		const char* hint = inItemPicker
			? "[X] 分類切替  [L/R] ページ送り  [A] 装備決定"
			: ((activeTab == POKE_STATUS_TAB_EV)
				? "[A] 0/最大即切替  [X] 32/32/2 プリセット  [SEL] クリア"
				: ((activeTab == POKE_STATUS_TAB_IV_LV)
					? "固定モード解除はオプション画面の CUSTOM タブから切替可能"
					: ((activeTab == POKE_STATUS_TAB_TRAITS)
						? "[ZL] どのタブからでももちもの選択  [ZR] 技編集へ切替"
						: "[X] ダイマックス 0/10・なつき度 0↔255 即切替")));
		DrawRoundedRectFill(&painter, 320, 410, 382, 26, 4, 0xFF1B2230u);
		DrawRoundedRectBorder(&painter, 320, 410, 382, 26, 4, 0xFF1E9E76u, 1);
		if (hint[0] == '[') {
			DrawUiChipGuide(&painter, hint, 328, 423, 696, 0xFFE2E8F0u, 7, mALIGN_LEFT, NULL, NULL);
		} else {
			DrawLabelFit(&painter, 7, 6, 364, 0xFFE2E8F0u, hint, 330, 423, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}

	/* Unified High-Contrast Controller Button-Chip Footer (y=454..480) */
	const char* footer = inItemPicker
		? "[十字]選択 [L/R]ページ [X]分類 [SEL]外す [A]決定 [B/ZL]戻る"
		: ((activeTab == POKE_STATUS_TAB_EV)
			? (pkt->draftDirty ? "[L/R]タブ [十字]調整 [A]最大/0 [X]振分 [Y]個体 [ZL]道具 [ZR]技 [START]図鑑 [B]確定/破棄"
			                   : "[L/R]タブ [十字]調整 [A]最大/0 [X]振分 [Y]個体 [ZL]道具 [ZR]技 [START]図鑑 [B]終了")
			: ((activeTab == POKE_STATUS_TAB_IV_LV)
				? (pkt->draftDirty ? "[L/R]タブ [十字]調整 [X]6V/Lv50 [A]0↔31 [Y]個体 [ZL]道具 [ZR]技 [START]図鑑 [B]確定/破棄"
				                   : "[L/R]タブ [十字]調整 [X]6V/Lv50 [A]0↔31 [Y]個体 [ZL]道具 [ZR]技 [START]図鑑 [B]終了")
				: ((activeTab == POKE_STATUS_TAB_TRAITS)
					? (pkt->draftDirty ? "[L/R]タブ [十字/A]変更 [X]既定 [Y]個体 [ZL]道具 [ZR]技 [START]図鑑 [B]確定/破棄"
					                   : "[L/R]タブ [十字/A]変更 [X]既定 [Y]個体 [ZL]道具 [ZR]技 [START]図鑑 [B]終了")
					: (pkt->draftDirty ? "[L/R]タブ [十字]変更 [X]0↔10/255 [Y]個体 [ZL]道具 [ZR]技 [START]図鑑 [B]確定/破棄"
					                   : "[L/R]タブ [十字]変更 [X]0↔10/255 [Y]個体 [ZL]道具 [ZR]技 [START]図鑑 [B]終了"))));
	DrawUiChipGuide(&painter, footer, 12, 467, 708, 0xFFE2E8F0u, 7, mALIGN_LEFT, NULL, NULL);

	if (pkt->billingDialog != 0) {
		DrawEditorBillingModal(ext, &painter, "ステータス変更の確認",
			pkt->pendingBpCost, pkt->rawBpCost, pkt->playerBp, pkt->billingCursor, pkt->editFreeFlag,
			pkt->statePendingBp, pkt->movePendingBp, pkt->dirtyScopeMask, false);
	}
}

/*
 * Draws one SwSh-style 2-zone slanted Active Move Slot Card (274x62) inside
 * the HPT4 left pane: pastel type-tinted body + auto-fit Bold move name on
 * Row 1 + full [icon + JP type] capsule, 24x16 category sprite, and power/acc
 * on Row 2, separated by a `/` diagonal cut from the obsidian PP cap on right.
 */
static void DrawEditorMoveSlotCard(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaMoveSlotView* s, const struct PoketopiaNameTable* mvTable,
	unsigned slotIndex, int x, int y, bool isFocused, bool inCandidates, bool isSwapSrc) {
	const int w = 274;
	const int h = 62;
	bool activeCursor = (isFocused && !inCandidates);
	bool targetCursor = (isFocused && inCandidates);
	bool disallowedBonus = (s->move != 0u && (s->flags & POKE_MOVE_SLOT_FLAG_DISALLOWED_BONUS) != 0u);

	if (s->move == 0) {
		DrawRoundedRectFill(p, x, y, w, h, 6, activeCursor ? 0xFFFFFFFFu : (targetCursor ? 0xFFFFF8DFu : 0xFFE8EEF5u));
		DrawRoundedRectBorder(p, x, y, w, h, 6,
			isSwapSrc ? 0xFFF6C038u : (activeCursor ? 0xFFF06824u : (targetCursor ? 0xFFD97706u : 0xFF94A3B8u)),
			(activeCursor || targetCursor || isSwapSrc) ? 2 : 1);
		char emptyBuf[40];
		snprintf(emptyBuf, sizeof(emptyBuf), "枠%u  --- 空きスロット ---", slotIndex + 1u);
		DrawLabelBold(ext, p, 8, 0xFF64748Bu, emptyBuf, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		return;
	}

	uint8_t tIdx = (s->type >= 1u && s->type <= 20u) ? s->type : 10u;
	uint32_t washCol = isSwapSrc
		? 0xFFFFF4CCu
		: TintColorTowardWhite(sTypes[tIdx].bg, activeCursor ? 86u : 80u);
	uint32_t capCol = (s->pp == 0u) ? 0xFF7F1D1Du : 0xFF161A22u;

	/* 2-zone scanline body split along `/` from top x=204 to bottom x=188 */
	for (int row = 2; row < h - 2; ++row) {
		int d = (row < h - 1 - row) ? row : (h - 1 - row);
		int ins = (d <= 2) ? 3 : ((d == 3) ? 1 : 0);
		int lx = x + ins;
		int rx = x + w - 1 - ins;
		int slashX = x + 204 - (row * 16) / (h - 1);
		if (slashX > lx) {
			DrawBox(p, lx, y + row, slashX - lx, 1, washCol, 0, 0);
		}
		if (rx >= slashX) {
			DrawBox(p, slashX, y + row, rx - slashX + 1, 1, capCol, 0, 0);
		}
	}

	/* Author-drawn slanted card chassis overlay (with code-drawn fallback) */
	struct mImage* frm = LoadUiSprite(ext, activeCursor ? POKE_UI_MOVE_SLOT_FOCUS : POKE_UI_MOVE_SLOT_CARD);
	if (frm) {
		BlitUiSprite(frameImg, frm, x, y);
		if (isSwapSrc || targetCursor) {
			DrawRoundedRectBorder(p, x, y, w, h, 6, 0xFFF6C038u, 2);
		}
	} else {
		DrawRoundedRectBorder(p, x, y, w, h, 6,
			isSwapSrc ? 0xFFF6C038u : (activeCursor ? 0xFFF06824u : (targetCursor ? 0xFFD97706u : 0xFF161A22u)),
			(activeCursor || targetCursor || isSwapSrc) ? 2 : 1);
	}

	/* Disallowed bonus move warning tint + CVD-safe bold red outer frame with inner focus ring. */
	if (disallowedBonus) {
		DrawRoundedRectFill(p, x + 2, y + 2, w - 4, h - 4, 5, 0x2EC82838u);
		DrawRoundedRectBorder(p, x, y, w, h, 6, 0xFFE84855u, 2);
		if (activeCursor || targetCursor || isSwapSrc) {
			DrawRoundedRectBorder(p, x + 2, y + 2, w - 4, h - 4, 4,
				(isSwapSrc || targetCursor) ? 0xFFF6C038u : 0xFFFFFFFFu, 1);
		}
	}

	/* Row 1: Slot index tag (1..4) + Auto-Fit Bold Japanese Move Name (+ optional 無効 chip) */
	char idxBuf[4];
	snprintf(idxBuf, sizeof(idxBuf), "%u", slotIndex + 1u);
	DrawRoundedRectFill(p, x + 6, y + 7, 15, 15, 3,
		activeCursor ? 0xFFF06824u : (targetCursor || isSwapSrc ? 0xFFF6C038u : 0xFF161A22u));
	DrawLabelBold(ext, p, 6, (targetCursor || isSwapSrc) ? 0xFF161A22u : 0xFFFFFFFFu, idxBuf, x + 13, y + 14, mALIGN_HCENTER | mALIGN_VCENTER);

	char mvBuf[32];
	const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), s->move, mvBuf, sizeof(mvBuf), "MV");
	DrawLabelBoldFit(ext, p, 9, 6, disallowedBonus ? 128 : 168, 0xFF161A22u, mvName, x + 26, y + 15, mALIGN_LEFT | mALIGN_VCENTER);
	if (disallowedBonus) {
		DrawRoundedRectFill(p, x + 158, y + 6, 34, 16, 3, 0xFFC82838u);
		DrawRoundedRectBorder(p, x + 158, y + 6, 34, 16, 3, 0xFFFF6B6Bu, 1);
		DrawLabelBoldFit(ext, p, 6, 5, 28, 0xFFFFFFFFu, "無効", x + 175, y + 14, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Row 2: [Icon + JP Type] Capsule + 24x16 Category Sprite + Power/Accuracy */
	DrawEditorTypeCapsule(ext, p, frameImg, x + 6, y + 34, 72, tIdx);
	DrawCategoryIconSprite(ext, p, frameImg, s->category, x + 82, y + 36);
	char powStr[8], accStr[8], metaBuf[32];
	if (s->power > 1u) {
		snprintf(powStr, sizeof(powStr), "%u", (unsigned) s->power);
	} else {
		snprintf(powStr, sizeof(powStr), "--");
	}
	if (s->accuracy > 0u) {
		snprintf(accStr, sizeof(accStr), "%u", (unsigned) s->accuracy);
	} else {
		snprintf(accStr, sizeof(accStr), "--");
	}
	snprintf(metaBuf, sizeof(metaBuf), "威%s 命%s", powStr, accStr);
	DrawLabel(p, 7, 0xFF334155u, metaBuf, x + 110, y + 44, mALIGN_LEFT | mALIGN_VCENTER);

	/* Right Obsidian PP Cap + Gold MAX badge */
	char ppBuf[16];
	snprintf(ppBuf, sizeof(ppBuf), "%u/%u", (unsigned) s->pp, (unsigned) s->maxPp);
	if (s->ppBonus >= 3u) {
		DrawLabelBold(ext, p, 9, 0xFFFFFFFFu, ppBuf, x + 236, y + 22, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawRoundedRectFill(p, x + 216, y + 37, 40, 15, 3, 0xFFF6C038u);
		DrawRoundedRectBorder(p, x + 216, y + 37, 40, 15, 3, 0xFFC57B00u, 1);
		DrawLabelBold(ext, p, 6, 0xFF161A22u, "MAX", x + 236, y + 44, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		DrawLabelBold(ext, p, 9, 0xFFFFFFFFu, ppBuf, x + 236, y + 31, mALIGN_HCENTER | mALIGN_VCENTER);
	}
}

/*
 * Returns the UTF-8 byte length of the codepoint starting at *s (1..4).
 */
static size_t Utf8StepBytes(const char* s) {
	unsigned char c = (unsigned char) s[0];
	if (c < 0x80u) {
		return 1u;
	}
	if ((c & 0xE0u) == 0xC0u && s[1]) {
		return 2u;
	}
	if ((c & 0xF0u) == 0xE0u && s[1] && s[2]) {
		return 3u;
	}
	if ((c & 0xF8u) == 0xF0u && s[1] && s[2] && s[3]) {
		return 4u;
	}
	return 1u;
}

/*
 * Returns true if the UTF-8 codepoint at s is a Japanese closing punctuation
 * mark that should stay attached to the end of the current line when possible.
 */
static bool IsJapaneseLineEndPunct(const char* s) {
	static const char* const sPuncts[] = { "。", "、", "）", "・", "」", "』" };
	for (size_t i = 0; i < sizeof(sPuncts) / sizeof(sPuncts[0]); ++i) {
		size_t plen = strlen(sPuncts[i]);
		if (strncmp(s, sPuncts[i], plen) == 0) {
			return true;
		}
	}
	return false;
}

/*
 * One laid-out visual row inside the HPT4 Champions Move Detail specification box.
 * Supports 2-tier layout (Core Effect + "細かい仕様・条件" hanging-indent bullets)
 * and automatic pagination with zero ellipsis truncation.
 */
enum DetailLineKind {
	DETAIL_LINE_PRIMARY = 0,
	DETAIL_LINE_DIVIDER = 1,
	DETAIL_LINE_BULLET_FIRST = 2,
	DETAIL_LINE_BULLET_CONT = 3,
};

struct DetailLayoutLine {
	uint8_t kind;
	char text[256];
};

/*
 * Wraps one UTF-8 paragraph into `outLines[*ioCount .. maxOut)` using FreeType
 * glyph metrics with Japanese closing-punctuation kinsoku slack. Never splits
 * mid-codepoint and never drops text when `maxOut` has room.
 */
static void AppendWrappedDetailLines(
	struct mPainter* p, int pt, const char* text, int maxW,
	uint8_t firstKind, uint8_t contKind,
	struct DetailLayoutLine* outLines, int* ioCount, int maxOut) {
	if (!p || !text || !text[0] || maxW <= 0 || !outLines || !ioCount) {
		return;
	}
	const char* cur = text;
	bool first = true;

	while (*cur && *ioCount < maxOut) {
		char lineBuf[256];
		size_t used = 0;
		const char* scan = cur;

		while (*scan) {
			if (*scan == '\n') {
				scan++;
				break;
			}
			size_t step = Utf8StepBytes(scan);
			if (used + step + 1u >= sizeof(lineBuf)) {
				break;
			}

			char trial[256];
			memcpy(trial, lineBuf, used);
			memcpy(trial + used, scan, step);
			trial[used + step] = '\0';

			int limit = maxW;
			if (used > 0 && IsJapaneseLineEndPunct(scan)) {
				limit = maxW + 10;
			}
			if (TextWidthPx(p, pt, trial) > limit && used > 0) {
				break;
			}
			memcpy(lineBuf + used, scan, step);
			used += step;
			scan += step;
		}

		if (used == 0 && *scan) {
			size_t step = Utf8StepBytes(scan);
			if (step < sizeof(lineBuf)) {
				memcpy(lineBuf, scan, step);
				used = step;
				scan += step;
			}
		}

		lineBuf[used] = '\0';
		struct DetailLayoutLine* dst = &outLines[*ioCount];
		dst->kind = first ? firstKind : contKind;
		memcpy(dst->text, lineBuf, used + 1u);
		(*ioCount)++;
		first = false;
		cur = scan;
	}
}

/*
 * Draws one auto-sized Champions move-property tag pill inside [minX..maxX]
 * with clean 2-row flow wrapping.
 */
static void DrawMoveDetailTagPill(
	struct GBAPoketopiaExt* ext, struct mPainter* p,
	int* ioX, int* ioY, int minX, int maxX, int maxRows, int* ioRow,
	uint32_t bg, uint32_t border, uint32_t fg, const char* label) {
	if (!label || !label[0] || *ioRow >= maxRows) {
		return;
	}
	int w = TextWidthPxBold(ext, p, 7, label) + 14;
	if (w < 32) {
		w = 32;
	}
	if (*ioX + w > maxX) {
		if (*ioRow + 1 >= maxRows) {
			return;
		}
		(*ioRow)++;
		*ioX = minX;
		*ioY += 23;
	}
	DrawRoundedRectFill(p, *ioX, *ioY, w, 19, 4, bg);
	DrawRoundedRectBorder(p, *ioX, *ioY, w, 19, 4, border, 1);
	DrawLabelBold(ext, p, 7, fg, label, *ioX + w / 2, *ioY + 9, mALIGN_HCENTER | mALIGN_VCENTER);
	*ioX += w + 6;
}

/*
 * Renders the Pokemon Champions-style Move Detail Modal over HPT4 when
 * pkt->detailOpen != 0, showing exact power/accuracy/PP/target, explicit
 * contact judgment, live STAB badge, competitive property tags, a 2-tier
 * structured effect specification (Core Effect + "細かい仕様・条件" hanging-indent
 * bullets), and automatic [左右] page splitting whenever a long move exceeds
 * one screen so zero text is ever truncated.
 */
static void DrawEditorMoveDetailModal(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaMoveEditorPacket* pkt,
	const struct PoketopiaAssetStore* store,
	const struct PoketopiaNameTable* mvTable) {
	if (!pkt || pkt->detailOpen == 0) {
		return;
	}

	bool inCandidates = (pkt->pane == POKE_MOVE_PANE_CANDIDATES);
	uint16_t moveId = 0;
	uint16_t power = 0;
	uint8_t typeId = 0;
	uint8_t category = 0;
	uint8_t accuracy = 0;
	int8_t priority = 0;
	uint8_t curPp = 0;
	uint8_t maxPp = 0;
	uint8_t ppBonus = 0;
	uint8_t basePp = 0;

	/* Extract focused move metadata from either Candidates or Slots pane. */
	if (inCandidates) {
		if (pkt->candidateCursor < pkt->candidateScroll) {
			return;
		}
		unsigned rel = (unsigned) (pkt->candidateCursor - pkt->candidateScroll);
		if (rel >= pkt->candidateVisibleCount || rel >= POKE_MOVE_VISIBLE) {
			return;
		}
		const struct PoketopiaMoveCandidateView* c = &pkt->visibleCandidates[rel];
		if (c->move == 0) {
			return;
		}
		moveId = c->move;
		power = c->power;
		typeId = c->type;
		category = c->category;
		accuracy = c->accuracy;
		priority = c->priority;
		basePp = c->basePp;
		if ((pkt->balanceModeMask & POKE_BALANCE_MASK_CHAMPIONS) != 0u) {
			maxPp = basePp;
		} else {
			maxPp = (basePp <= 1u) ? basePp : (uint8_t) ((basePp * 8u) / 5u);
		}
	} else {
		if (pkt->slotCursor >= 4u) {
			return;
		}
		const struct PoketopiaMoveSlotView* s = &pkt->moveSlots[pkt->slotCursor];
		if (s->move == 0) {
			return;
		}
		moveId = s->move;
		power = s->power;
		typeId = s->type;
		category = s->category;
		accuracy = s->accuracy;
		priority = s->priority;
		curPp = s->pp;
		maxPp = s->maxPp;
		ppBonus = s->ppBonus;
	}

	uint8_t tIdx = (typeId >= 1u && typeId <= 20u) ? typeId : 10u;
	const struct PoketopiaMoveDetailEntry* detail = ResolveEffectiveMoveDetail(store, moveId, pkt->balanceModeMask);

	/* Semi-transparent dark stadium veil */
	DrawBox(p, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xAC0B101Au, 0, 0);

	/* Spacious Centered Stadium Data Lab Modal Frame (608x412 at x=56, y=34) */
	const int dx = 56, dy = 34, dw = 608, dh = 412;
	DrawRoundedRectFill(p, dx + 4, dy + 5, dw, dh, 10, 0x9905070Cu);
	DrawRoundedRectFill(p, dx, dy, dw, dh, 10, 0xFFF3F6F9u);
	DrawRoundedRectBorder(p, dx, dy, dw, dh, 10, 0xFF161A22u, 3);

	/* 1. Top Obsidian Header Bar (h=50) with Move-Type Accent Slab */
	DrawBox(p, dx + 3, dy + 3, dw - 6, 50, 0xFF161A22u, 0, 0);
	DrawSlantedSlab(p, dx + 3, dy + 3, 22, 50, 0, -10, sTypes[tIdx].bg, 0, 0);
	DrawBox(p, dx + 3, dy + 51, (dw - 6) / 2, 2, sTypes[tIdx].bg, 0, 0);
	DrawBox(p, dx + 3 + (dw - 6) / 2, dy + 51, (dw - 6) - (dw - 6) / 2, 2, 0xFF1E9E76u, 0, 0);

	char mvBuf[32];
	const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), moveId, mvBuf, sizeof(mvBuf), "MV");
	DrawLabelBoldFit(ext, p, 13, 9, 254, 0xFFFFFFFFu, mvName, dx + 32, dy + 28, mALIGN_LEFT | mALIGN_VCENTER);

	/* Type Capsule + Category Pill + Priority Badge */
	DrawEditorTypeCapsule(ext, p, frameImg, dx + 294, dy + 18, 88, tIdx);

	const char* catName = (category == 1u) ? "物理" : ((category == 2u) ? "特殊" : "変化");
	uint32_t catBorder = (category == 1u) ? 0xFFF06824u : ((category == 2u) ? 0xFF60A5FAu : 0xFF94A3B8u);
	DrawRoundedRectFill(p, dx + 390, dy + 15, 82, 26, 5, 0xFF232B3Cu);
	DrawRoundedRectBorder(p, dx + 390, dy + 15, 82, 26, 5, catBorder, 1);
	DrawCategoryIconSprite(ext, p, frameImg, category, dx + 397, dy + 20);
	DrawLabelBold(ext, p, 8, 0xFFFFFFFFu, catName, dx + 446, dy + 28, mALIGN_HCENTER | mALIGN_VCENTER);

	char prioBuf[24];
	uint32_t prioBg = 0xFF232B3Cu;
	uint32_t prioBd = 0xFF475569u;
	uint32_t prioFg = 0xFFCBD5E1u;
	if (priority > 0) {
		snprintf(prioBuf, sizeof(prioBuf), "優先度 +%d", (int) priority);
		prioBg = 0xFF0F2E26u;
		prioBd = 0xFF4AD4A6u;
		prioFg = 0xFF4AD4A6u;
	} else if (priority < 0) {
		snprintf(prioBuf, sizeof(prioBuf), "優先度 %d", (int) priority);
		prioBg = 0xFF231B38u;
		prioBd = 0xFFA78BFAu;
		prioFg = 0xFFC4B5FDu;
	} else {
		snprintf(prioBuf, sizeof(prioBuf), "優先度 0");
	}
	DrawRoundedRectFill(p, dx + 480, dy + 15, 112, 26, 5, prioBg);
	DrawRoundedRectBorder(p, dx + 480, dy + 15, 112, 26, 5, prioBd, 1);
	DrawLabelBold(ext, p, 8, prioFg, prioBuf, dx + 536, dy + 28, mALIGN_HCENTER | mALIGN_VCENTER);

	/* 2. 4-Column Core Combat Spec Strip (Power / Accuracy / PP / Target) */
	const int specY = dy + 61;
	const int specH = 49;
	const int colX[4] = { dx + 16, dx + 144, dx + 272, dx + 442 };
	const int colW[4] = { 120, 120, 162, 150 };
	static const char* const sSpecTitles[4] = { "威力", "命中", "PP", "対象" };
	static const uint32_t sSpecAccents[4] = { 0xFFE62845u, 0xFF2563EBu, 0xFF1E9E76u, 0xFF475569u };

	for (int c = 0; c < 4; ++c) {
		DrawRoundedRectFill(p, colX[c], specY, colW[c], specH, 5, 0xFFFFFFFFu);
		DrawBox(p, colX[c] + 1, specY + 1, colW[c] - 2, 3, sSpecAccents[c], 0, 0);
		DrawRoundedRectBorder(p, colX[c], specY, colW[c], specH, 5, 0xFFCBD5E1u, 1);
		DrawLabelBold(ext, p, 7, 0xFF64748Bu, sSpecTitles[c], colX[c] + colW[c] / 2, specY + 14, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Col 0: Power */
	if (power > 1u) {
		char powBuf[16];
		snprintf(powBuf, sizeof(powBuf), "%u", (unsigned) power);
		DrawLabelBold(ext, p, 12, 0xFF161A22u, powBuf, colX[0] + colW[0] / 2, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (category == 3u) {
		DrawLabelBold(ext, p, 11, 0xFF94A3B8u, "—", colX[0] + colW[0] / 2, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		DrawLabelBold(ext, p, 10, 0xFFB45309u, "変動", colX[0] + colW[0] / 2, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Col 1: Accuracy */
	if (accuracy > 0u) {
		char accBuf[16];
		snprintf(accBuf, sizeof(accBuf), "%u%%", (unsigned) accuracy);
		DrawLabelBold(ext, p, 12, 0xFF161A22u, accBuf, colX[1] + colW[1] / 2, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (category == 3u) {
		DrawLabelBold(ext, p, 11, 0xFF94A3B8u, "—", colX[1] + colW[1] / 2, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		DrawLabelBold(ext, p, 11, 0xFF0E7C5Bu, "必中", colX[1] + colW[1] / 2, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Col 2: PP (Current/Max + MAX badge in Slots; Base & PP-Max in Candidates) */
	if (!inCandidates) {
		char ppBuf[20];
		snprintf(ppBuf, sizeof(ppBuf), "%u / %u", (unsigned) curPp, (unsigned) maxPp);
		if (ppBonus >= 3u) {
			DrawLabelBold(ext, p, 11, 0xFF161A22u, ppBuf, colX[2] + 56, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawRoundedRectFill(p, colX[2] + 110, specY + 25, 40, 18, 3, 0xFFF6C038u);
			DrawRoundedRectBorder(p, colX[2] + 110, specY + 25, 40, 18, 3, 0xFFC57B00u, 1);
			DrawLabelBold(ext, p, 6, 0xFF161A22u, "MAX", colX[2] + 130, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawLabelBold(ext, p, 12, 0xFF161A22u, ppBuf, colX[2] + colW[2] / 2, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	} else {
		char ppBuf[28];
		if ((pkt->balanceModeMask & POKE_BALANCE_MASK_CHAMPIONS) != 0u) {
			snprintf(ppBuf, sizeof(ppBuf), "%u", (unsigned) basePp);
		} else {
			snprintf(ppBuf, sizeof(ppBuf), "%u (最大 %u)", (unsigned) basePp, (unsigned) maxPp);
		}
		DrawLabelBoldFit(ext, p, 10, 8, colW[2] - 12, 0xFF161A22u, ppBuf, colX[2] + colW[2] / 2, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Col 3: Target Scope */
	const char* targetLabel = (detail && detail->target) ? detail->target : "—";
	DrawLabelBoldFit(ext, p, 10, 7, colW[3] - 12, 0xFF161A22u, targetLabel, colX[3] + colW[3] / 2, specY + 34, mALIGN_HCENTER | mALIGN_VCENTER);

	/* 3. Contact Judgment + Live STAB + Competitive Property Tags Strip (1..2 rows) */
	int tagX = dx + 16;
	int tagY = dy + 118;
	int tagRow = 0;
	const int tagMaxX = dx + dw - 16;

	if (detail) {
		if (detail->contact == 1u) {
			DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 16, tagMaxX, 2, &tagRow,
				0xFFFFE4E8u, 0xFFE62845u, 0xFF9E162Bu, "直接攻撃 (接触)");
		} else if (detail->contact == 0u) {
			DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 16, tagMaxX, 2, &tagRow,
				0xFFE8F1FBu, 0xFF3B82F6u, 0xFF1E40AFu, "非接触");
		} else {
			DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 16, tagMaxX, 2, &tagRow,
				0xFFE2E8F0u, 0xFF94A3B8u, 0xFF475569u, "接触なし");
		}
	}

	/* Live STAB indicator for the currently edited Pokemon (damaging moves only) */
	if (category != 3u && pkt->species != 0) {
		bool nativeStab = (typeId == pkt->type1 || typeId == pkt->type2);
		bool teraStab = (pkt->teraType >= 1u && pkt->teraType <= 19u && typeId == pkt->teraType);
		if (nativeStab && teraStab) {
			DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 16, tagMaxX, 2, &tagRow,
				0xFFE3F7EEu, 0xFF1E9E76u, 0xFF0E5A42u, "タイプ一致 (テラス時×2.0)");
		} else if (nativeStab) {
			DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 16, tagMaxX, 2, &tagRow,
				0xFFE3F7EEu, 0xFF1E9E76u, 0xFF0E5A42u, "タイプ一致 ×1.5");
		} else if (teraStab) {
			DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 16, tagMaxX, 2, &tagRow,
				0xFFE0F7FAu, 0xFF0891B2u, 0xFF155E75u, "テラス一致 ×1.5");
		}
	}

	/* Pipe-delimited battle property tags from moves_detail.tsv */
	if (detail && detail->tags && detail->tags[0]) {
		const char* s = detail->tags;
		while (*s) {
			const char* sep = strchr(s, '|');
			size_t tlen = sep ? (size_t) (sep - s) : strlen(s);
			if (tlen > 0 && tlen < 48u) {
				char tagBuf[48];
				memcpy(tagBuf, s, tlen);
				tagBuf[tlen] = '\0';

				uint32_t bg = 0xFF1B2230u;
				uint32_t bd = 0xFF4AD4A6u;
				uint32_t fg = 0xFFEAF7EEu;
				if (strstr(tagBuf, "急所")) {
					bg = 0xFFFFF4CCu; bd = 0xFFD97706u; fg = 0xFF78350Fu;
				} else if (strstr(tagBuf, "反動")) {
					bg = 0xFFFFEDE6u; bd = 0xFFEA580Cu; fg = 0xFF9A3412u;
				} else if (strstr(tagBuf, "吸収") || strstr(tagBuf, "回復")) {
					bg = 0xFFE3F7EEu; bd = 0xFF1E9E76u; fg = 0xFF0E5A42u;
				} else if (strstr(tagBuf, "貫通") || strstr(tagBuf, "特性無視")) {
					bg = 0xFFF3E8FFu; bd = 0xFF7C3AEDu; fg = 0xFF5B21B6u;
				}
				DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 16, tagMaxX, 2, &tagRow, bg, bd, fg, tagBuf);
			}
			if (!sep) {
				break;
			}
			s = sep + 1;
		}
	}

	/* 4. 2-Tier Concrete Champions Effect Specification Box w/ Auto-Pagination */
	int effY = (tagRow > 0) ? (dy + 168) : (dy + 145);
	int effH = (dy + dh - 36) - effY;
	const int effX = dx + 16;
	const int effW = dw - 32;
	DrawRoundedRectFill(p, effX, effY, effW, effH, 6, 0xFFFFFFFFu);
	DrawRoundedRectBorder(p, effX, effY, effW, effH, 6, 0xFFCBD5E1u, 1);
	DrawBox(p, effX + 1, effY + 2, 5, effH - 4, 0xFF1E9E76u, 0, 0);

	const char* effectText = (detail && detail->effect && detail->effect[0])
		? detail->effect
		: "わざ詳細データ（moves_detail.tsv）が未読込のため、基本スペックのみ表示しています。";
	bool hasNotes = (detail && detail->notes && detail->notes[0]);

	/* Measure and pack lines using 9pt for rich 2-tier moves and crisp 10pt for simple moves. */
	int fontPt = hasNotes ? 9 : 10;
	int lineH = hasNotes ? 19 : 23;
	int primaryMaxW = effW - 38;
	int bulletMaxW = effW - 50;
	struct DetailLayoutLine lines[32];
	int totalLines = 0;

	AppendWrappedDetailLines(p, fontPt, effectText, primaryMaxW,
		DETAIL_LINE_PRIMARY, DETAIL_LINE_PRIMARY, lines, &totalLines, 32);

	if (hasNotes && totalLines < 31) {
		lines[totalLines].kind = DETAIL_LINE_DIVIDER;
		snprintf(lines[totalLines].text, sizeof(lines[totalLines].text), "細かい仕様・条件");
		totalLines++;

		const char* ns = detail->notes;
		while (*ns && totalLines < 32) {
			const char* sep = strchr(ns, '|');
			size_t nlen = sep ? (size_t) (sep - ns) : strlen(ns);
			if (nlen > 0) {
				char noteBuf[512];
				if (nlen >= sizeof(noteBuf)) {
					nlen = sizeof(noteBuf) - 1u;
				}
				memcpy(noteBuf, ns, nlen);
				noteBuf[nlen] = '\0';
				AppendWrappedDetailLines(p, fontPt, noteBuf, bulletMaxW,
					DETAIL_LINE_BULLET_FIRST, DETAIL_LINE_BULLET_CONT, lines, &totalLines, 32);
			}
			if (!sep) {
				break;
			}
			ns = sep + 1;
		}
	}

	const int bodyY = effY + 33;
	const int bodyH = effH - 38;
	int visLines = bodyH / lineH;
	if (visLines < 4) {
		visLines = 4;
	}

	/*
	 * Split into 2 pages only when totalLines exceeds one screen.
	 * Break strictly at a bullet or section boundary (never mid-bullet or leaving
	 * an orphan section divider at the bottom of page 1).
	 */
	int page1End = visLines;
	if (totalLines > visLines) {
		int cleanEnd = page1End;
		while (cleanEnd > 1 && lines[cleanEnd].kind == DETAIL_LINE_BULLET_CONT) {
			cleanEnd--;
		}
		if (cleanEnd > 1 && lines[cleanEnd - 1].kind == DETAIL_LINE_DIVIDER) {
			cleanEnd--;
		}
		if (cleanEnd >= 2 && (totalLines - cleanEnd) <= visLines) {
			page1End = cleanEnd;
		} else if (page1End > 1 && lines[page1End - 1].kind == DETAIL_LINE_DIVIDER) {
			page1End--;
		}
	}
	int totalPages = (totalLines <= visLines) ? 1 : 2;
	int activePage = (totalPages > 1) ? ((int) pkt->detailPage % totalPages) : 0;
	int startLine = (activePage == 0) ? 0 : page1End;
	int endLine = (activePage == 0) ? ((totalLines < page1End) ? totalLines : page1End) : totalLines;
	if (endLine - startLine > visLines) {
		endLine = startLine + visLines;
	}

	/* Specification Box Header + Optional Page Pill */
	DrawLabelBold(ext, p, 9, 0xFF0E5A42u, "わざの効果（詳細・確率）", effX + 16, effY + 15, mALIGN_LEFT | mALIGN_VCENTER);
	if (totalPages > 1) {
		char pageBuf[24];
		snprintf(pageBuf, sizeof(pageBuf), "ページ %d / %d", activePage + 1, totalPages);
		DrawRoundedRectFill(p, effX + effW - 102, effY + 6, 90, 19, 4, 0xFFF6C038u);
		DrawRoundedRectBorder(p, effX + effW - 102, effY + 6, 90, 19, 4, 0xFFC57B00u, 1);
		DrawLabelBold(ext, p, 7, 0xFF161A22u, pageBuf, effX + effW - 57, effY + 15, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		DrawLabel(p, 7, 0xFF64748Bu, hasNotes ? "2段詳細・確率明記" : "具体仕様・確率明記", effX + effW - 14, effY + 15, mALIGN_RIGHT | mALIGN_VCENTER);
	}
	DrawBox(p, effX + 14, effY + 29, effW - 28, 1, 0xFFE2E8F0u, 0, 0);

	/* Render visible lines for activePage */
	for (int idx = startLine; idx < endLine; ++idx) {
		int row = idx - startLine;
		int ry = bodyY + row * lineH + lineH / 2;
		const struct DetailLayoutLine* ln = &lines[idx];

		if (ln->kind == DETAIL_LINE_PRIMARY) {
			if (hasNotes) {
				DrawLabelBold(ext, p, fontPt, 0xFF161A22u, ln->text, effX + 16, ry, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				DrawLabel(p, fontPt, 0xFF161A22u, ln->text, effX + 16, ry, mALIGN_LEFT | mALIGN_VCENTER);
			}
		} else if (ln->kind == DETAIL_LINE_DIVIDER) {
			DrawBox(p, effX + 16, ry - 9, effW - 36, 1, 0xFFE2E8F0u, 0, 0);
			DrawRoundedRectFill(p, effX + 16, ry - 6, 102, 15, 3, 0xFFE3F7EEu);
			DrawLabelBold(ext, p, 7, 0xFF0E5A42u, ln->text, effX + 67, ry + 1, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (ln->kind == DETAIL_LINE_BULLET_FIRST) {
			DrawLabelBold(ext, p, fontPt, 0xFF1E9E76u, "・", effX + 14, ry, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabel(p, fontPt, 0xFF334155u, ln->text, effX + 29, ry, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabel(p, fontPt, 0xFF334155u, ln->text, effX + 29, ry, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}

	/* Right-edge scrollbar when multi-page */
	if (totalPages > 1) {
		int sbX = effX + effW - 10;
		int sbY = bodyY + 2;
		int sbH = bodyH - 4;
		int thumbH = sbH / 2;
		int thumbY = (activePage == 0) ? sbY : (sbY + sbH - thumbH);
		DrawRoundedRectFill(p, sbX, sbY, 4, sbH, 2, 0xFFE2E8F0u);
		DrawRoundedRectFill(p, sbX, thumbY, 4, thumbH, 2, 0xFFF06824u);
	}

	/* 5. Bottom Obsidian Modal Action Guide */
	DrawBox(p, dx + 3, dy + dh - 31, dw - 6, 28, 0xFF161A22u, 0, 0);
	DrawBox(p, dx + 3, dy + dh - 31, dw - 6, 1, 0xFF1E9E76u, 0, 0);
	const char* modalGuide;
	if (totalPages > 1) {
		modalGuide = inCandidates
			? "[上下] 別の候補技  [左右] ページ切替  [A] 習得  [X/B] 閉じる"
			: "[上下] 別の技枠   [左右] ページ切替   [X/B] 閉じる";
	} else {
		modalGuide = inCandidates
			? "[上下] 別の候補技   [A] この技を習得   [X/START/B] 閉じる"
			: "[上下] 別の技枠   [X/B] 閉じる";
	}
	DrawUiChipGuide(p, modalGuide, dx + 16, dy + dh - 17, dx + dw - 16, 0xFFE2E8F0u, 8, mALIGN_HCENTER, NULL, NULL);
}

/*
 * Renders the 720x480 HD Move Editor (HPT4 v1) using the unified Poketopia
 * Stadium Data Lab sprites, SwSh-style slanted active move slot cards, full
 * [icon + JP type] capsules on both slots and candidate rows, 4 category tabs
 * (All/Physical/Special/Status), 24x16 category sprites, 2-weight Japanese
 * fonts, and unified high-contrast button chips.
 */
static void RenderMoveEditorOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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
	uint8_t sortIdx = (pkt->sortMode < POKE_MOVE_SORT_COUNT) ? pkt->sortMode : 0u;
	uint8_t catIdx = (pkt->categoryFilter < POKE_MOVE_CAT_COUNT) ? pkt->categoryFilter : 0u;
	bool stabActive = (pkt->stabOnly != 0);
	uint8_t natIdx = (pkt->nature < 25u) ? pkt->nature : 0u;
	const struct NatureVisual* natVis = &sNatures[natIdx];
	bool inCandidates = (pkt->pane == POKE_MOVE_PANE_CANDIDATES);
	bool hasBalPills = ((pkt->balanceModeMask & POKE_BALANCE_MASK_VISIBLE_PILLS) != 0u);
	bool hasDisallowedSlots = (pkt->disallowedBonusMask != 0u);
	bool focusedDisallowed = (pkt->slotCursor < 4u)
		&& (((pkt->disallowedBonusMask & (1u << pkt->slotCursor)) != 0u)
			|| ((pkt->moveSlots[pkt->slotCursor].flags & POKE_MOVE_SLOT_FLAG_DISALLOWED_BONUS) != 0u));

	/* Shared Stadium Data Lab Backdrop, Header, Left/Right Chassis, & Footer */
	DrawEditorStadiumFrame(ext, &painter, ext->canvas, POKE_UI_EMBLEM_MOVES, "わざ編集");

	/* Target Container, Focus Pane & Pool Pills (compact layout when BAL/BONUS pills are active). */
	char targetPill[48];
	if (pkt->sourceKind == POKE_STATUS_SOURCE_BOX) {
		snprintf(targetPill, sizeof(targetPill), "B%02u-%02u (%u/%u体)",
			(unsigned) pkt->sourceBoxId + 1u, (unsigned) pkt->sourceSlot + 1u,
			(unsigned) pkt->targetOrdinal, (unsigned) pkt->targetTotal);
	} else {
		snprintf(targetPill, sizeof(targetPill), "手持ち 枠%u (%u/%u体)",
			(unsigned) pkt->sourceSlot + 1u,
			(unsigned) pkt->targetOrdinal, (unsigned) pkt->targetTotal);
	}
	int tgtX = hasBalPills ? 124 : 134;
	int tgtW = hasBalPills ? 130 : 170;
	int paneX = hasBalPills ? 258 : 308;
	int paneW = hasBalPills ? 134 : 150;
	int poolX = hasBalPills ? 396 : 462;
	int poolW = hasBalPills ? 78 : 98;

	DrawRoundedRectFill(&painter, tgtX, 8, tgtW, 26, 5, 0xFF1B2230u);
	DrawRoundedRectBorder(&painter, tgtX, 8, tgtW, 26, 5, 0xFF1E9E76u, 1);
	DrawLabelBoldFit(ext, &painter, 8, 6, tgtW - 8, 0xFFEAF7EEu, targetPill, tgtX + tgtW / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawRoundedRectFill(&painter, paneX, 8, paneW, 26, 5, inCandidates ? 0xFFF6C038u : 0xFF1B2230u);
	DrawRoundedRectBorder(&painter, paneX, 8, paneW, 26, 5, inCandidates ? 0xFFC57B00u : 0xFF4AD4A6u, 1);
	DrawLabelBoldFit(ext, &painter, 7, 5, paneW - 8, inCandidates ? 0xFF161A22u : 0xFFEAF7EEu,
		inCandidates ? "操作中: 候補技リスト" : "操作中: 覚えている技",
		paneX + paneW / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	char poolPill[32];
	snprintf(poolPill, sizeof(poolPill), "候補 %u 技", (unsigned) pkt->allCandidateTotal);
	DrawRoundedRectFill(&painter, poolX, 8, poolW, 26, 5, 0xFF1B2230u);
	DrawRoundedRectBorder(&painter, poolX, 8, poolW, 26, 5, 0xFF4AD4A6u, 1);
	DrawLabelBoldFit(ext, &painter, 7, 5, poolW - 8, 0xFFE2E8F0u, poolPill, poolX + poolW / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	if (hasBalPills) {
		DrawBalanceModePills(ext, &painter, pkt->balanceModeMask, 560, 12, 18, 82, true, 1.0f);
	}

	/* Live BP Cost / Balance Pill (x=564..710) */
	DrawEditorBpPill(ext, &painter, 564, 8, 146, 26,
		pkt->pendingBpCost, pkt->playerBp, pkt->draftDirty, pkt->editFreeFlag, pkt->dirtyScopeMask);

	/* =====================================================================
	 * Left Pane: Compact Holo Pedestal + Identity + 4 SwSh Move Slot Cards
	 * ===================================================================== */
	if (pkt->species == 0) {
		DrawLabelBold(ext, &painter, 10, 0xFF64748Bu, "対象のポケモンがいません", 158, 248, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		struct mImage* pedSm = LoadUiSprite(ext, POKE_UI_MON_PEDESTAL_SM);
		if (pedSm) {
			BlitUiSprite(ext->canvas, pedSm, 18, 56);
		} else {
			DrawRoundedRectFill(&painter, 20, 58, 72, 72, 8, 0xFF1B2230u);
			DrawRoundedRectBorder(&painter, 20, 58, 72, 72, 8, 0xFF1E9E76u, 2);
		}
		struct mImage* frontImg = LoadCachedSprite(ext, POKE_SPRITE_FRONT, pkt->species);
		if (frontImg) {
			int fx = 18 + (76 - (int) frontImg->width) / 2;
			int fy = 56 + 4 + (64 - (int) frontImg->height) / 2;
			BlitUiSprite(ext->canvas, frontImg, fx, fy);
		}
		if (pkt->isShiny) {
			DrawEditorMicroIcon(ext, &painter, ext->canvas, POKE_UI_ICON_SHINY, 80, 58, 0xFFF6C038u, "*");
		}

		/* Species Name + Gender Disc */
		char spBuf[32];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), pkt->species, spBuf, sizeof(spBuf), "MON");
		bool hasGender = (pkt->gender == 0x00u || pkt->gender == 0xFEu);
		DrawLabelBoldFit(ext, &painter, 11, 8, hasGender ? 174 : 192, 0xFF161A22u, spName, 100, 68, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->gender == 0x00u) {
			DrawEditorMicroIcon(ext, &painter, ext->canvas, POKE_UI_ICON_GENDER_M, 282, 61, 0xFF2F7CF6u, "M");
		} else if (pkt->gender == 0xFEu) {
			DrawEditorMicroIcon(ext, &painter, ext->canvas, POKE_UI_ICON_GENDER_F, 282, 61, 0xFFE84C78u, "F");
		}

		/* Level Pill + Dual Circular Type Capsules */
		char lvBuf[16];
		snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) pkt->level);
		DrawRoundedRectFill(&painter, 100, 81, 46, 20, 4, 0xFF161A22u);
		DrawRoundedRectBorder(&painter, 100, 81, 46, 20, 4, 0xFF3A4559u, 1);
		DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, lvBuf, 123, 91, mALIGN_HCENTER | mALIGN_VCENTER);

		if (pkt->type2 != 0 && pkt->type2 != pkt->type1) {
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, 150, 81, 70, pkt->type1);
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, 224, 81, 72, pkt->type2);
		} else {
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, 150, 81, 84, pkt->type1);
		}

		/* Compact Offensive/Speed Stat & Nature Context */
		char statCtx[48];
		snprintf(statCtx, sizeof(statCtx), "攻%u 特攻%u 素%u  %s",
			(unsigned) pkt->stats[1], (unsigned) pkt->stats[3], (unsigned) pkt->stats[5], natVis->name);
		DrawLabelBoldFit(ext, &painter, 7, 6, 196, 0xFF475569u, statCtx, 100, 115, mALIGN_LEFT | mALIGN_VCENTER);

		/* Divider & Move Slots Section Header */
		DrawBox(&painter, 20, 136, 276, 1, 0xFFCBD5E1u, 0, 0);
		char slotHdr[32];
		snprintf(slotHdr, sizeof(slotHdr), "覚えている技 (%u / 4)", (unsigned) pkt->moveCount);
		DrawLabelBold(ext, &painter, 8, 0xFF161A22u, slotHdr, 22, 147, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->swapSourceSlot < 4u) {
			char swapTag[24];
			snprintf(swapTag, sizeof(swapTag), "枠%uを入替中", (unsigned) pkt->swapSourceSlot + 1u);
			DrawRoundedRectFill(&painter, 214, 139, 80, 17, 3, 0xFFF6C038u);
			DrawRoundedRectBorder(&painter, 214, 139, 80, 17, 3, 0xFFC57B00u, 1);
			DrawLabelBold(ext, &painter, 7, 0xFF161A22u, swapTag, 254, 147, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawLabelBold(ext, &painter, 7, inCandidates ? 0xFFD97706u : 0xFF1E9E76u,
				inCandidates ? "対象枠へ習得" : "Aで候補から変更", 294, 147, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* 4 SwSh-style Slanted Active Move Slot Cards (y=158..430) */
		for (unsigned i = 0; i < 4; ++i) {
			DrawEditorMoveSlotCard(ext, &painter, ext->canvas,
				&pkt->moveSlots[i], mvTable, i, 21, 158 + (int) i * 69,
				(pkt->slotCursor == (uint8_t) i), inCandidates,
				(pkt->swapSourceSlot == (uint8_t) i));
		}
	}

	/* =====================================================================
	 * Right Pane: 4 Slanted Category Tabs + 10-Row Candidate List + Toast
	 * ===================================================================== */
	static const char* const sCatTabNames[POKE_MOVE_CAT_COUNT] = {
		"すべて",
		"物理",
		"特殊",
		"変化",
	};
	static const enum PoketopiaUiAssetId sCatTabIcons[POKE_MOVE_CAT_COUNT] = {
		POKE_UI_CAT_PHYSICAL,
		POKE_UI_CAT_PHYSICAL,
		POKE_UI_CAT_SPECIAL,
		POKE_UI_CAT_STATUS,
	};
	for (unsigned t = 0; t < POKE_MOVE_CAT_COUNT; ++t) {
		DrawEditorTabButton(ext, &painter, ext->canvas,
			310 + (int) t * 100, 48, 98, (t == catIdx), false,
			sCatTabIcons[t], (t > 0u), sCatTabNames[t]);
	}

	/* Sort / STAB Toolbar Strip (y=86..106) */
	static const char* const sSortLabels[POKE_MOVE_SORT_COUNT] = {
		"並替: ID順",
		"並替: 威力",
		"並替: タイプ",
		"並替: 分類",
	};

	char subLeft[48];
	if (pkt->candidateTotal > 0) {
		snprintf(subLeft, sizeof(subLeft), "枠%u  %u/%u件",
			(unsigned) pkt->slotCursor + 1u,
			(unsigned) pkt->candidateCursor + 1u,
			(unsigned) pkt->candidateTotal);
	} else {
		snprintf(subLeft, sizeof(subLeft), "枠%u  0件", (unsigned) pkt->slotCursor + 1u);
	}
	DrawLabelBold(ext, &painter, 7, 0xFF161A22u, subLeft, 320, 96, mALIGN_LEFT | mALIGN_VCENTER);

	bool customSort = (sortIdx != POKE_MOVE_SORT_TYPE);
	DrawRoundedRectFill(&painter, 512, 87, 96, 18, 4, customSort ? 0xFFF6C038u : 0xFF1B2230u);
	DrawRoundedRectBorder(&painter, 512, 87, 96, 18, 4, customSort ? 0xFFC57B00u : 0xFF475569u, 1);
	DrawLabelBold(ext, &painter, 7, customSort ? 0xFF161A22u : 0xFFE2E8F0u, sSortLabels[sortIdx], 560, 96, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawRoundedRectFill(&painter, 614, 87, 88, 18, 4, stabActive ? 0xFFF6C038u : 0xFF1B2230u);
	DrawRoundedRectBorder(&painter, 614, 87, 88, 18, 4, stabActive ? 0xFFC57B00u : 0xFF475569u, 1);
	DrawLabelBold(ext, &painter, 7, stabActive ? 0xFF161A22u : 0xFFE2E8F0u, stabActive ? "タイプ一致" : "全タイプ", 658, 96, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Obsidian Column Header Strip (y=109..126) */
	DrawRoundedRectFill(&painter, 318, 109, 384, 17, 3, 0xFF1B2230u);
	DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "わざ名", 326, 117, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "タイプ", 505, 117, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "分類", 557, 117, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "威力", 602, 117, mALIGN_RIGHT | mALIGN_VCENTER);
	DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "命中", 631, 117, mALIGN_RIGHT | mALIGN_VCENTER);
	DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "PP", 654, 117, mALIGN_RIGHT | mALIGN_VCENTER);
	DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "先制", 674, 117, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Scrollable Candidate Rows (y=129..399, 10 rows x 27px pitch, 24px height) */
	if (pkt->candidateTotal == 0 || pkt->candidateVisibleCount == 0) {
		DrawRoundedRectFill(&painter, 318, 129, 384, 270, 5, 0xFFF1F5F9u);
		DrawRoundedRectBorder(&painter, 318, 129, 384, 270, 5, 0xFFCBD5E1u, 1);
		DrawLabelBold(ext, &painter, 9, 0xFF475569u, "この絞り込みに該当する候補技はありません", 510, 246, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawUiChipGuide(&painter, "[L/R] 分類  [SEL] タイプ一致 を変更", 350, 274, 670, 0xFF64748Bu, 7, mALIGN_HCENTER, NULL, NULL);
	} else {
		for (unsigned i = 0; i < pkt->candidateVisibleCount && i < POKE_MOVE_VISIBLE; ++i) {
			const struct PoketopiaMoveCandidateView* c = &pkt->visibleCandidates[i];
			int ry = 129 + (int) i * 27;
			uint16_t absIdx = (uint16_t) (pkt->candidateScroll + i);
			bool focused = (inCandidates && pkt->candidateCursor == absIdx);

			/* Row 0 virtual "Forget Move" entry (c->move == 0) */
			if (c->move == 0) {
				bool blocked = (pkt->moveCount <= 1u);
				DrawRoundedRectFill(&painter, 318, ry, 374, 24, 3,
					focused ? 0xFFFFE4E8u : 0xFFFFF1F3u);
				DrawRoundedRectBorder(&painter, 318, ry, 374, 24, 3,
					focused ? 0xFFF06824u : (blocked ? 0xFFCBD5E1u : 0xFFE62845u),
					focused ? 2 : 1);
				if (focused) {
					DrawBox(&painter, 318, ry + 1, 4, 22, 0xFFF06824u, 0, 0);
				}
				DrawRoundedRectFill(&painter, 323, ry + 3, 28, 18, 3, blocked ? 0xFF64748Bu : 0xFFE62845u);
				DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "忘却", 337, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
				DrawLabelBold(ext, &painter, 8, blocked ? 0xFF64748Bu : 0xFF9E162Bu, "この枠の技をわすれる", 357, ry + 12, mALIGN_LEFT | mALIGN_VCENTER);

				char forgetHint[24];
				if (blocked) {
					snprintf(forgetHint, sizeof(forgetHint), "最後1技は不可");
				} else {
					snprintf(forgetHint, sizeof(forgetHint), "枠%uを空ける", (unsigned) pkt->slotCursor + 1u);
				}
				DrawRoundedRectFill(&painter, 596, ry + 3, 90, 18, 3, blocked ? 0xFFE2E8F0u : 0xFFFFDCE2u);
				DrawLabelBold(ext, &painter, 7, blocked ? 0xFF64748Bu : 0xFF9E162Bu, forgetHint, 641, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
				continue;
			}

			DrawRoundedRectFill(&painter, 318, ry, 374, 24, 3,
				focused ? 0xFFFFFFFFu : 0xFFF3F6FAu);
			DrawRoundedRectBorder(&painter, 318, ry, 374, 24, 3,
				focused ? 0xFFF06824u : 0xFFCBD5E1u,
				focused ? 2 : 1);
			if (focused) {
				DrawBox(&painter, 318, ry + 1, 4, 22, 0xFFF06824u, 0, 0);
			}

			/* Japanese Move Name (shrunk cleanly when BONUS source pill sits at x=428..466) */
			bool isBonusCand = ((c->sourceMask & POKE_MOVE_SRC_BONUS) != 0u);
			int mvMaxW = isBonusCand ? 98 : 140;
			char mvBuf[32];
			const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), c->move, mvBuf, sizeof(mvBuf), "MV");
			if (focused) {
				DrawLabelBoldFit(ext, &painter, 8, 6, mvMaxW, 0xFF161A22u, mvName, 326, ry + 12, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				DrawLabelFit(&painter, 8, 6, mvMaxW, 0xFF1E293Bu, mvName, 326, ry + 12, mALIGN_LEFT | mALIGN_VCENTER);
			}
			if (isBonusCand) {
				DrawRoundedRectFill(&painter, 428, ry + 4, 38, 16, 3, 0xFF5B21B6u);
				DrawRoundedRectBorder(&painter, 428, ry + 4, 38, 16, 3, 0xFFFBBF24u, 1);
				DrawLabelBoldFit(ext, &painter, 6, 5, 32, 0xFFFFFFFFu, "BONUS", 447, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
			}

			/* Full [Icon + JP Type] Capsule + 24x16 Category Sprite */
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, 470, ry + 2, 70, c->type);
			DrawCategoryIconSprite(ext, &painter, ext->canvas, c->category, 545, ry + 4);

			/* Power / Accuracy / Base PP */
			char numBuf[12];
			if (c->power > 1u) {
				snprintf(numBuf, sizeof(numBuf), "%u", (unsigned) c->power);
			} else {
				snprintf(numBuf, sizeof(numBuf), "--");
			}
			DrawLabelBold(ext, &painter, 7, 0xFF161A22u, numBuf, 602, ry + 12, mALIGN_RIGHT | mALIGN_VCENTER);

			if (c->accuracy > 0) {
				snprintf(numBuf, sizeof(numBuf), "%u", (unsigned) c->accuracy);
			} else {
				snprintf(numBuf, sizeof(numBuf), "--");
			}
			DrawLabel(&painter, 7, 0xFF475569u, numBuf, 631, ry + 12, mALIGN_RIGHT | mALIGN_VCENTER);

			snprintf(numBuf, sizeof(numBuf), "%u", (unsigned) c->basePp);
			DrawLabel(&painter, 7, 0xFF475569u, numBuf, 654, ry + 12, mALIGN_RIGHT | mALIGN_VCENTER);

			/* Priority Pill ("+3", "+1", "-6") when non-zero */
			if (c->priority != 0) {
				char prioBuf[8];
				snprintf(prioBuf, sizeof(prioBuf), "%+d", (int) c->priority);
				bool fast = (c->priority > 0);
				DrawRoundedRectFill(&painter, 659, ry + 3, 30, 18, 3, 0xFF1B2230u);
				DrawRoundedRectBorder(&painter, 659, ry + 3, 30, 18, 3, fast ? 0xFF4AD4A6u : 0xFFA78BFAu, 1);
				DrawLabelBold(ext, &painter, 7, fast ? 0xFF4AD4A6u : 0xFFC4B5FDu, prioBuf, 674, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		/* Obsidian Stadium Scrollbar */
		int trackX = 695;
		int trackY = 129;
		int trackH = 267;
		DrawRoundedRectFill(&painter, trackX, trackY, 6, trackH, 2, 0xFF1B2230u);
		if (pkt->candidateTotal > POKE_MOVE_VISIBLE) {
			int thumbH = (int) (((uint32_t) POKE_MOVE_VISIBLE * (uint32_t) (trackH - 2)) / pkt->candidateTotal);
			if (thumbH < 18) {
				thumbH = 18;
			}
			int maxScroll = (int) (pkt->candidateTotal - POKE_MOVE_VISIBLE);
			int thumbTravel = (trackH - 2) - thumbH;
			int thumbY = trackY + 1 + (maxScroll > 0 ? (int) (((uint32_t) pkt->candidateScroll * (uint32_t) thumbTravel) / (uint32_t) maxScroll) : 0);
			DrawRoundedRectFill(&painter, trackX + 1, thumbY, 4, thumbH, 2, inCandidates ? 0xFFF06824u : 0xFF1E9E76u);
		} else {
			DrawRoundedRectFill(&painter, trackX + 1, trackY + 1, 4, trackH - 2, 2, 0xFF475569u);
		}
	}

	/* Status / Contextual Hint Strip (x=318..702, y=410..436) */
	if (pkt->statusUtf8[0] != 0) {
		bool isWarn = (pkt->statusCode != 0);
		bool bonusWarnBorder = (!inCandidates && hasDisallowedSlots && focusedDisallowed);
		DrawRoundedRectFill(&painter, 318, 410, 384, 26, 4, isWarn ? 0xFFFFF4CCu : 0xFFE3F7EEu);
		DrawRoundedRectBorder(&painter, 318, 410, 384, 26, 4,
			bonusWarnBorder ? 0xFFE84855u : (isWarn ? 0xFFD97706u : 0xFF1E9E76u),
			bonusWarnBorder ? 2 : 1);
		DrawLabelBoldFit(ext, &painter, 8, 6, 366, isWarn ? 0xFF6B3E00u : 0xFF0E5A42u, (const char*) pkt->statusUtf8, 328, 423, mALIGN_LEFT | mALIGN_VCENTER);
	} else if (!inCandidates && hasDisallowedSlots) {
		const char* warnHint = focusedDisallowed
			? "[A] 代替技へ差し替え (追加技OFF)"
			: "[A] 赤枠の無効な追加技を差し替え";
		DrawRoundedRectFill(&painter, 318, 410, 384, 26, 4, 0xFF4A121Au);
		DrawRoundedRectBorder(&painter, 318, 410, 384, 26, 4, 0xFFFF6B6Bu, 2);
		DrawUiChipGuide(&painter, warnHint, 326, 423, 696, 0xFFFFFFFFu, 7, mALIGN_LEFT, NULL, NULL);
	} else {
		const bool championsModeOn = ((pkt->balanceModeMask & POKE_BALANCE_MASK_CHAMPIONS) != 0u);
		const char* hint = inCandidates
			? "[X] わざ詳細  [L/R] 分類  [Y] 並替  [SEL] 一致  [A] 決定(先頭で忘却)"
			: (championsModeOn
				? "[A] 候補から変更/忘却  [X] わざ詳細  [Y] 技の順番入替"
				: "[A] 候補から変更/忘却  [X] わざ詳細  [START] PP最大  [SEL] 全PP最大");
		DrawRoundedRectFill(&painter, 318, 410, 384, 26, 4, 0xFF1B2230u);
		DrawRoundedRectBorder(&painter, 318, 410, 384, 26, 4, 0xFF1E9E76u, 1);
		DrawUiChipGuide(&painter, hint, 326, 423, 696, 0xFFE2E8F0u, 7, mALIGN_LEFT, NULL, NULL);
	}

	/* Unified High-Contrast Controller Button-Chip Footer (y=454..480) */
	const bool championsModeFooter = ((pkt->balanceModeMask & POKE_BALANCE_MASK_CHAMPIONS) != 0u);
	const char* footer = inCandidates
		? "[上下]移動 [左右]10件 [X]詳細 [L/R]分類 [Y]並替 [SEL]一致 [A]決定 [ZL]能力 [B]戻る"
		: ((pkt->statusUtf8[0] != 0 && hasDisallowedSlots)
			? (focusedDisallowed
				? (pkt->draftDirty
					? "[A]代替技へ差し替え(追加技OFF) [X]詳細 [Y]入替 [ZL]能力 [B]確定/破棄"
					: "[A]代替技へ差し替え(追加技OFF) [X]詳細 [Y]入替 [ZL]能力 [B]終了")
				: (pkt->draftDirty
					? "[A]赤枠の無効な追加技を差し替え [X]詳細 [Y]入替 [ZL]能力 [B]確定/破棄"
					: "[A]赤枠の無効な追加技を差し替え [X]詳細 [Y]入替 [ZL]能力 [B]終了"))
			: (championsModeFooter
				? (pkt->draftDirty
					? "[上下]枠 [A/右]変更 [X]詳細 [Y]入替 [ZL]能力 [ZR]個体 [START]図鑑 [B]確定/破棄"
					: "[上下]枠 [A/右]変更 [X]詳細 [Y]入替 [ZL]能力 [ZR]個体 [START]図鑑 [B]終了")
				: (pkt->draftDirty
					? "[上下]枠 [A/右]変更 [X]詳細 [左/SEL]PP最大 [Y]入替 [ZL]能力 [ZR]個体 [START]図鑑 [B]確定/破棄"
					: "[上下]枠 [A/右]変更 [X]詳細 [左/SEL]PP最大 [Y]入替 [ZL]能力 [ZR]個体 [START]図鑑 [B]終了")));
	DrawUiChipGuide(&painter, footer, 12, 467, 708, 0xFFE2E8F0u, 7, mALIGN_LEFT, NULL, NULL);

	/* Champions-style Move Detail Modal rendered above both panes when pkt->detailOpen != 0 */
	DrawEditorMoveDetailModal(ext, &painter, ext->canvas, pkt, store, mvTable);

	/* Commit / Discard BP Billing Modal rendered topmost when pkt->billingDialog != 0 */
	if (pkt->billingDialog != 0) {
		DrawEditorBillingModal(ext, &painter, "わざ変更の確認",
			pkt->pendingBpCost, pkt->rawBpCost, pkt->playerBp, pkt->billingCursor, pkt->editFreeFlag,
			pkt->statePendingBp, pkt->movePendingBp, pkt->dirtyScopeMask, true);
	}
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
 * Maps a Poketopia battle status1 code and alive flag to its 14x14 Aseprite
 * status icon asset ID.
 *
 * Params:
 *   statusCode - POKE_BATTLE_STATUS_* code (0 = none).
 *   alive      - false overrides statusCode to return POKE_UI_STATUS_FNT.
 * Returns:
 *   Valid PoketopiaUiAssetId, or POKE_UI_ASSET_COUNT when no icon applies.
 */
static enum PoketopiaUiAssetId BattleStatusAssetId(uint8_t statusCode, bool alive) {
	/* Fainted state takes visual precedence over residual status bits. */
	if (!alive) {
		return POKE_UI_STATUS_FNT;
	}
	switch (statusCode) {
	case POKE_BATTLE_STATUS_SLP: return POKE_UI_STATUS_SLP;
	case POKE_BATTLE_STATUS_PSN: return POKE_UI_STATUS_PSN;
	case POKE_BATTLE_STATUS_TOX: return POKE_UI_STATUS_TOX;
	case POKE_BATTLE_STATUS_BRN: return POKE_UI_STATUS_BRN;
	case POKE_BATTLE_STATUS_PAR: return POKE_UI_STATUS_PAR;
	case POKE_BATTLE_STATUS_FRZ: return POKE_UI_STATUS_FRZ;
	case POKE_BATTLE_STATUS_FRB: return POKE_UI_STATUS_FRB;
	default: return POKE_UI_ASSET_COUNT;
	}
}

/*
 * Maps a Poketopia weather code (1..10) to its 14x14 Aseprite weather icon ID.
 * Returns POKE_UI_ASSET_COUNT when weather is none (0) or out of range.
 */
static enum PoketopiaUiAssetId BattleWeatherAssetId(uint8_t weatherId) {
	switch (weatherId) {
	case 1u: return POKE_UI_WEATHER_RAIN;
	case 2u:
	case 3u: return POKE_UI_WEATHER_HEAVY_RAIN;
	case 4u: return POKE_UI_WEATHER_SUN;
	case 5u: return POKE_UI_WEATHER_HARSH_SUN;
	case 6u: return POKE_UI_WEATHER_SAND;
	case 7u: return POKE_UI_WEATHER_HAIL;
	case 8u: return POKE_UI_WEATHER_SNOW;
	case 9u: return POKE_UI_WEATHER_FOG;
	case 10u: return POKE_UI_WEATHER_WINDS;
	default: return POKE_UI_ASSET_COUNT;
	}
}

/*
 * Maps a Poketopia terrain code (1..4) to its 14x14 Aseprite terrain icon ID.
 * Returns POKE_UI_ASSET_COUNT when terrain is none (0) or out of range.
 */
static enum PoketopiaUiAssetId BattleTerrainAssetId(uint8_t terrainId) {
	switch (terrainId) {
	case 1u: return POKE_UI_TERRAIN_GRASS;
	case 2u: return POKE_UI_TERRAIN_MISTY;
	case 3u: return POKE_UI_TERRAIN_ELECTRIC;
	case 4u: return POKE_UI_TERRAIN_PSYCHIC;
	default: return POKE_UI_ASSET_COUNT;
	}
}

/*
 * Draws one alpha-aware horizontal flow pill with an optional 14x14 UI icon on
 * its left edge. Falls back seamlessly to a tight text-only pill when iconId is
 * POKE_UI_ASSET_COUNT or the PNG sprite is missing.
 *
 * Precondition: ext/p/ioX are non-NULL; frameImg may be NULL (skips icon).
 * Postcondition: *ioX advances past the drawn pill + 4px gap on true return;
 *   unchanged on false return (empty text or overflow past maxX).
 */
static bool TryDrawIconPill(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int* ioX, int maxX, int y, int h, int pt, bool bold,
	uint32_t bg, uint32_t bd, uint32_t fg,
	enum PoketopiaUiAssetId iconId, const char* text, float alpha) {
	/* Empty labels produce no badge. */
	if (!text || !text[0]) {
		return false;
	}
	struct mImage* ico = (frameImg && iconId < POKE_UI_ASSET_COUNT) ? LoadUiSprite(ext, iconId) : NULL;
	int icoW = ico ? (int) ico->width : 0;
	int icoH = ico ? (int) ico->height : 0;
	int tw = bold ? TextWidthPxBold(ext, p, pt, text) : TextWidthPx(p, pt, text);
	int pw = ico ? (4 + icoW + 3 + tw + 5) : (tw + 10);
	if (pw < 24) {
		pw = 24;
	}
	/* Reject without advancing cursor if pill would clip past maxX. */
	if (*ioX + pw > maxX) {
		return false;
	}
	DrawBox(p, *ioX, y, pw, h,
		ScaleColorAlpha(bg, alpha),
		bd ? ScaleColorAlpha(bd, alpha) : 0u,
		bd ? 1u : 0u);
	if (ico) {
		CompositeImageAlpha(frameImg, ico, *ioX + 3, y + (h - icoH) / 2, alpha);
		int tx = *ioX + 4 + icoW + 2;
		if (bold) {
			DrawLabelBold(ext, p, pt, ScaleColorAlpha(fg, alpha), text,
				tx, y + h / 2, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabel(p, pt, ScaleColorAlpha(fg, alpha), text,
				tx, y + h / 2, mALIGN_LEFT | mALIGN_VCENTER);
		}
	} else {
		if (bold) {
			DrawLabelBold(ext, p, pt, ScaleColorAlpha(fg, alpha), text,
				*ioX + pw / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawLabel(p, pt, ScaleColorAlpha(fg, alpha), text,
				*ioX + pw / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}
	*ioX += pw + 4;
	return true;
}

/*
 * Draws one active Stadium battler card (342x91) onto targetImg with 1x front
 * sprite, 4-segment HP gauge, circular type icons, Aseprite gimmick icons, and chips.
 */
static void DrawBattleMonCard(struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* targetImg, const struct PoketopiaBattleHudPacket* pkt, uint8_t slot, int x, int y, int w, int h) {
	const struct PoketopiaBattleMonView* mon = &pkt->battlers[slot];
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	bool isOpp = (slot >= 2u);
	bool focused = (pkt->focusSlot == slot);
	bool present = ((mon->flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0 && mon->species != 0);

	if (!present) {
		DrawRoundedRectFill(p, x, y, w, h, 6, 0xCC1E2534u);
		DrawRoundedRectBorder(p, x, y, w, h, 6, focused ? 0xFFF06824u : 0xFF3A455Cu, focused ? 2 : 1);
		const char* emptyMsg = (pkt->isDoubles == 0 && (slot == 1u || slot == 3u))
			? "シングルバトル（2体目スロットなし）"
			: "空きスロット";
		DrawLabel(p, 8, 0xFF8A9AB0u, emptyMsg, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		return;
	}

	struct mImage* cardImg = LoadUiSprite(ext,
		focused ? POKE_UI_HPT5_MON_CARD_FOCUS
			: (isOpp ? POKE_UI_HPT5_MON_CARD_OPP : POKE_UI_HPT5_MON_CARD_PLAYER));
	if (cardImg) {
		BlitUiSprite(targetImg, cardImg, x, y);
	} else {
		uint32_t bg = focused ? 0xF5FFFFFFu : (isOpp ? 0xEEFAF3F5u : 0xEEF3F7F5u);
		uint32_t border = focused ? 0xFFF06824u : (isOpp ? 0xFF5A2A36u : 0xFF234D42u);
		DrawRoundedRectFill(p, x, y, w, h, 6, bg);
		DrawRoundedRectBorder(p, x, y, w, h, 6, border, focused ? 2 : 1);
		if (focused) {
			DrawBox(p, x + 1, y + 3, 4, h - 6, 0xFFF06824u, 0, 0);
		}
		/* Left 64x64 1x front sprite box fallback */
		DrawRoundedRectFill(p, x + 8, y + 13, 64, 64, 4, 0xFFE8EEF5u);
		DrawRoundedRectBorder(p, x + 8, y + 13, 64, 64, 4, isOpp ? 0xFFD9B6BEu : 0xFFB6D2C8u, 1);
	}
	struct mImage* frontImg = LoadCachedSprite(ext, POKE_SPRITE_FRONT, ResolveBattleSpriteSpecies(mon));
	if (frontImg) {
		BlitUiSprite(targetImg, frontImg, x + 8, y + 13);
	}
	if ((mon->flags & POKE_BATTLE_MON_FLAG_ACTING) != 0) {
		DrawBox(p, x + 8, y + 4, 42, 14, 0xFFF6C038u, 0xFFC57B00u, 1);
		DrawLabelBold(ext, p, 7, 0xFF161A22u, "行動中", x + 29, y + 11, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Line 1: Bold Species Name (+ Shiny icon) + Status1 Icon Pill + Level */
	char spBuf[32];
	const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), mon->species, spBuf, sizeof(spBuf), "MON");
	bool isShiny = ((mon->flags & POKE_BATTLE_MON_FLAG_SHINY) != 0);
	struct mImage* shinyImg = isShiny ? LoadUiSprite(ext, POKE_UI_ICON_SHINY) : NULL;
	bool isAlive = ((mon->flags & POKE_BATTLE_MON_FLAG_ALIVE) != 0);

	static const char* const sStatus1Names[8] = { "", "ねむり", "どく", "もうどく", "やけど", "まひ", "こおり", "しもやけ" };
	static const uint32_t sStatus1Colors[8] = { 0, 0xFF6B7280u, 0xFF9E44A1u, 0xFF6B2A78u, 0xFFD9532Fu, 0xFFC89B14u, 0xFF3FA6C4u, 0xFF3B76B8u };
	int statusLeftX = x + w - 50;
	if ((mon->status1Code > 0 && mon->status1Code < 8u) || !isAlive) {
		const char* stName = !isAlive ? "ひんし" : sStatus1Names[mon->status1Code];
		uint32_t stCol = !isAlive ? 0xFF525B6Bu : sStatus1Colors[mon->status1Code];
		enum PoketopiaUiAssetId stAid = BattleStatusAssetId(mon->status1Code, isAlive);
		struct mImage* stIco = (stAid < POKE_UI_ASSET_COUNT) ? LoadUiSprite(ext, stAid) : NULL;
		int stW = stIco ? 60 : 48;
		int stX = x + 284 - stW;
		DrawBox(p, stX, y + 6, stW, 16, stCol, 0xFF161A22u, 1);
		if (stIco) {
			BlitUiSprite(targetImg, stIco, stX + 2, y + 7);
			DrawLabelBold(ext, p, 7, 0xFFFFFFFFu, stName, stX + 18, y + 14, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabelBold(ext, p, 7, 0xFFFFFFFFu, stName, stX + stW / 2, y + 14, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		statusLeftX = stX - 4;
	}

	int maxNameW = statusLeftX - (x + 78) - (isShiny ? 16 : 0);
	if (maxNameW < 48) {
		maxNameW = 48;
	}
	int namePt = 9;
	while (namePt > 6 && TextWidthPxBold(ext, p, namePt, spName) > maxNameW) {
		namePt--;
	}
	DrawLabelBold(ext, p, namePt, 0xFF161A22u, spName, x + 78, y + 14, mALIGN_LEFT | mALIGN_VCENTER);
	if (isShiny) {
		int sx = x + 78 + TextWidthPxBold(ext, p, namePt, spName) + 3;
		if (sx + 14 <= statusLeftX + 2) {
			if (shinyImg) {
				BlitUiSprite(targetImg, shinyImg, sx, y + 7);
			} else {
				DrawLabelBold(ext, p, 8, 0xFFD9960Fu, "★", sx, y + 14, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}
	}

	char lvBuf[16];
	snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) mon->level);
	DrawLabelBold(ext, p, 8, 0xFF475569u, lvBuf, x + w - 8, y + 14, mALIGN_RIGHT | mALIGN_VCENTER);

	/* Line 2: Stadium 4-Segment HP Bar + Bold Exact HP (Player) or % Only (Opponent) */
	int barX = x + 78;
	int barY = y + 28;
	int barW = 140;
	int barH = 10;
	DrawBox(p, barX, barY, barW, barH, 0xFF1E2430u, 0xFF161A22u, 1);
	uint8_t pct = (mon->hpPercent <= 100u) ? mon->hpPercent : 100u;
	if (pct > 0) {
		int fillW = (int) (((uint32_t) (barW - 2) * (uint32_t) pct) / 100u);
		if (fillW < 2) {
			fillW = 2;
		}
		uint32_t hpCol = (pct > 50u) ? 0xFF1E9E76u : ((pct > 20u) ? 0xFFF59E0Bu : 0xFFE62845u);
		DrawBox(p, barX + 1, barY + 1, fillW, barH - 2, hpCol, 0, 0);
	}
	/* 25/50/75% segment ticks matching HPT8 Stadium plates */
	for (int t = 1; t <= 3; ++t) {
		DrawBox(p, barX + (barW * t) / 4, barY + 1, 1, barH - 2, 0x55161A22u, 0, 0);
	}

	char hpBuf[32];
	if (!isOpp) {
		snprintf(hpBuf, sizeof(hpBuf), "%u/%u (%u%%)", (unsigned) mon->hp, (unsigned) mon->maxHp, (unsigned) pct);
	} else {
		snprintf(hpBuf, sizeof(hpBuf), "%u%%", (unsigned) pct);
	}
	DrawLabelBold(ext, p, 8, 0xFF161A22u, hpBuf, x + w - 8, y + 33, mALIGN_RIGHT | mALIGN_VCENTER);

	/* Line 3: Circular Type Badges (respecting disclosure policy) + Gimmick Icons */
	int ty = y + 44;
	if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN) {
		DrawTypeBadgeWithIcon(ext, p, targetImg, x + 78, ty, 114, 17, 10, "タイプ非公開", 0xFF525D6Eu);
	} else if (mon->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY) {
		DrawTypeBadgeWithIcon(ext, p, targetImg, x + 78, ty, 102, 17, 1, "ノーマル(基本)", 0xFF8C8C78u);
	} else {
		DrawTypeBadgeWithIcon(ext, p, targetImg, x + 78, ty, 60, 17, mon->type1, NULL, 0);
		int nextTx = x + 141;
		if (mon->type2 != 0 && mon->type2 != mon->type1) {
			DrawTypeBadgeWithIcon(ext, p, targetImg, nextTx, ty, 60, 17, mon->type2, NULL, 0);
			nextTx += 63;
		}
		if (mon->type3 != 0 && mon->type3 != 10u && mon->type3 != mon->type1 && mon->type3 != mon->type2) {
			DrawTypeBadgeWithIcon(ext, p, targetImg, nextTx, ty, 52, 17, mon->type3, NULL, 0);
		}
	}

	if (mon->activeGimmick == 5u) { /* GIMMICK_TERA */
		DrawGimmickIconSized(ext, p, targetImg, 5u, x + w - 86, ty, 17);
		DrawBox(p, x + w - 67, ty, 59, 17, 0xFFF6C038u, 0xFFC57B00u, 1);
		DrawLabelBold(ext, p, 7, 0xFF161A22u, "テラス中", x + w - 37, ty + 8, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (mon->activeGimmick == 1u) { /* GIMMICK_MEGA */
		DrawGimmickIconSized(ext, p, targetImg, 1u, x + w - 82, ty, 17);
		DrawBox(p, x + w - 63, ty, 55, 17, 0xFF6B5CE7u, 0xFF473AA8u, 1);
		DrawLabelBold(ext, p, 7, 0xFFFFFFFFu, "メガ進化", x + w - 35, ty + 8, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (mon->activeGimmick == 4u) { /* GIMMICK_DYNAMAX */
		DrawGimmickIconSized(ext, p, targetImg, 4u, x + w - 82, ty, 17);
		DrawBox(p, x + w - 63, ty, 55, 17, 0xFFE62845u, 0xFF9E182Eu, 1);
		DrawLabelBold(ext, p, 7, 0xFFFFFFFFu, "ダイマ中", x + w - 35, ty + 8, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (!isOpp && mon->teraType > 0 && mon->teraType < 21u) {
		DrawGimmickIconSized(ext, p, targetImg, 5u, x + w - 82, ty, 17);
		DrawTypeBadgeWithIcon(ext, p, targetImg, x + w - 63, ty, 55, 17, mon->teraType, NULL, 0);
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
		uint32_t cBg = (v > 0) ? 0xFFE0F4E8u : 0xFFFCE4E8u;
		uint32_t cBd = (v > 0) ? 0xFF1E9E76u : 0xFFE62845u;
		uint32_t cFg = (v > 0) ? 0xFF116A4Eu : 0xFFB81D36u;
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
		if (TryDrawFlowPill(p, &cx, maxCx - 26, cy, 18, 0xFFEDE8F5u, 0xFF7C69A8u, 0xFF473670u, chipBuf)) {
			shown++;
		} else {
			hidden++;
		}
	}

	if (hidden > 0) {
		snprintf(chipBuf, sizeof(chipBuf), "+%u", hidden);
		DrawBox(p, maxCx - 24, cy, 24, 18, 0xFF161A22u, 0xFF1E9E76u, 1);
		DrawLabel(p, 7, 0xFFFFFFFFu, chipBuf, maxCx - 12, cy + 9, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (shown == 0) {
		DrawLabel(p, 7, 0xFF7A8B9Eu, "ランク変化・状態変化なし", x + 78, cy + 9, mALIGN_LEFT | mALIGN_VCENTER);
	}
}

/*
 * Draws one compact public type-effectiveness pill (x8, x4, x2, x1, 1/2, 1/4, 1/8, 無効, ?).
 */
static void DrawBattleEffChip(struct mPainter* p, int x, int y, int w, int h, uint8_t effCode, bool foeHidden) {
	uint32_t bg = 0xFFE4EFE9u;
	uint32_t bd = 0xFF9AB5A6u;
	uint32_t fg = 0xFF4B5C55u;
	const char* label = "×1";

	switch (effCode) {
	case POKE_EFF_OCTUPLE:
		bg = 0xFFA01256u; bd = 0xFFF6C038u; fg = 0xFFFFFFFFu; label = "×8";
		break;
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
	case POKE_EFF_EIGHTH:
		bg = 0xFF28364Au; bd = 0xFF151E2Bu; fg = 0xFFC4D8F0u; label = "1/8";
		break;
	case POKE_EFF_IMMUNE:
		bg = 0xFF3E2028u; bd = 0xFFE62845u; fg = 0xFFFFDCE3u; label = "無効";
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
		.width = POKE_EXT_OUT_WIDTH,
		.height = POKE_EXT_OUT_HEIGHT,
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
		DrawLabelBold(ext, &painter, 8, textCol, pctBuf, bx + 6 + (bw - 8) / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	}
}

/*
 * Draws one spacious Page-0 side panel (Player or Opponent) inside the
 * translucent HPT5 Field State overlay, separating timed walls/support effects
 * from entry hazards cleanly.
 */
static void DrawBattleHudFieldSidePanel(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* targetImg,
	const struct PoketopiaBattleSideState* side,
	int x, int y, int w, int h, bool isOpp, uint8_t totalParty) {
	uint32_t hdrBg = isOpp ? 0xE6C8203Cu : 0xE61A8C68u;
	uint32_t hdrBd = isOpp ? 0xFF8C1428u : 0xFF0E5E44u;
	uint32_t cardBd = isOpp ? 0xFF7A2D3Cu : 0xFF286854u;

	DrawRoundedRectFill(p, x, y, w, h, 6, 0xD8151C28u);
	DrawRoundedRectBorder(p, x, y, w, h, 6, cardBd, 1);
	DrawBox(p, x + 2, y + 2, w - 4, 24, hdrBg, hdrBd, 0);

	char cntBuf[32];
	snprintf(cntBuf, sizeof(cntBuf), "残 %u / %u体", (unsigned) side->alivePartyCount, (unsigned) totalParty);
	DrawLabelBold(ext, p, 8, 0xFFFFFFFFu, isOpp ? "相手サイド" : "自分サイド",
		x + 10, y + 14, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelBold(ext, p, 8, isOpp ? 0xFFFFE4E8u : 0xFFE4FAF0u, cntBuf,
		x + w - 10, y + 14, mALIGN_RIGHT | mALIGN_VCENTER);

	/* Upper sub-box: Walls & timed support effects */
	int bx = x + 8;
	int bw = w - 16;
	int wBoxY = y + 32;
	int wBoxH = 78;
	DrawRoundedRectFill(p, bx, wBoxY, bw, wBoxH, 4, 0xC8101520u);
	DrawRoundedRectBorder(p, bx, wBoxY, bw, wBoxH, 4, 0xFF2E3A4Eu, 1);
	DrawLabelBold(ext, p, 7, 0xFF9FB0C8u, "壁・サポート効果（残りターン）",
		bx + 8, wBoxY + 11, mALIGN_LEFT | mALIGN_VCENTER);

	struct SideEffectRow {
		enum PoketopiaUiAssetId aid;
		uint32_t bg;
		uint32_t bd;
		char text[36];
	};
	struct SideEffectRow rows[7];
	unsigned nRows = 0;

	if (side->reflectTurns > 0) {
		rows[nRows].aid = POKE_UI_SIDE_REFLECT;
		rows[nRows].bg = 0xFFD47B2Au; rows[nRows].bd = 0xFF8C4C14u;
		snprintf(rows[nRows].text, sizeof(rows[nRows].text), "リフレクター %u/%u",
			(unsigned) side->reflectTurns, (unsigned) (side->reflectTotal ? side->reflectTotal : 5u));
		nRows++;
	}
	if (side->lightScreenTurns > 0) {
		rows[nRows].aid = POKE_UI_SIDE_LIGHTSCREEN;
		rows[nRows].bg = 0xFF3E84C8u; rows[nRows].bd = 0xFF235285u;
		snprintf(rows[nRows].text, sizeof(rows[nRows].text), "ひかりのかべ %u/%u",
			(unsigned) side->lightScreenTurns, (unsigned) (side->lightScreenTotal ? side->lightScreenTotal : 5u));
		nRows++;
	}
	if (side->auroraVeilTurns > 0) {
		rows[nRows].aid = POKE_UI_SIDE_VEIL;
		rows[nRows].bg = 0xFF38A4B8u; rows[nRows].bd = 0xFF1F6978u;
		snprintf(rows[nRows].text, sizeof(rows[nRows].text), "オーロラベール %u/%u",
			(unsigned) side->auroraVeilTurns, (unsigned) (side->auroraVeilTotal ? side->auroraVeilTotal : 5u));
		nRows++;
	}
	if (side->tailwindTurns > 0 || (side->sideStatusMask & (1u << 4))) {
		rows[nRows].aid = POKE_UI_SIDE_TAILWIND;
		rows[nRows].bg = 0xFF1E9E76u; rows[nRows].bd = 0xFF116A4Eu;
		if (side->tailwindTurns > 0) {
			snprintf(rows[nRows].text, sizeof(rows[nRows].text), "おいかぜ %u/4", (unsigned) side->tailwindTurns);
		} else {
			snprintf(rows[nRows].text, sizeof(rows[nRows].text), "おいかぜ ∞");
		}
		nRows++;
	}
	if (side->safeguardTurns > 0 || (side->sideStatusMask & (1u << 2))) {
		rows[nRows].aid = POKE_UI_SIDE_WARD;
		rows[nRows].bg = 0xFF4F9E68u; rows[nRows].bd = 0xFF2B683Eu;
		if (side->safeguardTurns > 0) {
			snprintf(rows[nRows].text, sizeof(rows[nRows].text), "しんぴのまもり %u/5", (unsigned) side->safeguardTurns);
		} else {
			snprintf(rows[nRows].text, sizeof(rows[nRows].text), "しんぴのまもり ∞");
		}
		nRows++;
	}
	if (side->mistTurns > 0 || (side->sideStatusMask & (1u << 3))) {
		rows[nRows].aid = POKE_UI_SIDE_WARD;
		rows[nRows].bg = 0xFF6C88A8u; rows[nRows].bd = 0xFF425972u;
		if (side->mistTurns > 0) {
			snprintf(rows[nRows].text, sizeof(rows[nRows].text), "しろいきり %u/5", (unsigned) side->mistTurns);
		} else {
			snprintf(rows[nRows].text, sizeof(rows[nRows].text), "しろいきり ∞");
		}
		nRows++;
	}
	if (side->pledgeTurns > 0) {
		rows[nRows].aid = POKE_UI_SIDE_WARD;
		rows[nRows].bg = 0xFF8C5CA8u; rows[nRows].bd = 0xFF583370u;
		snprintf(rows[nRows].text, sizeof(rows[nRows].text), "ちかい効果 %u/4", (unsigned) side->pledgeTurns);
		nRows++;
	}

	if (nRows == 0) {
		DrawLabel(p, 8, 0xFF7B8CA4u, "壁・サポート効果なし",
			bx + bw / 2, wBoxY + 46, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		/* Render 2-column spacious icon pills (up to 6 visible + overflow) */
		int cellW = (bw - 20) / 2;
		for (unsigned r = 0; r < nRows && r < 4u; ++r) {
			int cx = bx + 8 + (int) (r & 1u) * (cellW + 4);
			int cy = wBoxY + 22 + (int) (r >> 1u) * 26;
			DrawRoundedRectFill(p, cx, cy, cellW, 22, 4, rows[r].bg);
			DrawRoundedRectBorder(p, cx, cy, cellW, 22, 4, rows[r].bd, 1);
			struct mImage* ico = LoadUiSprite(ext, rows[r].aid);
			if (ico) {
				BlitUiSprite(targetImg, ico, cx + 4, cy + 4);
				DrawLabelBold(ext, p, 7, 0xFFFFFFFFu, rows[r].text,
					cx + 21, cy + 11, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				DrawLabelBold(ext, p, 7, 0xFFFFFFFFu, rows[r].text,
					cx + cellW / 2, cy + 11, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}
	}

	/* Lower sub-box: Entry Hazards */
	int hBoxY = wBoxY + wBoxH + 6;
	int hBoxH = h - (hBoxY - y) - 8;
	DrawRoundedRectFill(p, bx, hBoxY, bw, hBoxH, 4, 0xC8101520u);
	DrawRoundedRectBorder(p, bx, hBoxY, bw, hBoxH, 4, 0xFF2E3A4Eu, 1);
	DrawLabelBold(ext, p, 7, 0xFF9FB0C8u, "設置技（ハザード）",
		bx + 8, hBoxY + 11, mALIGN_LEFT | mALIGN_VCENTER);

	int hx = bx + 8;
	int hMaxX = bx + bw - 8;
	int hy = hBoxY + 22;
	unsigned hDrawn = 0;
	char hBuf[24];
	if (side->hazardFlags & POKE_BATTLE_HAZARD_STEALTH_ROCK) {
		if (TryDrawIconPill(ext, p, targetImg, &hx, hMaxX, hy, 20, 7, true,
			0xFF8C7044u, 0xFF594326u, 0xFFFFFFFFu, POKE_UI_SIDE_ROCK, "ステロ", 1.0f)) hDrawn++;
	}
	if (side->spikesLayers > 0) {
		snprintf(hBuf, sizeof(hBuf), "まきびし×%u", (unsigned) side->spikesLayers);
		if (TryDrawIconPill(ext, p, targetImg, &hx, hMaxX, hy, 20, 7, true,
			0xFFA68646u, 0xFF6B5326u, 0xFFFFFFFFu, POKE_UI_SIDE_SPIKES, hBuf, 1.0f)) hDrawn++;
	}
	if (side->toxicSpikesLayers > 0) {
		snprintf(hBuf, sizeof(hBuf), "どくびし×%u", (unsigned) side->toxicSpikesLayers);
		if (TryDrawIconPill(ext, p, targetImg, &hx, hMaxX, hy, 20, 7, true,
			0xFF8E4AA8u, 0xFF5A2A70u, 0xFFFFFFFFu, POKE_UI_SIDE_TSPIKES, hBuf, 1.0f)) hDrawn++;
	}
	if (side->hazardFlags & POKE_BATTLE_HAZARD_STICKY_WEB) {
		if (TryDrawIconPill(ext, p, targetImg, &hx, hMaxX, hy, 20, 7, true,
			0xFF6B9648u, 0xFF3E5E26u, 0xFFFFFFFFu, POKE_UI_SIDE_WEB, "ねばねば", 1.0f)) hDrawn++;
	}
	if (side->hazardFlags & POKE_BATTLE_HAZARD_STEELSURGE) {
		if (TryDrawIconPill(ext, p, targetImg, &hx, hMaxX, hy, 20, 7, true,
			0xFF6E8096u, 0xFF425060u, 0xFFFFFFFFu, POKE_UI_SIDE_ROCK, "コウジン", 1.0f)) hDrawn++;
	}
	if (hDrawn == 0) {
		DrawLabel(p, 8, 0xFF7B8CA4u, "設置技なし",
			bx + bw / 2, hBoxY + 32, mALIGN_HCENTER | mALIGN_VCENTER);
	}
}

/*
 * Draws one compact 4-mon quick status card at the bottom of HPT5 Page 0
 * (Field State) so players can check HP/status/stages and jump to Page 1.
 */
static void DrawBattleHudQuickMonSlot(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* targetImg,
	const struct PoketopiaBattleHudPacket* pkt, uint8_t slot, int x, int y, int w, int h) {
	const struct PoketopiaBattleMonView* mon = &pkt->battlers[slot];
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	bool isOpp = (slot >= 2u);
	bool focused = (pkt->focusSlot == slot);
	bool present = ((mon->flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0 && mon->species != 0);

	uint32_t bg = focused ? 0xE8242E42u : 0xD4141B28u;
	uint32_t bd = focused ? 0xFFF06824u : (isOpp ? 0xFF6E2B3Au : 0xFF235C4Au);
	DrawRoundedRectFill(p, x, y, w, h, 5, bg);
	DrawRoundedRectBorder(p, x, y, w, h, 5, bd, focused ? 2 : 1);
	DrawBox(p, x + 2, y + 3, 3, h - 6, isOpp ? 0xFFE62845u : 0xFF1E9E76u, 0, 0);

	if (!present) {
		DrawLabel(p, 7, 0xFF6F8098u, isOpp ? "相手空き" : "自分空き",
			x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		return;
	}

	struct mImage* iconImg = LoadCachedSprite(ext, POKE_SPRITE_ICON, ResolveBattleSpriteSpecies(mon));
	if (iconImg) {
		BlitUiSprite(targetImg, iconImg, x + 7, y + 8);
	}

	char spBuf[32];
	const char* spName = LookupName(spTable, sSpeciesNamesFallback,
		sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
		mon->species, spBuf, sizeof(spBuf), "MON");
	int namePt = 8;
	while (namePt > 6 && TextWidthPxBold(ext, p, namePt, spName) > w - 48) {
		namePt--;
	}
	DrawLabelBold(ext, p, namePt, 0xFFFFFFFFu, spName, x + 42, y + 14, mALIGN_LEFT | mALIGN_VCENTER);

	/* Compact HP gauge + value */
	uint8_t pct = (mon->hpPercent <= 100u) ? mon->hpPercent : 100u;
	int barX = x + 42;
	int barY = y + 26;
	int barW = w - 50;
	DrawBox(p, barX, barY, barW, 6, 0xFF0A0E16u, 0xFF3E4B62u, 1);
	if (pct > 0) {
		int fw = (int) (((uint32_t) (barW - 2) * (uint32_t) pct) / 100u);
		if (fw < 2) fw = 2;
		uint32_t hpCol = (pct > 50u) ? 0xFF20C866u : ((pct > 20u) ? 0xFFEEB618u : 0xFFE62845u);
		DrawBox(p, barX + 1, barY + 1, fw, 4, hpCol, 0, 0);
	}

	char hpBuf[24];
	if (!isOpp) {
		snprintf(hpBuf, sizeof(hpBuf), "%u/%u", (unsigned) mon->hp, (unsigned) mon->maxHp);
	} else {
		snprintf(hpBuf, sizeof(hpBuf), "%u%%", (unsigned) pct);
	}
	DrawLabelBold(ext, p, 7, 0xFFD8E4F2u, hpBuf, x + 42, y + 44, mALIGN_LEFT | mALIGN_VCENTER);

	/* Status / stage micro-tag on right */
	static const char* const sStatusShort[8] = { "", "ねむり", "どく", "もうどく", "やけど", "まひ", "こおり", "しも" };
	static const uint32_t sStatusCol[8] = { 0, 0xFF6B7280u, 0xFF9E44A1u, 0xFF6B2A78u, 0xFFD9532Fu, 0xFFC89B14u, 0xFF3FA6C4u, 0xFF3B76B8u };
	bool isAlive = ((mon->flags & POKE_BATTLE_MON_FLAG_ALIVE) != 0);
	if (!isAlive || (mon->status1Code > 0 && mon->status1Code < 8u)) {
		const char* sLbl = !isAlive ? "ひんし" : sStatusShort[mon->status1Code];
		uint32_t sBg = !isAlive ? 0xFF525B6Bu : sStatusCol[mon->status1Code];
		int sw = TextWidthPxBold(ext, p, 6, sLbl) + 8;
		DrawRoundedRectFill(p, x + w - sw - 6, y + 37, sw, 14, 3, sBg);
		DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, sLbl, x + w - sw / 2 - 6, y + 44, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (mon->activeGimmick == 5u) {
		DrawRoundedRectFill(p, x + w - 42, y + 37, 36, 14, 3, 0xFFF6C038u);
		DrawLabelBold(ext, p, 6, 0xFF161A22u, "★T", x + w - 24, y + 44, mALIGN_HCENTER | mALIGN_VCENTER);
	}
}

/*
 * Renders the 720x480 In-Battle Field State HD HUD (HPT5 v1) as a translucent
 * 2-page modal overlay directly on top of the live battle frame (`out720x480`),
 * keeping the dimmed battle scene visible underneath:
 *   Page 0 (`場の状態`):   Global weather/terrain/rooms + Player/Opp side panels + 4-mon quick bar
 *   Page 1 (`ポケモン詳細`): Compact field strip + 4-battler cards + focused mon detail console
 *
 * Params:
 *   ext        - Extension context holding battleHudPacket, fonts, and assets.
 *   out720x480 - Destination 720x480 live frame buffer.
 *   outStride  - Row stride in pixels of out720x480.
 * Returns:
 *   None (void).
 * Preconditions:
 *   ext != NULL and out720x480 != NULL.
 * Postconditions:
 *   Composites header BAL/BONUS/PAS pills and player/opponent passive readouts
 *   strictly from ROM packet fields (never infers unrevealed opponent passives).
 * Edge cases:
 *   Shows "パッシブ: 未確認" for opponents when POKE_BALANCE_MASK_PASSIVE is set
 *   and battlerPassiveAbilities[fSlot] == 0; leaves layout untouched when OFF.
 */
static void DrawBattleHudOverlayOnFrame(struct GBAPoketopiaExt* ext, mColor* out720x480, size_t outStride) {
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
		.width = POKE_EXT_OUT_WIDTH,
		.height = POKE_EXT_OUT_HEIGHT,
		.stride = (unsigned) outStride,
		.depth = BYTES_PER_PIXEL,
		.palSize = 0,
		.format = mCOLOR_NATIVE,
	};
	struct mPainter painter;
	mPainterInit(&painter, &frameImg);
	painter.blend = true;
	painter.font = ext->font;

	const struct PoketopiaBattleHudPacket* pkt = &ext->battleHudPacket;
	uint8_t activePage = (pkt->activePage < POKE_BATTLE_HUD_PAGE_COUNT)
		? pkt->activePage
		: (uint8_t) POKE_BATTLE_HUD_PAGE_FIELD;
	uint8_t pTotal = (pkt->sides[0].hazardFlags >> 4) & 0x0Fu;
	uint8_t oTotal = (pkt->sides[1].hazardFlags >> 4) & 0x0Fu;
	if (pTotal > 6u) pTotal = 6u;
	if (oTotal > 6u) oTotal = 6u;

	/* 1. Translucent dark scrim over live battle scene so Pokémon remain softly visible */
	DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0x82080B12u, 0, 0);

	/* 2. Floating frosted obsidian modal container (x=10..709, y=10..469) */
	const int mx = 10, my = 10, mw = 700, mh = 460;
	DrawRoundedRectFill(&painter, mx + 3, my + 4, mw, mh, 8, 0x7A04060Au);
	DrawRoundedRectFill(&painter, mx, my, mw, mh, 8, 0xB2101520u);
	DrawRoundedRectBorder(&painter, mx, my, mw, mh, 8, 0xFF4A5A74u, 2);

	/* =====================================================================
	 * Unified Header Bar + [L] / [R] Page Switch Tabs (y=12..50)
	 * ===================================================================== */
	DrawBox(&painter, mx + 2, my + 2, mw - 4, 38, 0xE8151B27u, 0, 0);
	DrawBox(&painter, mx + 2, my + 40, (mw - 4) / 2, 2, 0xFF1E9E76u, 0, 0);
	DrawBox(&painter, mx + 2 + (mw - 4) / 2, my + 40, (mw - 4) / 2, 2, 0xFFE62845u, 0, 0);

	bool hasBalPills = ((pkt->balanceModeMask & POKE_BALANCE_MASK_VISIBLE_PILLS) != 0u);
	char fmtBuf[48];
	snprintf(fmtBuf, sizeof(fmtBuf), "%s T%u",
		pkt->isDoubles ? "ダブル" : "シングル",
		(unsigned) (pkt->turnNumber > 0 ? pkt->turnNumber : 1u));
	int fmtX = hasBalPills ? 125 : 134;
	int fmtW = hasBalPills ? 68 : 86;
	int pBallSlabX = hasBalPills ? 197 : 224;
	int vsX = hasBalPills ? 306 : 333;
	int oBallSlabX = hasBalPills ? 315 : 342;
	int lBtnX = hasBalPills ? 502 : 456;
	int tab0X = hasBalPills ? 528 : 482;
	int tab0W = hasBalPills ? 66 : 94;
	int tab1X = hasBalPills ? 598 : 580;
	int tab1W = hasBalPills ? 78 : 96;

	struct mImage* hudEmblem = LoadUiSprite(ext, POKE_UI_EMBLEM_BATTLE_HUD);
	int titleX = hudEmblem ? 50 : 22;
	int titleMaxPt = hudEmblem ? 10 : 11;
	/* Keep >= 5 px clearance from the slanted turn slab's bottom-left edge (fmtX - 5). */
	int titleMaxW = (fmtX - 10) - titleX;
	if (hudEmblem) {
		BlitUiSprite(&frameImg, hudEmblem, 18, 17);
	}
	DrawLabelBoldFit(ext, &painter, titleMaxPt, 7, titleMaxW, 0xFFFFFFFFu, "バトル状況", titleX, 31, mALIGN_LEFT | mALIGN_VCENTER);

	DrawSlantedSlab(&painter, fmtX, 18, fmtW, 24, -5, -5, 0xFF222A38u, 0xFF4B5C78u, 0);
	DrawLabelBoldFit(ext, &painter, 7, 5, fmtW - 8, 0xFFE5ECF4u, fmtBuf, fmtX + fmtW / 2, 30, mALIGN_HCENTER | mALIGN_VCENTER);

	uint8_t pBalls[6] = { 0 };
	uint8_t oBalls[6] = { 0 };
	for (unsigned i = 0; i < 6u; ++i) {
		if (i < pTotal) {
			pBalls[i] = (i < pkt->sides[0].alivePartyCount) ? POKE_BALL_ALIVE : POKE_BALL_FAINTED;
		}
		if (i < oTotal) {
			oBalls[i] = (i < pkt->sides[1].alivePartyCount) ? POKE_BALL_ALIVE : POKE_BALL_FAINTED;
		}
	}
	DrawSlantedSlab(&painter, pBallSlabX, 18, 100, 24, -5, -5, 0xFF1A2624u, 0xFF1E9E76u, 0);
	DrawPartyBallRow(ext, &painter, &frameImg, pBalls, pBallSlabX + 6, 23, 1.0f);
	DrawLabelBold(ext, &painter, 7, 0xFFF6C038u, "VS", vsX, 30, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawSlantedSlab(&painter, oBallSlabX, 18, 100, 24, -5, -5, 0xFF281A22u, 0xFFE62845u, 0);
	DrawPartyBallRow(ext, &painter, &frameImg, oBalls, oBallSlabX + 6, 23, 1.0f);

	if (hasBalPills) {
		/* maxW=80 keeps >= 3 px clearance from oBallSlab top-right (415) and 4 px to lBtn (502). */
		DrawBalanceModePills(ext, &painter, pkt->balanceModeMask, 498, 21, 18, 80, true, 1.0f);
	}

	/* Interactive Page Tabs: [L] [ 場の状態 ] [ ポケモン詳細 ] [R] */
	DrawRoundedRectFill(&painter, lBtnX, 20, 22, 20, 4, 0xFF263042u);
	DrawRoundedRectBorder(&painter, lBtnX, 20, 22, 20, 4, 0xFF6B7F9Eu, 1);
	DrawLabelBold(ext, &painter, 7, 0xFFE2EAF4u, "L", lBtnX + 11, 30, mALIGN_HCENTER | mALIGN_VCENTER);

	bool tab0Active = (activePage == POKE_BATTLE_HUD_PAGE_FIELD);
	DrawRoundedRectFill(&painter, tab0X, 17, tab0W, 26, 4, tab0Active ? 0xFF1E9E76u : 0xDD1E2634u);
	DrawRoundedRectBorder(&painter, tab0X, 17, tab0W, 26, 4, tab0Active ? 0xFFF6C038u : 0xFF475569u, tab0Active ? 2 : 1);
	DrawLabelBoldFit(ext, &painter, 8, 6, tab0W - 8, tab0Active ? 0xFFFFFFFFu : 0xFFA2B2C8u, "場の状態",
		tab0X + tab0W / 2, 30, mALIGN_HCENTER | mALIGN_VCENTER);

	bool tab1Active = (activePage == POKE_BATTLE_HUD_PAGE_DETAIL);
	DrawRoundedRectFill(&painter, tab1X, 17, tab1W, 26, 4, tab1Active ? 0xFFF06824u : 0xDD1E2634u);
	DrawRoundedRectBorder(&painter, tab1X, 17, tab1W, 26, 4, tab1Active ? 0xFFF6C038u : 0xFF475569u, tab1Active ? 2 : 1);
	DrawLabelBoldFit(ext, &painter, 8, 6, tab1W - 8, tab1Active ? 0xFFFFFFFFu : 0xFFA2B2C8u, "ポケモン詳細",
		tab1X + tab1W / 2, 30, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawRoundedRectFill(&painter, 680, 20, 22, 20, 4, 0xFF263042u);
	DrawRoundedRectBorder(&painter, 680, 20, 22, 20, 4, 0xFF6B7F9Eu, 1);
	DrawLabelBold(ext, &painter, 7, 0xFFE2EAF4u, "R", 691, 30, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Shared Weather / Terrain Tables */
	static const char* const sWeatherNames[11] = {
		"なし", "あめ", "おおあめ", "豪雨", "にほんばれ", "おおひでり",
		"すなあらし", "あられ", "ゆき", "きり", "らんきりゅう"
	};
	static const uint32_t sWeatherBgs[11] = {
		0xFF2C3444u, 0xFF3A82E0u, 0xFF225CB0u, 0xFF225CB0u, 0xFFE06024u, 0xFFC43B14u,
		0xFFB8923Au, 0xFF4EB8C8u, 0xFF5DAFD4u, 0xFF7B8C9Eu, 0xFF3A9478u
	};
	static const char* const sTerrainNames[5] = { "なし", "グラスフィールド", "ミストフィールド", "エレキフィールド", "サイコフィールド" };
	static const char* const sTerrainShort[5] = { "なし", "グラス", "ミスト", "エレキ", "サイコ" };
	static const uint32_t sTerrainBgs[5] = { 0xFF2C3444u, 0xFF4CA844u, 0xFFD86EA8u, 0xFFD4A818u, 0xFFE04878u };
	uint8_t wId = (pkt->weather < 11u) ? pkt->weather : 0u;
	uint8_t tId = (pkt->terrain < 5u) ? pkt->terrain : 0u;

	if (activePage == POKE_BATTLE_HUD_PAGE_FIELD) {
		/* =================================================================
		 * PAGE 0: Dedicated Field & Side State View over Dimmed Battle
		 * ================================================================= */
		int gx = 20, gy = 58, gw = 680, gh = 114;
		DrawRoundedRectFill(&painter, gx, gy, gw, gh, 6, 0xD8151C28u);
		DrawRoundedRectBorder(&painter, gx, gy, gw, gh, 6, 0xFF3E4E68u, 1);
		DrawSlantedSlab(&painter, gx + 1, gy + 1, 68, 22, 0, -6, 0xFF1E9E76u, 0, 0xFF3AC496u);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "場全体", gx + 31, gy + 12, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabel(&painter, 7, 0xFFB0C0D8u, "天候・フィールド・ルーム・全体効果",
			gx + 76, gy + 12, mALIGN_LEFT | mALIGN_VCENTER);
		DrawRoundedRectFill(&painter, gx + gw - 122, gy + 4, 114, 16, 3, 0xFF232B3Cu);
		DrawRoundedRectBorder(&painter, gx + gw - 122, gy + 4, 114, 16, 3, 0xFFF6C038u, 1);
		DrawLabelBold(ext, &painter, 6, 0xFFF6E3A4u, "公開情報のみ表示",
			gx + gw - 65, gy + 12, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Weather Card (left) */
		int wx = gx + 10, wy = gy + 28, cw = 325, ch = 44;
		DrawRoundedRectFill(&painter, wx, wy, cw, ch, 5, 0xDD101622u);
		DrawRoundedRectBorder(&painter, wx, wy, cw, ch, 5, (wId > 0) ? sWeatherBgs[wId] : 0xFF344156u, 1);
		DrawBox(&painter, wx + 2, wy + 3, 5, ch - 6, sWeatherBgs[wId], 0, 0);
		if (wId > 0) {
			struct mImage* wIco = LoadUiSprite(ext, BattleWeatherAssetId(wId));
			if (wIco) BlitUiSprite(&frameImg, wIco, wx + 13, wy + 15);
		}
		DrawLabel(&painter, 7, 0xFF94A3B8u, "天候", wx + 32, wy + 12, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 10, (wId > 0) ? 0xFFFFFFFFu : 0xFF7B8CA4u,
			sWeatherNames[wId], wx + 32, wy + 30, mALIGN_LEFT | mALIGN_VCENTER);
		if (wId > 0) {
			char wTurnBuf[32];
			bool wPerm = ((pkt->fieldFlags & POKE_BATTLE_FIELD_WEATHER_PERM) != 0 || pkt->weatherTurns == 0);
			if (wPerm) {
				snprintf(wTurnBuf, sizeof(wTurnBuf), "∞ 永続");
			} else {
				snprintf(wTurnBuf, sizeof(wTurnBuf), "残 %u / %u ターン",
					(unsigned) pkt->weatherTurns, (unsigned) (pkt->weatherTotal ? pkt->weatherTotal : 5u));
			}
			DrawLabelBold(ext, &painter, 8, 0xFFF6E3A4u, wTurnBuf, wx + cw - 10, wy + 15, mALIGN_RIGHT | mALIGN_VCENTER);
			int pbX = wx + cw - 110, pbY = wy + 28, pbW = 100;
			DrawBox(&painter, pbX, pbY, pbW, 6, 0xFF0A0D14u, 0xFF3E4B62u, 1);
			int fillW = wPerm ? (pbW - 2) : (int) (((uint32_t) (pbW - 2) * (uint32_t) pkt->weatherTurns) / (pkt->weatherTotal ? pkt->weatherTotal : 5u));
			if (fillW > pbW - 2) fillW = pbW - 2;
			if (fillW > 0) DrawBox(&painter, pbX + 1, pbY + 1, fillW, 4, sWeatherBgs[wId], 0, 0);
		} else {
			DrawLabel(&painter, 7, 0xFF6B7C94u, "---", wx + cw - 12, wy + 22, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Terrain Card (right) */
		int tx = wx + cw + 10;
		DrawRoundedRectFill(&painter, tx, wy, cw, ch, 5, 0xDD101622u);
		DrawRoundedRectBorder(&painter, tx, wy, cw, ch, 5, (tId > 0) ? sTerrainBgs[tId] : 0xFF344156u, 1);
		DrawBox(&painter, tx + 2, wy + 3, 5, ch - 6, sTerrainBgs[tId], 0, 0);
		if (tId > 0) {
			struct mImage* tIco = LoadUiSprite(ext, BattleTerrainAssetId(tId));
			if (tIco) BlitUiSprite(&frameImg, tIco, tx + 13, wy + 15);
		}
		DrawLabel(&painter, 7, 0xFF94A3B8u, "フィールド", tx + 32, wy + 12, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 9, (tId > 0) ? 0xFFFFFFFFu : 0xFF7B8CA4u,
			sTerrainNames[tId], tx + 32, wy + 30, mALIGN_LEFT | mALIGN_VCENTER);
		if (tId > 0) {
			char tTurnBuf[32];
			bool tPerm = ((pkt->fieldFlags & POKE_BATTLE_FIELD_TERRAIN_PERM) != 0 || pkt->terrainTurns == 0);
			if (tPerm) {
				snprintf(tTurnBuf, sizeof(tTurnBuf), "∞ 永続");
			} else {
				snprintf(tTurnBuf, sizeof(tTurnBuf), "残 %u / %u ターン",
					(unsigned) pkt->terrainTurns, (unsigned) (pkt->terrainTotal ? pkt->terrainTotal : 5u));
			}
			DrawLabelBold(ext, &painter, 8, 0xFFF6E3A4u, tTurnBuf, tx + cw - 10, wy + 15, mALIGN_RIGHT | mALIGN_VCENTER);
			int pbX = tx + cw - 110, pbY = wy + 28, pbW = 100;
			DrawBox(&painter, pbX, pbY, pbW, 6, 0xFF0A0D14u, 0xFF3E4B62u, 1);
			int fillW = tPerm ? (pbW - 2) : (int) (((uint32_t) (pbW - 2) * (uint32_t) pkt->terrainTurns) / (pkt->terrainTotal ? pkt->terrainTotal : 5u));
			if (fillW > pbW - 2) fillW = pbW - 2;
			if (fillW > 0) DrawBox(&painter, pbX + 1, pbY + 1, fillW, 4, sTerrainBgs[tId], 0, 0);
		} else {
			DrawLabel(&painter, 7, 0xFF6B7C94u, "---", tx + cw - 12, wy + 22, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Global Rooms & Effects Row */
		int ry = gy + 78;
		DrawRoundedRectFill(&painter, gx + 10, ry, gw - 20, 28, 4, 0xC8101622u);
		DrawRoundedRectBorder(&painter, gx + 10, ry, gw - 20, 28, 4, 0xFF2E3A4Eu, 1);
		DrawLabelBold(ext, &painter, 7, 0xFF9FB0C8u, "ルーム・全体", gx + 18, ry + 14, mALIGN_LEFT | mALIGN_VCENTER);
		int fx = gx + 94;
		int maxFx = gx + gw - 16;
		int fy = ry + 4;
		unsigned extraGlobal = 0;
		char fBuf[40];
		if (pkt->trickRoomTurns > 0 || (pkt->fieldFlags & POKE_BATTLE_FIELD_TRICK_ROOM_PERM)) {
			snprintf(fBuf, sizeof(fBuf), pkt->trickRoomTurns > 0 ? "トリックルーム %u/5" : "トリックルーム ∞", (unsigned) pkt->trickRoomTurns);
			TryDrawIconPill(ext, &painter, &frameImg, &fx, maxFx, fy, 20, 7, true,
				0xFF6A4CA8u, 0xFF452E75u, 0xFFFFFFFFu, POKE_UI_FIELD_TRICKROOM, fBuf, 1.0f);
			extraGlobal++;
		}
		if (pkt->gravityTurns > 0 || (pkt->fieldFlags & POKE_BATTLE_FIELD_GRAVITY_PERM)) {
			snprintf(fBuf, sizeof(fBuf), pkt->gravityTurns > 0 ? "じゅうりょく %u/5" : "じゅうりょく ∞", (unsigned) pkt->gravityTurns);
			TryDrawIconPill(ext, &painter, &frameImg, &fx, maxFx, fy, 20, 7, true,
				0xFF4F5F9Au, 0xFF333F6Bu, 0xFFFFFFFFu, POKE_UI_FIELD_GRAVITY, fBuf, 1.0f);
			extraGlobal++;
		}
		if (pkt->magicRoomTurns > 0 || (pkt->fieldFlags & POKE_BATTLE_FIELD_MAGIC_ROOM_PERM)) {
			snprintf(fBuf, sizeof(fBuf), pkt->magicRoomTurns > 0 ? "マジックルーム %u/5" : "マジックルーム ∞", (unsigned) pkt->magicRoomTurns);
			TryDrawFlowPill(&painter, &fx, maxFx, fy, 20, 0xFF964B8Au, 0xFF632D5Au, 0xFFFFFFFFu, fBuf);
			extraGlobal++;
		}
		if (pkt->wonderRoomTurns > 0 || (pkt->fieldFlags & POKE_BATTLE_FIELD_WONDER_ROOM_PERM)) {
			snprintf(fBuf, sizeof(fBuf), pkt->wonderRoomTurns > 0 ? "ワンダールーム %u/5" : "ワンダールーム ∞", (unsigned) pkt->wonderRoomTurns);
			TryDrawFlowPill(&painter, &fx, maxFx, fy, 20, 0xFF2E7D8Bu, 0xFF1D525Cu, 0xFFFFFFFFu, fBuf);
			extraGlobal++;
		}
		if (pkt->fairyLockTurns > 0) {
			snprintf(fBuf, sizeof(fBuf), "フェアリーロック %u/2", (unsigned) pkt->fairyLockTurns);
			TryDrawFlowPill(&painter, &fx, maxFx, fy, 20, 0xFFC2588Cu, 0xFF85375Du, 0xFFFFFFFFu, fBuf);
			extraGlobal++;
		}
		if (pkt->fieldFlags & POKE_BATTLE_FIELD_NEUTRALIZING_GAS) {
			TryDrawFlowPill(&painter, &fx, maxFx, fy, 20, 0xFF586368u, 0xFF363E42u, 0xFFFFFFFFu, "かがくへんかガス");
			extraGlobal++;
		}
		if (pkt->fieldFlags & POKE_BATTLE_FIELD_ION_DELUGE) {
			TryDrawFlowPill(&painter, &fx, maxFx, fy, 20, 0xFFC28B1Au, 0xFF855E0Eu, 0xFFFFFFFFu, "プラズマシャワー");
			extraGlobal++;
		}
		if (pkt->mudSportTurns > 0) {
			snprintf(fBuf, sizeof(fBuf), "どろあそび %u/5", (unsigned) pkt->mudSportTurns);
			TryDrawFlowPill(&painter, &fx, maxFx, fy, 20, 0xFF9A7844u, 0xFF69502Bu, 0xFFFFFFFFu, fBuf);
			extraGlobal++;
		}
		if (pkt->waterSportTurns > 0) {
			snprintf(fBuf, sizeof(fBuf), "みずあそび %u/5", (unsigned) pkt->waterSportTurns);
			TryDrawFlowPill(&painter, &fx, maxFx, fy, 20, 0xFF3A82C8u, 0xFF24578Au, 0xFFFFFFFFu, fBuf);
			extraGlobal++;
		}
		if (extraGlobal == 0) {
			DrawLabel(&painter, 7, 0xFF7B8CA4u, "ルーム・その他全体効果なし", fx + 4, ry + 14, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Two Spacious Side Panels: Player Side (left) & Opponent Side (right) (y=180..352) */
		DrawBattleHudFieldSidePanel(ext, &painter, &frameImg, &pkt->sides[0], 20, 180, 334, 172, false, pTotal);
		DrawBattleHudFieldSidePanel(ext, &painter, &frameImg, &pkt->sides[1], 366, 180, 334, 172, true, oTotal);

		/* Compact 4-Battler Quick Status Strip (y=360..432) */
		DrawLabelBold(ext, &painter, 7, 0xFFA2B2C8u, "場のポケモン状況（[◀/▶] で選択  [A] で詳細・バインド等を確認）",
			22, 368, mALIGN_LEFT | mALIGN_VCENTER);
		for (uint8_t s = 0; s < 4u; ++s) {
			int qx = 20 + (int) s * 172;
			DrawBattleHudQuickMonSlot(ext, &painter, &frameImg, pkt, s, qx, 376, 164, 56);
		}
	} else {
		/* =================================================================
		 * PAGE 1: Dedicated 4-Battler Detail Inspector over Dimmed Battle
		 * ================================================================= */
		/* Compact Global Field Reminder Strip (y=56..82) */
		DrawRoundedRectFill(&painter, 16, 56, 688, 26, 4, 0xD4161D2Au);
		DrawRoundedRectBorder(&painter, 16, 56, 688, 26, 4, 0xFF3E4C64u, 1);
		DrawSlantedSlab(&painter, 17, 57, 52, 24, 0, -5, 0xFF1E9E76u, 0, 0);
		DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "場全体", 40, 69, mALIGN_HCENTER | mALIGN_VCENTER);

		int fx = 76;
		int maxFx = 576;
		int fy = 60;
		char fBuf[40];
		if (wId > 0) {
			if ((pkt->fieldFlags & POKE_BATTLE_FIELD_WEATHER_PERM) != 0 || pkt->weatherTurns == 0) {
				snprintf(fBuf, sizeof(fBuf), "%s ∞", sWeatherNames[wId]);
			} else {
				snprintf(fBuf, sizeof(fBuf), "%s %u/%u", sWeatherNames[wId], (unsigned) pkt->weatherTurns, (unsigned) pkt->weatherTotal);
			}
			TryDrawIconPill(ext, &painter, &frameImg, &fx, maxFx, fy, 18, 7, true,
				sWeatherBgs[wId], 0xFF161A22u, 0xFFFFFFFFu, BattleWeatherAssetId(wId), fBuf, 1.0f);
		} else {
			TryDrawFlowPill(&painter, &fx, maxFx, fy, 18, 0xFF283142u, 0xFF475569u, 0xFFB0BDD0u, "天候: なし");
		}
		if (tId > 0) {
			if ((pkt->fieldFlags & POKE_BATTLE_FIELD_TERRAIN_PERM) != 0 || pkt->terrainTurns == 0) {
				snprintf(fBuf, sizeof(fBuf), "%s ∞", sTerrainShort[tId]);
			} else {
				snprintf(fBuf, sizeof(fBuf), "%s %u/%u", sTerrainShort[tId], (unsigned) pkt->terrainTurns, (unsigned) pkt->terrainTotal);
			}
			TryDrawIconPill(ext, &painter, &frameImg, &fx, maxFx, fy, 18, 7, true,
				sTerrainBgs[tId], 0xFF161A22u, 0xFFFFFFFFu, BattleTerrainAssetId(tId), fBuf, 1.0f);
		} else {
			TryDrawFlowPill(&painter, &fx, maxFx, fy, 18, 0xFF283142u, 0xFF475569u, 0xFFB0BDD0u, "フィールド: なし");
		}
		if (pkt->trickRoomTurns > 0 || (pkt->fieldFlags & POKE_BATTLE_FIELD_TRICK_ROOM_PERM)) {
			snprintf(fBuf, sizeof(fBuf), pkt->trickRoomTurns > 0 ? "TR %u/5" : "TR ∞", (unsigned) pkt->trickRoomTurns);
			TryDrawIconPill(ext, &painter, &frameImg, &fx, maxFx, fy, 18, 7, true,
				0xFF6A4CA8u, 0xFF452E75u, 0xFFFFFFFFu, POKE_UI_FIELD_TRICKROOM, fBuf, 1.0f);
		}
		if (pkt->gravityTurns > 0 || (pkt->fieldFlags & POKE_BATTLE_FIELD_GRAVITY_PERM)) {
			snprintf(fBuf, sizeof(fBuf), pkt->gravityTurns > 0 ? "重力 %u/5" : "重力 ∞", (unsigned) pkt->gravityTurns);
			TryDrawIconPill(ext, &painter, &frameImg, &fx, maxFx, fy, 18, 7, true,
				0xFF4F5F9Au, 0xFF333F6Bu, 0xFFFFFFFFu, POKE_UI_FIELD_GRAVITY, fBuf, 1.0f);
		}
		DrawRoundedRectFill(&painter, 582, 61, 114, 16, 3, 0xFF232B3Cu);
		DrawRoundedRectBorder(&painter, 582, 61, 114, 16, 3, 0xFFF6C038u, 1);
		DrawLabelBold(ext, &painter, 6, 0xFFF6E3A4u, "公開情報のみ表示", 639, 69, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Side Mini-Headers (y=88..108) */
		char pSideHdr[48], oSideHdr[48];
		snprintf(pSideHdr, sizeof(pSideHdr), "残 %u / %u体", (unsigned) pkt->sides[0].alivePartyCount, (unsigned) pTotal);
		snprintf(oSideHdr, sizeof(oSideHdr), "残 %u / %u体", (unsigned) pkt->sides[1].alivePartyCount, (unsigned) oTotal);

		DrawSlantedSlab(&painter, 16, 88, 342, 20, 0, -6, 0xE61E9E76u, 0xFF116A4Eu, 0xFF3AC496u);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "自分サイド", 24, 98, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 8, 0xFFEAF7EEu, pSideHdr, 348, 98, mALIGN_RIGHT | mALIGN_VCENTER);

		DrawSlantedSlab(&painter, 362, 88, 342, 20, 6, 0, 0xE6E62845u, 0xFF9E182Eu, 0xFFFF5C75u);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "相手サイド", 374, 98, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 8, 0xFFFFE8ECu, oSideHdr, 696, 98, mALIGN_RIGHT | mALIGN_VCENTER);

		/* 2x2 Active Battler Cards (342x91 exact sprite fit, y=112..300)
		 * In Doubles, place Screen-Left Opponent (slot 3, far Y=32) on top and
		 * Screen-Right Opponent (slot 2, near Y=40) on bottom to match live HUD bars. */
		DrawBattleMonCard(ext, &painter, &frameImg, pkt, 0, 16, 112, 342, 91);
		DrawBattleMonCard(ext, &painter, &frameImg, pkt, 1, 16, 209, 342, 91);
		DrawBattleMonCard(ext, &painter, &frameImg, pkt, pkt->isDoubles ? 3u : 2u, 362, 112, 342, 91);
		DrawBattleMonCard(ext, &painter, &frameImg, pkt, pkt->isDoubles ? 2u : 3u, 362, 209, 342, 91);

		/* Bottom Focused-Battler Detail Console (696x114 exact sprite fit, y=310..424) */
		const int dy = 310;
		uint8_t fSlot = (pkt->focusSlot < 4u) ? pkt->focusSlot : 0u;
		const struct PoketopiaBattleMonView* fMon = &pkt->battlers[fSlot];
		bool fIsOpp = (fSlot >= 2u);
		uint32_t sideAcc = fIsOpp ? 0xFFE62845u : 0xFF1E9E76u;

		struct mImage* detailPanelImg = LoadUiSprite(ext, POKE_UI_HPT5_DETAIL_PANEL);
		if (detailPanelImg) {
			BlitUiSprite(&frameImg, detailPanelImg, 12, dy);
			DrawBox(&painter, 14, dy + 2, 5, 21, sideAcc, 0, 0);
			DrawBox(&painter, 14, dy + 23, 692, 1, sideAcc, 0, 0);
		} else {
			DrawRoundedRectFill(&painter, 12, dy, 696, 114, 6, 0xF5F8FAFCu);
			DrawRoundedRectBorder(&painter, 12, dy, 696, 114, 6, 0xFF161A22u, 2);
			DrawBox(&painter, 14, dy + 2, 692, 21, 0xFF161A22u, 0, 0);
			DrawBox(&painter, 14, dy + 2, 5, 21, sideAcc, 0, 0);
			DrawBox(&painter, 14, dy + 22, 692, 1, sideAcc, 0, 0);
		}

		if ((fMon->flags & POKE_BATTLE_MON_FLAG_PRESENT) == 0 || fMon->species == 0) {
			DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "選択中: なし", 24, dy + 12, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			char fSpBuf[32], fHdrBuf[192];
			const char* fSpName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]), fMon->species, fSpBuf, sizeof(fSpBuf), "MON");

			if (!fIsOpp) {
				char fAbBuf[32], fItBuf[32], fPasBuf[32];
				const char* abName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), fMon->ability, fAbBuf, sizeof(fAbBuf), "AB");
				const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]), fMon->heldItem, fItBuf, sizeof(fItBuf), "なし");
				uint16_t playerPas = pkt->battlerPassiveAbilities[fSlot];
				if (playerPas != 0u) {
					const char* pasName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), playerPas, fPasBuf, sizeof(fPasBuf), "AB");
					snprintf(fHdrBuf, sizeof(fHdrBuf), "選択中（自分）: %s  Lv.%u  特:%s  パ:%s  持:%s",
						fSpName, (unsigned) fMon->level, abName, pasName, itName);
				} else {
					snprintf(fHdrBuf, sizeof(fHdrBuf), "選択中（自分）: %s  Lv.%u   特性: %s   持ち物: %s",
						fSpName, (unsigned) fMon->level, abName, itName);
				}
				// Keep wide clearance before right-aligned effLegend at x=700 (x=24+466=490).
				int hdrMaxW = pkt->isDoubles ? 466 : 550;
				DrawLabelBoldFit(ext, &painter, 8, 6, hdrMaxW, 0xFFFFFFFFu, fHdrBuf, 24, dy + 12, mALIGN_LEFT | mALIGN_VCENTER);
				const char* effLegend = pkt->isDoubles
					? "相性: [相手左 / 相手右]（公開情報）"
					: "相性: 公開情報基準";
				DrawLabel(&painter, 7, 0xFFA8E6D0u, effLegend, 700, dy + 12, mALIGN_RIGHT | mALIGN_VCENTER);
			} else {
				snprintf(fHdrBuf, sizeof(fHdrBuf), "選択中（相手）: %s  Lv.%u", fSpName, (unsigned) fMon->level);
				DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, fHdrBuf, 24, dy + 12, mALIGN_LEFT | mALIGN_VCENTER);
				DrawLabel(&painter, 7, 0xFFFFB8C4u, "※ HP実数値・未確認の特性/技・持ち物・未発動テラスは非公開", 700, dy + 12, mALIGN_RIGHT | mALIGN_VCENTER);
			}

			/* Left Sub-Pane (x=20..364, y=dy+28..dy+108) */
			if (!fIsOpp && fSlot < 2u) {
				bool opp0Present = ((pkt->battlers[2].flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0 && pkt->battlers[2].species != 0);
				bool opp1Present = (pkt->isDoubles != 0 && (pkt->battlers[3].flags & POKE_BATTLE_MON_FLAG_PRESENT) != 0 && pkt->battlers[3].species != 0);
				bool opp0Hidden = (opp0Present && pkt->battlers[2].typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);
				bool opp1Hidden = (opp1Present && pkt->battlers[3].typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);

				for (unsigned m = 0; m < 4u; ++m) {
					int cmx = 20 + (int) (m & 1u) * 174;
					int cmy = dy + 28 + (int) (m >> 1u) * 40;
					uint16_t mv = fMon->moves[m];
					if (mv == 0) {
						DrawRoundedRectFill(&painter, cmx, cmy, 168, 36, 4, 0xFFE6EBF2u);
						DrawRoundedRectBorder(&painter, cmx, cmy, 168, 36, 4, 0xFFB6C2D2u, 1);
						DrawLabel(&painter, 8, 0xFF7A8B9Eu, "---", cmx + 84, cmy + 18, mALIGN_HCENTER | mALIGN_VCENTER);
					} else {
						char mvBuf[32], powBuf[12], ppBuf[16];
						const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), mv, mvBuf, sizeof(mvBuf), "MV");
						uint8_t mvType = pkt->playerMoveTypes[fSlot][m];
						uint8_t tIdx = (mvType < 21u) ? mvType : 10u;
						uint16_t mvPow = pkt->playerMovePower[fSlot][m];
						uint8_t mvCat = pkt->playerMoveCategory[fSlot][m];
						uint8_t effPacked = pkt->playerMoveEffVsOpp[fSlot][m];
						uint8_t eff0 = effPacked & 0x0Fu;
						uint8_t eff1 = (effPacked >> 4) & 0x0Fu;
						uint8_t curPp = fMon->movePp[m];
						uint8_t maxPp = pkt->playerMoveMaxPp[fSlot][m];

						DrawRoundedRectFill(&painter, cmx, cmy, 168, 36, 4, TintColorTowardWhite(sTypes[tIdx].bg, 86u));
						DrawRoundedRectBorder(&painter, cmx, cmy, 168, 36, 4, 0xFF2B3448u, 1);

						DrawCircularTypeIconSized(ext, &painter, &frameImg, tIdx, cmx + 4, cmy + 2, 16);
						int namePt = 8;
						while (namePt > 6 && TextWidthPxBold(ext, &painter, namePt, mvName) > 100) {
							namePt--;
						}
						DrawLabelBold(ext, &painter, namePt, 0xFF161A22u, mvName, cmx + 23, cmy + 10, mALIGN_LEFT | mALIGN_VCENTER);

						if (maxPp > 0) {
							snprintf(ppBuf, sizeof(ppBuf), "%u/%u", (unsigned) curPp, (unsigned) maxPp);
						} else {
							snprintf(ppBuf, sizeof(ppBuf), "%u", (unsigned) curPp);
						}
						uint32_t ppBg = (curPp == 0) ? 0xFF7F1D1Du : 0xFF161A22u;
						uint32_t ppFg = (curPp == 0) ? 0xFFFFB4B4u : ((maxPp > 0 && curPp * 4u <= maxPp) ? 0xFFF6C038u : 0xFFFFFFFFu);
						DrawRoundedRectFill(&painter, cmx + 125, cmy + 2, 40, 15, 4, ppBg);
						DrawLabelBold(ext, &painter, 7, ppFg, ppBuf, cmx + 145, cmy + 9, mALIGN_HCENTER | mALIGN_VCENTER);

						DrawCategoryIconSized(ext, &painter, &frameImg, mvCat, cmx + 4, cmy + 20, 20, 13);
						if (mvPow > 1u) {
							snprintf(powBuf, sizeof(powBuf), "威%u", (unsigned) mvPow);
						} else {
							snprintf(powBuf, sizeof(powBuf), "威--");
						}
						DrawLabelBold(ext, &painter, 7, 0xFF334155u, powBuf, cmx + 28, cmy + 26, mALIGN_LEFT | mALIGN_VCENTER);

						if (mvCat != 3u) {
							if (pkt->isDoubles) {
								/* Screen-based L/R order: Left=slot 3 (eff1), Right=slot 2 (eff0). */
								if (opp1Present) {
									DrawBattleEffChip(&painter, cmx + 104, cmy + 19, 28, 14, eff1, opp1Hidden);
								}
								if (opp0Present) {
									DrawBattleEffChip(&painter, cmx + 135, cmy + 19, 29, 14, eff0, opp0Hidden);
								}
							} else if (opp0Present) {
								DrawBattleEffChip(&painter, cmx + 130, cmy + 19, 34, 14, eff0, opp0Hidden);
							}
						}
					}
				}
			} else {
				uint8_t oppIdx = (fSlot >= 2u && fSlot < 4u) ? (uint8_t) (fSlot - 2u) : 0u;
				uint16_t knownAb = pkt->oppKnownAbility[oppIdx];
				bool pasModeOn = ((pkt->balanceModeMask & POKE_BALANCE_MASK_PASSIVE) != 0u);
				// Strictly read ROM-redacted opponent passive from packet (never infer from species).
				uint16_t oppPas = (fSlot < 4u) ? pkt->battlerPassiveAbilities[fSlot] : 0u;
				DrawRoundedRectFill(&painter, 20, dy + 28, 344, 78, 4, 0xFFFAF3F5u);
				DrawRoundedRectBorder(&painter, 20, dy + 28, 344, 78, 4, 0xFFE0B4BEu, 1);

				int line1Y = pasModeOn ? (dy + 37) : (dy + 40);
				int line1Pt = pasModeOn ? 7 : 8;
				if (knownAb != 0) {
					char abBuf[32], abLine[64];
					const char* abName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), knownAb, abBuf, sizeof(abBuf), "AB");
					snprintf(abLine, sizeof(abLine), "既出特性: %s", abName);
					DrawLabelBoldFit(ext, &painter, line1Pt, 6, 248, 0xFF1E9E76u, abLine, 28, line1Y, mALIGN_LEFT | mALIGN_VCENTER);
				} else {
					DrawLabel(&painter, line1Pt, 0xFF7A6870u, "既出特性: 未確認", 28, line1Y, mALIGN_LEFT | mALIGN_VCENTER);
				}
				char oppHpBuf[24];
				snprintf(oppHpBuf, sizeof(oppHpBuf), "HP: %u%%", (unsigned) fMon->hpPercent);
				DrawLabelBold(ext, &painter, line1Pt, 0xFF161A22u, oppHpBuf, 356, line1Y, mALIGN_RIGHT | mALIGN_VCENTER);

				if (pasModeOn) {
					bool eligValid = (pkt->passiveEligibleMask & POKE_PASSIVE_ELIG_VALID) != 0u;
					bool slotElig = !eligValid || (fSlot < 4u && (pkt->passiveEligibleMask & (1u << fSlot)) != 0u);
					if (oppPas != 0u) {
						char pasBuf[32], pasLine[64];
						const char* pasName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), oppPas, pasBuf, sizeof(pasBuf), "AB");
						snprintf(pasLine, sizeof(pasLine), "パッシブ: %s", pasName);
						DrawLabelBoldFit(ext, &painter, 7, 6, 326, 0xFF1D4ED8u, pasLine, 28, dy + 49, mALIGN_LEFT | mALIGN_VCENTER);
					} else if (!slotElig) {
						DrawLabel(&painter, 7, 0xFF94A3B8u, "パッシブ: なし", 28, dy + 49, mALIGN_LEFT | mALIGN_VCENTER);
					} else {
						DrawLabel(&painter, 7, 0xFF7A6870u, "パッシブ: 未確認", 28, dy + 49, mALIGN_LEFT | mALIGN_VCENTER);
					}
				}

				int divY = pasModeOn ? (dy + 57) : (dy + 51);
				int mvHdrY = pasModeOn ? (dy + 64) : (dy + 60);
				int mvGridY = pasModeOn ? (dy + 70) : (dy + 68);
				int mvRowStep = pasModeOn ? 17 : 18;
				int mvBoxH = pasModeOn ? 15 : 16;
				int mvIcoSz = pasModeOn ? 13 : 14;
				int mvBadgeH = pasModeOn ? 13 : 14;
				DrawBox(&painter, 28, divY, 328, 1, 0xFFE0B4BEu, 0, 0);

				DrawLabelBold(ext, &painter, pasModeOn ? 6 : 7, 0xFFB81D36u, "既出技（バトル中に確認済み）", 28, mvHdrY, mALIGN_LEFT | mALIGN_VCENTER);
				for (unsigned m = 0; m < 4u; ++m) {
					int ox = 28 + (int) (m & 1u) * 166;
					int oy = mvGridY + (int) (m >> 1u) * mvRowStep;
					uint16_t omv = pkt->oppKnownMoves[oppIdx][m];
					if (omv != 0) {
						char omvBuf[32];
						const char* omvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]), omv, omvBuf, sizeof(omvBuf), "MV");
						uint8_t omType = pkt->oppKnownMoveTypes[oppIdx][m];
						DrawBox(&painter, ox, oy, 162, mvBoxH, 0xFFFFFFFFu, 0xFF5A2A36u, 1);
						DrawCircularTypeIconSized(ext, &painter, &frameImg, omType, ox + 2, oy + 1, mvIcoSz);
						DrawLabelBoldFit(ext, &painter, 7, 6, 92, 0xFF161A22u, omvName, ox + 19, oy + mvBoxH / 2, mALIGN_LEFT | mALIGN_VCENTER);
						DrawTypeBadge(&painter, ox + 114, oy + 1, 47, mvBadgeH, omType, NULL, 0);
					} else {
						DrawBox(&painter, ox, oy, 162, mvBoxH, 0xFFF2E6EAu, 0xFFD9B8C0u, 1);
						DrawLabel(&painter, 7, 0xFF8C737Cu, "--- 未確認 ---", ox + 81, oy + mvBoxH / 2, mALIGN_HCENTER | mALIGN_VCENTER);
					}
				}
			}

			/* Right Sub-Pane Row 1: Full 7-Stat Rank Stage Grid */
			static const char* const sFullStatNames[7] = { "攻撃", "防御", "特攻", "特防", "素早", "命中", "回避" };
			for (unsigned st = 0; st < 7u; ++st) {
				int sx = 374 + (int) st * 47;
				int8_t v = fMon->statStages[st];
				uint32_t sBg = (v > 0) ? 0xFFE0F4E8u : ((v < 0) ? 0xFFFCE4E8u : 0xFFEFF3F8u);
				uint32_t sBd = (v > 0) ? 0xFF1E9E76u : ((v < 0) ? 0xFFE62845u : 0xFFB8C4D4u);
				uint32_t sFg = (v > 0) ? 0xFF116A4Eu : ((v < 0) ? 0xFFB81D36u : 0xFF526074u);
				DrawRoundedRectFill(&painter, sx, dy + 28, 44, 34, 4, sBg);
				DrawRoundedRectBorder(&painter, sx, dy + 28, 44, 34, 4, sBd, 1);
				DrawLabel(&painter, 7, 0xFF475569u, sFullStatNames[st], sx + 22, dy + 37, mALIGN_HCENTER | mALIGN_VCENTER);
				char stBuf[8];
				if (v == 0) {
					snprintf(stBuf, sizeof(stBuf), "±0");
				} else {
					snprintf(stBuf, sizeof(stBuf), "%+d", (int) v);
				}
				DrawLabelBold(ext, &painter, 8, sFg, stBuf, sx + 22, dy + 52, mALIGN_HCENTER | mALIGN_VCENTER);
			}

			/* Right Sub-Pane Row 2: Volatiles & Turn Countdowns */
			DrawRoundedRectFill(&painter, 374, dy + 68, 326, 38, 4, fIsOpp ? 0xFFFAF3F5u : 0xFFEFF5F3u);
			DrawRoundedRectBorder(&painter, 374, dy + 68, 326, 38, 4, fIsOpp ? 0xFFE0B4BEu : 0xFFB4D2C8u, 1);
			DrawLabelBold(ext, &painter, 7, fIsOpp ? 0xFFB81D36u : 0xFF1E9E76u, "状態変化・カウント", 382, dy + 78, mALIGN_LEFT | mALIGN_VCENTER);

			int vx = 382;
			int maxVx = 694;
			int vy = dy + 86;
			unsigned vDrawn = 0;
			unsigned vOverflow = 0;
			char vBuf[32];

			if (fMon->wishTurns > 0) {
				snprintf(vBuf, sizeof(vBuf), "ねがいごと 残%u", (unsigned) fMon->wishTurns);
				if (TryDrawFlowPill(&painter, &vx, maxVx - 26, vy, 16, 0xFFE0F4E8u, 0xFF1E9E76u, 0xFF116A4Eu, vBuf)) vDrawn++;
				else vOverflow++;
			}
			if (fMon->futureSightTurns > 0) {
				snprintf(vBuf, sizeof(vBuf), "みらいよち 残%u", (unsigned) fMon->futureSightTurns);
				if (TryDrawFlowPill(&painter, &vx, maxVx - 26, vy, 16, 0xFFEDE8F5u, 0xFF7B5EA7u, 0xFF473670u, vBuf)) vDrawn++;
				else vOverflow++;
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
				if (TryDrawFlowPill(&painter, &vx, maxVx - 26, vy, 16, 0xFFEDE8F5u, 0xFF7C69A8u, 0xFF473670u, vBuf)) vDrawn++;
				else vOverflow++;
			}
			if (vOverflow > 0) {
				snprintf(vBuf, sizeof(vBuf), "+%u", vOverflow);
				DrawBox(&painter, maxVx - 24, vy, 24, 16, 0xFF161A22u, 0xFF1E9E76u, 1);
				DrawLabel(&painter, 7, 0xFFFFFFFFu, vBuf, maxVx - 12, vy + 8, mALIGN_HCENTER | mALIGN_VCENTER);
			} else if (vDrawn == 0) {
				DrawLabel(&painter, 7, 0xFF7A8B9Eu, "なし", 382, vy + 8, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}
	}

	/* Unified Translucent Modal Footer (y=440..467) */
	DrawBox(&painter, mx + 2, my + mh - 30, mw - 4, 28, 0xE8121722u, 0, 0);
	DrawBox(&painter, mx + 2, my + mh - 30, mw - 4, 1, 0xFF3E4C64u, 0, 0);
	const char* hudFoot = (activePage == POKE_BATTLE_HUD_PAGE_FIELD)
		? "[◀/▶] ポケモン選択  [A] 詳細を見る  [L/R] ページ切替  [B] [ZL] 閉じる"
		: "[十字] ポケモン切替  [L/R] 場の状態へ  [B] 戻る  [ZL] 閉じる";
	DrawUiChipGuide(&painter, hudFoot, mx + 12, my + mh - 16, mx + mw - 12,
		0xFFE5ECF4u, 8, mALIGN_LEFT, NULL, NULL);
}

/* =========================================================================
 * 720x480 HD Poketopia Colosseum UI (HPT7 v1: Lobby / Intermission / Result)
 * ========================================================================= */

static void FormatScoutYen(uint32_t amount, char* dst, size_t dstSize, bool suffixYen);
static void CompositeImageFitBox(struct mImage* dst, const struct mImage* src, int boxX, int boxY, int boxW, int boxH);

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
	uint16_t moneyWinStd;
	uint16_t moneyWinMst;
	uint16_t moneyClrStd;
	uint16_t moneyClrMst;
};

struct ColosseumShopUiMeta {
	const char* catLabel;
	uint32_t catBg;
	const char* name;
	const char* desc1;
	const char* desc2;
	uint16_t costBp;
	bool isItemPack;
	uint8_t progressionGate; /* 0=None, 1=Clear1, 2=Clear2, 3=CastleOr3, 4=CastleClear */
	const char* gateHint;
};

static const struct ColosseumCupUiMeta sColosseumCupMeta[POKE_COLOSSEUM_TOTAL_CUP_COUNT] = {
	{
		"ゲートコロシアム", "標準ルール・テラスタル",
		"Lv50固定 / 禁伝・幻なし", "テラス可", "最初から解放",
		2, 4, 20, 40,
		1000, 2000, 5000, 10000,
	},
	{
		"サンセットコロシアム", "ノーギミック純戦術",
		"Lv50固定 / 禁伝・幻なし", "ギミックなし", "最初から解放",
		2, 4, 22, 44,
		1200, 2400, 6000, 12000,
	},
	{
		"ファクトリーコロシアム", "レンタル構築限定・全帯対応",
		"Lv50固定 / 全帯レンタル対応", "選択帯に連動", "最初から解放",
		2, 4, 24, 48,
		1200, 2400, 6000, 12000,
	},
	{
		"キャッスルコロシアム", "GSルール・禁伝2体・テラス",
		"Lv50固定 / 禁伝2体まで", "テラス可", "初期カップ制覇 または BP交換",
		3, 5, 30, 60,
		1500, 3000, 10000, 20000,
	},
	{
		"スタービューコロシアム", "全解禁・全ギミック許可",
		"Lv50固定 / 禁伝・幻解禁", "全ギミック可", "キャッスル制覇 または BP交換",
		4, 6, 40, 80,
		2000, 4000, 15000, 30000,
	},
	{
		"リバースコロシアム", "さかさバトル・タイプ相性反転",
		"Lv50固定 / 相性完全反転", "テラス可", "いずれか1施設制覇で解放",
		3, 5, 30, 60,
		1500, 3000, 8000, 16000,
	},
	{
		"サバイバルコロシアム", "HP/PP引継・補給2回限定",
		"Lv50固定 / 消耗持ち越し", "テラス可", "いずれか2施設制覇で解放",
		3, 5, 36, 72,
		1800, 3600, 12000, 24000,
	},
	{
		"ネオンコロシアム", "ネオントレード・1勝1体交換",
		"Lv50固定 / 勝利後1体交換", "テラス可", "いずれか1施設制覇で解放",
		3, 5, 32, 64,
		1500, 3000, 9000, 18000,
	},
};

static const struct PoketopiaColosseumCupView* GetColosseumCupView(
	const struct PoketopiaColosseumPacket* pkt,
	unsigned cupIdx) {
	if (cupIdx < POKE_COLOSSEUM_CUP_COUNT) {
		return &pkt->cups[cupIdx];
	}
	if (cupIdx < POKE_COLOSSEUM_TOTAL_CUP_COUNT) {
		return &pkt->extraCups[cupIdx - POKE_COLOSSEUM_CUP_COUNT];
	}
	return &pkt->cups[0];
}

static const char* CauldronMultLabel(uint8_t lv) {
	static const char* const sMults[5] = { "1.0×", "1.25×", "1.5×", "2.0×", "2.5×" };
	return (lv <= 4u) ? sMults[lv] : "1.0×";
}

static const char* CauldronTierSummary(uint8_t lv) {
	switch (lv) {
	case 1u: return "R4〜GS級へ昇格";
	case 2u: return "R2〜GS / R5〜無制限";
	case 3u: return "序盤GS / R3〜無制限 / R6達人";
	case 4u: return "全戦無制限＋R4〜6達人3連戦";
	default: return "通常の相手構成";
	}
}

static const struct ColosseumShopUiMeta sColosseumShopMeta[POKE_COLOSSEUM_SHOP_COUNT] = {
	{ "道具①",   0xFF2B7A5Fu, "対戦道具①: 開拓・メモリ", "くっつきバリ / ヌケガラ / 破壊遺伝子",   "メモリ17種 / カセット4種等43種",       8, true,  0, NULL },
	{ "道具②",   0xFF2B7A5Fu, "対戦道具②: 中堅・タイプ", "力ハチ / 物知り / レンズ / 天候岩",    "シード / タイプ強化23種 / RNG系等50種", 12, true,  0, NULL },
	{ "道具③",   0xFF2B7A5Fu, "対戦道具③: 展開・対策",   "脱出 / ハーブ / 保険 / ダイス / マント", "チャーム / ジュエル18種等43種",         18, true,  1, "解放条件: 基本コロシアム1施設制覇" },
	{ "道具④",   0xFF2B7A5Fu, "対戦道具④: 環境最定番",   "タスキ / こだわり3種 / 珠 / 残飯",     "チョッキ / ゴツメ / ブーツ / エナジー11種", 26, true,  2, "解放条件: 基本コロシアム2施設制覇" },
	{ "きのみ①", 0xFF0F766Eu, "きのみ①: 単一・特殊系",   "オレン / 単一状態異常回復 / ヒメリ",   "ミクル / ナゾ / ジャポ / レンブ等14種", 6, true,  0, NULL },
	{ "きのみ②", 0xFF0F766Eu, "きのみ②: 半減・ピンチ系", "タイプ半減きのみ全18種 / チイラ〜ズア", "イバン / アッキ / タラプ等26種",        12, true,  1, "解放条件: 基本コロシアム1施設制覇" },
	{ "きのみ③", 0xFF0F766Eu, "きのみ③: 主力回復・ラム", "オボンのみ / ラムのみ / フィラ系5種",  "定番の主力回復・状態異常きのみ7種",    18, true,  2, "解放条件: 基本コロシアム2施設制覇" },
	{ "メガ①",   0xFF7C3AEDu, "メガ石①: 開拓・低ランク", "タブンネ / オニゴーリ / ドリュウズ",   "ヤミラミ / 通常ガブ / ZA低帯等18種",   10, true,  0, NULL },
	{ "メガ②",   0xFF7C3AEDu, "メガ石②: 中堅ランク帯",   "デンリュウ / ヘルガー / チルタリス",   "ハガネール / ゲッコウガ / ZA中堅等22種", 15, true,  0, NULL },
	{ "メガ③",   0xFF7C3AEDu, "メガ石③: 上位・X先行",    "リザX / ハッサム / ギャラ / ミミロップ","サーナイト / カメックス等24種",        22, true,  1, "解放条件: 基本コロシアム1施設制覇" },
	{ "メガ④",   0xFF7C3AEDu, "メガ石④: 最上位・Y後発",  "リザY / マンダ / ゲンガー / ガルーラ", "クチート / フラエッテ / ムクホーク等18種", 30, true,  2, "解放条件: 基本コロシアム2施設制覇" },
	{ "メガ⑤",   0xFF7C3AEDu, "メガ石⑤: 伝説・幻メガ",   "ミュウツーXY / ジガルデ / マギアナ",   "ラティ / ディアンシー / ヒードラン等10種", 40, true,  3, "解放条件: キャッスルまたは基本3施設制覇" },
	{ "Z技①",    0xFFD97706u, "Zクリスタル①: 開拓専用Z","ガオガエンZ / カビゴンZ / カプZ",      "ジュナイパーZ / ピカ系Z等7種",         10, true,  0, NULL },
	{ "Z技②",    0xFFD97706u, "Zクリスタル②: 汎用＋中堅","汎用18タイプZクリスタルすべて",        "アシレーヌZ / ルガルガンZ / ミュウZ等22種", 20, true,  1, "解放条件: 基本コロシアム1施設制覇" },
	{ "Z技③",    0xFFD97706u, "Zクリスタル③: 上位・禁伝","ミミッキュZ / ジャラランガZ / ネクロZ", "マーシャドーZ / ソルガレオZ / ルナアーラZ", 30, true,  2, "解放条件: 基本コロシアム2施設制覇" },
	{ "伝説具",   0xFFBE123Cu, "伝説専用道具パック",       "べに・あいいろの玉 / くちた剣盾",      "オリジン玉 / お面 / しずく / プレート32種", 45, true,  4, "解放条件: キャッスルコロシアム制覇" },
	{ "レンタル", 0xFF2A6FA8u, "レンタル: ハイパー攻め",   "サーフゴー＋カイリュー＋パオジアン",   "ファクトリー向け高速アタッカー構築",   20, false, 0, NULL },
	{ "レンタル", 0xFF2A6FA8u, "レンタル: オールスター",   "ミライドン＋メガレック＋ネクロZ",      "ファクトリー全ギミック対応構築",       30, false, 0, NULL },
	{ "招待状",   0xFFB06D00u, "キャッスル招待状",         "GSルール（禁伝2体）カップを",          "先行カップ未制覇でも即時解放",         25, false, 0, NULL },
	{ "招待状",   0xFFB06D00u, "スタービュー招待状",       "全解禁・全ギミック頂点カップを",       "キャッスル未制覇でも即時解放",         40, false, 0, NULL },
};

/*
 * Mirrors ROM CustomColosseum_IsShopItemUnlocked() from HPT7 public cup clears
 * and sandbox flags so UI lock badges always match ROM purchase rules.
 */
static bool IsColosseumShopUnlocked(const struct PoketopiaColosseumPacket* pkt, unsigned shopIdx) {
	if (shopIdx >= POKE_COLOSSEUM_SHOP_COUNT) {
		return false;
	}
	if ((pkt->shopPurchasedMask & (1u << shopIdx)) != 0
	    || pkt->sandboxUnlocked
	    || (pkt->economyFlags & 2u) != 0) {
		return true;
	}

	uint8_t gate = sColosseumShopMeta[shopIdx].progressionGate;
	if (gate == 0u) {
		return true;
	}

	unsigned clearedBase = 0;
	for (unsigned c = 0; c < POKE_COLOSSEUM_CUP_COUNT; ++c) {
		if (pkt->cups[c].singlesClearRank > 0 || pkt->cups[c].doublesClearRank > 0) {
			clearedBase++;
		}
	}

	if (gate == 1u) {
		return clearedBase >= 1u;
	}
	if (gate == 2u) {
		return clearedBase >= 2u;
	}
	if (gate == 3u) {
		bool castleCleared = (pkt->cups[3].singlesClearRank > 0 || pkt->cups[3].doublesClearRank > 0);
		return castleCleared || clearedBase >= 3u;
	}
	if (gate == 4u) {
		return (pkt->cups[3].singlesClearRank > 0 || pkt->cups[3].doublesClearRank > 0);
	}
	return false;
}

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
	case 0xFD: return "このカップでは使用不可";
	case 0xFE: return "未解放のレンタル構築";
	case 0xFF: return "未解放のカップ/ランク";
	default: return "ルール条件を満たしていません";
	}
}

/* Short list labels mirroring ROM sRentalDefs[0..7].nameUtf8 for HPTJ unselected rows. */
static const char* const sColosseumRentalNames[8] = {
	"スタンダード・サイクル",
	"レイン・ブリッツ",
	"トリル・ヘビープレス",
	"ハイパー・オフェンス",
	"GS・サン＆シャドー",
	"スタービュー・オールスター",
	"スノウ＆サイコ",
	"GS・ミライ＆白バド",
};

static uint32_t EntrySourceAccentColor(uint8_t entrySource) {
	if (entrySource == 0u) {
		return 0xFF1E9E76u; /* Party: Emerald */
	}
	if (entrySource == 1u) {
		return 0xFF7C3AEDu; /* Battle Team: Violet */
	}
	return 0xFF2563EBu; /* Rental: Cobalt */
}

static uint32_t EntrySourceBorderColor(uint8_t entrySource) {
	if (entrySource == 0u) {
		return 0xFF14654Bu;
	}
	if (entrySource == 1u) {
		return 0xFF5B21B6u;
	}
	return 0xFF1D4ED8u;
}

/*
 * Draws a unified colorblind-safe party-source badge ("[手持ち]" / "[BT1..6]" /
 * "[レンタル]") shared across HPT7, HPTJ, and HPTC preview headers.
 */
static void DrawEntrySourceBadge(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	int x,
	int y,
	int w,
	int h,
	uint8_t entrySource,
	uint8_t entryIndex) {
	char tag[20];
	if (entrySource == 0u) {
		snprintf(tag, sizeof(tag), "手持ち");
	} else if (entrySource == 1u) {
		snprintf(tag, sizeof(tag), "BT%u", (unsigned) (entryIndex % 6u) + 1u);
	} else {
		snprintf(tag, sizeof(tag), "レンタル");
	}
	DrawRoundedRectFill(painter, x, y, w, h, 4, EntrySourceAccentColor(entrySource));
	DrawRoundedRectBorder(painter, x, y, w, h, 4, EntrySourceBorderColor(entrySource), 1);
	DrawLabelBoldFit(ext, painter, 7, 6, w - 6, 0xFFFFFFFFu, tag, x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Renders the centered on-demand (and first-time mandatory) Party & Facility
 * FAQ modal over a dimmed 720x480 backdrop. Shared by HPT7 and HPTJ so players
 * see clear guidance once and can reopen it anytime with [SELECT].
 */
static void DrawPartyGuideFaqModal(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	bool firstTime) {
	/* Full-screen dim scrim */
	DrawBox(painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xC80C1018u, 0, 0);

	/* Centered modal container (608x388) */
	DrawRoundedRectFill(painter, 56, 46, 608, 388, 8, 0xFFF8FAFCu);
	DrawRoundedRectBorder(painter, 56, 46, 608, 388, 8, 0xFFF6C038u, 2);

	/* Obsidian header strip */
	DrawBox(painter, 58, 48, 604, 38, 0xFF161A22u, 0, 0);
	DrawBox(painter, 58, 84, 604, 2, 0xFF1E9E76u, 0, 0);
	DrawLabelBold(ext, painter, 10, 0xFFFFFFFFu, "参加パーティと施設のガイド", 74, 66, mALIGN_LEFT | mALIGN_VCENTER);

	DrawRoundedRectFill(painter, 574, 56, 74, 22, 4, 0xFFF6C038u);
	DrawRoundedRectBorder(painter, 574, 56, 74, 22, 4, 0xFFC57B00u, 1);
	DrawLabelBold(ext, painter, 7, 0xFF161A22u, firstTime ? "初回案内" : "FAQ", 611, 67, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Section 1: 3 Party Types */
	DrawLabelBold(ext, painter, 8, 0xFF161A22u, "1. パーティ種別のちがい", 72, 102, mALIGN_LEFT | mALIGN_VCENTER);
	static const char* const sFaqBadges[3] = { "手持ち", "BT1..6", "レンタル" };
	static const char* const sFaqLines[3] = {
		"いま連れている6体で参加。Lv50コピーで対戦するため実データは変化しません",
		"PCボックスから最大6組を保存。手持ちと独立して管理でき持ち物上書きも可能",
		"育成・持ち物完備の貸出8構築（一部BPで解放）。手持ちを育てていなくても即挑戦可",
	};
	for (unsigned g = 0; g < 3u; ++g) {
		int gy = 116 + (int) g * 38;
		DrawRoundedRectFill(painter, 72, gy, 576, 32, 4, 0xFFFFFFFFu);
		DrawRoundedRectBorder(painter, 72, gy, 576, 32, 4, EntrySourceAccentColor((uint8_t) g), 1);
		DrawRoundedRectFill(painter, 80, gy + 7, 56, 18, 4, EntrySourceAccentColor((uint8_t) g));
		DrawRoundedRectBorder(painter, 80, gy + 7, 56, 18, 4, EntrySourceBorderColor((uint8_t) g), 1);
		DrawLabelBoldFit(ext, painter, 7, 6, 50, 0xFFFFFFFFu, sFaqBadges[g], 108, gy + 16, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, painter, 8, 6, 496, 0xFF1E293Bu, sFaqLines[g], 146, gy + 16, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Section 2: Facility Entry Split */
	DrawLabelBold(ext, painter, 8, 0xFF161A22u, "2. 使える施設の分け方", 72, 244, mALIGN_LEFT | mALIGN_VCENTER);

	/* Left Card: Factory = Rental Only */
	DrawRoundedRectFill(painter, 72, 258, 282, 118, 5, 0xFFEFF6FFu);
	DrawRoundedRectBorder(painter, 72, 258, 282, 118, 5, 0xFF2563EBu, 2);
	DrawBox(painter, 72, 260, 5, 114, 0xFF2563EBu, 0, 0);
	DrawRoundedRectFill(painter, 86, 268, 76, 18, 4, 0xFF2563EBu);
	DrawLabelBold(ext, painter, 7, 0xFFFFFFFFu, "レンタル限定", 124, 277, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabelBold(ext, painter, 9, 0xFF161A22u, "ファクトリーコロシアム", 170, 277, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelBoldFit(ext, painter, 8, 6, 258, 0xFF1E3A8Au, "貸出レンタル全8組のみ使用可能", 86, 304, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelFit(painter, 7, 6, 258, 0xFF334155u, "選んだ構築の帯（標準 / GS / 全ギミック）に", 86, 326, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelFit(painter, 7, 6, 258, 0xFF334155u, "合わせて相手編成とリーダーも連動します", 86, 344, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelFit(painter, 7, 6, 258, 0xFF475569u, "未解放レンタルも[X]で技・特性を事前確認可", 86, 362, mALIGN_LEFT | mALIGN_VCENTER);

	/* Right Card: Other 7 Cups = Own Pokemon + Rule-Fitting Rentals */
	DrawRoundedRectFill(painter, 366, 258, 282, 118, 5, 0xFFECFDF5u);
	DrawRoundedRectBorder(painter, 366, 258, 282, 118, 5, 0xFF1E9E76u, 2);
	DrawBox(painter, 366, 260, 5, 114, 0xFF1E9E76u, 0, 0);
	DrawRoundedRectFill(painter, 380, 268, 108, 18, 4, 0xFF1E9E76u);
	DrawLabelBoldFit(ext, painter, 7, 5, 102, 0xFFFFFFFFu, "自前＋適合レンタル", 434, 277, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabelBold(ext, painter, 9, 0xFF161A22u, "その他7施設", 494, 277, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelBoldFit(ext, painter, 8, 6, 258, 0xFF14532Du, "手持ち・BT・ルール適合レンタルで挑戦", 380, 304, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelFit(painter, 7, 6, 258, 0xFF334155u, "ゲート・サンセットは標準帯レンタルに対応", 380, 326, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelFit(painter, 7, 6, 258, 0xFF334155u, "キャッスル・スタービュー等は上位レンタルも可", 380, 344, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelFit(painter, 7, 6, 258, 0xFF475569u, "レンタルはパッシブEXP対象外（解放済種族は発動）", 380, 362, mALIGN_LEFT | mALIGN_VCENTER);

	/* Bottom Modal Dismiss Bar */
	DrawRoundedRectFill(painter, 72, 388, 576, 34, 5, 0xFF161A22u);
	DrawRoundedRectBorder(painter, 72, 388, 576, 34, 5, 0xFF1E9E76u, 1);
	if (firstTime) {
		DrawUiChipGuide(painter, "[A]確認して進む  （次回以降は [SELECT] でいつでも確認できます）",
			80, 405, 640, 0xFFFFE57Au, 7, mALIGN_HCENTER, NULL, NULL);
	} else {
		DrawUiChipGuide(painter, "[A] / [B] / [SELECT] ガイドを閉じる",
			80, 405, 640, 0xFFFFE57Au, 8, mALIGN_HCENTER, NULL, NULL);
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

		DrawRoundedRectFill(painter, cx, cy, cardW, cardH, 4,
			present ? 0xFFFFFFFFu : 0xFFE9EEF5u);
		DrawRoundedRectBorder(painter, cx, cy, cardW, cardH, 4,
			present ? 0xFFCBD5E1u : 0xFFD5DCE6u, 1);

		if (!present) {
			DrawLabel(painter, 7, 0xFF8896AAu, "---", cx + cardW / 2, cy + cardH / 2, mALIGN_HCENTER | mALIGN_VCENTER);
			continue;
		}

		struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, mons[i].species);
		if (icon) {
			int ix = cx + 4;
			int iy = cy + (cardH - (int) icon->height) / 2;
			BlitUiSprite(ext->canvas, icon, ix, iy);
		}
		if (showHeldItem && mons[i].heldItem != 0) {
			struct mImage* holdImg = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);
			if (holdImg) {
				BlitUiSprite(ext->canvas, holdImg, cx + 28, cy + cardH - 12);
			}
		}

		char spBuf[32];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			mons[i].species, spBuf, sizeof(spBuf), "MON");
		int spPt = 8;
		while (spPt > 6 && TextWidthPxBold(ext, painter, spPt, spName) > cardW - 44) {
			spPt--;
		}
		DrawLabelBold(ext, painter, spPt, 0xFF161A22u, spName, cx + 40, cy + (showHeldItem ? 18 : cardH / 2), mALIGN_LEFT | mALIGN_VCENTER);

		if (showHeldItem) {
			char itBuf[32];
			const char* itName = (mons[i].heldItem != 0)
				? LookupName(itTable, sItemNamesFallback,
					sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
					mons[i].heldItem, itBuf, sizeof(itBuf), "ITEM")
				: "もちものなし";
			DrawLabel(painter, 7, 0xFF526074u, itName, cx + 40, cy + 40, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}
}

/*
 * Renders the 720x480 HD Colosseum UI (HPT7) in the Scheme C Stadium aesthetic
 * (obsidian #161A22 / dark slate #1B212D / crisp white cards / emerald #1E9E76 /
 * stadium crimson #E62845 / gold #F6C038) with Aseprite gimmick icons, 2-weight
 * Japanese typography, and unified high-contrast button chips.
 */
static void RenderColosseumOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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
	uint8_t cupIdx = (pkt->selectedCup < POKE_COLOSSEUM_TOTAL_CUP_COUNT) ? pkt->selectedCup : 0u;
	uint8_t activeTab = (pkt->activeTab < POKE_COLOSSEUM_TAB_COUNT) ? pkt->activeTab : 0u;
	uint8_t shopIdx = (pkt->shopCursor < POKE_COLOSSEUM_SHOP_COUNT) ? pkt->shopCursor : 0u;
	const struct ColosseumCupUiMeta* cupMeta = &sColosseumCupMeta[cupIdx];
	const struct PoketopiaColosseumCupView* cupView = GetColosseumCupView(pkt, cupIdx);
	bool standaloneTab = (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY)
		&& ((pkt->phaseCFlags & POKE_COLOSSEUM_PFLAG_STANDALONE_TAB) != 0)
		&& (activeTab == POKE_COLOSSEUM_TAB_SHOP || activeTab == POKE_COLOSSEUM_TAB_RECORDS);
	bool returnToPicker = standaloneTab
		&& ((pkt->phaseCFlags & POKE_COLOSSEUM_PFLAG_RETURN_TO_PICKER) != 0);

	/* Scheme C Stadium Backdrop + Obsidian Top Bar + Pokeball Watermark */
	DrawStadiumScreenBackdrop(ext, &painter, ext->canvas);
	DrawLabelBold(ext, &painter, 10, 0xFFFFFFFFu,
		standaloneTab ? "ポケトピア" : "ポケトピア・コロシアム",
		14, 21, mALIGN_LEFT | mALIGN_VCENTER);

	if (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY) {
		if (standaloneTab) {
			/* Standalone BP Shop / Records header hides Colosseum tabs to match locked L/R navigation. */
			const char* standaloneTitle = (activeTab == POKE_COLOSSEUM_TAB_SHOP) ? "BP交換" : "戦績";
			DrawSlantedSlab(&painter, 210, 8, 250, 26, -6, -6,
				0xFFF6C038u, 0xFFC57B00u, 0xFFFFE590u);
			DrawLabelBold(ext, &painter, 9, 0xFF161A22u, standaloneTitle, 335, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			static const char* const sTabLabels[POKE_COLOSSEUM_TAB_COUNT] = {
				"コロシアム", "挑戦設定", "BP交換", "戦績"
			};
			for (unsigned t = 0; t < POKE_COLOSSEUM_TAB_COUNT; ++t) {
				int tx = 194 + (int) t * 76;
				bool sel = (t == activeTab);
				DrawRoundedRectFill(&painter, tx, 8, 72, 26, 4,
					sel ? 0xFFF6C038u : 0xFF232B3Au);
				DrawRoundedRectBorder(&painter, tx, 8, 72, 26, 4,
					sel ? 0xFFC57B00u : 0xFF475569u, 1);
				if (sel) {
					DrawLabelBold(ext, &painter, 8, 0xFF161A22u, sTabLabels[t], tx + 36, 21, mALIGN_HCENTER | mALIGN_VCENTER);
				} else {
					DrawLabel(&painter, 8, 0xFFE2E8F0u, sTabLabels[t], tx + 36, 21, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			}
		}
	} else if (pkt->screenMode == POKE_COLOSSEUM_MODE_INTERMISSION) {
		char roundHdr[48];
		bool isOpening = (pkt->specialBattleKind == POKE_COLOSSEUM_SPECIAL_OPENING);
		bool isLeader = (!isOpening && (pkt->battleIndex >= 6u || pkt->opponentIsLeader != 0));
		if (isOpening) {
			snprintf(roundHdr, sizeof(roundHdr), "開幕エキシビション 1戦");
		} else if (isLeader) {
			snprintf(roundHdr, sizeof(roundHdr), "FINAL 第7戦 / 7  リーダー戦");
		} else {
			snprintf(roundHdr, sizeof(roundHdr), "7連戦チャレンジ  第%u戦 / 7", (unsigned) pkt->battleIndex + 1u);
		}
		DrawSlantedSlab(&painter, 210, 8, 250, 26, -6, -6,
			(isLeader || isOpening) ? 0xFFF6C038u : 0xFF232B3Au,
			(isLeader || isOpening) ? 0xFFC57B00u : 0xFFE62845u,
			(isLeader || isOpening) ? 0xFFFFE590u : 0xFF3E4B63u);
		DrawLabelBold(ext, &painter, 9, (isLeader || isOpening) ? 0xFF161A22u : 0xFFFFFFFFu, roundHdr, 335, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		bool cleared = (pkt->runCleared != 0);
		DrawSlantedSlab(&painter, 210, 8, 250, 26, -6, -6,
			cleared ? 0xFFF6C038u : 0xFF232B3Au,
			cleared ? 0xFFC57B00u : 0xFFE62845u,
			cleared ? 0xFFFFE590u : 0xFF3E4B63u);
		DrawLabelBold(ext, &painter, 9, cleared ? 0xFF161A22u : 0xFFFFFFFFu,
			cleared ? "★ コロシアム制覇！ ★" : "チャレンジ結果", 335, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	if (pkt->sandboxUnlocked != 0) {
		DrawRoundedRectFill(&painter, 504, 8, 70, 26, 4, 0xFFF6C038u);
		DrawRoundedRectBorder(&painter, 504, 8, 70, 26, 4, 0xFFC57B00u, 1);
		DrawLabelBold(ext, &painter, 7, 0xFF161A22u, "全解放中", 539, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	char bpHdr[32];
	snprintf(bpHdr, sizeof(bpHdr), "BP: %u", (unsigned) pkt->battlePoints);
	DrawRoundedRectFill(&painter, 582, 8, 126, 26, 4, 0xFF232B3Au);
	DrawRoundedRectBorder(&painter, 582, 8, 126, 26, 4, 0xFFF6C038u, 1);
	DrawLabelBold(ext, &painter, 9, 0xFFFFE57Au, bpHdr, 645, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* =====================================================================
	 * Body Area (y = 50..414)
	 * ===================================================================== */
	const char* footerText = "";

	if (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY && activeTab == POKE_COLOSSEUM_TAB_CUPS) {
		/* Left Pane: All 8 Theme Colosseum Cards (zero-scroll 40px rows) */
		DrawBox(&painter, 12, 50, 322, 362, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		for (unsigned c = 0; c < POKE_COLOSSEUM_TOTAL_CUP_COUNT; ++c) {
			int ry = 56 + (int) c * 44;
			bool sel = (c == cupIdx);
			const struct PoketopiaColosseumCupView* cv = GetColosseumCupView(pkt, c);
			bool open = (cv->unlocked != 0);
			uint32_t bg = sel ? 0xFFFFF7EEu : (open ? 0xFFFFFFFFu : 0xFFE6EBF2u);
			uint32_t border = sel ? 0xFFF06824u : 0xFFCBD5E1u;
			uint32_t accent = 0xFFE62845u;
			if (c == 5u) accent = 0xFF7C3AEDu;
			else if (c == 6u) accent = 0xFFD97706u;
			else if (c == 7u) accent = 0xFF0891B2u;

			DrawRoundedRectFill(&painter, 20, ry, 306, 40, 4, bg);
			DrawRoundedRectBorder(&painter, 20, ry, 306, 40, 4, border, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, 20, ry + 2, 5, 36, accent, 0, 0);
			} else if (c >= 5u && open) {
				DrawBox(&painter, 20, ry + 4, 3, 32, accent, 0, 0);
			}
			DrawLabelBoldFit(ext, &painter, 9, 7, 208, open ? 0xFF161A22u : 0xFF7B879Cu,
				sColosseumCupMeta[c].name, 31, ry + 13, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabelFit(&painter, 7, 6, 210, open ? 0xFF475569u : 0xFF8C97ABu,
				sColosseumCupMeta[c].subtitle, 31, ry + 29, mALIGN_LEFT | mALIGN_VCENTER);

			if (!open) {
				static const char* const sShortUnlock[8] = {
					"初期解放", "初期解放", "初期解放", "1制覇で解放",
					"C制覇で解放", "1制覇で解放", "2制覇で解放", "1制覇で解放"
				};
				DrawRoundedRectFill(&painter, 240, ry + 10, 78, 20, 4, 0xFFD5DCE6u);
				DrawRoundedRectBorder(&painter, 240, ry + 10, 78, 20, 4, 0xFF94A3B8u, 1);
				DrawLabelBoldFit(ext, &painter, 7, 6, 72, 0xFF475569u,
					sShortUnlock[c], 279, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
			} else {
				uint8_t sRank = cv->singlesClearRank;
				uint8_t dRank = cv->doublesClearRank;
				if (c == 0u && sRank == 0u && dRank == 0u && pkt->totalWins < 7u) {
					DrawRoundedRectFill(&painter, 172, ry + 11, 68, 18, 4, 0xFF1E9E76u);
					DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "入門おすすめ", 206, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
				}
				DrawRoundedRectFill(&painter, 244, ry + 10, 34, 20, 4,
					sRank >= 2u ? 0xFFF6C038u : (sRank == 1u ? 0xFF1E9E76u : 0xFFE8EEF5u));
				DrawRoundedRectBorder(&painter, 244, ry + 10, 34, 20, 4,
					sRank >= 2u ? 0xFFC57B00u : (sRank == 1u ? 0xFF147255u : 0xFFCBD5E1u), 1);
				DrawLabelBold(ext, &painter, 7, sRank >= 2u ? 0xFF161A22u : (sRank == 1u ? 0xFFFFFFFFu : 0xFF64748Bu),
					sRank >= 2u ? "S★" : (sRank == 1u ? "S済" : "S未"), 261, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);

				DrawRoundedRectFill(&painter, 282, ry + 10, 34, 20, 4,
					dRank >= 2u ? 0xFFF6C038u : (dRank == 1u ? 0xFF1E9E76u : 0xFFE8EEF5u));
				DrawRoundedRectBorder(&painter, 282, ry + 10, 34, 20, 4,
					dRank >= 2u ? 0xFFC57B00u : (dRank == 1u ? 0xFF147255u : 0xFFCBD5E1u), 1);
				DrawLabelBold(ext, &painter, 7, dRank >= 2u ? 0xFF161A22u : (dRank == 1u ? 0xFFFFFFFFu : 0xFF64748Bu),
					dRank >= 2u ? "D★" : (dRank == 1u ? "D済" : "D未"), 299, ry + 20, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		/* Right Pane: Selected Colosseum Detail + Leader Spotlight */
		DrawBox(&painter, 344, 50, 364, 362, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 346, 52, 360, 44, 0xFF161A22u, 0, 0);
		DrawBox(&painter, 346, 94, 360, 2, 0xFFE62845u, 0, 0);
		DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu, cupMeta->name, 358, 74, mALIGN_LEFT | mALIGN_VCENTER);

		/* Quick Format Toggle Pill */
		DrawSlantedSlab(&painter, 554, 60, 144, 28, -5, -5,
			pkt->selectedFormat ? 0xFFE62845u : 0xFF1E9E76u,
			pkt->selectedFormat ? 0xFFFF90A0u : 0xFF6EE7B7u, 0);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu,
			pkt->selectedFormat ? "< ダブル 6→4 >" : "< シングル 6→3 >",
			626, 74, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Rule Pills with real Aseprite gimmick icons */
		DrawRoundedRectFill(&painter, 356, 106, 154, 24, 4, 0xFFFFFFFFu);
		DrawRoundedRectBorder(&painter, 356, 106, 154, 24, 4, 0xFFCBD5E1u, 1);
		DrawLabel(&painter, 7, 0xFF1E293Bu, cupMeta->ruleSummary, 433, 118, mALIGN_HCENTER | mALIGN_VCENTER);

		uint8_t gMask = cupView->gimmickMask;
		bool multiGimmick = (gMask != 0 && (gMask & (uint8_t) (gMask - 1u)) != 0);
		DrawRoundedRectFill(&painter, 514, 106, 132, 24, 4,
			gMask == 0 ? 0xFFE8EEF5u : (multiGimmick ? 0xFFF6C038u : 0xFFE6F6F0u));
		DrawRoundedRectBorder(&painter, 514, 106, 132, 24, 4,
			gMask == 0 ? 0xFFCBD5E1u : (multiGimmick ? 0xFFC57B00u : 0xFF1E9E76u), 1);
		if (gMask == 0) {
			DrawLabel(&painter, 8, 0xFF475569u, cupMeta->gimmickLabel, 580, 118, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (multiGimmick) {
			static const uint8_t sGimmickOrder[4] = { 1u, 3u, 4u, 5u };
			int gx = 520;
			for (unsigned gi = 0; gi < 4u; ++gi) {
				if (gMask & (uint8_t) (1u << sGimmickOrder[gi])) {
					DrawGimmickIconSized(ext, &painter, ext->canvas, sGimmickOrder[gi], gx, 110, 16);
					gx += 18;
				}
			}
			DrawLabelBold(ext, &painter, 7, 0xFF161A22u, "全解禁", 640, 118, mALIGN_RIGHT | mALIGN_VCENTER);
		} else {
			uint8_t singleG = 5u;
			if (gMask & (1u << 1)) singleG = 1u;
			else if (gMask & (1u << 3)) singleG = 3u;
			else if (gMask & (1u << 4)) singleG = 4u;
			DrawGimmickIconSized(ext, &painter, ext->canvas, singleG, 522, 110, 16);
			DrawLabelBold(ext, &painter, 8, 0xFF165B45u, cupMeta->gimmickLabel, 542, 118, mALIGN_LEFT | mALIGN_VCENTER);
		}

		DrawRoundedRectFill(&painter, 650, 106, 46, 24, 4, 0xFFE62845u);
		DrawRoundedRectBorder(&painter, 650, 106, 46, 24, 4, 0xFF9E162Cu, 1);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "7連戦", 673, 118, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Reward & Clear Box (compact y=134..202 to give room for Active Entry Party Strip) */
		DrawRoundedRectFill(&painter, 356, 134, 340, 68, 4, 0xFFFFFFFFu);
		DrawRoundedRectBorder(&painter, 356, 134, 340, 68, 4, 0xFFCBD5E1u, 1);
		char rewardStd[96], rewardMst[96], recLine[80];
		char mWinStd[20], mClrStd[20], mWinMst[20], mClrMst[20];
		FormatScoutYen(cupMeta->moneyWinStd, mWinStd, sizeof(mWinStd), false);
		FormatScoutYen(cupMeta->moneyClrStd, mClrStd, sizeof(mClrStd), false);
		FormatScoutYen(cupMeta->moneyWinMst, mWinMst, sizeof(mWinMst), false);
		FormatScoutYen(cupMeta->moneyClrMst, mClrMst, sizeof(mClrMst), false);
		snprintf(rewardStd, sizeof(rewardStd), "標準: 1勝 +%uBP/%s  制覇 +%uBP/%s",
			(unsigned) cupMeta->bpWinStd, mWinStd, (unsigned) cupMeta->bpClrStd, mClrStd);
		snprintf(rewardMst, sizeof(rewardMst), "達人: 1勝 +%uBP/%s  制覇 +%uBP/%s%s",
			(unsigned) cupMeta->bpWinMst, mWinMst, (unsigned) cupMeta->bpClrMst, mClrMst,
			cupView->masterUnlocked ? "" : " (未解放)");
		snprintf(recLine, sizeof(recLine), "シングル: %s  /  ダブル: %s",
			ColosseumClearRankLabel(cupView->singlesClearRank),
			ColosseumClearRankLabel(cupView->doublesClearRank));
		DrawLabelBoldFit(ext, &painter, 8, 6, 322, 0xFF1E293Bu, rewardStd, 366, 147, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, &painter, 8, 6, 322, cupView->masterUnlocked ? 0xFF1E293Bu : 0xFF8896AAu, rewardMst, 366, 168, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 8, 0xFF165B45u, recLine, 366, 190, mALIGN_LEFT | mALIGN_VCENTER);

		/* Leader Spotlight + 6-Mon 1x Icon Strip (y=208..304) */
		DrawRoundedRectFill(&painter, 356, 208, 340, 96, 4, 0xFFEEF3F8u);
		DrawRoundedRectBorder(&painter, 356, 208, 340, 96, 4, 0xFFCBD5E1u, 1);
		DrawBox(&painter, 358, 209, 336, 3, 0xFFE62845u, 0, 0);
		char leaderLine[64];
		snprintf(leaderLine, sizeof(leaderLine), "最終戦リーダー: %s", (const char*) pkt->opponentNameUtf8);
		DrawLabelBoldFit(ext, &painter, 9, 7, 190, 0xFF161A22u, leaderLine, 366, 224, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelFit(&painter, 7, 6, 130, 0xFF475569u, (const char*) pkt->opponentThemeUtf8, 688, 224, mALIGN_RIGHT | mALIGN_VCENTER);

		for (unsigned m = 0; m < 6u; ++m) {
			int mx = 364 + (int) m * 54;
			int my = 238;
			DrawRoundedRectFill(&painter, mx, my, 48, 56, 4, 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, mx, my, 48, 56, 4, 0xFFCBD5E1u, 1);
			if (m < pkt->oppPreviewCount && pkt->oppPreview[m].species != 0) {
				struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, pkt->oppPreview[m].species);
				if (icon) {
					BlitUiSprite(ext->canvas, icon, mx + (48 - (int) icon->width) / 2, my + 7);
				}
				if (pkt->oppPreview[m].heldItem != 0) {
					struct mImage* holdImg = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);
					if (holdImg) {
						BlitUiSprite(ext->canvas, holdImg, mx + 36, my + 42);
					}
				}
			}
		}

		/* Active Entry Party Strip (y=310..364): always shows which party enters on [START] */
		{
			bool partyOk = (pkt->entryValid != 0);
			uint32_t srcAccent = EntrySourceAccentColor(pkt->entrySource);
			DrawRoundedRectFill(&painter, 356, 310, 340, 54, 4, 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, 356, 310, 340, 54, 4, partyOk ? srcAccent : 0xFFE62845u, 2);
			DrawBox(&painter, 356, 312, 4, 50, srcAccent, 0, 0);
			DrawEntrySourceBadge(ext, &painter, 366, 315, 56, 18, pkt->entrySource, pkt->entryIndex);
			DrawLabelBoldFit(ext, &painter, 8, 6, 190, 0xFF161A22u,
				(const char*) pkt->teamLabelUtf8, 428, 324, mALIGN_LEFT | mALIGN_VCENTER);
			DrawRoundedRectFill(&painter, 624, 315, 64, 18, 4, partyOk ? 0xFFE6F6F0u : 0xFFFEECEEu);
			DrawRoundedRectBorder(&painter, 624, 315, 64, 18, 4, partyOk ? 0xFF1E9E76u : 0xFFE62845u, 1);
			DrawLabelBold(ext, &painter, 7, partyOk ? 0xFF14654Bu : 0xFFB01C32u,
				partyOk ? "出撃OK" : "要変更", 656, 324, mALIGN_HCENTER | mALIGN_VCENTER);

			for (unsigned m = 0; m < 6u; ++m) {
				int ix = 366 + (int) m * 28;
				int iy = 336;
				DrawRoundedRectFill(&painter, ix, iy, 24, 24, 3, 0xFFF1F5F9u);
				if (m < pkt->previewCount && pkt->previewTeam[m].species != 0) {
					struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, pkt->previewTeam[m].species);
					if (icon) {
						CompositeImageFitBox(ext->canvas, icon, ix + 1, iy + 1, 22, 22);
					}
				}
			}
			DrawUiChipGuide(&painter, "[Y]変更 [X]詳細", 540, 348, 690, 0xFF334155u, 7, mALIGN_RIGHT, NULL, NULL);
		}

		/* Bottom CTA Banner inside Right Pane with unified chips */
		if (cupView->unlocked) {
			DrawRoundedRectFill(&painter, 356, 370, 340, 34, 4, 0xFF161A22u);
			DrawRoundedRectBorder(&painter, 356, 370, 340, 34, 4, 0xFF1E9E76u, 2);
			DrawUiChipGuide(&painter, "[A]挑戦設定  [Y]パーティ一覧  [START]挑戦", 360, 387, 692, 0xFFFFFFFFu, 7, mALIGN_HCENTER, NULL, NULL);
		} else {
			char lockBuf[80];
			snprintf(lockBuf, sizeof(lockBuf), "解放条件: %s", cupMeta->unlockHint);
			DrawRoundedRectFill(&painter, 356, 370, 340, 34, 4, 0xFFE2E8F0u);
			DrawRoundedRectBorder(&painter, 356, 370, 340, 34, 4, 0xFF94A3B8u, 1);
			DrawLabel(&painter, 8, 0xFF475569u, lockBuf, 526, 387, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		footerText = "[L/R]タブ [上下]施設 [左右]形式 [A]設定 [Y]一覧 [X]詳細 [SELECT]ガイド [START]挑戦";

	} else if (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY && activeTab == POKE_COLOSSEUM_TAB_SETUP) {
		/* Left Pane: Streamlined 5 Setup Controls (Format, Rank, Unified Party, Cauldron, Start CTA) */
		DrawBox(&painter, 12, 50, 346, 362, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 14, 52, 342, 34, 0xFF161A22u, 0, 0);
		DrawBox(&painter, 14, 84, 342, 2, 0xFF1E9E76u, 0, 0);
		DrawLabelBoldFit(ext, &painter, 10, 8, 200, 0xFFFFFFFFu, cupMeta->name, 24, 68, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFFCBD5E1u, "7連戦エントリー設定", 346, 68, mALIGN_RIGHT | mALIGN_VCENTER);

		for (unsigned row = 0; row < 5u; ++row) {
			bool sel = (pkt->setupCursor == row);

			if (row == 4u) {
				int ctaY = 344;
				bool ok = (pkt->entryValid != 0);
				uint32_t bg = sel ? (ok ? 0xFFE62845u : 0xFFA65246u) : (ok ? 0xFF1E9E76u : 0xFF94A3B8u);
				uint32_t bd = sel ? 0xFFF6C038u : 0xFF161A22u;
				char ctaBuf[64];
				if (!ok) {
					snprintf(ctaBuf, sizeof(ctaBuf), "参加パーティを確認してください");
				} else if (pkt->cauldronLevel > 0) {
					snprintf(ctaBuf, sizeof(ctaBuf), "7連戦に挑戦！（釜Lv.%u / %s）",
						(unsigned) pkt->cauldronLevel, CauldronMultLabel(pkt->cauldronLevel));
				} else {
					snprintf(ctaBuf, sizeof(ctaBuf), "7連戦に挑戦する！");
				}
				DrawRoundedRectFill(&painter, 22, ctaY, 326, 58, 6, bg);
				DrawRoundedRectBorder(&painter, 22, ctaY, 326, 58, 6, bd, sel ? 2 : 1);
				DrawLabelBoldFit(ext, &painter, 11, 8, 308, 0xFFFFFFFFu, ctaBuf, 185, ctaY + 29, mALIGN_HCENTER | mALIGN_VCENTER);
				continue;
			}

			if (row == 2u) {
				/* Unified Party Row (y=198, h=78): Badge + Title + Role Guide + Picker Prompt */
				int ry = 198;
				uint32_t srcAccent = EntrySourceAccentColor(pkt->entrySource);
				uint32_t rowBg = sel ? 0xFFFFF7EEu : 0xFFFFFFFFu;
				uint32_t rowBd = sel ? 0xFFF06824u : srcAccent;
				DrawRoundedRectFill(&painter, 22, ry, 326, 78, 5, rowBg);
				DrawRoundedRectBorder(&painter, 22, ry, 326, 78, 5, rowBd, sel ? 2 : 1);
				DrawBox(&painter, 22, ry + 2, 5, 74, sel ? 0xFFF06824u : srcAccent, 0, 0);

				DrawLabelBold(ext, &painter, 7, 0xFF475569u,
					cupView->rentalOnly ? "参加パーティ（レンタル限定）" : "参加パーティ（手持ち・BT・レンタル）",
					34, ry + 13, mALIGN_LEFT | mALIGN_VCENTER);
				DrawUiChipGuide(&painter, "[◀/▶]切替 [A]一覧", 204, ry + 13, 340, 0xFF334155u, 6, mALIGN_RIGHT, NULL, NULL);

				DrawEntrySourceBadge(ext, &painter, 34, ry + 25, 58, 22, pkt->entrySource, pkt->entryIndex);
				char partyVal[80];
				if (pkt->entrySource == 2u) {
					bool rOpen = (pkt->rentalUnlockedMask & (1u << pkt->entryIndex)) != 0;
					snprintf(partyVal, sizeof(partyVal), "#%u %s%s",
						(unsigned) pkt->entryIndex + 1u,
						(const char*) pkt->teamLabelUtf8,
						rOpen ? "" : " [未解放]");
				} else {
					snprintf(partyVal, sizeof(partyVal), "%s", (const char*) pkt->teamLabelUtf8);
				}
				DrawLabelBoldFit(ext, &painter, 9, 7, 238, 0xFF161A22u, partyVal, 98, ry + 36, mALIGN_LEFT | mALIGN_VCENTER);
				DrawLabelFit(&painter, 7, 6, 304, 0xFF475569u,
					cupView->rentalOnly
						? "選んだレンタルのルール帯に合わせて相手編成も連動"
						: "Lv50コピーで対戦（適合レンタル可・レンタルはEXP対象外）",
					34, ry + 62, mALIGN_LEFT | mALIGN_VCENTER);
				continue;
			}

			int ry = (row == 0u) ? 92 : ((row == 1u) ? 145 : 284);
			int rh = (row == 3u) ? 52 : 47;
			bool cauldronHot = (row == 3u && pkt->cauldronLevel > 0);
			uint32_t rowBg = sel ? 0xFFFFF7EEu : (cauldronHot ? 0xFFFFF1F2u : 0xFFFFFFFFu);
			uint32_t rowBd = sel ? 0xFFF06824u : (cauldronHot ? 0xFFE62845u : 0xFFCBD5E1u);
			DrawRoundedRectFill(&painter, 22, ry, 326, rh, 4, rowBg);
			DrawRoundedRectBorder(&painter, 22, ry, 326, rh, 4, rowBd, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, 22, ry + 2, 5, rh - 4, cauldronHot ? 0xFFE62845u : 0xFFF06824u, 0, 0);
			}

			const char* label = "";
			char valBuf[80] = "";
			if (row == 0u) {
				label = "対戦形式";
				snprintf(valBuf, sizeof(valBuf), "< %s >",
					pkt->selectedFormat ? "ダブル (6→4)" : "シングル (6→3)");
			} else if (row == 1u) {
				label = cupView->masterUnlocked ? "ランク" : "ランク（制覇で達人解放）";
				snprintf(valBuf, sizeof(valBuf), "< %s%s >",
					pkt->selectedRank ? "マスター" : "スタンダード",
					(pkt->selectedRank && !cupView->masterUnlocked) ? " [未解放]" : "");
			} else {
				bool pasPrevOn = (pkt->passivePreviewFlags & POKE_COLOSSEUM_PAS_ENABLED) != 0u;
				label = pasPrevOn
					? "悪魔の釜"
					: ((pkt->cauldronLevel == 0 && pkt->totalWins < 7u)
						? "悪魔の釜（上級者向け・初回はLv.0のままでOK）"
						: "悪魔の釜（相手ランクアップ・報酬倍率）");
				snprintf(valBuf, sizeof(valBuf), "< Lv.%u (%s) %s >",
					(unsigned) pkt->cauldronLevel,
					CauldronMultLabel(pkt->cauldronLevel),
					CauldronTierSummary(pkt->cauldronLevel));
			}
			DrawLabel(&painter, 7, cauldronHot ? 0xFFB01C32u : 0xFF64748Bu, label, 34, ry + 13, mALIGN_LEFT | mALIGN_VCENTER);
			if (row == 3u && (pkt->passivePreviewFlags & POKE_COLOSSEUM_PAS_ENABLED) != 0u) {
				uint8_t tier = (uint8_t) ((pkt->passivePreviewFlags & POKE_COLOSSEUM_PAS_TIER_MASK) >> POKE_COLOSSEUM_PAS_TIER_SHIFT);
				const char* tierTxt = "敵PAS:なし";
				switch (tier) {
				case POKE_COLOSSEUM_PAS_TIER_LEADER1: tierTxt = "敵PAS:ボス1体"; break;
				case POKE_COLOSSEUM_PAS_TIER_LV1:     tierTxt = "敵PAS:-1帯以下"; break;
				case POKE_COLOSSEUM_PAS_TIER_LV2:     tierTxt = "敵PAS:平均以下"; break;
				case POKE_COLOSSEUM_PAS_TIER_LV3:     tierTxt = "敵PAS:+1帯以下"; break;
				case POKE_COLOSSEUM_PAS_TIER_ALL:     tierTxt = "敵PAS:全員"; break;
				default: break;
				}
				bool oppAct = (pkt->passivePreviewFlags & POKE_COLOSSEUM_PAS_OPP_ACTIVE) != 0u;
				DrawRoundedRectFill(&painter, 102, ry + 6, 128, 15, 3, oppAct ? 0xFF1D4ED8u : 0xFF64748Bu);
				DrawLabelBoldFit(ext, &painter, 6, 5, 122, 0xFFFFFFFFu, tierTxt, 166, ry + 13, mALIGN_HCENTER | mALIGN_VCENTER);

				bool allUnl = (pkt->passivePreviewFlags & POKE_COLOSSEUM_PAS_ALL_UNLOCKED) != 0u;
				bool expOk = (pkt->passivePreviewFlags & POKE_COLOSSEUM_PAS_EXP_ELIGIBLE) != 0u;
				const char* expTxt = allUnl ? "PAS全解放中" : (expOk ? "PAS EXP ○" : "PAS EXP ×");
				uint32_t expBg = allUnl ? 0xFF2563EBu : (expOk ? 0xFF1E9E76u : 0xFF64748Bu);
				DrawRoundedRectFill(&painter, 234, ry + 6, 108, 15, 3, expBg);
				DrawLabelBoldFit(ext, &painter, 6, 5, 102, 0xFFFFFFFFu, expTxt, 288, ry + 13, mALIGN_HCENTER | mALIGN_VCENTER);
			}
			DrawLabelBoldFit(ext, &painter, 9, 7, 304, cauldronHot ? 0xFF9E162Cu : 0xFF161A22u, valBuf, 34, ry + 34, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Right Pane: Live 6-Pokemon Team Preview + Source Badge + Rule Check */
		{
			uint32_t srcAccent = EntrySourceAccentColor(pkt->entrySource);
			DrawBox(&painter, 368, 50, 340, 362, 0xFFF8FAFCu, 0xFF2A3346u, 2);
			DrawBox(&painter, 370, 52, 336, 34, 0xFF161A22u, 0, 0);
			DrawBox(&painter, 370, 84, 336, 2, srcAccent, 0, 0);
			DrawEntrySourceBadge(ext, &painter, 376, 60, 56, 18, pkt->entrySource, pkt->entryIndex);
			DrawLabelBoldFit(ext, &painter, 9, 7, 198, 0xFFFFFFFFu, (const char*) pkt->teamLabelUtf8, 438, 69, mALIGN_LEFT | mALIGN_VCENTER);
			DrawUiChipGuide(&painter, "[X]詳細", 640, 69, 700, 0xFFFFE57Au, 7, mALIGN_RIGHT, NULL, NULL);
		}

		bool valid = (pkt->entryValid != 0);
		DrawRoundedRectFill(&painter, 378, 94, 320, 26, 4,
			valid ? 0xFFE6F6F0u : 0xFFFEECEEu);
		DrawRoundedRectBorder(&painter, 378, 94, 320, 26, 4,
			valid ? 0xFF1E9E76u : 0xFFE62845u, 1);
		char eligBuf[80];
		if (valid) {
			snprintf(eligBuf, sizeof(eligBuf), "エントリーOK（Lv50・全ルール適合）");
		} else {
			snprintf(eligBuf, sizeof(eligBuf), "エントリー不可: %s", ColosseumViolationReason(pkt->entryViolation));
		}
		DrawLabelBold(ext, &painter, 8, valid ? 0xFF14654Bu : 0xFFB01C32u, eligBuf, 538, 107, mALIGN_HCENTER | mALIGN_VCENTER);

		DrawColosseumMiniMonGrid(ext, &painter, pkt->previewTeam, pkt->previewCount,
			378, 128, 156, 76, 8, 6, true);

		DrawRoundedRectFill(&painter, 378, 376, 320, 28, 4, 0xFFEEF3F8u);
		DrawRoundedRectBorder(&painter, 378, 376, 320, 28, 4, 0xFFCBD5E1u, 1);
		DrawUiChipGuide(&painter, "[Y]パーティ一覧  [X]個体詳細  [SELECT]ガイド",
			384, 390, 692, 0xFF334155u, 7, mALIGN_HCENTER, NULL, NULL);
		footerText = "[L/R]タブ [上下]項目 [左右]切替 [A]決定/一覧 [Y]一覧 [X]詳細 [SELECT]ガイド [START]開始";

	} else if (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY && activeTab == POKE_COLOSSEUM_TAB_SHOP) {
		/* Left Pane: Scrollable BP Exchange Rows (9 visible of POKE_COLOSSEUM_SHOP_COUNT) */
		DrawBox(&painter, 12, 50, 430, 362, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		unsigned visRows = POKE_COLOSSEUM_SHOP_VISIBLE;
		unsigned maxScroll = (POKE_COLOSSEUM_SHOP_COUNT > visRows)
			? (POKE_COLOSSEUM_SHOP_COUNT - visRows) : 0u;
		unsigned scrollTop = 0u;
		if (shopIdx > visRows / 2u) {
			scrollTop = shopIdx - (visRows / 2u);
		}
		if (scrollTop > maxScroll) {
			scrollTop = maxScroll;
		}

		for (unsigned row = 0; row < visRows && (scrollTop + row) < POKE_COLOSSEUM_SHOP_COUNT; ++row) {
			unsigned s = scrollTop + row;
			int ry = 56 + (int) row * 39;
			bool sel = (s == shopIdx);
			bool owned = (pkt->shopPurchasedMask & (1u << s)) != 0;
			bool unlocked = IsColosseumShopUnlocked(pkt, s);
			bool packFree = (sColosseumShopMeta[s].isItemPack && (pkt->economyFlags & 1u) != 0)
				|| ((pkt->economyFlags & 2u) != 0);
			uint16_t effCost = packFree ? 0u : sColosseumShopMeta[s].costBp;
			bool afford = (pkt->battlePoints >= effCost);

			DrawRoundedRectFill(&painter, 18, ry, 404, 35, 4,
				sel ? 0xFFFFF7EEu : (owned ? 0xFFEDF2F7u : (unlocked ? 0xFFFFFFFFu : 0xFFF1F5F9u)));
			DrawRoundedRectBorder(&painter, 18, ry, 404, 35, 4,
				sel ? 0xFFF06824u : 0xFFCBD5E1u, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, 18, ry + 2, 4, 31, 0xFFF06824u, 0, 0);
			}

			DrawRoundedRectFill(&painter, 26, ry + 7, 54, 21, 4,
				unlocked ? sColosseumShopMeta[s].catBg : 0xFF94A3B8u);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, sColosseumShopMeta[s].catLabel, 53, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBoldFit(ext, &painter, 8, 6, 260,
				(owned || !unlocked) ? 0xFF64748Bu : 0xFF161A22u,
				sColosseumShopMeta[s].name, 86, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);

			if (owned) {
				DrawRoundedRectFill(&painter, 354, ry + 7, 62, 21, 4, 0xFF1E9E76u);
				DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "交換済み", 385, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
			} else if (!unlocked) {
				DrawRoundedRectFill(&painter, 354, ry + 7, 62, 21, 4, 0xFFE2E8F0u);
				DrawRoundedRectBorder(&painter, 354, ry + 7, 62, 21, 4, 0xFF94A3B8u, 1);
				DrawLabelBold(ext, &painter, 7, 0xFF475569u, "未解放", 385, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
			} else {
				char costBuf[24];
				if (effCost == 0u) {
					snprintf(costBuf, sizeof(costBuf), "無料");
				} else {
					snprintf(costBuf, sizeof(costBuf), "%u BP", (unsigned) effCost);
				}
				DrawRoundedRectFill(&painter, 354, ry + 7, 62, 21, 4,
					effCost == 0u ? 0xFF1E9E76u : (afford ? 0xFFF6C038u : 0xFFFEECEEu));
				DrawRoundedRectBorder(&painter, 354, ry + 7, 62, 21, 4,
					effCost == 0u ? 0xFF145C46u : (afford ? 0xFFC57B00u : 0xFFE62845u), 1);
				DrawLabelBold(ext, &painter, 8, effCost == 0u ? 0xFFFFFFFFu : (afford ? 0xFF161A22u : 0xFFB01C32u),
					costBuf, 385, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		/* Vertical Scrollbar for BP Exchange list */
		if (maxScroll > 0u) {
			int trackX = 428;
			int trackY = 58;
			int trackH = 346;
			DrawRoundedRectFill(&painter, trackX, trackY, 8, trackH, 4, 0xFFE2E8F0u);
			int thumbH = (trackH * (int) visRows) / (int) POKE_COLOSSEUM_SHOP_COUNT;
			if (thumbH < 24) thumbH = 24;
			int thumbY = trackY + ((trackH - thumbH) * (int) scrollTop) / (int) maxScroll;
			DrawRoundedRectFill(&painter, trackX + 1, thumbY, 6, thumbH, 3, 0xFF1E9E76u);
		}

		/* Right Pane: Selected Shop Item Detail */
		const struct ColosseumShopUiMeta* sm = &sColosseumShopMeta[shopIdx];
		bool owned = (pkt->shopPurchasedMask & (1u << shopIdx)) != 0;
		bool selUnlocked = IsColosseumShopUnlocked(pkt, shopIdx);
		bool selPackFree = (sm->isItemPack && (pkt->economyFlags & 1u) != 0)
			|| ((pkt->economyFlags & 2u) != 0);
		uint16_t selEffCost = selPackFree ? 0u : sm->costBp;
		bool afford = (pkt->battlePoints >= selEffCost);

		DrawBox(&painter, 452, 50, 256, 362, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 454, 52, 252, 34, 0xFF161A22u, 0, 0);
		DrawBox(&painter, 454, 84, 252, 2, 0xFFF6C038u, 0, 0);
		char shopHeader[48];
		snprintf(shopHeader, sizeof(shopHeader), "BP交換カウンター (%u/%u)",
			(unsigned) (shopIdx + 1u), (unsigned) POKE_COLOSSEUM_SHOP_COUNT);
		DrawLabelBold(ext, &painter, 9, 0xFFFFFFFFu, shopHeader, 580, 68, mALIGN_HCENTER | mALIGN_VCENTER);

		DrawRoundedRectFill(&painter, 464, 98, 66, 22, 4, selUnlocked ? sm->catBg : 0xFF94A3B8u);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, sm->catLabel, 497, 109, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, &painter, 10, 7, 232, 0xFF161A22u, sm->name, 464, 140, mALIGN_LEFT | mALIGN_VCENTER);

		DrawRoundedRectFill(&painter, 464, 162, 232, 96, 4, 0xFFFFFFFFu);
		DrawRoundedRectBorder(&painter, 464, 162, 232, 96, 4, 0xFFCBD5E1u, 1);
		DrawLabelFit(&painter, 8, 6, 214, 0xFF1E293Bu, sm->desc1, 474, 186, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelFit(&painter, 8, 6, 214, 0xFF1E293Bu, sm->desc2, 474, 212, mALIGN_LEFT | mALIGN_VCENTER);
		if (sm->gateHint != NULL) {
			DrawLabelBoldFit(ext, &painter, 7, 6, 214,
				selUnlocked ? 0xFF1E9E76u : 0xFFB01C32u,
				sm->gateHint, 474, 240, mALIGN_LEFT | mALIGN_VCENTER);
		}

		char costDetail[48], curDetail[48];
		if (selEffCost == 0u) {
			snprintf(costDetail, sizeof(costDetail), "必要BP:  0 BP (無料)");
		} else {
			snprintf(costDetail, sizeof(costDetail), "必要BP:  %u BP", (unsigned) selEffCost);
		}
		snprintf(curDetail, sizeof(curDetail), "所持BP:  %u BP", (unsigned) pkt->battlePoints);
		DrawLabelBold(ext, &painter, 9, 0xFF161A22u, costDetail, 474, 282, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 9, afford ? 0xFF1E9E76u : 0xFFE62845u, curDetail, 474, 308, mALIGN_LEFT | mALIGN_VCENTER);

		DrawRoundedRectFill(&painter, 464, 344, 232, 46, 6,
			owned ? 0xFF1E9E76u : (!selUnlocked ? 0xFFCBD5E1u : (afford ? 0xFFE62845u : 0xFFCBD5E1u)));
		DrawRoundedRectBorder(&painter, 464, 344, 232, 46, 6,
			owned ? 0xFF14654Bu : (!selUnlocked ? 0xFF94A3B8u : (afford ? 0xFF9E162Cu : 0xFF94A3B8u)), 1);
		if (!owned && selUnlocked && afford) {
			DrawUiChipGuide(&painter, "[A]BPで交換する", 468, 367, 692, 0xFFFFFFFFu, 9, mALIGN_HCENTER, NULL, NULL);
		} else {
			const char* btnLabel = owned ? "交換済み" : (!selUnlocked ? "条件未達成（未解放）" : "BPが不足しています");
			DrawLabelBold(ext, &painter, 9, owned ? 0xFFFFFFFFu : 0xFF475569u,
				btnLabel, 580, 367, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		if (returnToPicker) {
			footerText = "[上下]景品選択 [A]BP交換 [B]パーティ一覧へ戻る";
		} else if (standaloneTab) {
			footerText = "[上下]景品選択 [A]BP交換 [B]もどる";
		} else {
			footerText = "[L/R]タブ [上下]景品選択 [A]BP交換 [B]一覧へ戻る";
		}

	} else if (pkt->screenMode == POKE_COLOSSEUM_MODE_LOBBY) {
		/* Tab 3: Records & 8-Colosseum Clear Matrix */
		unsigned clearedCups = 0;
		for (unsigned c = 0; c < POKE_COLOSSEUM_TOTAL_CUP_COUNT; ++c) {
			const struct PoketopiaColosseumCupView* cv = GetColosseumCupView(pkt, c);
			if (cv->singlesClearRank > 0 || cv->doublesClearRank > 0) {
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
		snprintf(kpiVals[3], sizeof(kpiVals[3]), "%u / %u 制覇", clearedCups, (unsigned) POKE_COLOSSEUM_TOTAL_CUP_COUNT);
		static const char* const kpiTitles[4] = { "通算戦績", "現在の連勝", "所持 / 累計BP", "制覇コロシアム" };
		static const uint32_t kpiTrim[4] = { 0xFF1E9E76u, 0xFFE62845u, 0xFFF6C038u, 0xFF3B82F6u };

		for (unsigned k = 0; k < 4u; ++k) {
			int kx = 12 + (int) k * 176;
			DrawBox(&painter, kx, 50, 168, 66, 0xFFF8FAFCu, 0xFF2A3346u, 2);
			DrawBox(&painter, kx + 2, 52, 164, 4, kpiTrim[k], 0, 0);
			DrawLabel(&painter, 7, 0xFF64748Bu, kpiTitles[k], kx + 84, 70, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBold(ext, &painter, 9, 0xFF161A22u, kpiVals[k], kx + 84, 96, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* 8-Colosseum Clear Matrix Table (zero-scroll 29px rows) */
		DrawBox(&painter, 12, 124, 696, 288, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 14, 126, 692, 24, 0xFF161A22u, 0, 0);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "コロシアム", 26, 138, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "シングル (6→3)", 280, 138, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "ダブル (6→4)", 430, 138, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "最高連勝", 560, 138, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "制覇数", 654, 138, mALIGN_HCENTER | mALIGN_VCENTER);

		for (unsigned c = 0; c < POKE_COLOSSEUM_TOTAL_CUP_COUNT; ++c) {
			int ry = 154 + (int) c * 32;
			bool sel = (c == cupIdx);
			const struct PoketopiaColosseumCupView* cv = GetColosseumCupView(pkt, c);
			DrawRoundedRectFill(&painter, 20, ry, 680, 29, 4,
				sel ? 0xFFFFF7EEu : 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, 20, ry, 680, 29, 4,
				sel ? 0xFFF06824u : 0xFFCBD5E1u, sel ? 2 : 1);

			DrawLabelBoldFit(ext, &painter, 8, 7, 185, cv->unlocked ? 0xFF161A22u : 0xFF7B879Cu,
				sColosseumCupMeta[c].name, 30, ry + 14, mALIGN_LEFT | mALIGN_VCENTER);

			DrawRoundedRectFill(&painter, 224, ry + 4, 112, 21, 4,
				cv->singlesClearRank >= 2u ? 0xFFF6C038u : (cv->singlesClearRank == 1u ? 0xFF1E9E76u : 0xFFE8EEF5u));
			DrawRoundedRectBorder(&painter, 224, ry + 4, 112, 21, 4, 0xFFCBD5E1u, 1);
			DrawLabelBold(ext, &painter, 7,
				cv->singlesClearRank >= 2u ? 0xFF161A22u : (cv->singlesClearRank == 1u ? 0xFFFFFFFFu : 0xFF64748Bu),
				ColosseumClearRankLabel(cv->singlesClearRank), 280, ry + 14, mALIGN_HCENTER | mALIGN_VCENTER);

			DrawRoundedRectFill(&painter, 374, ry + 4, 112, 21, 4,
				cv->doublesClearRank >= 2u ? 0xFFF6C038u : (cv->doublesClearRank == 1u ? 0xFF1E9E76u : 0xFFE8EEF5u));
			DrawRoundedRectBorder(&painter, 374, ry + 4, 112, 21, 4, 0xFFCBD5E1u, 1);
			DrawLabelBold(ext, &painter, 7,
				cv->doublesClearRank >= 2u ? 0xFF161A22u : (cv->doublesClearRank == 1u ? 0xFFFFFFFFu : 0xFF64748Bu),
				ColosseumClearRankLabel(cv->doublesClearRank), 430, ry + 14, mALIGN_HCENTER | mALIGN_VCENTER);

			char bestBuf[32], clrBuf[24];
			snprintf(bestBuf, sizeof(bestBuf), "S:%u / D:%u", (unsigned) cv->singlesBestWins, (unsigned) cv->doublesBestWins);
			snprintf(clrBuf, sizeof(clrBuf), "%u 回", (unsigned) cv->totalClears);
			DrawLabel(&painter, 8, 0xFF334155u, bestBuf, 560, ry + 14, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBold(ext, &painter, 8, 0xFF165B45u, clrBuf, 654, ry + 14, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		if (standaloneTab) {
			footerText = "[上下]強調切替 [B]もどる";
		} else {
			footerText = "[L/R]タブ [上下]強調切替 [B]一覧へ戻る";
		}

	} else if (pkt->screenMode == POKE_COLOSSEUM_MODE_INTERMISSION) {
		bool isOpening = (pkt->specialBattleKind == POKE_COLOSSEUM_SPECIAL_OPENING);

		if (isOpening) {
			/* Dedicated Opening Exhibition 1-Battle Intro Banner (C02/C28/C27) */
			DrawBox(&painter, 12, 50, 696, 66, 0xFF161A22u, 0xFFF6C038u, 2);
			DrawBox(&painter, 14, 52, 692, 4, 0xFFF6C038u, 0, 0);
			DrawLabelBold(ext, &painter, 12, 0xFFFFE57Au,
				"★ 開幕エキシビション 1 戦 — ゲートコロシアム（3v3 シングル） ★",
				360, 74, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBoldFit(ext, &painter, 8, 7, 668, 0xFFE2E8F0u,
				"カントー先発3体でまずは1戦！ 勝っても負けても報酬付きでホームへ進めます（初回スキップ可）",
				360, 100, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			/* 7-Battle Progress Rail */
			DrawBox(&painter, 12, 50, 696, 66, 0xFFF8FAFCu, 0xFF2A3346u, 2);
			DrawBox(&painter, 56, 81, 608, 4, 0xFFCBD5E1u, 0, 0);
			for (unsigned b = 0; b < 7u; ++b) {
				int nx = 32 + (int) b * 96;
				bool done = (b < pkt->battleIndex);
				bool cur = (b == pkt->battleIndex);
				bool isFinal = (b == 6u);
				uint32_t bg = cur ? 0xFFE62845u : (done ? 0xFF1E9E76u : (isFinal ? 0xFFFFF4D1u : 0xFFE8EEF5u));
				uint32_t bd = cur ? 0xFFF6C038u : (done ? 0xFF14654Bu : (isFinal ? 0xFFC57B00u : 0xFF94A3B8u));
				uint32_t fg = (cur || done) ? 0xFFFFFFFFu : (isFinal ? 0xFF7A4400u : 0xFF475569u);

				DrawRoundedRectFill(&painter, nx, 60, 80, 44, 5, bg);
				DrawRoundedRectBorder(&painter, nx, 60, 80, 44, 5, bd, cur ? 2 : 1);
				char nLabel[24];
				if (isFinal) {
					snprintf(nLabel, sizeof(nLabel), "FINAL 7");
				} else {
					snprintf(nLabel, sizeof(nLabel), "第%u戦", b + 1u);
				}
				DrawLabelBold(ext, &painter, 8, fg, nLabel, nx + 40, 74, mALIGN_HCENTER | mALIGN_VCENTER);
				DrawLabel(&painter, 7, fg, done ? "WIN" : (cur ? "NEXT" : (isFinal ? "LEADER" : "---")),
					nx + 40, 92, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		/* Left Card: Player's Active Roster (source-colored accent + badge) */
		uint32_t runSrcAccent = isOpening ? 0xFF1E9E76u : EntrySourceAccentColor(pkt->entrySource);
		DrawBox(&painter, 12, 124, 340, 288, 0xFFF8FAFCu, runSrcAccent, 2);
		DrawBox(&painter, 14, 126, 336, 48, 0xFF161A22u, 0, 0);
		DrawBox(&painter, 14, 172, 336, 2, runSrcAccent, 0, 0);
		if (isOpening) {
			DrawLabelBold(ext, &painter, 9, 0xFFFFFFFFu, (const char*) pkt->teamLabelUtf8, 24, 142, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawEntrySourceBadge(ext, &painter, 20, 132, 54, 18, pkt->entrySource, pkt->entryIndex);
			DrawLabelBoldFit(ext, &painter, 9, 7, 172, 0xFFFFFFFFu, (const char*) pkt->teamLabelUtf8, 80, 141, mALIGN_LEFT | mALIGN_VCENTER);
		}
		char runInfo[80], runYen[24];
		if (isOpening) {
			snprintf(runInfo, sizeof(runInfo), "選出スキップ・即バトル開始（勝利報酬 +¥3,000 / +10BP）");
		} else {
			FormatScoutYen(pkt->moneyEarnedInRun, runYen, sizeof(runYen), true);
			snprintf(runInfo, sizeof(runInfo), "%s / %s  +%uBP / +%s",
				pkt->selectedFormat ? "ダブル" : "シングル",
				pkt->selectedRank ? "マスター" : "スタンダード",
				(unsigned) pkt->bpEarnedInRun,
				runYen);
		}
		DrawLabelBoldFit(ext, &painter, 8, 6, 320, 0xFFA7F3D0u, runInfo, 24, 161, mALIGN_LEFT | mALIGN_VCENTER);

		/* Phase C Header Pills inside Player Card (Cauldron Lv / Survival Supplies / Neon Trade) */
		if (!isOpening && pkt->cauldronLevel > 0) {
			char cPill[32];
			snprintf(cPill, sizeof(cPill), "釜Lv.%u %s", (unsigned) pkt->cauldronLevel, CauldronMultLabel(pkt->cauldronLevel));
			DrawRoundedRectFill(&painter, 260, 130, 84, 20, 4, 0xFFE62845u);
			DrawRoundedRectBorder(&painter, 260, 130, 84, 20, 4, 0xFFF6C038u, 1);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, cPill, 302, 140, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (!isOpening && pkt->specialRuleMode == POKE_COLOSSEUM_RULE_SURVIVAL) {
			char sPill[32];
			snprintf(sPill, sizeof(sPill), "補給 残%u/2", (unsigned) pkt->survivalHealsLeft);
			DrawRoundedRectFill(&painter, 260, 130, 84, 20, 4, pkt->survivalHealsLeft > 0 ? 0xFFD97706u : 0xFF475569u);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, sPill, 302, 140, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (!isOpening && pkt->specialRuleMode == POKE_COLOSSEUM_RULE_NEON_TRADE) {
			bool canT = (pkt->phaseCFlags & POKE_COLOSSEUM_PFLAG_TRADE_AVAILABLE) != 0;
			bool doneT = (pkt->phaseCFlags & POKE_COLOSSEUM_PFLAG_TRADE_DONE) != 0;
			DrawRoundedRectFill(&painter, 252, 130, 92, 20, 4, canT ? 0xFF0891B2u : 0xFF475569u);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, canT ? "[Y]トレード可" : (doneT ? "交換済み" : "1勝で交換可"), 298, 140, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		DrawColosseumMiniMonGrid(ext, &painter, pkt->previewTeam, pkt->previewCount,
			22, 182, 156, 68, 8, 8, true);

		/* Survival fainted overlays on dimmed player slots */
		if (!isOpening && pkt->specialRuleMode == POKE_COLOSSEUM_RULE_SURVIVAL) {
			for (unsigned m = 0; m < pkt->previewCount && m < 6u; ++m) {
				if ((pkt->survivalAliveMask & (1u << m)) == 0) {
					int col = (int) (m % 2u);
					int row = (int) (m / 2u);
					int cx = 22 + col * 164;
					int cy = 182 + row * 76;
					DrawRoundedRectFill(&painter, cx, cy, 156, 68, 4, 0xAA161A22u);
					DrawRoundedRectFill(&painter, cx + 98, cy + 6, 52, 18, 3, 0xFFE62845u);
					DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "ひんし", cx + 124, cy + 15, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			}
		}

		/* Right Card: Upcoming Opponent Roster (Crimson / Gold Leader trim) */
		bool isLeader = (!isOpening && (pkt->opponentIsLeader != 0 || pkt->battleIndex >= 6u));
		DrawBox(&painter, 368, 124, 340, 288, 0xFFF8FAFCu, isLeader ? 0xFFF6C038u : 0xFF0284C7u, 2);
		DrawBox(&painter, 370, 126, 336, 48, isLeader ? 0xFF282012u : 0xFF161A22u, 0, 0);
		DrawBox(&painter, 370, 172, 336, 2, isLeader ? 0xFFF6C038u : 0xFF38BDF8u, 0, 0);
		char oppHdr[64];
		snprintf(oppHdr, sizeof(oppHdr), isLeader ? "★ リーダー: %s" : "対戦相手: %s",
			(const char*) pkt->opponentNameUtf8);
		DrawLabelBold(ext, &painter, 10, isLeader ? 0xFFFFE57Au : 0xFFFFFFFFu, oppHdr, 380, 142, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 8, isLeader ? 0xFFFDE68Au : 0xFFBAE6FDu, (const char*) pkt->opponentThemeUtf8, 380, 161, mALIGN_LEFT | mALIGN_VCENTER);
		if (!isOpening && cupIdx == 0u && pkt->selectedRank == 0u && pkt->cauldronLevel == 0u && pkt->battleIndex < 2u) {
			DrawRoundedRectFill(&painter, 622, 130, 78, 20, 4, 0xFF1E9E76u);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu,
				(pkt->battleIndex == 0u) ? "入門戦" : "中級戦",
				661, 140, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		DrawColosseumMiniMonGrid(ext, &painter, pkt->oppPreview, pkt->oppPreviewCount,
			378, isOpening ? 182 : 179, 156, isOpening ? 68 : 62, 8, isOpening ? 8 : 6, false);
		if (!isOpening) {
			DrawRoundedRectFill(&painter, 378, 384, 320, 21, 4, 0xFFEEF3F8u);
			DrawRoundedRectBorder(&painter, 378, 384, 320, 21, 4, 0xFFCBD5E1u, 1);
			DrawLabelBoldFit(ext, &painter, 7, 6, 310, 0xFF334155u,
				"流れ: ①設定 → [②相手確認] → ③選出 → ④バトル開始",
				538, 394, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Phase C Sub-mode Modals (Survival Supply / Neon 2-step Trade) */
		if (!isOpening && pkt->intermissionSubMode == POKE_COLOSSEUM_SUB_SURVIVAL_SUPPLY) {
			DrawBox(&painter, 130, 128, 460, 250, 0xFF161A22u, 0xFFF6C038u, 2);
			DrawBox(&painter, 132, 130, 456, 36, 0xFF232B3Au, 0, 0);
			char supHdr[64];
			snprintf(supHdr, sizeof(supHdr), "サバイバル補給メニュー（残り %u / 2 回）", (unsigned) pkt->survivalHealsLeft);
			DrawLabelBold(ext, &painter, 10, 0xFFFFE57Au, supHdr, 360, 148, mALIGN_HCENTER | mALIGN_VCENTER);
			static const char* const sSupTitles[3] = {
				"全体 HP +50% 回復（生存メンバー全員）",
				"PP・状態異常 全回復（全メンバー）",
				"ひんし 1 体を HP 50% で蘇生"
			};
			static const char* const sSupSubs[3] = {
				"生存中メンバーの現在HPに最大HPの50%を加算",
				"全技のPPを上限へ戻し、状態異常も解除",
				"最初にひんしになっているメンバーを復活"
			};
			for (unsigned s = 0; s < 3u; ++s) {
				int sy = 178 + (int) s * 62;
				bool sel = (pkt->intermissionSubCursor == s);
				DrawRoundedRectFill(&painter, 148, sy, 424, 54, 5, sel ? 0xFFFFF7EEu : 0xFF232B3Au);
				DrawRoundedRectBorder(&painter, 148, sy, 424, 54, 5, sel ? 0xFFF6C038u : 0xFF475569u, sel ? 2 : 1);
				DrawLabelBold(ext, &painter, 9, sel ? 0xFF161A22u : 0xFFFFFFFFu, sSupTitles[s], 164, sy + 18, mALIGN_LEFT | mALIGN_VCENTER);
				DrawLabel(&painter, 7, sel ? 0xFF475569u : 0xFFCBD5E1u, sSupSubs[s], 164, sy + 38, mALIGN_LEFT | mALIGN_VCENTER);
			}
			footerText = "[▲/▼]補給項目を選択  [A]実行  [B/Y]閉じる";
		} else if (!isOpening
			&& (pkt->intermissionSubMode == POKE_COLOSSEUM_SUB_NEON_PICK_OPP
			 || pkt->intermissionSubMode == POKE_COLOSSEUM_SUB_NEON_PICK_SELF)) {
			bool pickingOpp = (pkt->intermissionSubMode == POKE_COLOSSEUM_SUB_NEON_PICK_OPP);
			const struct PoketopiaAssetStore* store = ext->assets;
			const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;

			DrawBox(&painter, 42, 114, 636, 294, 0xFF161A22u, 0xFF38BDF8u, 2);
			DrawBox(&painter, 44, 116, 632, 34, 0xFF0F2A3Au, 0, 0);
			DrawLabelBold(ext, &painter, 10, 0xFF7DD3FCu,
				pickingOpp ? "ネオントレード Step 1/2：倒した相手から欲しい1体を選択"
				           : "ネオントレード Step 2/2：入れ替える自分の枠を選択",
				360, 133, mALIGN_HCENTER | mALIGN_VCENTER);

			/* Top Strip: Defeated Opponent 6 Mons */
			DrawLabelBold(ext, &painter, 8, 0xFFFDE68Au, "倒した相手の6体（獲得候補）", 60, 164, mALIGN_LEFT | mALIGN_VCENTER);
			for (unsigned m = 0; m < 6u; ++m) {
				int mx = 58 + (int) m * 102;
				int my = 178;
				bool cur = pickingOpp && (pkt->intermissionSubCursor == m);
				bool picked = (!pickingOpp && pkt->tradeOppPickedSlot == m);
				DrawRoundedRectFill(&painter, mx, my, 94, 86, 5,
					cur ? 0xFFFFF7EEu : (picked ? 0xFF14532Du : 0xFF232B3Au));
				DrawRoundedRectBorder(&painter, mx, my, 94, 86, 5,
					(cur || picked) ? 0xFFF6C038u : 0xFF475569u, (cur || picked) ? 2 : 1);
				if (m < pkt->oppPreviewCount && pkt->oppPreview[m].species != 0) {
					struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, pkt->oppPreview[m].species);
					if (icon) {
						BlitUiSprite(ext->canvas, icon, mx + (94 - (int) icon->width) / 2, my + 8);
					}
					char spBuf[32];
					const char* nm = LookupName(spTable, sSpeciesNamesFallback,
						sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
						pkt->oppPreview[m].species, spBuf, sizeof(spBuf), "MON");
					DrawLabelBoldFit(ext, &painter, 7, 6, 86, cur ? 0xFF161A22u : 0xFFFFFFFFu, nm, mx + 47, my + 56, mALIGN_HCENTER | mALIGN_VCENTER);
					if (picked) {
						DrawLabelBold(ext, &painter, 7, 0xFF86EFACu, "選択中", mx + 47, my + 74, mALIGN_HCENTER | mALIGN_VCENTER);
					}
				}
			}

			/* Bottom Strip: Player Roster 6 Mons */
			DrawLabelBold(ext, &painter, 8, 0xFFA7F3D0u, "自分の挑戦チーム（入れ替え枠）", 60, 286, mALIGN_LEFT | mALIGN_VCENTER);
			for (unsigned m = 0; m < 6u; ++m) {
				int mx = 58 + (int) m * 102;
				int my = 300;
				bool cur = (!pickingOpp && pkt->intermissionSubCursor == m);
				DrawRoundedRectFill(&painter, mx, my, 94, 86, 5, cur ? 0xFFFFF7EEu : 0xFF232B3Au);
				DrawRoundedRectBorder(&painter, mx, my, 94, 86, 5, cur ? 0xFF38BDF8u : 0xFF475569u, cur ? 2 : 1);
				if (m < pkt->previewCount && pkt->previewTeam[m].species != 0) {
					struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, pkt->previewTeam[m].species);
					if (icon) {
						BlitUiSprite(ext->canvas, icon, mx + (94 - (int) icon->width) / 2, my + 8);
					}
					char spBuf[32];
					const char* nm = LookupName(spTable, sSpeciesNamesFallback,
						sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
						pkt->previewTeam[m].species, spBuf, sizeof(spBuf), "MON");
					DrawLabelBoldFit(ext, &painter, 7, 6, 86, cur ? 0xFF161A22u : 0xFFFFFFFFu, nm, mx + 47, my + 56, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			}
			footerText = pickingOpp
				? "[◀/▶]相手ポケモン選択  [A]決定  [B/Y]キャンセル"
				: "[◀/▶]自分の入替枠選択  [A]トレード実行  [B]相手を選び直す";
		} else if (isOpening) {
			footerText = "[A]初戦へすぐ出発！  [START/X/B]スキップしてホームへ";
		} else if (pkt->retireConfirm) {
			footerText = pkt->cauldronLevel > 0
				? "[B]撤退確定（釜倍率込み保持）  [A/START]戻る"
				: "[B]リタイア確定  [A/START]取り消して戻る";
		} else if (pkt->specialRuleMode == POKE_COLOSSEUM_RULE_SURVIVAL && pkt->survivalHealsLeft > 0) {
			footerText = "[A/START]選出へ進む  [X]詳細確認  [Y]サバイバル補給  [B]途中撤退";
		} else if (pkt->specialRuleMode == POKE_COLOSSEUM_RULE_NEON_TRADE
			&& (pkt->phaseCFlags & POKE_COLOSSEUM_PFLAG_TRADE_AVAILABLE) != 0) {
			footerText = "[A/START]選出へ進む  [X]詳細確認  [Y]ネオントレード  [B]途中撤退";
		} else {
			footerText = "[A/START]選出画面へ進む  [X]パーティ詳細確認  [B]挑戦をリタイア";
		}

	} else {
		/* Mode 2: Cup Result / Opening Result / Fast Defeat Retry Screen */
		bool isOpening = (pkt->specialBattleKind == POKE_COLOSSEUM_SPECIAL_OPENING);
		bool cleared = (pkt->runCleared != 0);
		DrawBox(&painter, 48, 56, 624, 354, 0xFFF8FAFCu, cleared ? 0xFFF6C038u : 0xFF2A3346u, 2);
		DrawBox(&painter, 50, 58, 620, 56, cleared ? 0xFFF6C038u : 0xFF161A22u, 0, 0);
		DrawBox(&painter, 50, 112, 620, 2, cleared ? 0xFFC57B00u : 0xFF38BDF8u, 0, 0);
		const char* resBanner = cleared
			? (isOpening ? "★ 開幕エキシビション勝利！おめでとう！ ★" : "★ コロシアム制覇！おめでとう！ ★")
			: (isOpening ? "ナイスファイト！（開幕エキシビション）" : "チャレンジ終了 — 次の一手を選ぼう");
		DrawLabelBold(ext, &painter, 12, cleared ? 0xFF161A22u : 0xFFFFFFFFu,
			resBanner, 360, 78, mALIGN_HCENTER | mALIGN_VCENTER);

		char subLine[80];
		if (isOpening) {
			snprintf(subLine, sizeof(subLine), "ゲートコロシアム  （開幕エキシビション 3v3 シングル）");
		} else {
			snprintf(subLine, sizeof(subLine), "%s  （%s / %s%s%s）",
				cupMeta->name,
				pkt->selectedFormat ? "ダブル 6→4" : "シングル 6→3",
				pkt->selectedRank ? "マスター" : "スタンダード",
				pkt->cauldronLevel > 0 ? " / 釜" : "",
				pkt->cauldronLevel > 0 ? CauldronMultLabel(pkt->cauldronLevel) : "");
		}
		DrawLabel(&painter, 8, cleared ? 0xFF422800u : 0xFFCBD5E1u, subLine, 360, 100, mALIGN_HCENTER | mALIGN_VCENTER);

		/* 4 Summary Boxes */
		char statA[32], statB[32], statC[32], statD[32], earnedYen[24];
		if (isOpening) {
			FormatScoutYen(pkt->bonusMoneyAwarded, earnedYen, sizeof(earnedYen), true);
			snprintf(statA, sizeof(statA), cleared ? "初戦 勝利！" : "再戦 / 進む");
			snprintf(statB, sizeof(statB), "+%u BP", (unsigned) pkt->bonusBpAwarded);
			snprintf(statC, sizeof(statC), "+%s", earnedYen);
			snprintf(statD, sizeof(statD), "%u BP", (unsigned) pkt->battlePoints);
		} else {
			FormatScoutYen(pkt->moneyEarnedInRun, earnedYen, sizeof(earnedYen), true);
			snprintf(statA, sizeof(statA), "%u / 7 勝", (unsigned) pkt->battlesWonInRun);
			snprintf(statB, sizeof(statB), "+%u BP", (unsigned) pkt->bpEarnedInRun);
			snprintf(statC, sizeof(statC), "+%s", earnedYen);
			snprintf(statD, sizeof(statD), "%u BP", (unsigned) pkt->battlePoints);
		}
		const char* sTitles[4] = {
			isOpening ? "結果" : "今回戦績",
			isOpening ? (cleared ? "勝利ボーナスBP" : "参加ボーナスBP") : "今回獲得BP",
			isOpening ? (cleared ? "勝利ボーナス賞金" : "参加ボーナス賞金") : "今回獲得賞金",
			"現在の所持BP"
		};
		const char* sVals[4] = { statA, statB, statC, statD };

		for (unsigned k = 0; k < 4u; ++k) {
			int bx = 72 + (int) k * 146;
			DrawRoundedRectFill(&painter, bx, 128, 138, 68, 4, 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, bx, 128, 138, 68, 4,
				k == 2u ? 0xFF0284C7u : 0xFFCBD5E1u, 1);
			DrawLabel(&painter, 7, 0xFF64748Bu, sTitles[k], bx + 69, 148, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBoldFit(ext, &painter, 10, 7, 126, k == 2u ? 0xFF0C4A6Eu : 0xFF161A22u,
				sVals[k], bx + 69, 174, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Fast Retry Action Bar (Opening Loss 2-choice or Cup Defeat 4-choice) */
		if (pkt->resultActionCount == 2u) {
			static const char* const sOpenBtns[2] = {
				"▶ すぐ再戦する（1秒リトライ）",
				"参加ボーナスをもらってホームへ"
			};
			DrawLabelBold(ext, &painter, 8, 0xFF334155u, "次の行動を選択", 360, 214, mALIGN_HCENTER | mALIGN_VCENTER);
			for (unsigned a = 0; a < 2u; ++a) {
				int ax = 72 + (int) a * 296;
				bool sel = (pkt->resultActionCursor == a);
				DrawRoundedRectFill(&painter, ax, 228, 280, 48, 6, sel ? 0xFF0F172Au : 0xFFE2E8F0u);
				DrawRoundedRectBorder(&painter, ax, 228, 280, 48, 6, sel ? 0xFFF6C038u : 0xFF94A3B8u, sel ? 2 : 1);
				DrawLabelBoldFit(ext, &painter, 9, 7, 260, sel ? 0xFFFFE57Au : 0xFF334155u,
					sOpenBtns[a], ax + 140, 252, mALIGN_HCENTER | mALIGN_VCENTER);
			}
			footerText = "[◀/▶]行動選択  [A]決定  [B]ホームへ進む";
		} else if (pkt->resultActionCount == 4u) {
			static const char* const sRetryTitles[4] = {
				"▶ すぐ再戦",
				"ボックス整理",
				"おまかせ再戦",
				"ロビーへ戻る"
			};
			static const char* const sRetrySubs[4] = {
				"同じ条件で第1戦へ",
				"HPTDで組み直す",
				"自動編成で即挑戦",
				"施設一覧に戻る"
			};
			DrawLabelBold(ext, &painter, 8, 0xFF334155u, "クイックリトライ（獲得済みBP・賞金は保持済み）",
				360, 214, mALIGN_HCENTER | mALIGN_VCENTER);
			for (unsigned a = 0; a < 4u; ++a) {
				int ax = 72 + (int) a * 146;
				bool sel = (pkt->resultActionCursor == a);
				DrawRoundedRectFill(&painter, ax, 228, 138, 56, 6, sel ? 0xFF0F172Au : 0xFFE2E8F0u);
				DrawRoundedRectBorder(&painter, ax, 228, 138, 56, 6, sel ? 0xFFF6C038u : 0xFF94A3B8u, sel ? 2 : 1);
				DrawLabelBoldFit(ext, &painter, 9, 7, 126, sel ? 0xFFFFE57Au : 0xFF161A22u,
					sRetryTitles[a], ax + 69, 247, mALIGN_HCENTER | mALIGN_VCENTER);
				DrawLabelFit(&painter, 7, 6, 126, sel ? 0xFFE2E8F0u : 0xFF475569u,
					sRetrySubs[a], ax + 69, 269, mALIGN_HCENTER | mALIGN_VCENTER);
			}
			footerText = "[◀/▶]リトライ選択  [A]即実行  [B]ロビーへ戻る";
		} else {
			/* Newly Unlocked Milestone Banners (up to 6 bits across 2 compact rows if needed) */
			if (pkt->newlyUnlockedMask != 0) {
				static const struct { uint8_t bit; const char* text; } sUnlockBadges[6] = {
					{ POKE_COLOSSEUM_NEW_MASTER,   "★ マスターランク解放！" },
					{ POKE_COLOSSEUM_NEW_CASTLE,   "★ キャッスル解放！" },
					{ POKE_COLOSSEUM_NEW_STARVIEW, "★ スタービュー解放！" },
					{ POKE_COLOSSEUM_NEW_REVERSE,  "★ リバース解放！" },
					{ POKE_COLOSSEUM_NEW_SURVIVAL, "★ サバイバル解放！" },
					{ POKE_COLOSSEUM_NEW_NEON,     "★ ネオン解放！" },
				};
				unsigned shown = 0;
				for (unsigned u = 0; u < 6u && shown < 4u; ++u) {
					if ((pkt->newlyUnlockedMask & sUnlockBadges[u].bit) != 0) {
						int ux = 72 + (int) shown * 146;
						DrawRoundedRectFill(&painter, ux, 208, 138, 30, 4, 0xFFF6C038u);
						DrawRoundedRectBorder(&painter, ux, 208, 138, 30, 4, 0xFFC57B00u, 1);
						DrawLabelBoldFit(ext, &painter, 8, 6, 130, 0xFF161A22u, sUnlockBadges[u].text, ux + 69, 223, mALIGN_HCENTER | mALIGN_VCENTER);
						shown++;
					}
				}
			}
			footerText = isOpening ? "[A/B/START]ポケトピア・ホームへ進む" : "[A/B/START]コロシアムロビーへ戻る";
		}

		/* Roster Strip of Your Challenge Team */
		int rTop = (pkt->resultActionCount > 0) ? 294 : 250;
		int rH = (pkt->resultActionCount > 0) ? 104 : 144;
		DrawRoundedRectFill(&painter, 72, rTop, 576, rH, 4, 0xFFEEF3F8u);
		DrawRoundedRectBorder(&painter, 72, rTop, 576, rH, 4, 0xFFCBD5E1u, 1);
		char rosterTitle[64];
		snprintf(rosterTitle, sizeof(rosterTitle), "使用構築: %s", (const char*) pkt->teamLabelUtf8);
		DrawLabelBold(ext, &painter, 8, 0xFF161A22u, rosterTitle, 84, rTop + 16, mALIGN_LEFT | mALIGN_VCENTER);

		const struct PoketopiaAssetStore* store = ext->assets;
		const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
		for (unsigned m = 0; m < 6u; ++m) {
			int mx = 84 + (int) m * 92;
			int my = rTop + 28;
			int mh = rH - 36;
			DrawRoundedRectFill(&painter, mx, my, 84, mh, 4, 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, mx, my, 84, mh, 4, 0xFFCBD5E1u, 1);
			if (m < pkt->previewCount && pkt->previewTeam[m].species != 0) {
				struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, pkt->previewTeam[m].species);
				if (icon) {
					BlitUiSprite(ext->canvas, icon, mx + (84 - (int) icon->width) / 2, my + 4);
				}
				char spBuf[32];
				const char* spName = LookupName(spTable, sSpeciesNamesFallback,
					sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
					pkt->previewTeam[m].species, spBuf, sizeof(spBuf), "MON");
				DrawLabelBoldFit(ext, &painter, 7, 5, 76, 0xFF161A22u, spName, mx + 42, my + mh - 12, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}
	}

	/* Shared Toast Strip (y = 420..448) */
	if (pkt->statusUtf8[0] != '\0') {
		bool warn = (pkt->retireConfirm != 0);
		DrawRoundedRectFill(&painter, 12, 420, 696, 28, 4,
			warn ? 0xFFFEECEEu : 0xFF161A22u);
		DrawRoundedRectBorder(&painter, 12, 420, 696, 28, 4,
			warn ? 0xFFE62845u : 0xFF1E9E76u, 1);
		DrawLabelBold(ext, &painter, 8, warn ? 0xFFB01C32u : 0xFFA7F3D0u,
			(const char*) pkt->statusUtf8, 24, 434, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Bottom Stadium Footer Guide Bar (y = 454..480) */
	DrawStadiumFooterGuide(&painter, footerText);

	/* Centered On-Demand / First-Time Party & Facility FAQ Modal */
	if ((pkt->phaseCFlags & POKE_COLOSSEUM_PFLAG_FAQ_OPEN) != 0) {
		DrawPartyGuideFaqModal(ext, &painter, (pkt->phaseCFlags & POKE_COLOSSEUM_PFLAG_FAQ_FIRST_TIME) != 0);
	}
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
 * Opponent (1) strictly when at least one screen, Tailwind, or hazard is active,
 * pairing 14x14 Aseprite icons with alpha-synchronized labels.
 */
static void DrawBattleHdSideStrip(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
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
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFFD97706u, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_REFLECT, buf, alpha);
	}
	if (pkt->sideLightScreenTurns[side] > 0) {
		snprintf(buf, sizeof(buf), "壁%u", (unsigned) pkt->sideLightScreenTurns[side]);
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFF3A82E0u, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_LIGHTSCREEN, buf, alpha);
	}
	if (pkt->sideAuroraVeilTurns[side] > 0) {
		snprintf(buf, sizeof(buf), "ベール%u", (unsigned) pkt->sideAuroraVeilTurns[side]);
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFF4EB8C8u, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_VEIL, buf, alpha);
	}
	if (pkt->sideTailwindTurns[side] > 0) {
		snprintf(buf, sizeof(buf), "追風%u", (unsigned) pkt->sideTailwindTurns[side]);
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFF1E9E76u, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_TAILWIND, buf, alpha);
	}
	if (pkt->sideHazardFlags[side] & POKE_BATTLE_HAZARD_STEALTH_ROCK) {
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFF8D724Au, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_ROCK, "ステロ", alpha);
	}
	if (pkt->sideSpikes[side] > 0) {
		snprintf(buf, sizeof(buf), "まき×%u", (unsigned) pkt->sideSpikes[side]);
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFF9C6B3Cu, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_SPIKES, buf, alpha);
	}
	if (pkt->sideToxicSpikes[side] > 0) {
		snprintf(buf, sizeof(buf), "どく×%u", (unsigned) pkt->sideToxicSpikes[side]);
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFF8A4496u, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_TSPIKES, buf, alpha);
	}
	if (pkt->sideHazardFlags[side] & POKE_BATTLE_HAZARD_STICKY_WEB) {
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFF6B8A2Cu, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_WEB, "ねばねば", alpha);
	}
	if (pkt->sideHazardFlags[side] & POKE_BATTLE_HAZARD_STEELSURGE) {
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFF6A7B8Cu, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_SPIKES, "はがね", alpha);
	}
	if (pkt->sideExtraFlags[side] & POKE_BATTLE_SIDE_EXTRA_SAFEGUARD) {
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFF5FA87Eu, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_WARD, "神秘", alpha);
	}
	if (pkt->sideExtraFlags[side] & POKE_BATTLE_SIDE_EXTRA_MIST) {
		TryDrawIconPill(ext, p, frameImg, &cx, maxX, y, 16, 6, true, 0xFF6C88A8u, 0xFF1F2925u, 0xFFFFFFFFu, POKE_UI_SIDE_WARD, "霧", alpha);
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
		*outColor = 0xFFFF8A9Cu;
		return "こうかなし (x0)";
	case POKE_EFF_EIGHTH:
		*outColor = 0xFF7CB8FFu;
		return "いまひとつ (x1/8)";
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
	case POKE_EFF_OCTUPLE:
		*outColor = 0xFFFF78B8u;
		return "超絶ばつぐん (x8)";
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
	if (w <= 0 || h <= 0 || !p || !p->backing) {
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int px = x * S, py = y * S, pw = w * S, ph = h * S, pr = radius * S;
	for (int row = 0; row < ph; ++row) {
		int ins = RoundedCornerInset(row, ph, pr);
		int rw = pw - ins * 2;
		if (rw > 0) {
			FillRectPhysFast(p->backing, px + ins, py + row, rw, 1, fill);
		}
	}
}

/*
 * Draws a gap-free rounded rectangle border of thickness bw around (x, y, w, h)
 * directly in 1440x960 physical space for smooth corners.
 */
static void DrawRoundedRectBorder(struct mPainter* p, int x, int y, int w, int h, int radius, uint32_t border, int bw) {
	if (w <= 0 || h <= 0 || bw <= 0 || !p || !p->backing) {
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int px = x * S, py = y * S, pw = w * S, ph = h * S, pr = radius * S, pbw = bw * S;
	for (int row = 0; row < ph; ++row) {
		int ins = RoundedCornerInset(row, ph, pr);
		int rw = pw - ins * 2;
		if (rw <= 0) {
			continue;
		}
		if (row < pbw || row >= ph - pbw || rw <= pbw * 2) {
			FillRectPhysFast(p->backing, px + ins, py + row, rw, 1, border);
		} else {
			int nextIns = RoundedCornerInset(row + 1, ph, pr);
			int prevIns = RoundedCornerInset(row - 1, ph, pr);
			int step = 0;
			if (nextIns > ins && nextIns - ins > step) step = nextIns - ins;
			if (prevIns > ins && prevIns - ins > step) step = prevIns - ins;
			int sideW = (step > pbw) ? step : pbw;
			if (sideW * 2 >= rw) {
				FillRectPhysFast(p->backing, px + ins, py + row, rw, 1, border);
			} else {
				FillRectPhysFast(p->backing, px + ins, py + row, sideW, 1, border);
				FillRectPhysFast(p->backing, px + pw - ins - sideW, py + row, sideW, 1, border);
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
		BlitUiSprite(frameImg, img, x, y);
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
		BlitUiSprite(frameImg, img, x, y);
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
		BlitUiSprite(frameImg, img, x, y);
		return;
	}
	DrawRoundedRectFill(p, x + 1, y + 1, 22, 22, 8, 0xFF161A22u);
	DrawRoundedRectFill(p, x + 3, y + 3, 18, 18, 6, fbCol);
	DrawLabelBold(ext, p, 8, 0xFFFFFFFFu, fbTxt, x + 12, y + 12, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Draws a Sun/Moon-inspired Stadium action command button using a sculpted
 * Nano Banana RGBA plate (falling back to 2-tone glossy scanlines when absent),
 * Nano Banana RGBA emblem, shortcut chip, and high-contrast gold focus ring.
 */
static void DrawStadiumActionButton(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int x, int y, int w, int h,
	const char* label, enum PoketopiaUiAssetId btnPlateId, enum PoketopiaUiAssetId emblemId,
	uint32_t fillTop, uint32_t fillBot, uint32_t rimCol,
	bool focused, const char* chipTok, bool chipPressed, int labelPt) {
	/* Soft drop shadow */
	DrawRoundedRectFill(p, x + 2, y + 3, w, h, 8, 0xAA080A10u);

	struct mImage* plateImg = (btnPlateId < POKE_UI_ASSET_COUNT) ? LoadUiSprite(ext, btnPlateId) : NULL;
	if (plateImg && (int) plateImg->width == w && (int) plateImg->height == h) {
		BlitUiSprite(frameImg, plateImg, x, y);
		if (focused) {
			DrawRoundedRectBorder(p, x, y, w, h, 8, 0xFFF6C038u, 3);
			DrawRoundedRectBorder(p, x + 3, y + 3, w - 6, h - 6, 6, 0xDDFFFFFFu, 1);
		}
	} else {
		/* Safe 2-tone vertical fill fallback when Nano Banana button plate PNG is missing */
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
	}

	/* Nano Banana RGBA Emblem (or crisp code-drawn fallback if PNG missing) */
	struct mImage* emb = LoadUiSprite(ext, emblemId);
	if (emb) {
		int ex = x + w - (int) emb->width - ((w > 240) ? 14 : 10);
		int ey = y + (h - (int) emb->height) / 2;
		BlitUiSprite(frameImg, emb, ex, ey);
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
	bool disallowedBonus = ((mv->moveFlags & POKE_BATTLE_MOVE_FLAG_DISALLOWED_BONUS) != 0u);
	bool noPp = (mv->pp == 0u && !disallowedBonus);
	/* Keep locked bonus moves visually dimmed without mimicking a PP 0 crimson cap. */
	uint32_t washCol = disallowedBonus
		? 0xFFDAD0D4u
		: TintColorTowardWhite(tBg, focused ? 88u : (noPp ? 86u : 80u));
	uint32_t leftGlow = disallowedBonus ? 0xFFB8A8AEu : TintColorTowardWhite(tBg, 46u);
	uint32_t capBg = disallowedBonus ? 0xFF2B2229u : (noPp ? 0xFF7F1D1Du : 0xFF161A22u);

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

	/* Composite upgraded rich slanted move card frame (fallback to v1 PNG -> code border) */
	struct mImage* frm = LoadUiSprite(ext, focused ? POKE_UI_BATTLE_MOVE_CARD_FOCUS_RICH : POKE_UI_BATTLE_MOVE_CARD_RICH);
	if (!frm) {
		frm = LoadUiSprite(ext, focused ? POKE_UI_MOVE_CARD_FOCUS : POKE_UI_MOVE_CARD_FRAME);
	}
	if (frm) {
		BlitUiSprite(frameImg, frm, x, y);
	} else {
		DrawRoundedRectBorder(p, x, y, w, h, 8, focused ? 0xFFF06824u : 0xFF161A22u, focused ? 3 : 2);
		for (int row = 2; row < h - 2; ++row) {
			int slashX = 178 - (row * 14) / (h - 1);
			DrawBox(p, x + slashX, y + row, 1, 1, focused ? 0xFFF6C038u : 0xCCFFFFFFu, 0, 0);
		}
	}

	/* Dimmed locked bonus card receives a CVD-safe red outer frame plus inner focus ring. */
	if (disallowedBonus) {
		DrawRoundedRectFill(p, x + 2, y + 2, w - 4, h - 4, 6, 0x20180A0Cu);
		DrawRoundedRectBorder(p, x, y, w, h, 8, 0xFFE84855u, 2);
		if (focused) {
			DrawRoundedRectBorder(p, x + 2, y + 2, w - 4, h - 4, 6, 0xFFFFF08Au, 1);
		}
	}

	/* Left Circular Type Icon (26x26) */
	DrawCircularTypeIcon(ext, p, frameImg, mv->type, x + 7, y + 13);

	/* Singles public effectiveness pill (category icon omitted on Move Select) */
	const char* eTxt = NULL;
	uint32_t eBg = 0xFF5A6572u;
	if (!disallowedBonus && showSingleEff && !foeHidden && effCode != POKE_EFF_NONE && effCode != POKE_EFF_NEUTRAL) {
		if (effCode == POKE_EFF_OCTUPLE) {
			eTxt = "×8 ばつぐん";
			eBg = 0xFFA01256u;
		} else if (effCode == POKE_EFF_QUAD) {
			eTxt = "超ばつぐん";
			eBg = 0xFFD91E3Cu;
		} else if (effCode == POKE_EFF_SUPER) {
			eTxt = "ばつぐん";
			eBg = 0xFFE62845u;
		} else if (effCode == POKE_EFF_HALF || effCode == POKE_EFF_QUARTER || effCode == POKE_EFF_EIGHTH) {
			eTxt = "いまひとつ";
			eBg = 0xFF3A72D0u;
		} else if (effCode == POKE_EFF_IMMUNE) {
			eTxt = "こうかなし";
			eBg = 0xFF586270u;
		}
	}

	/* Bold dark Move Name (vertically centered when no sub-badge is drawn) */
	int nameX = x + 38;
	int nameMaxW = disallowedBonus ? 128 : 132;
	int namePt = 10;
	while (namePt > 6 && TextWidthPxBold(ext, p, namePt, mvName) > nameMaxW) {
		namePt--;
	}
	int nameY = (disallowedBonus || eTxt) ? (y + 17) : (y + h / 2);
	DrawLabelBold(ext, p, namePt, disallowedBonus ? 0xFF47373Bu : (noPp ? 0xFF6B7784u : 0xFF161A22u),
		mvName, nameX, nameY, mALIGN_LEFT | mALIGN_VCENTER);

	if (disallowedBonus) {
		const char* lockTxt = "無効・追加技OFF";
		int lw = TextWidthPxBold(ext, p, 6, lockTxt) + 10;
		if (lw > 124) {
			lw = 124;
		}
		DrawRoundedRectFill(p, nameX, y + 31, lw, 15, 3, 0xFFC82838u);
		DrawRoundedRectBorder(p, nameX, y + 31, lw, 15, 3, 0xFFFF8A93u, 1);
		DrawLabelBoldFit(ext, p, 6, 5, lw - 6, 0xFFFFFFFFu, lockTxt,
			nameX + lw / 2, y + 38, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (eTxt) {
		int ew = TextWidthPxBold(ext, p, 6, eTxt) + 10;
		if (nameX + ew <= x + 164) {
			DrawRoundedRectFill(p, nameX, y + 31, ew, 14, 4, eBg);
			DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, eTxt,
				nameX + ew / 2, y + 38, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}

	/* Right PP Cap: Bold White X/Y (NO "PP" prefix!) plus lock cue when disallowed */
	char ppBuf[16];
	snprintf(ppBuf, sizeof(ppBuf), "%u/%u", (unsigned) mv->pp, (unsigned) mv->maxPp);
	uint32_t ppCol = 0xFFFFFFFFu;
	if (disallowedBonus) {
		ppCol = 0xFFD4CCD0u;
		DrawLabelBold(ext, p, 10, ppCol, ppBuf, x + 210, y + 20, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, p, 6, 5, 56, 0xFFFFB4BAu, "使用不可", x + 210, y + 37, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		if (noPp) {
			ppCol = 0xFFFFC2C2u;
		} else if (mv->maxPp > 0u && mv->pp * 4u <= mv->maxPp) {
			ppCol = 0xFFF6C038u;
		}
		DrawLabelBold(ext, p, 11, ppCol, ppBuf, x + 210, y + 26, mALIGN_HCENTER | mALIGN_VCENTER);
	}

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
/*
 * Computes horizontal semicircular end-cap inset for scanline row `ry` within a
 * rounded pill of height `h` so code-drawn capsules, highlights, and HP fills
 * share identical XY pill curvature.
 */
static int PillRowInset(int ry, int h) {
	if (h <= 2 || ry < 0 || ry >= h) {
		return 0;
	}
	float r = (float) h * 0.5f;
	float dy = ((float) ry + 0.5f) - r;
	float inside = r * r - dy * dy;
	if (inside <= 0.0f) {
		return h / 2;
	}
	int inset = (int) (r - sqrtf(inside) + 0.5f);
	if (inset < 0) {
		inset = 0;
	}
	return inset;
}

/*
 * Draws a filled horizontal rounded pill (semicircular caps) with an optional
 * 1px border color using horizontal scanline spans.
 */
static void DrawRoundedPill(
	struct mPainter* p, int x, int y, int w, int h,
	uint32_t fillCol, uint32_t borderCol, bool fillBody) {
	if (w <= 0 || h <= 0) {
		return;
	}
	for (int ry = 0; ry < h; ++ry) {
		int in0 = PillRowInset(ry, h);
		int lx = x + in0;
		int rx = x + w - in0;
		if (rx <= lx) {
			continue;
		}
		if (fillBody && fillCol != 0) {
			DrawBox(p, lx, y + ry, rx - lx, 1, fillCol, 0, 0);
		}
		if (borderCol != 0) {
			if (ry == 0 || ry == h - 1) {
				DrawBox(p, lx, y + ry, rx - lx, 1, borderCol, 0, 0);
			} else {
				int prevIn = PillRowInset(ry - 1, h);
				int nextIn = PillRowInset(ry + 1, h);
				int stepL = prevIn - in0;
				int stepR = nextIn - in0;
				int edgeW = (stepL > stepR ? stepL : stepR);
				if (edgeW < 1) {
					edgeW = 1;
				}
				if (edgeW * 2 >= rx - lx) {
					DrawBox(p, lx, y + ry, rx - lx, 1, borderCol, 0, 0);
				} else {
					DrawBox(p, lx, y + ry, edgeW, 1, borderCol, 0, 0);
					DrawBox(p, rx - edgeW, y + ry, edgeW, 1, borderCol, 0, 0);
				}
			}
		}
	}
}

/*
 * Renders the rounded glossy XY HP fill bar and damage-trail bar inside the
 * recessed pill trough `(barX, barY, barW, barH)`, rounding both the left cap
 * and right termination so depleted bars close cleanly without square edges.
 */
static void DrawRoundedXyHpGauge(
	struct mPainter* p, int barX, int barY, int barW, int barH,
	float dispFrac, float trailFrac, bool trailHolding, float alpha) {
	int innerX = barX + 1;
	int innerY = barY + 1;
	int fillMax = barW - 2;
	int fillH = barH - 2;
	if (fillMax <= 4 || fillH <= 2) {
		return;
	}

	if (dispFrac < 0.0f) dispFrac = 0.0f;
	if (dispFrac > 1.0f) dispFrac = 1.0f;
	if (trailFrac < dispFrac) trailFrac = dispFrac;
	if (trailFrac > 1.0f) trailFrac = 1.0f;

	int dispW = (int) ((float) fillMax * dispFrac + 0.5f);
	if (dispFrac > 0.0f && dispW < 3) {
		dispW = 3;
	}
	int trailW = (int) ((float) fillMax * trailFrac + 0.5f);

	/* Damage trail bar behind active HP fill, clipped to trough pill curvature */
	if (trailW > dispW) {
		uint32_t trailCol = ScaleColorAlpha(
			trailHolding ? 0xFFFFE4DCu : 0xFFE86A58u, alpha);
		for (int ry = 0; ry < fillH; ++ry) {
			int capIn = PillRowInset(ry, fillH);
			int lx = innerX + (dispW > capIn ? dispW : capIn);
			int rxCap = innerX + fillMax - capIn;
			int rxTrail = innerX + trailW - ((ry == 0 || ry == fillH - 1) ? 1 : 0);
			int rx = (rxTrail < rxCap) ? rxTrail : rxCap;
			if (rx > lx) {
				DrawBox(p, lx, innerY + ry, rx - lx, 1, trailCol, 0, 0);
			}
		}
	}

	/* Glossy 4-band XY active HP fill with rounded left & right end caps */
	if (dispW > 0) {
		uint32_t hpHi, hpTop, hpMid, hpBot;
		if (dispFrac > 0.50f) {
			hpHi  = 0xFF8EF7BEu;
			hpTop = 0xFF42E488u;
			hpMid = 0xFF20C866u;
			hpBot = 0xFF138F46u;
		} else if (dispFrac > 0.20f) {
			hpHi  = 0xFFFFF0A0u;
			hpTop = 0xFFFCD94Au;
			hpMid = 0xFFEEB618u;
			hpBot = 0xFFB8800Cu;
		} else {
			hpHi  = 0xFFFF96A8u;
			hpTop = 0xFFFF5A72u;
			hpMid = 0xFFE62845u;
			hpBot = 0xFF9E142Au;
		}

		for (int ry = 0; ry < fillH; ++ry) {
			int capIn = PillRowInset(ry, fillH);
			int lx = innerX + capIn;
			int rxCap = innerX + fillMax - capIn;
			/* Round right edge cleanly even when HP is partially depleted */
			int rEdgeIn = (dispW >= fillMax - capIn) ? capIn : ((ry == 0 || ry == fillH - 1) ? 1 : 0);
			int rxFill = innerX + dispW - rEdgeIn;
			int rx = (rxFill < rxCap) ? rxFill : rxCap;
			if (rx <= lx) {
				continue;
			}
			uint32_t rowCol;
			if (ry == 0) {
				rowCol = hpHi;
			} else if (ry == 1) {
				rowCol = hpTop;
			} else if (ry >= fillH - 2) {
				rowCol = hpBot;
			} else {
				rowCol = hpMid;
			}
			DrawBox(p, lx, innerY + ry, rx - lx, 1, ScaleColorAlpha(rowCol, alpha), 0, 0);
		}
	}

	/* Subtle 25% / 50% / 75% threshold tick hairlines inside the rounded bar */
	uint32_t tickCol = ScaleColorAlpha(0x700A0E16u, alpha);
	DrawBox(p, innerX + (fillMax * 1) / 4, innerY + 1, 1, fillH - 2, tickCol, 0, 0);
	DrawBox(p, innerX + (fillMax * 2) / 4, innerY + 1, 1, fillH - 2, tickCol, 0, 0);
	DrawBox(p, innerX + (fillMax * 3) / 4, innerY + 1, 1, fillH - 2, tickCol, 0, 0);
}

/*
 * Draws one Plan-A XY-style frameless floating HD healthbar HUD:
 * outlined white name/gender/shiny + two-tone Lv. above a rounded dark metallic
 * HP capsule (Aseprite PNG or code-drawn fallback), with outlined HP value or
 * opponent percentage right-aligned directly below the capsule alongside public
 * stat-stage chips. Fades cleanly via alpha during battle animations.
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
	bool isDouble = (h < 56);
	bool alive = ((sv->flags & POKE_BATTLE_MON_FLAG_ALIVE) != 0);
	bool acting = ((sv->flags & POKE_BATTLE_MON_FLAG_ACTING) != 0) && (pkt->phase != POKE_BATTLE_UI_PHASE_LIVE);
	bool done = (!isOpp && (pkt->slotActionDoneMask & (1u << slot)) != 0 && pkt->phase != POKE_BATTLE_UI_PHASE_LIVE);
	bool pinch = (alive && sv->hpPercent <= 20u);

	uint32_t stBg = 0;
	const char* stTxt = BattleUiStatusShort(sv->status1Code, &stBg);

	/* Capsule & inner gauge geometry aligned 1:1 with gen_battle_hud_sprites.lua */
	int capX = x + 4;
	int capW = w - 8;
	int capH = isDouble ? 18 : 20;
	int capY = y + (isDouble ? 19 : 21);
	int barX = capX + (isDouble ? 38 : 40);
	int barW = capW - (isDouble ? 46 : 48);
	int barH = isDouble ? 10 : 12;
	int barY = capY + 4;

	enum PoketopiaUiAssetId richPlateAid = isOpp
		? (isDouble ? POKE_UI_HP_RICH_OPP_DOUBLE : POKE_UI_HP_RICH_OPP_SINGLE)
		: (isDouble ? POKE_UI_HP_RICH_PLAYER_DOUBLE : POKE_UI_HP_RICH_PLAYER_SINGLE);
	struct mImage* plateImg = LoadUiSprite(ext, richPlateAid);

	if (plateImg) {
		CompositeImageAlpha(frameImg, plateImg, x, y, alpha);
	} else {
		/* Code-drawn XY dark rounded capsule fallback when ui/ PNGs are absent */
		DrawRoundedPill(p, capX + 1, capY + 2, capW, capH,
			ScaleColorAlpha(0x88060910u, alpha), 0, true);
		DrawRoundedPill(p, capX, capY, capW, capH,
			ScaleColorAlpha(0xFF1A212Eu, alpha),
			ScaleColorAlpha(0xFF070A10u, alpha), true);
		DrawRoundedPill(p, capX + 1, capY + 1, capW - 2, capH - 2,
			0, ScaleColorAlpha(0xFF4C5B72u, alpha), false);
		DrawRoundedPill(p, barX, barY, barW, barH,
			ScaleColorAlpha(0xFF070A10u, alpha),
			ScaleColorAlpha(0xFF3A475Cu, alpha), true);
	}

	/* Dynamic state ring on outer capsule contour (Gold = Acting, Crimson = Pinch) */
	if (acting && !isOpp) {
		DrawRoundedPill(p, capX, capY, capW, capH,
			0, ScaleColorAlpha(0xFFF6C038u, alpha), false);
	} else if (pinch) {
		DrawRoundedPill(p, capX, capY, capW, capH,
			0, ScaleColorAlpha(0xFFE62845u, alpha), false);
	}

	int innerL = capX + 6;
	int innerR = capX + capW - 6;

	/* Row 1: Outlined White Name + Gender + Shiny + Status/Gimmick/Done + XY 2-tone Lv. */
	int row1Y = y + (isDouble ? 10 : 11);
	int rightCursor = innerR;
	char lvNumBuf[12];
	snprintf(lvNumBuf, sizeof(lvNumBuf), "%u", (unsigned) sv->level);
	int lvNumPt = isDouble ? 8 : 9;
	int lvNumW = TextWidthPxBold(ext, p, lvNumPt, lvNumBuf);
	int lvPrefW = TextWidthPxBold(ext, p, 7, "Lv.");
	DrawLabelBoldOutlined(ext, p, lvNumPt, 0xFFFFFFFFu, 0xFF0C1018u, alpha,
		lvNumBuf, rightCursor, row1Y, mALIGN_RIGHT | mALIGN_VCENTER);
	DrawLabelBoldOutlined(ext, p, 7, 0xFFF4DC4Eu, 0xFF0C1018u, alpha,
		"Lv.", rightCursor - lvNumW - 1, row1Y + 1, mALIGN_RIGHT | mALIGN_VCENTER);
	rightCursor -= lvNumW + lvPrefW + 6;

	if (done) {
		int dw = 20;
		DrawBox(p, rightCursor - dw, row1Y - 7, dw, 14,
			ScaleColorAlpha(0xFF1E9E76u, alpha),
			ScaleColorAlpha(0xFF0C1018u, alpha), 1);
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
			ScaleColorAlpha(0xFF0C1018u, alpha), 1);
		DrawLabelBold(ext, p, 6, ScaleColorAlpha(gFg, alpha), gLbl,
			rightCursor - gw / 2, row1Y, mALIGN_HCENTER | mALIGN_VCENTER);
		rightCursor -= gw + 4;
	}

	if (stTxt || !alive) {
		const char* badgeStr = !alive ? "ひんし" : stTxt;
		uint32_t badgeBg = !alive ? 0xFF525B6Bu : stBg;
		enum PoketopiaUiAssetId stAid = BattleStatusAssetId(sv->status1Code, alive);
		struct mImage* stIco = (stAid < POKE_UI_ASSET_COUNT) ? LoadUiSprite(ext, stAid) : NULL;
		int tw = TextWidthPxBold(ext, p, 6, badgeStr);
		int sw = stIco ? (2 + 14 + 2 + tw + 4) : (tw + 8);
		int sx = rightCursor - sw;
		DrawBox(p, sx, row1Y - 7, sw, 14,
			ScaleColorAlpha(badgeBg, alpha),
			ScaleColorAlpha(0xFF0C1018u, alpha), 1);
		if (stIco) {
			CompositeImageAlpha(frameImg, stIco, sx + 1, row1Y - 7, alpha);
			DrawLabelBold(ext, p, 6, ScaleColorAlpha(0xFFFFFFFFu, alpha), badgeStr,
				sx + 16, row1Y, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabelBold(ext, p, 6, ScaleColorAlpha(0xFFFFFFFFu, alpha), badgeStr,
				sx + sw / 2, row1Y, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		rightCursor -= sw + 4;
	}

	/* Left side of Row 1: optional gold acting marker + outlined species name + gender/shiny */
	int nameX = innerL;
	if (acting && !isOpp) {
		DrawLabelBoldOutlined(ext, p, 7, 0xFFF6C038u, 0xFF0C1018u, alpha,
			"▶", nameX, row1Y, mALIGN_LEFT | mALIGN_VCENTER);
		nameX += 11;
	}

	uint8_t gender = pkt->slotGender[slot];
	const char* gSym = (gender == 0u) ? "♂" : ((gender == 0xFEu) ? "♀" : NULL);
	uint32_t gCol = (gender == 0u) ? 0xFF5CB6FFu : 0xFFFF6E9Eu;
	struct mImage* genderImg = (gender == 0u) ? LoadUiSprite(ext, POKE_UI_ICON_GENDER_M)
		: ((gender == 0xFEu) ? LoadUiSprite(ext, POKE_UI_ICON_GENDER_F) : NULL);
	bool shiny = ((sv->flags & POKE_BATTLE_MON_FLAG_SHINY) != 0);
	struct mImage* shinyImg = shiny ? LoadUiSprite(ext, POKE_UI_ICON_SHINY) : NULL;
	int suffixW = (genderImg ? 16 : (gSym ? 12 : 0)) + (shinyImg ? 16 : (shiny ? 12 : 0));

	char spBuf[32];
	const char* spName = LookupName(spTable, sSpeciesNamesFallback,
		sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
		sv->species, spBuf, sizeof(spBuf), "MON");
	int maxNameW = rightCursor - nameX - suffixW - 4;
	if (maxNameW < 40) {
		maxNameW = 40;
	}
	int namePt = isDouble ? 9 : 10;
	while (namePt > 6 && TextWidthPxBold(ext, p, namePt, spName) > maxNameW) {
		namePt--;
	}
	DrawLabelBoldOutlined(ext, p, namePt, 0xFFFFFFFFu, 0xFF0C1018u, alpha,
		spName, nameX, row1Y, mALIGN_LEFT | mALIGN_VCENTER);
	int afterNameX = nameX + TextWidthPxBold(ext, p, namePt, spName) + 3;
	if (gSym && afterNameX + (genderImg ? 14 : 10) <= rightCursor) {
		if (genderImg) {
			CompositeImageAlpha(frameImg, genderImg, afterNameX, row1Y - 7, alpha);
			afterNameX += 15;
		} else {
			DrawLabelBoldOutlined(ext, p, 8, gCol, 0xFF0C1018u, alpha,
				gSym, afterNameX, row1Y, mALIGN_LEFT | mALIGN_VCENTER);
			afterNameX += 11;
		}
	}
	if (shiny && afterNameX + (shinyImg ? 14 : 10) <= rightCursor) {
		if (shinyImg) {
			CompositeImageAlpha(frameImg, shinyImg, afterNameX, row1Y - 7, alpha);
		} else {
			DrawLabelBoldOutlined(ext, p, 7, 0xFFF6C038u, 0xFF0C1018u, alpha,
				"★", afterNameX, row1Y, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}

	/* Row 2: XY Lime-Green "HP" Label + Rounded 60fps Glossy HP Gauge inside Capsule */
	int hpLblX = capX + (isDouble ? 22 : 23);
	int hpLblY = capY + capH / 2;
	int hpLblPt = isDouble ? 7 : 8;
	uint32_t hpLblCol = pinch ? 0xFFFF647Au : 0xFFC8F53Eu;
	DrawLabelBold(ext, p, hpLblPt, ScaleColorAlpha(0xFF04060Au, alpha), "HP",
		hpLblX + 1, hpLblY + 1, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabelBold(ext, p, hpLblPt, ScaleColorAlpha(hpLblCol, alpha), "HP",
		hpLblX, hpLblY, mALIGN_HCENTER | mALIGN_VCENTER);

	DrawRoundedXyHpGauge(p, barX, barY, barW, barH,
		ext->hudDispHp[slot], ext->hudTrailHp[slot],
		(ext->hudTrailHold[slot] > 0), alpha);

	/* Row 3: XY Floating Outlined HP Value / Opponent % (Right) + Stat Chips (Left) */
	char hpText[24];
	if (!isOpp) {
		snprintf(hpText, sizeof(hpText), "%u/%u", (unsigned) sv->hp, (unsigned) sv->maxHp);
	} else {
		snprintf(hpText, sizeof(hpText), "%u%%", (unsigned) sv->hpPercent);
	}
	int hpPt = isDouble ? 8 : 9;
	int row3Y = capY + capH + (isDouble ? 8 : 9);
	int hpRightX = capX + capW - 8;
	uint32_t hpValCol = pinch ? 0xFFFF7A8Cu : 0xFFFFFFFFu;
	DrawLabelBoldOutlined(ext, p, hpPt, hpValCol, 0xFF0C1018u, alpha,
		hpText, hpRightX, row3Y, mALIGN_RIGHT | mALIGN_VCENTER);

	int hpTextW = TextWidthPxBold(ext, p, hpPt, hpText);
	static const char* const sStatShort[7] = { "攻", "防", "特攻", "特防", "素", "命", "回" };
	int sx = capX + 4;
	int sMaxX = hpRightX - hpTextW - 8;
	int sy = capY + capH + 1;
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
		/* Opponent Top-Left XY Floating HUDs (y=30..150, strictly below y=0..26 top bar).
		 * Place Screen-Left/far opponent (slot 3, Y=32) on top and Screen-Right/near (slot 2, Y=40) below. */
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 3u, 8, 30, 290, 54, alpha);
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 2u, 8, 96, 290, 54, alpha);
		DrawBattleHdSideStrip(ext, p, frameImg, pkt, 1u, 12, 160, 280, alpha);

		/* Player Bottom-Right XY Floating HUDs (y=196..316, strictly above y=336 dock) */
		DrawBattleHdSideStrip(ext, p, frameImg, pkt, 0u, 428, 174, 280, alpha);
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 0u, 422, 196, 290, 54, alpha);
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 1u, 422, 262, 290, 54, alpha);
	} else {
		/* Singles Opponent Top-Left XY Floating HUD */
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 2u, 8, 34, 294, 60, alpha);
		DrawBattleHdSideStrip(ext, p, frameImg, pkt, 1u, 12, 102, 280, alpha);

		/* Singles Player Bottom-Right XY Floating HUD */
		DrawBattleHdSideStrip(ext, p, frameImg, pkt, 0u, 426, 232, 280, alpha);
		DrawBattleHdHealthbarPlate(ext, p, frameImg, pkt, 0u, 418, 256, 294, 60, alpha);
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
	int balW = DrawBalanceModePills(ext, p, pkt->balanceModeMask, maxFx, 6, 16, maxFx - fx, true, alpha);
	if (balW > 0) {
		maxFx -= balW + 4;
	}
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
		TryDrawIconPill(ext, p, frameImg, &fx, maxFx, 4, 20, 7, true,
			sBattleUiWeatherBg[pkt->weather], 0xFF161A22u, 0xFFFFFFFFu,
			BattleWeatherAssetId(pkt->weather), buf, alpha);
	}
	if (pkt->terrain > 0 && pkt->terrain < 5u) {
		if (pkt->terrainTurns == 0xFFu || pkt->terrainTurns == 0) {
			snprintf(buf, sizeof(buf), "%s ∞", sBattleUiTerrainShort[pkt->terrain]);
		} else {
			snprintf(buf, sizeof(buf), "%s %u", sBattleUiTerrainShort[pkt->terrain], (unsigned) pkt->terrainTurns);
		}
		TryDrawIconPill(ext, p, frameImg, &fx, maxFx, 4, 20, 7, true,
			sBattleUiTerrainBg[pkt->terrain], 0xFF161A22u, 0xFFFFFFFFu,
			BattleTerrainAssetId(pkt->terrain), buf, alpha);
	}
	if (pkt->trickRoomTurns > 0) {
		if (pkt->trickRoomTurns == 0xFFu) {
			snprintf(buf, sizeof(buf), "トリル ∞");
		} else {
			snprintf(buf, sizeof(buf), "トリル %u", (unsigned) pkt->trickRoomTurns);
		}
		TryDrawIconPill(ext, p, frameImg, &fx, maxFx, 4, 20, 7, true,
			0xFF6A4CA8u, 0xFF161A22u, 0xFFFFFFFFu, POKE_UI_FIELD_TRICKROOM, buf, alpha);
	}
	if (pkt->gravityTurns > 0) {
		if (pkt->gravityTurns == 0xFFu) {
			snprintf(buf, sizeof(buf), "重力 ∞");
		} else {
			snprintf(buf, sizeof(buf), "重力 %u", (unsigned) pkt->gravityTurns);
		}
		TryDrawIconPill(ext, p, frameImg, &fx, maxFx, 4, 20, 7, true,
			0xFF4F5F9Au, 0xFF161A22u, 0xFFFFFFFFu, POKE_UI_FIELD_GRAVITY, buf, alpha);
	}
}

/*
 * Draws up to 4 simultaneous 720x480 Stadium Japanese Ability / Item activation
 * popups (replacing vanilla GBA English sprite popups). Positioned strictly in
 * the open quadrants opposite the XY floating healthbar plates so nothing collides.
 */
static void DrawBattleHdPopups(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaBattleUiPacket* pkt) {
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	const struct PoketopiaNameTable* abTable = store ? &store->abilityNames : NULL;
	const struct PoketopiaNameTable* itTable = store ? &store->itemNames : NULL;
	bool isDoubles = (pkt->isDoubles != 0);

	for (unsigned slot = 0; slot < 4u; ++slot) {
		const struct PoketopiaBattlePopupSlot* pop = &pkt->popups[slot];
		if (pop->state == POKE_BATTLE_POPUP_STATE_HIDDEN
		 || pop->kind == POKE_BATTLE_POPUP_NONE
		 || pop->entryId == 0u) {
			continue;
		}

		const struct PoketopiaBattleUiSlot* sv = &pkt->battlers[slot];
		bool isOpp = (slot >= 2u);
		bool isItem = (pop->kind == POKE_BATTLE_POPUP_ITEM);
		bool updated = ((pop->flags & POKE_BATTLE_POPUP_FLAG_UPDATED) != 0u);

		float t = (float) ((pop->progress <= 100u) ? pop->progress : 100u) / 100.0f;
		float ease = 1.0f - (1.0f - t) * (1.0f - t);

		const int pw = 250;
		const int ph = 48;
		int px;
		int py;
		if (!isOpp) {
			/* Player side slides in from the left edge (clear of Player HP plates at x=422+). */
			px = -pw - 8 + (int) ((float) (pw + 18) * ease + 0.5f);
			py = (slot == 0u) ? 214 : 270;
		} else {
			/* Opponent side slides in from the right edge (clear of Opp HP plates at x=8..298).
			 * Doubles top slot = slot 3 (Screen-Left, far), bottom slot = slot 2 (Screen-Right, near). */
			px = POKE_EXT_WIDTH + 8 - (int) ((float) (pw + 18) * ease + 0.5f);
			if (!isDoubles) {
				py = 38;
			} else {
				py = (slot == 3u) ? 38 : 94;
			}
		}

		uint32_t accentCol = isItem ? 0xFFF6C038u : (isOpp ? 0xFFE62845u : 0xFF1E9E76u);
		uint32_t borderCol = updated ? 0xFFF6C038u : accentCol;

		DrawRoundedRectFill(p, px + 2, py + 3, pw, ph, 7, 0x8804060Cu);
		DrawRoundedRectFill(p, px, py, pw, ph, 7, 0xF2141B28u);
		DrawRoundedRectBorder(p, px, py, pw, ph, 7, borderCol, 2);
		DrawBox(p, isOpp ? (px + pw - 7) : (px + 2), py + 6, 5, ph - 12, accentCol, 0, 0);

		/* Left recessed 32x32 icon socket (Pokémon mini icon for Ability, Item sprite for Item). */
		int icoX = px + (isOpp ? 10 : 12);
		int icoY = py + 8;
		DrawRoundedRectFill(p, icoX, icoY, 32, 32, 5, 0xFF1D2638u);
		DrawRoundedRectBorder(p, icoX, icoY, 32, 32, 5, 0xFF334155u, 1);
		if (isItem) {
			struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, pop->entryId);
			if (itemImg) {
				BlitUiSprite(frameImg, itemImg, icoX + 4, icoY + 4);
			}
		} else if (sv->species != 0u) {
			uint16_t spDisp = ResolveBattleUiSpriteSpecies(sv);
			struct mImage* monImg = LoadCachedSprite(ext, POKE_SPRITE_ICON, spDisp);
			if (monImg) {
				CompositeSpriteTrimmedCentered(frameImg, monImg, icoX + 16, icoY + 16, 1, 1.0f, false);
			}
		}

		/* Row 1: Illusion-safe Pokémon name + kind badge ("特性" / "もちもの"). */
		int tx = icoX + 38;
		int rightEdge = px + pw - (isOpp ? 14 : 10);
		const char* kindLbl = isItem ? "もちもの" : (updated ? "特性変化" : "特性");
		uint32_t badgeBg = isItem ? 0xFFF6C038u : (updated ? 0xFFF6C038u : accentCol);
		uint32_t badgeFg = (isItem || updated) ? 0xFF141A26u : 0xFFFFFFFFu;
		int badgeW = TextWidthPxBold(ext, p, 6, kindLbl) + 10;
		DrawRoundedRectFill(p, rightEdge - badgeW, py + 5, badgeW, 15, 3, badgeBg);
		DrawLabelBold(ext, p, 6, badgeFg, kindLbl, rightEdge - badgeW / 2, py + 12, mALIGN_HCENTER | mALIGN_VCENTER);

		char spBuf[32];
		const char* spName = (sv->species != 0u)
			? LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				sv->species, spBuf, sizeof(spBuf), "ポケモン")
			: (isOpp ? "相手" : "味方");
		int spMaxW = (rightEdge - badgeW - 6) - tx;
		if (spMaxW < 40) {
			spMaxW = 40;
		}
		DrawLabelBoldFit(ext, p, 7, 6, spMaxW, 0xFFCBD5E1u, spName, tx, py + 13, mALIGN_LEFT | mALIGN_VCENTER);

		/* Row 2: Bold Japanese Ability or Item name. */
		char entryBuf[48];
		const char* entryName = isItem
			? LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
				pop->entryId, entryBuf, sizeof(entryBuf), "もちもの")
			: LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
				pop->entryId, entryBuf, sizeof(entryBuf), "特性");
		int entryMaxW = rightEdge - tx;
		if (entryMaxW < 60) {
			entryMaxW = 60;
		}
		DrawLabelBoldFit(ext, p, 10, 7, entryMaxW, 0xFFFFFFFFu, entryName, tx, py + 34, mALIGN_LEFT | mALIGN_VCENTER);
	}
}

/*
 * Draws the HD Japanese [L] Move Detail overlay above the Move Select dock
 * (y=34..328) using moves_detail.tsv while keeping the 2x2 Move Cards visible
 * underneath so the player can browse all 4 moves live with the D-Pad.
 */
static void DrawBattleMoveDetailOverlay(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaBattleUiPacket* pkt) {
	if (pkt->phase != POKE_BATTLE_UI_PHASE_MOVE || pkt->moveDetailOpen == 0u) {
		return;
	}
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* mvTable = store ? &store->moveNames : NULL;
	const struct PoketopiaBattleUiMove* fm = &pkt->moves[(pkt->moveCursor < 4u) ? pkt->moveCursor : 0u];
	if (fm->move == 0u) {
		return;
	}

	uint8_t tIdx = (fm->type >= 1u && fm->type <= 20u) ? fm->type : 10u;
	const struct PoketopiaMoveDetailEntry* detail = ResolveEffectiveMoveDetail(store, fm->move, pkt->balanceModeMask);
	if (!detail && fm->baseMove != 0u && fm->baseMove != fm->move) {
		detail = ResolveEffectiveMoveDetail(store, fm->baseMove, pkt->balanceModeMask);
	}

	/* Dim live arena behind the detail card while leaving top bar & 2x2 Move Cards clear. */
	DrawBox(p, 0, 27, POKE_EXT_WIDTH, 309, 0xA40B101Au, 0, 0);

	const int dx = 24, dy = 34, dw = 672, dh = 294;
	DrawRoundedRectFill(p, dx + 3, dy + 4, dw, dh, 8, 0x8805070Cu);
	DrawRoundedRectFill(p, dx, dy, dw, dh, 8, 0xF6F4F7FAu);
	DrawRoundedRectBorder(p, dx, dy, dw, dh, 8, 0xFF161A22u, 2);

	/* 1. Top Obsidian Header Bar (h=42) */
	DrawBox(p, dx + 2, dy + 2, dw - 4, 42, 0xFF161A22u, 0, 0);
	DrawSlantedSlab(p, dx + 2, dy + 2, 18, 42, 0, -8, sTypes[tIdx].bg, 0, 0);
	DrawBox(p, dx + 2, dy + 43, (dw - 4) / 2, 2, sTypes[tIdx].bg, 0, 0);
	DrawBox(p, dx + 2 + (dw - 4) / 2, dy + 43, (dw - 4) - (dw - 4) / 2, 2, 0xFF1E9E76u, 0, 0);

	DrawCircularTypeIconSized(ext, p, frameImg, tIdx, dx + 24, dy + 11, 24);
	char mvBuf[48];
	const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
		fm->move, mvBuf, sizeof(mvBuf), "わざ");
	DrawLabelBoldFit(ext, p, 12, 8, 224, 0xFFFFFFFFu, mvName, dx + 54, dy + 23, mALIGN_LEFT | mALIGN_VCENTER);

	/* Type + Category + Power + Accuracy + PP compact header pills */
	const char* catName = (fm->category == 1u) ? "物理" : ((fm->category == 2u) ? "特殊" : "変化");
	uint32_t catBd = (fm->category == 1u) ? 0xFFF06824u : ((fm->category == 2u) ? 0xFF60A5FAu : 0xFF94A3B8u);
	DrawRoundedRectFill(p, dx + 286, dy + 10, 74, 24, 4, 0xFF232B3Cu);
	DrawRoundedRectBorder(p, dx + 286, dy + 10, 74, 24, 4, catBd, 1);
	DrawCategoryIconSprite(ext, p, frameImg, fm->category, dx + 292, dy + 15);
	DrawLabelBold(ext, p, 8, 0xFFFFFFFFu, catName, dx + 336, dy + 22, mALIGN_HCENTER | mALIGN_VCENTER);

	char specBuf[96];
	char pwrStr[12], accStr[12];
	if (fm->power > 1u) {
		snprintf(pwrStr, sizeof(pwrStr), "%u", (unsigned) fm->power);
	} else if (fm->category == 3u) {
		snprintf(pwrStr, sizeof(pwrStr), "—");
	} else {
		snprintf(pwrStr, sizeof(pwrStr), "変動");
	}
	if (fm->accuracy > 0u) {
		snprintf(accStr, sizeof(accStr), "%u%%", (unsigned) fm->accuracy);
	} else if (fm->category == 3u) {
		snprintf(accStr, sizeof(accStr), "—");
	} else {
		snprintf(accStr, sizeof(accStr), "必中");
	}
	snprintf(specBuf, sizeof(specBuf), "威力 %s   命中 %s   PP %u/%u",
		pwrStr, accStr, (unsigned) fm->pp, (unsigned) fm->maxPp);
	DrawRoundedRectFill(p, dx + 368, dy + 10, 290, 24, 4, 0xFF232B3Cu);
	DrawRoundedRectBorder(p, dx + 368, dy + 10, 290, 24, 4, 0xFF475569u, 1);
	DrawLabelBoldFit(ext, p, 8, 6, 276, 0xFFF8FAFCu, specBuf, dx + 513, dy + 22, mALIGN_HCENTER | mALIGN_VCENTER);

	/* 2. Target / Contact / STAB / Property Tags Strip */
	int tagX = dx + 14;
	int tagY = dy + 54;
	int tagRow = 0;
	const int tagMaxX = dx + dw - 14;

	if (detail && detail->target && detail->target[0]) {
		char tgtBuf[48];
		snprintf(tgtBuf, sizeof(tgtBuf), "対象: %s", detail->target);
		DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 14, tagMaxX, 2, &tagRow,
			0xFFE2E8F0u, 0xFF64748Bu, 0xFF1E293Bu, tgtBuf);
	}
	if (detail) {
		if (detail->contact == 1u) {
			DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 14, tagMaxX, 2, &tagRow,
				0xFFFFE4E8u, 0xFFE62845u, 0xFF9E162Bu, "直接攻撃");
		} else if (detail->contact == 0u) {
			DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 14, tagMaxX, 2, &tagRow,
				0xFFE8F1FBu, 0xFF3B82F6u, 0xFF1E40AFu, "非接触");
		}
	}
	if ((fm->moveFlags & POKE_BATTLE_MOVE_FLAG_STAB) != 0u && fm->category != 3u) {
		DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 14, tagMaxX, 2, &tagRow,
			0xFFE3F7EEu, 0xFF1E9E76u, 0xFF0E5A42u, "タイプ一致 ×1.5");
	}
	if (detail && detail->tags && detail->tags[0]) {
		const char* s = detail->tags;
		while (*s) {
			const char* sep = strchr(s, '|');
			size_t tlen = sep ? (size_t) (sep - s) : strlen(s);
			if (tlen > 0 && tlen < 48u) {
				char tagBuf[48];
				memcpy(tagBuf, s, tlen);
				tagBuf[tlen] = '\0';
				DrawMoveDetailTagPill(ext, p, &tagX, &tagY, dx + 14, tagMaxX, 2, &tagRow,
					0xFF1B2230u, 0xFF4AD4A6u, 0xFFEAF7EEu, tagBuf);
			}
			if (!sep) {
				break;
			}
			s = sep + 1;
		}
	}

	/* 3. Wrapped Japanese Effect & Notes Box */
	int effY = (tagRow > 0) ? (dy + 102) : (dy + 80);
	int effH = (dy + dh - 28) - effY;
	const int effX = dx + 14;
	const int effW = dw - 28;
	DrawRoundedRectFill(p, effX, effY, effW, effH, 6, 0xFFFFFFFFu);
	DrawRoundedRectBorder(p, effX, effY, effW, effH, 6, 0xFFCBD5E1u, 1);
	DrawBox(p, effX + 1, effY + 2, 5, effH - 4, sTypes[tIdx].bg, 0, 0);

	const char* effectText = (detail && detail->effect && detail->effect[0])
		? detail->effect
		: "わざ詳細データ（moves_detail.tsv）に該当記述がありません。";
	bool hasNotes = (detail && detail->notes && detail->notes[0]);
	int fontPt = hasNotes ? 9 : 10;
	int lineH = hasNotes ? 19 : 22;
	struct DetailLayoutLine lines[20];
	int totalLines = 0;

	AppendWrappedDetailLines(p, fontPt, effectText, effW - 28,
		DETAIL_LINE_PRIMARY, DETAIL_LINE_PRIMARY, lines, &totalLines, 20);
	if (hasNotes && totalLines < 19) {
		lines[totalLines].kind = DETAIL_LINE_DIVIDER;
		snprintf(lines[totalLines].text, sizeof(lines[totalLines].text), "細かい仕様・条件");
		totalLines++;
		const char* ns = detail->notes;
		while (*ns && totalLines < 20) {
			const char* sep = strchr(ns, '|');
			size_t nlen = sep ? (size_t) (sep - ns) : strlen(ns);
			if (nlen > 0) {
				char noteBuf[256];
				if (nlen >= sizeof(noteBuf)) {
					nlen = sizeof(noteBuf) - 1u;
				}
				memcpy(noteBuf, ns, nlen);
				noteBuf[nlen] = '\0';
				AppendWrappedDetailLines(p, fontPt, noteBuf, effW - 40,
					DETAIL_LINE_BULLET_FIRST, DETAIL_LINE_BULLET_CONT, lines, &totalLines, 20);
			}
			if (!sep) {
				break;
			}
			ns = sep + 1;
		}
	}

	int maxVisLines = (effH - 12) / lineH;
	if (maxVisLines < 1) {
		maxVisLines = 1;
	}
	int drawCount = (totalLines < maxVisLines) ? totalLines : maxVisLines;
	for (int li = 0; li < drawCount; ++li) {
		int ly = effY + 12 + li * lineH;
		if (lines[li].kind == DETAIL_LINE_DIVIDER) {
			DrawLabelBold(ext, p, 7, 0xFF1E7E60u, lines[li].text, effX + 14, ly, mALIGN_LEFT | mALIGN_VCENTER);
		} else if (lines[li].kind == DETAIL_LINE_BULLET_FIRST) {
			DrawLabelBold(ext, p, fontPt, 0xFF1E9E76u, "・", effX + 12, ly, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabel(p, fontPt, 0xFF334155u, lines[li].text, effX + 24, ly, mALIGN_LEFT | mALIGN_VCENTER);
		} else if (lines[li].kind == DETAIL_LINE_BULLET_CONT) {
			DrawLabel(p, fontPt, 0xFF334155u, lines[li].text, effX + 24, ly, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabelBold(ext, p, fontPt, 0xFF161A22u, lines[li].text, effX + 14, ly, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}

	/* 4. Bottom control strip inside Move Detail card */
	DrawBox(p, dx + 2, dy + dh - 24, dw - 4, 22, 0xFF1E2432u, 0, 0);
	DrawUiChipGuide(p, "[十字] 別の技を見る   [L / A / B] 技詳細を閉じる",
		dx + 14, dy + dh - 13, dx + dw - 14, 0xFFE2EAF4u, 7, mALIGN_HCENTER, "L", NULL);
}

/*
 * Renders the 720x480 HD Battle Command UI (HPT8 v1) over the live 3x arena,
 * including top-bar BAL/BONUS/PAS pills and the 3-row acting context strip
 * (held item, normal ability, and passive ability when actingPassiveAbility != 0).
 *
 * Params:
 *   ext        - Extension context holding battleUiPacket, fonts, and assets.
 *   out720x480 - Destination 720x480 frame buffer.
 *   outStride  - Row stride in pixels of out720x480.
 * Returns:
 *   None (void).
 * Preconditions:
 *   ext != NULL, out720x480 != NULL, and ext->battleUiPacket is active.
 * Postconditions:
 *   Draws top stadium bar, healthbars, popups, and command dock strictly within
 *   720x480; preserves 2-row acting context strip when actingPassiveAbility == 0.
 * Edge cases:
 *   Uses compact top-bar slabs when any POKE_BALANCE_MASK_VISIBLE_PILLS bit is set.
 */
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
		.width = POKE_EXT_OUT_WIDTH,
		.height = POKE_EXT_OUT_HEIGHT,
		.stride = (unsigned) outStride,
		.depth = BYTES_PER_PIXEL,
		.palSize = 0,
		.format = mCOLOR_NATIVE,
	};
	struct mPainter painter;
	mPainterInit(&painter, &frameImg);
	painter.blend = true;
	painter.font = ext->font;

	/* Always composite full-time 60fps Stadium HD healthbar plates & Japanese Ability/Item popups. */
	DrawBattleHdHealthbars(ext, &painter, &frameImg, pkt);
	DrawBattleHdPopups(ext, &painter, &frameImg, pkt);

	if (pkt->phase == POKE_BATTLE_UI_PHASE_LIVE) {
		/* LIVE / non-input phase: bottom area is owned by the 2-column Stadium narration & mini-log tray. */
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
	struct mImage* topBarImg = LoadUiSprite(ext, POKE_UI_BATTLE_TOP_BAR_RICH);
	if (!topBarImg) {
		topBarImg = LoadUiSprite(ext, POKE_UI_TOP_BAR_BG);
	}
	if (topBarImg) {
		BlitUiSprite(&frameImg, topBarImg, 0, 0);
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
		int chipW = DrawUiButtonChip(&painter, 10, 12, "SEL", POKE_UI_CHIP_PRESSED, true);
		char holdBuf[64];
		snprintf(holdBuf, sizeof(holdBuf), "%s %u%%  %s",
			surrenderVerb, (unsigned) pct,
			(pkt->surrenderMode == 1u) ? "長押しで確定..." : "長押しで確認を開く...");
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, holdBuf, 10 + chipW + 8, 12, mALIGN_LEFT | mALIGN_VCENTER);
		/* Right edge 568 clears [ZL] slab bottom-left vertex (570 at y=22, 571 at y=20). */
		DrawBalanceModePills(ext, &painter, pkt->balanceModeMask, 568, 5, 16, 142, true, 1.0f);
	} else {
		bool hasBalPills = ((pkt->balanceModeMask & POKE_BALANCE_MASK_VISIBLE_PILLS) != 0u);
		/* Compact left/ball slabs when BAL/BONUS/PAS pills are active so 2+ field pills still fit. */
		int forfeitW = hasBalPills ? 104 : 138;
		int fmtX = hasBalPills ? 106 : 140;
		int fmtW = hasBalPills ? 68 : 86;
		int fmtCx = hasBalPills ? 135 : 178;
		int pBallX = hasBalPills ? 176 : 228;
		int pBallW = hasBalPills ? 102 : 106;
		int pBallsDrawX = hasBalPills ? 178 : 232;
		int vsX = hasBalPills ? 283 : 342;
		int oBallX = hasBalPills ? 298 : 356;
		int oBallW = hasBalPills ? 102 : 106;
		int oBallsDrawX = hasBalPills ? 300 : 360;

		if (canForfeit) {
			DrawSlantedSlab(&painter, 0, 2, forfeitW, 21, 0, -10, 0xFF161A22u, 0xFFE62845u, 0xFF262D3Bu);
			DrawBox(&painter, 0, 3, 4, 19, 0xFFE62845u, 0, 0);
			int chipW = DrawUiButtonChip(
				&painter, 8, 12, "SEL",
				surrPressed ? POKE_UI_CHIP_PRESSED : POKE_UI_CHIP_DEFAULT, true);
			char chipBuf[24];
			if (pkt->surrenderMode == 0u) {
				snprintf(chipBuf, sizeof(chipBuf), "%s", surrenderVerb);
			} else {
				snprintf(chipBuf, sizeof(chipBuf), "%s(長押)", surrenderVerb);
			}
			int chipTextX = 8 + chipW + 5;
			int chipTextMaxW = (forfeitW - 7) - chipTextX;
			DrawLabelBoldFit(ext, &painter, 7, 5, (chipTextMaxW > 12) ? chipTextMaxW : 12,
				0xFFFFFFFFu, chipBuf, chipTextX, 12, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Format & Turn Slanted Slab */
		char fmtBuf[48];
		snprintf(fmtBuf, sizeof(fmtBuf), "%s T%u",
			isDoubles ? "ダブル" : (isWild ? "野生" : "シングル"),
			(unsigned) (pkt->turnNumber > 0 ? pkt->turnNumber : 1u));
		DrawSlantedSlab(&painter, fmtX, 2, fmtW, 21, -10, -10, 0xFF1D2330u, 0xFF64748Bu, 0xFF2F384Cu);
		DrawLabelBoldFit(ext, &painter, 7, 5, fmtW - 14, 0xFFF3F6F9u, fmtBuf, fmtCx, 12, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Player 6-Slot Pokeball Row */
		DrawSlantedSlab(&painter, pBallX, 2, pBallW, 21, -10, -10, 0xFF141E24u, 0xFF1E9E76u, 0xFF203038u);
		DrawPartyBallRow(ext, &painter, &frameImg, pkt->playerBallState, pBallsDrawX, 5, 1.0f);

		/* Opponent 6-Slot Pokeball Row (strictly hidden in wild battles) */
		int nextX = pBallX + pBallW + 4;
		if (!isWild) {
			DrawLabelBold(ext, &painter, 7, 0xFFF6C038u, "VS", vsX, 12, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawSlantedSlab(&painter, oBallX, 2, oBallW, 21, -10, -10, 0xFF22161Cu, 0xFFE62845u, 0xFF332028u);
			DrawPartyBallRow(ext, &painter, &frameImg, pkt->oppBallState, oBallsDrawX, 5, 1.0f);
			nextX = oBallX + oBallW + 4;
		}

		/* Right edge 568 clears [ZL] slab bottom-left vertex (570 at y=22, 571 at y=20). */
		int pillMaxX = 568;
		int balW = DrawBalanceModePills(ext, &painter, pkt->balanceModeMask, pillMaxX, 5, 16, pillMaxX - nextX, true, 1.0f);
		if (balW > 0) {
			pillMaxX -= balW + 4;
		}
		char fBuf[28];
		if (pkt->weather > 0 && pkt->weather < 11u) {
			if (pkt->weatherTurns == 0xFFu || pkt->weatherTurns == 0) {
				snprintf(fBuf, sizeof(fBuf), "%s∞", sBattleUiWeatherShort[pkt->weather]);
			} else {
				snprintf(fBuf, sizeof(fBuf), "%s%u", sBattleUiWeatherShort[pkt->weather], (unsigned) pkt->weatherTurns);
			}
			TryDrawIconPill(ext, &painter, &frameImg, &nextX, pillMaxX, 4, 17, 6, true,
				sBattleUiWeatherBg[pkt->weather], 0xFF161A22u, 0xFFFFFFFFu,
				BattleWeatherAssetId(pkt->weather), fBuf, 1.0f);
		}
		if (pkt->terrain > 0 && pkt->terrain < 5u) {
			if (pkt->terrainTurns == 0xFFu || pkt->terrainTurns == 0) {
				snprintf(fBuf, sizeof(fBuf), "%s∞", sBattleUiTerrainShort[pkt->terrain]);
			} else {
				snprintf(fBuf, sizeof(fBuf), "%s%u", sBattleUiTerrainShort[pkt->terrain], (unsigned) pkt->terrainTurns);
			}
			TryDrawIconPill(ext, &painter, &frameImg, &nextX, pillMaxX, 4, 17, 6, true,
				sBattleUiTerrainBg[pkt->terrain], 0xFF161A22u, 0xFFFFFFFFu,
				BattleTerrainAssetId(pkt->terrain), fBuf, 1.0f);
		}
		if (pkt->trickRoomTurns > 0) {
			if (pkt->trickRoomTurns == 0xFFu) {
				snprintf(fBuf, sizeof(fBuf), "TR∞");
			} else {
				snprintf(fBuf, sizeof(fBuf), "TR%u", (unsigned) pkt->trickRoomTurns);
			}
			TryDrawIconPill(ext, &painter, &frameImg, &nextX, pillMaxX, 4, 17, 6, true,
				0xFF6A4CA8u, 0xFF161A22u, 0xFFFFFFFFu, POKE_UI_FIELD_TRICKROOM, fBuf, 1.0f);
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

	/* Phase B.5 Real-Time 1-Line Inline Prompt Banner (D12/C10; non-blocking, clears 3x arena sprites) */
	if (pkt->onboardingTipId != 0) {
		const char* tipMsg = NULL;
		uint32_t tipBg = 0xE60F172Au;
		uint32_t tipBd = 0xFFF6C038u;
		uint32_t tipFg = 0xFFFFFBEB;
		if (pkt->onboardingTipId == 1u) {
			tipMsg = "【初戦ヒント】 わざカードの「2× / 4×」相性で攻めよう！ [START]でテラスタルも試せる";
		} else if (pkt->onboardingTipId == 2u) {
			tipMsg = "【初戦ヒント】 [ZL]で場の詳細・[ポケモン]で有利な仲間へこうたいもできる";
		} else if (pkt->onboardingTipId == 3u) {
			tipMsg = "【スパーリング試運転】 勝敗・BP・戦績に一切影響しません（[SEL]降参で即BOXへ戻る）";
			tipBd = 0xFF38BDF8u;
			tipFg = 0xFFE0F2FEu;
		}
		if (tipMsg) {
			DrawRoundedRectFill(&painter, 14, 314, 692, 20, 4, tipBg);
			DrawRoundedRectBorder(&painter, 14, 314, 692, 20, 4, tipBd, 1);
			DrawLabelBoldFit(ext, &painter, 8, 6, 672, tipFg, tipMsg, 360, 324, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	} else if ((pkt->battleBannerFlags & (POKE_BATTLE_BANNER_REVERSE | POKE_BATTLE_BANNER_SURVIVAL | POKE_BATTLE_BANNER_NEON | POKE_BATTLE_BANNER_CAULDRON)) != 0) {
		/* Phase C 1-Line Special Rule & Fiend's Cauldron Battle Banner (y=314..334, clears HP bars) */
		char phaseCBuf[128] = "";
		uint32_t tipBg = 0xE60F172Au;
		uint32_t tipBd = 0xFF38BDF8u;
		uint32_t tipFg = 0xFFFFFFFFu;
		const char* rulePart = NULL;

		if (pkt->battleBannerFlags & POKE_BATTLE_BANNER_REVERSE) {
			rulePart = "【さかさバトル】タイプ相性反転中（無効・半減→2× / 弱点→1/2×）";
			tipBd = 0xFFA78BFAu;
		} else if (pkt->battleBannerFlags & POKE_BATTLE_BANNER_SURVIVAL) {
			rulePart = "【サバイバル連戦】HP・PP・状態異常は次戦へ引き継ぎ";
			tipBd = 0xFFF59E0Bu;
		} else if (pkt->battleBannerFlags & POKE_BATTLE_BANNER_NEON) {
			rulePart = "【ネオンコロシアム】勝利後に相手の1体とトレード可能";
			tipBd = 0xFF22D3EEu;
		}
		if (pkt->battleBannerFlags & POKE_BATTLE_BANNER_CAULDRON) {
			if (rulePart) {
				snprintf(phaseCBuf, sizeof(phaseCBuf), "%s ｜ 悪魔の釜 Lv.%u (%s)",
					rulePart, (unsigned) pkt->cauldronLevel, CauldronMultLabel(pkt->cauldronLevel));
			} else {
				snprintf(phaseCBuf, sizeof(phaseCBuf), "【悪魔の釜 Lv.%u (%s)】相手ランクアップ中！ 途中撤退なら倍率込み保持",
					(unsigned) pkt->cauldronLevel, CauldronMultLabel(pkt->cauldronLevel));
				tipBd = 0xFFE62845u;
			}
		} else if (rulePart) {
			snprintf(phaseCBuf, sizeof(phaseCBuf), "%s", rulePart);
		}
		if (phaseCBuf[0] != '\0') {
			DrawRoundedRectFill(&painter, 14, 314, 692, 20, 4, tipBg);
			DrawRoundedRectBorder(&painter, 14, 314, 692, 20, 4, tipBd, 1);
			DrawLabelBoldFit(ext, &painter, 8, 6, 672, tipFg, phaseCBuf, 360, 324, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}

	/* =====================================================================
	 * 2. Bottom Stadium Command Dock (y=336..479, 144px; pixel-locked)
	 *    Nano Banana carbon-hex console plate (fallback to v1 dock_bg -> code).
	 * ===================================================================== */
	struct mImage* dockBgImg = LoadUiSprite(ext, POKE_UI_BATTLE_DOCK_PLATE);
	if (!dockBgImg) {
		dockBgImg = LoadUiSprite(ext, POKE_UI_DOCK_BG);
	}
	if (dockBgImg) {
		BlitUiSprite(&frameImg, dockBgImg, 0, 336);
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
			struct mImage* ctxImg = LoadUiSprite(ext, POKE_UI_BATTLE_CTX_STRIP);
			if (ctxImg) {
				BlitUiSprite(&frameImg, ctxImg, cx, cy);
			} else {
				DrawRoundedRectFill(&painter, cx, cy, cw, ch, 6, 0xEE161A22u);
				DrawRoundedRectBorder(&painter, cx, cy, cw, ch, 6, 0xFF424E62u, 1);
				DrawBox(&painter, cx + 1, cy + 5, 3, ch - 10, 0xFF1E9E76u, 0, 0);
			}

			/* Keep text right of the recessed 24x24 item socket when ctxImg is active. */
			int textX = ctxImg ? (cx + 38) : (cx + 10);
			if (actMon->heldItem != 0) {
				struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, actMon->heldItem);
				if (itemImg) {
					BlitUiSprite(&frameImg, itemImg, cx + 8, cy + 14);
					textX = cx + 38;
				}
			} else if (ctxImg) {
				DrawLabel(&painter, 7, 0xFF64748Bu, "--", cx + 20, cy + 26, mALIGN_HCENTER | mALIGN_VCENTER);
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
			if (pkt->actingPassiveAbility != 0u) {
				// Compact 3-row layout inside 53px strip when passive ability is active.
				char pasBuf[32], line3[48];
				const char* pasName = LookupName(abTable, sAbilityNamesFallback,
					sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
					pkt->actingPassiveAbility, pasBuf, sizeof(pasBuf), "ABILITY");
				snprintf(line3, sizeof(line3), "パ %s", pasName);
				DrawLabelBoldFit(ext, &painter, 7, 5, maxW, 0xFFF3F6F9u, line1, textX, cy + 10, mALIGN_LEFT | mALIGN_VCENTER);
				DrawLabelBoldFit(ext, &painter, 7, 5, maxW, 0xFF5CE0B2u, line2, textX, cy + 26, mALIGN_LEFT | mALIGN_VCENTER);
				DrawLabelBoldFit(ext, &painter, 7, 5, maxW, 0xFF93C5FDu, line3, textX, cy + 42, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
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
		}

		/* Top-Left: Emerald POKEMON ([Y] chip + sculpted plate + 3D Pokeball emblem) */
		DrawStadiumActionButton(ext, &painter, &frameImg,
			10, 340, 218, 53,
			"ポケモン", POKE_UI_BATTLE_BTN_POKEMON, POKE_UI_EMBLEM_POKEMON,
			0xFF1E9E76u, 0xFF12664Cu, 0xFF74E8C0u,
			fMon, "Y", yPressed, 13);

		/* Bottom-Left: Gold BAG ([X] chip + sculpted plate + Satchel emblem; hidden in Battle Mode) */
		if (bagOn) {
			DrawStadiumActionButton(ext, &painter, &frameImg,
				10, 398, 218, 53,
				"バッグ", POKE_UI_BATTLE_BTN_BAG, POKE_UI_EMBLEM_BAG,
				0xFFE6A81Eu, 0xFFB07210u, 0xFFFFE27Cu,
				fBag, "X", xPressed, 13);
		}

		/* Center-Bottom: Cobalt RUN (sculpted plate + Dash emblem; Normal Wild battles only) */
		if (bagOn && isWild) {
			DrawStadiumActionButton(ext, &painter, &frameImg,
				236, 398, 210, 53,
				"逃げる", POKE_UI_BATTLE_BTN_RUN, POKE_UI_EMBLEM_RUN,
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
			"戦う", POKE_UI_BATTLE_BTN_FIGHT, POKE_UI_EMBLEM_FIGHT,
			0xFFE62845u, 0xFFA4142Cu, 0xFFFF8298u,
			fFight, NULL, false, 20);

		if (!bagOn) {
			footerText = pkt->canCancelPartner
				? (canForfeit
					? "[◀/▶] 選択  [A] 決定  [Y] ポケモン  [B] 1体目  [L] 詳細  [ZL] 場  [ZR] 図鑑  [SEL] 降参"
					: "[◀/▶] 選択  [A] 決定  [Y] ポケモン  [B] 1体目  [L] 詳細  [ZL] 場の状態  [ZR] 図鑑")
				: (canForfeit
					? (isWild
						? "[◀/▶] 選択  [A] 決定  [Y] ポケモン  [L] 詳細  [ZL] 場  [ZR] 図鑑  [SEL] 逃げる"
						: "[◀/▶] 選択  [A] 決定  [Y] ポケモン  [L] 詳細  [ZL] 場  [ZR] 図鑑  [SEL] 降参")
					: "[◀/▶] 選択  [A] 決定  [Y] ポケモン  [L] 詳細  [ZL] 場の状態  [ZR] 図鑑");
		} else if (!isWild) {
			footerText = pkt->canCancelPartner
				? (canForfeit
					? "[十字] 選択 [A] 決定 [Y] 交代 [X] バッグ [B] 1体目 [L] 詳細 [ZL] 場 [ZR] 図鑑 [SEL] 降参"
					: "[十字] 選択  [A] 決定  [Y] 交代  [X] バッグ  [B] 1体目  [L] 詳細  [ZL] 場  [ZR] 図鑑")
				: (canForfeit
					? "[十字] 選択  [A] 決定  [Y] 交代  [X] バッグ  [L] 詳細  [ZL] 場  [ZR] 図鑑  [SEL] 降参"
					: "[十字] 選択  [A] 決定  [Y] 交代  [X] バッグ  [L] 詳細  [ZL] 場の状態  [ZR] 図鑑");
		} else {
			footerText = (pkt->uiFlags & POKE_BATTLE_UI_FLAG_LAST_BALL_OK)
				? "[十字] 選択 [A] 決定 [Y] 交代 [X] バッグ [R] 球 [L] 詳細 [ZL] 場 [ZR] 図鑑 [SEL] 逃"
				: "[十字] 選択  [A] 決定  [Y] 交代  [X] バッグ  [L] 詳細  [ZL] 場  [ZR] 図鑑  [SEL] 逃げる";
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
		struct mImage* gimPanelImg = LoadUiSprite(ext, POKE_UI_BATTLE_GIMMICK_PANEL);
		if (gimPanelImg) {
			BlitUiSprite(&frameImg, gimPanelImg, gx, gy);
			if (pkt->gimmickArmed) {
				DrawRoundedRectBorder(&painter, gx, gy, gw, gh, 6, 0xFFF6C038u, 2);
			}
		} else {
			DrawRoundedRectFill(&painter, gx, gy, gw, gh, 6, 0xEE161A22u);
			DrawRoundedRectBorder(&painter, gx, gy, gw, gh, 6,
				pkt->gimmickArmed ? 0xFFF6C038u : 0xFF4A566Cu, 2);
			DrawBox(&painter, gx + 2, gy + 2, gw - 4, 21, 0xFF222A38u, 0, 0);
		}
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
			struct mImage* haloImg = LoadUiSprite(ext, POKE_UI_BATTLE_GIMMICK_HALO);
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
				/* High-contrast obsidian-gold armed tile when halo PNG is active so the halo pops. */
				uint32_t bg = isArmed ? (haloImg ? 0xFF2E2208u : 0xFFF6C038u)
					: (isSel ? 0xFF2B3548u : 0xFF1D2330u);
				uint32_t bd = isArmed ? 0xFFF6C038u : (isSel ? 0xFFF06824u : 0xFF4A566Cu);
				uint32_t fg = isArmed ? (haloImg ? 0xFFFFE066u : 0xFF201400u)
					: (isSel ? 0xFFFFFFFFu : 0xFFB8C4D4u);
				DrawRoundedRectFill(&painter, px, py, tileW, ph, 4, bg);
				DrawRoundedRectBorder(&painter, px, py, tileW, ph, 4, bd, isSel ? 2 : 1);
				if (isArmed && haloImg) {
					BlitUiSprite(&frameImg, haloImg, px + tileW / 2 - 14, py);
				}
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
		if (isDoubles) {
			/* Screen-based L/R order: Screen Left = slot 3 (effVsOpp1), Screen Right = slot 2 (effVsOpp0). */
			if (opp1Present) {
				uint32_t ec = 0xFF94A3B8u;
				bool hidden = (pkt->battlers[3].typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);
				const char* el = BattleUiEffLabelStadium(fm->effVsOpp1, hidden, &ec);
				char line[48];
				snprintf(line, sizeof(line), "対 相手左: %s", el);
				DrawLabelBold(ext, &painter, 7, ec, line, gx + 9, gy + 79, mALIGN_LEFT | mALIGN_VCENTER);
			}
			if (opp0Present) {
				uint32_t ec = 0xFF94A3B8u;
				bool hidden = (pkt->battlers[2].typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);
				const char* el = BattleUiEffLabelStadium(fm->effVsOpp0, hidden, &ec);
				char line[48];
				snprintf(line, sizeof(line), "対 相手右: %s", el);
				DrawLabelBold(ext, &painter, 7, ec, line, gx + 9, gy + 97, mALIGN_LEFT | mALIGN_VCENTER);
			}
		} else {
			if (opp0Present) {
				uint32_t ec = 0xFF94A3B8u;
				bool hidden = (pkt->battlers[2].typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);
				const char* el = BattleUiEffLabelStadium(fm->effVsOpp0, hidden, &ec);
				char line[48];
				snprintf(line, sizeof(line), "相性: %s", el);
				DrawLabelBold(ext, &painter, 7, ec, line, gx + 9, gy + 79, mALIGN_LEFT | mALIGN_VCENTER);
			}
			static const char* const sTargetLabels[6] = {
				"対象: 単体  [L]詳細", "対象: 相手全体  [L]詳細", "対象: 全体  [L]詳細",
				"対象: 自分  [L]詳細", "対象: 味方/自分  [L]詳細", "対象: 場全体  [L]詳細"
			};
			uint8_t tc = (fm->targetClass < 6u) ? fm->targetClass : 0u;
			DrawLabel(&painter, 7, 0xFFB4C2D4u, sTargetLabels[tc], gx + 9, gy + 97, mALIGN_LEFT | mALIGN_VCENTER);
		}

		if (candCount > 1u) {
			footerText = canForfeit
				? "[十字] 選択 [A] 決定 [B] 戻 [START] ギミック [R] 候補 [L] 詳細 [ZL] 場 [ZR] 図鑑 [SEL] 降参"
				: "[十字] 技選択  [A] 決定  [B] 戻  [START] ギミック  [R] 候補  [L] 詳細  [ZL] 場  [ZR] 図鑑";
		} else if (candCount == 1u) {
			footerText = canForfeit
				? "[十字] 技選択  [A] 決定  [B] 戻  [START] ギミック  [L] 詳細  [ZL] 場  [ZR] 図鑑  [SEL] 降参"
				: "[十字] 技選択  [A] 決定  [B] 戻  [START] ギミック  [L] 技詳細  [ZL] 場の状態  [ZR] 図鑑";
		} else {
			footerText = canForfeit
				? "[十字] 技選択  [A] 決定  [B] 戻る  [L] 技詳細  [ZL] 場の状態  [ZR] 図鑑  [SEL] 降参"
				: "[十字] 技選択  [A] 決定  [B] 戻る  [L] 技詳細  [ZL] 場の状態  [ZR] 図鑑";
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

		/* 2x2 Screen-Aligned Field Target Map:
		 * Top=[3:Screen-Left Opp (B_POSITION_OPPONENT_RIGHT, X=152), 2:Screen-Right Opp (B_POSITION_OPPONENT_LEFT, X=200)]
		 * Bottom=[0:Player Left (X=32), 1:Player Right (X=90)] — matches both arena sprites & GBA D-pad order! */
		static const uint8_t sGridSlots[4] = { 3u, 2u, 0u, 1u };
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

			bool slotHasEff = false;
			uint8_t slotEff = POKE_EFF_NONE;
			bool slotHidden = false;
			if (isOpp) {
				slotEff = (sl == 2u) ? fm->effVsOpp0 : fm->effVsOpp1;
				slotHidden = (sv->typeDisplayPolicy != POKE_TYPE_DISPLAY_PUBLIC);
				slotHasEff = (slotEff != POKE_EFF_NONE || slotHidden);
			} else if (sl != pkt->actingSlot) {
				slotEff = fm->effVsAlly;
				slotHasEff = (slotEff != POKE_EFF_NONE);
			}
			bool slotImmune = (slotHasEff && !slotHidden && slotEff == POKE_EFF_IMMUNE);

			struct mImage* tCardImg = present
				? LoadUiSprite(ext, targeted ? POKE_UI_BATTLE_TARGET_CARD_FOCUS : POKE_UI_BATTLE_TARGET_CARD)
				: NULL;
			if (tCardImg) {
				BlitUiSprite(&frameImg, tCardImg, gx, gy);
				uint32_t stripe = targeted ? 0xFFF06824u
					: (slotImmune ? 0xFF6B7280u : (isOpp ? 0xFFE62845u : 0xFF1E9E76u));
				DrawBox(&painter, gx + 3, gy + 4, 4, gh - 8, stripe, 0, 0);
			} else {
				uint32_t cardFill = targeted ? 0xFFFFF8DFu : (present ? 0xFFF6F9FCu : 0xCC1E2430u);
				uint32_t cardBd = targeted ? 0xFFF06824u : (present ? 0xFF161A22u : 0xFF3A4456u);
				DrawRoundedRectFill(&painter, gx, gy, gw, gh, 6, cardFill);
				DrawRoundedRectBorder(&painter, gx, gy, gw, gh, 6, cardBd, targeted ? 3 : 2);
				if (present) {
					uint32_t stripe = targeted ? 0xFFF06824u
						: (slotImmune ? 0xFF6B7280u : (isOpp ? 0xFFE62845u : 0xFF1E9E76u));
					DrawBox(&painter, gx + 3, gy + 4, 5, gh - 8, stripe, 0, 0);
				}
			}

			if (!present) {
				DrawLabel(&painter, 7, 0xFF6B778Cu, sSlotTags[idx], gx + gw / 2, gy + gh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
				continue;
			}

			uint16_t spDisp = ResolveBattleUiSpriteSpecies(sv);
			struct mImage* iconImg = LoadCachedSprite(ext, POKE_SPRITE_ICON, spDisp);
			if (iconImg) {
				BlitUiSprite(&frameImg, iconImg, gx + 12, gy + 10);
			}

			struct mImage* reticleImg = targeted ? LoadUiSprite(ext, POKE_UI_BATTLE_TARGET_RETICLE) : NULL;
			int rightReserve = (slotHasEff ? 52 : 8) + ((targeted && reticleImg) ? 36 : (targeted && !slotHasEff ? 56 : 0));
			int spMaxW = gw - 52 - rightReserve;
			if (spMaxW < 52) {
				spMaxW = 52;
			}
			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback,
				sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				sv->species, spBuf, sizeof(spBuf), "MON");
			int spPt = 8;
			while (spPt > 6 && TextWidthPxBold(ext, &painter, spPt, spName) > spMaxW) {
				spPt--;
			}
			DrawLabelBold(ext, &painter, spPt, slotImmune ? 0xFF525D6Eu : 0xFF161A22u, spName, gx + 50, gy + 18, mALIGN_LEFT | mALIGN_VCENTER);

			char sub[32];
			if (!isOpp) {
				snprintf(sub, sizeof(sub), "%s  HP %u/%u", sSlotTags[idx], (unsigned) sv->hp, (unsigned) sv->maxHp);
			} else {
				snprintf(sub, sizeof(sub), "%s  HP %u%%", sSlotTags[idx], (unsigned) sv->hpPercent);
			}
			DrawLabel(&painter, 7, 0xFF4A5568u, sub, gx + 50, gy + 36, mALIGN_LEFT | mALIGN_VCENTER);

			if (slotHasEff) {
				DrawBattleEffChip(&painter, gx + gw - 48, gy + 18, 42, 16, slotEff, slotHidden);
			}
			if (targeted && reticleImg) {
				int rx = slotHasEff ? (gx + gw - 84) : (gx + gw - 42);
				BlitUiSprite(&frameImg, reticleImg, rx, gy + 10);
			} else if (!slotHasEff && targeted) {
				DrawRoundedRectFill(&painter, gx + gw - 52, gy + 18, 46, 16, 4, 0xFFF06824u);
				DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "対象", gx + gw - 29, gy + 26, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		footerText = canForfeit
			? "[十字] 対象切替  [A] 攻撃確定  [B] 戻る  [ZL] 場の状態  [ZR] 図鑑  [SEL] 降参"
			: "[十字] 対象切替  [A] 攻撃確定  [B] 戻る  [ZL] 場の状態  [ZR] 図鑑";
	}

	/* Dim bottom dock cleanly whenever input is temporarily blocked (anim / fade). */
	if ((pkt->uiFlags & (POKE_BATTLE_UI_FLAG_DOING_ANIM | POKE_BATTLE_UI_FLAG_FADING)) != 0) {
		DrawBox(&painter, 0, 336, POKE_EXT_WIDTH, 120, 0x8810141Cu, 0, 0);
	}

	/* Bottom Obsidian Stadium Footer Strip (y=456..479, 24px height for 16px unified chips) */
	struct mImage* bFooterImg = LoadUiSprite(ext, POKE_UI_BATTLE_FOOTER_RICH);
	if (bFooterImg) {
		BlitUiSprite(&frameImg, bFooterImg, 0, 456);
	} else {
		DrawBox(&painter, 0, 456, POKE_EXT_WIDTH, 24, 0xFF12161Eu, 0, 0);
		DrawBox(&painter, 0, 456, POKE_EXT_WIDTH, 1, 0xFF3E4A5Eu, 0, 0);
	}
	DrawUiChipGuide(
		&painter, footerText, 12, 468, POKE_EXT_WIDTH - 12,
		0xFFE2EAF4u, 7, mALIGN_LEFT,
		surrPressed ? "SEL" : (zlPressed ? "ZL" : (yPressed ? "Y" : (xPressed ? "X" : NULL))),
		NULL);

	/* Render HD Japanese [L] Move Detail modal above Move Select dock when open. */
	DrawBattleMoveDetailOverlay(ext, &painter, &frameImg, pkt);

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
		struct mImage* dlgImg = LoadUiSprite(ext, POKE_UI_BATTLE_DIALOG_CHASSIS);
		if (dlgImg) {
			BlitUiSprite(&frameImg, dlgImg, dx, dy);
		} else {
			DrawRoundedRectFill(&painter, dx, dy, dw, dh, 8, 0xFFF3F6F9u);
			DrawRoundedRectBorder(&painter, dx, dy, dw, dh, 8, 0xFF161A22u, 3);
			DrawBox(&painter, dx + 3, dy + 3, dw - 6, 36, 0xFF161A22u, 0, 0);
			DrawSlantedSlab(&painter, dx + 3, dy + 3, 20, 36, 0, -8, 0xFFE62845u, 0, 0);
			DrawBox(&painter, dx + 3, dy + 39, dw - 6, 2, 0xFFE62845u, 0, 0);
		}

		struct mImage* surrEmb = LoadUiSprite(ext, POKE_UI_EMBLEM_SURRENDER);
		if (surrEmb) {
			BlitUiSprite(&frameImg, surrEmb, dx + 22, dy + 7);
			DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu,
				isWild ? "逃げる確認" : "降参の確認",
				dx + 56, dy + 21, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu,
				isWild ? "逃げる確認" : "降参の確認",
				dx + 30, dy + 21, mALIGN_LEFT | mALIGN_VCENTER);
		}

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

		if (!dlgImg) {
			DrawBox(&painter, dx + 3, dy + dh - 28, dw - 6, 25, 0xFF222834u, 0, 0);
		}
		DrawUiChipGuide(
			&painter, dlgFoot,
			dx + 12, dy + dh - 16, dx + dw - 12,
			0xFFE2EAF4u, 7, mALIGN_HCENTER, NULL, dlgDisTok);
	}
}

/*
 * Formats an integer yen amount with thousands separators (e.g. 150000 -> "150,000円").
 */
static void FormatScoutYen(uint32_t amount, char* dst, size_t dstSize, bool suffixYen) {
	char digits[24];
	char rev[32];
	snprintf(digits, sizeof(digits), "%u", (unsigned) amount);
	size_t len = strlen(digits);
	size_t o = 0;
	for (size_t i = 0; i < len && o + 2 < sizeof(rev); ++i) {
		if (i > 0 && (i % 3u) == 0) {
			rev[o++] = ',';
		}
		rev[o++] = digits[len - 1u - i];
	}
	char num[32];
	size_t n = 0;
	while (o > 0 && n + 1 < sizeof(num)) {
		num[n++] = rev[--o];
	}
	num[n] = '\0';
	if (suffixYen) {
		snprintf(dst, dstSize, "%s円", num);
	} else {
		snprintf(dst, dstSize, "¥%s", num);
	}
}

struct ScoutRarityVisual {
	const char* label;
	uint32_t badgeBg;
	uint32_t badgeFg;
	uint32_t borderCol;
	uint32_t cardTint;
	uint32_t barCol;
};

static const struct ScoutRarityVisual sScoutRarityVisuals[4] = {
	/* 0: N  - Emerald Slate */
	{ "N",  0xFFE2F5EDu, 0xFF165B45u, 0xFF62B48Bu, 0xFFFFFFFFu, 0xFF3A8B70u },
	/* 1: R  - Cobalt Sky */
	{ "R",  0xFFDBEAFEu, 0xFF1D4ED8u, 0xFF3B82F6u, 0xFFF8FBFFu, 0xFF2563EBu },
	/* 2: SR - Royal Amethyst */
	{ "SR", 0xFFF3E8FFu, 0xFF7E22CEu, 0xFF9333EAu, 0xFFFAF5FFu, 0xFF9333EAu },
	/* 3: UR - Radiant Gold */
	{ "UR", 0xFFFEF3C7u, 0xFF92400Eu, 0xFFEAB308u, 0xFFFFFBEBu, 0xFFF59E0Bu },
};

struct ScoutTierUiMeta {
	const char* name;
	const char* poolDesc;
	const char* unlockCond;
	uint32_t baseCost;
};

static const struct ScoutTierUiMeta sScoutTierMeta[4] = {
	{ "ティア1：ベーシック",   "通常種族・序盤向けバランス枠",     "初期解放",                               3000u },
	{ "ティア2：スタンダード", "対戦定番・進化済みエース枠",       "ゲートコロシアム制覇で解放",             6000u },
	{ "ティア3：エリート",     "600族・準伝説・パラドックス枠",    "サンセットまたはファクトリー制覇で解放", 12000u },
	{ "ティア4：マスター",     "禁止伝説・幻のポケモン枠",         "キャッスルまたはスタービュー制覇で解放", 20000u },
};

/*
 * Renders the 720x480 HD Poketopia Scout UI (HPTA v1, command 0x000A) in the
 * Emerald / Scheme C Stadium palette with FreeType Japanese typography,
 * 3x3 rarity-framed Gacha cards, Direct Scout catalog, and safe confirm modals.
 */
static void RenderScoutOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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

	const struct PoketopiaScoutPacket* pkt = &ext->scoutPacket;
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	const struct PoketopiaNameTable* abTable = store ? &store->abilityNames : NULL;
	const struct PoketopiaNameTable* mvTable = store ? &store->moveNames : NULL;

	uint8_t mode = (pkt->mode < POKE_SCOUT_MODE_COUNT) ? pkt->mode : POKE_SCOUT_MODE_GACHA;
	uint8_t phase = pkt->phase;
	uint8_t selTier = (pkt->selectedTier < 4u) ? pkt->selectedTier : 0u;
	uint8_t unlockedTier = (pkt->unlockedTier < 4u) ? pkt->unlockedTier : 0u;
	bool scoutFree = ((pkt->freeFlags & 1u) != 0) || (pkt->sandboxUnlocked != 0);

	/* Stadium Backdrop + Obsidian Top Bar */
	DrawStadiumScreenBackdrop(ext, &painter, ext->canvas);
	DrawLabelBold(ext, &painter, 10, 0xFFFFFFFFu, "ポケトピア・スカウト", 14, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* Mode Tabs (Gacha / Direct) */
	static const char* const sModeLabels[2] = { "ガチャスカウト", "指名スカウト" };
	for (unsigned m = 0; m < 2u; ++m) {
		int tx = 186 + (int) m * 120;
		bool sel = (m == mode);
		bool lockedTab = (phase == POKE_SCOUT_PHASE_PICK9 || phase == POKE_SCOUT_PHASE_EXIT_CONFIRM);
		uint32_t bg = sel ? 0xFFF6C038u : (lockedTab ? 0xFF1A202Cu : 0xFF232B3Au);
		uint32_t border = sel ? 0xFFC57B00u : 0xFF475569u;
		DrawRoundedRectFill(&painter, tx, 8, 114, 26, 4, bg);
		DrawRoundedRectBorder(&painter, tx, 8, 114, 26, 4, border, 1);
		if (sel) {
			DrawLabelBold(ext, &painter, 8, 0xFF161A22u, sModeLabels[m], tx + 57, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawLabel(&painter, 8, lockedTab ? 0xFF64748Bu : 0xFFE2E8F0u, sModeLabels[m], tx + 57, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}

	if (scoutFree) {
		DrawRoundedRectFill(&painter, 434, 8, 60, 26, 4, 0xFFF6C038u);
		DrawRoundedRectBorder(&painter, 434, 8, 60, 26, 4, 0xFFC57B00u, 1);
		DrawLabelBold(ext, &painter, 7, 0xFF161A22u,
			pkt->sandboxUnlocked ? "全解放" : "無料中", 464, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Live Money & BP Header Badges */
	char moneyHdr[32];
	FormatScoutYen(pkt->playerMoney, moneyHdr, sizeof(moneyHdr), false);
	DrawRoundedRectFill(&painter, 500, 8, 122, 26, 4, 0xFF232B3Au);
	DrawRoundedRectBorder(&painter, 500, 8, 122, 26, 4, 0xFF62B48Bu, 1);
	DrawLabelBoldFit(ext, &painter, 9, 7, 112, 0xFFA7F3D0u, moneyHdr, 561, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	char bpHdr[24];
	snprintf(bpHdr, sizeof(bpHdr), "BP:%u", (unsigned) pkt->playerBp);
	DrawRoundedRectFill(&painter, 628, 8, 80, 26, 4, 0xFF232B3Au);
	DrawRoundedRectBorder(&painter, 628, 8, 80, 26, 4, 0xFFF6C038u, 1);
	DrawLabelBoldFit(ext, &painter, 8, 7, 72, 0xFFFFE57Au, bpHdr, 668, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* =====================================================================
	 * Body Area (y = 48..412)
	 * ===================================================================== */
	const char* footerSpec = "";

	if (mode == POKE_SCOUT_MODE_GACHA && phase == POKE_SCOUT_PHASE_SETUP) {
		/* Left Pane: 4 Gacha Tier Cards */
		DrawBox(&painter, 12, 48, 336, 364, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		for (unsigned t = 0; t < 4u; ++t) {
			int ry = 58 + (int) t * 88;
			bool sel = (t == selTier);
			bool open = (t <= unlockedTier);
			bool hasMaster = ((pkt->masterBonusMask & (1u << t)) != 0);
			uint32_t bg = sel ? 0xFFFFF7EEu : (open ? 0xFFFFFFFFu : 0xFFE6EBF2u);
			uint32_t border = sel ? 0xFFF06824u : 0xFFCBD5E1u;

			DrawRoundedRectFill(&painter, 20, ry, 320, 80, 5, bg);
			DrawRoundedRectBorder(&painter, 20, ry, 320, 80, 5, border, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, 20, ry + 2, 5, 76, 0xFF1E9E76u, 0, 0);
			}

			DrawLabelBold(ext, &painter, 10, open ? 0xFF161A22u : 0xFF7B879Cu,
				sScoutTierMeta[t].name, 32, ry + 20, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabel(&painter, 7, open ? 0xFF475569u : 0xFF8C97ABu,
				sScoutTierMeta[t].poolDesc, 32, ry + 42, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabel(&painter, 7, open ? 0xFF1E9E76u : 0xFFB91C1Cu,
				open ? (hasMaster ? "解放済み ★マスター確率UP" : "解放済み") : sScoutTierMeta[t].unlockCond,
				32, ry + 63, mALIGN_LEFT | mALIGN_VCENTER);

			char priceBuf[24];
			if (scoutFree) {
				snprintf(priceBuf, sizeof(priceBuf), "無料");
			} else {
				FormatScoutYen(sScoutTierMeta[t].baseCost, priceBuf, sizeof(priceBuf), true);
			}
			DrawRoundedRectFill(&painter, 246, ry + 10, 86, 24, 4,
				open ? (scoutFree ? 0xFFFEF3C7u : 0xFFE2F5EDu) : 0xFFD5DCE6u);
			DrawRoundedRectBorder(&painter, 246, ry + 10, 86, 24, 4,
				open ? (scoutFree ? 0xFFD97706u : 0xFF1E9E76u) : 0xFF94A3B8u, 1);
			DrawLabelBoldFit(ext, &painter, 8, 6, 78,
				open ? 0xFF161A22u : 0xFF64748Bu, priceBuf, 289, ry + 22, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Right Pane: Selected Tier Odds & Roll Box */
		bool tierOpen = (selTier <= unlockedTier);
		bool hasMaster = ((pkt->masterBonusMask & (1u << selTier)) != 0);
		bool canAfford = (pkt->playerMoney >= pkt->activeCost);
		bool hasSpace = (pkt->freeSlots > 0);

		DrawBox(&painter, 358, 48, 350, 364, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 360, 50, 346, 44, 0xFF1F6B58u, 0, 0);
		DrawBox(&painter, 360, 92, 346, 2, 0xFF62B48Bu, 0, 0);
		DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu, sScoutTierMeta[selTier].name, 372, 72, mALIGN_LEFT | mALIGN_VCENTER);

		if (hasMaster) {
			DrawRoundedRectFill(&painter, 608, 60, 90, 22, 4, 0xFFF6C038u);
			DrawLabelBold(ext, &painter, 7, 0xFF161A22u, "★マスターUP", 653, 71, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Rarity Probability Bars */
		DrawLabelBold(ext, &painter, 8, 0xFF343836u, "レア度 排出確率（9候補・種族重複なし）", 372, 112, mALIGN_LEFT | mALIGN_VCENTER);
		for (unsigned r = 0; r < 4u; ++r) {
			int by = 132 + (int) r * 34;
			uint8_t pct = pkt->activeWeights[r];
			const struct ScoutRarityVisual* rv = &sScoutRarityVisuals[r];

			DrawRoundedRectFill(&painter, 372, by, 38, 24, 4, rv->badgeBg);
			DrawRoundedRectBorder(&painter, 372, by, 38, 24, 4, rv->borderCol, 1);
			DrawLabelBold(ext, &painter, 8, rv->badgeFg, rv->label, 391, by + 12, mALIGN_HCENTER | mALIGN_VCENTER);

			DrawRoundedRectFill(&painter, 418, by + 4, 214, 16, 4, 0xFFE2E8F0u);
			int fillW = (int) ((214u * pct) / 100u);
			if (fillW > 0) {
				DrawRoundedRectFill(&painter, 418, by + 4, fillW, 16, 4, rv->barCol);
			}
			DrawRoundedRectBorder(&painter, 418, by + 4, 214, 16, 4, 0xFFCBD5E1u, 1);

			char pctBuf[16];
			snprintf(pctBuf, sizeof(pctBuf), "%u%%", (unsigned) pct);
			DrawLabelBold(ext, &painter, 9, pct > 0 ? 0xFF161A22u : 0xFF94A3B8u,
				pctBuf, 694, by + 12, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Economy & Storage Readiness Card */
		DrawRoundedRectFill(&painter, 370, 274, 326, 72, 5, 0xFFFFFFFFu);
		DrawRoundedRectBorder(&painter, 370, 274, 326, 72, 5, 0xFFA7C7B7u, 1);
		char costLine[48];
		char costVal[24];
		if (scoutFree) {
			snprintf(costLine, sizeof(costLine), "1回コスト：0円（無料設定ON）");
		} else {
			FormatScoutYen(pkt->activeCost, costVal, sizeof(costVal), true);
			snprintf(costLine, sizeof(costLine), "1回コスト：%s", costVal);
		}
		DrawLabelBold(ext, &painter, 9, canAfford ? 0xFF1F6B58u : 0xFFD91E3Cu,
			costLine, 382, 294, mALIGN_LEFT | mALIGN_VCENTER);

		char slotLine[48];
		snprintf(slotLine, sizeof(slotLine), "空き枠（手持ち+PC）：%u枠", (unsigned) pkt->freeSlots);
		DrawLabel(&painter, 8, hasSpace ? 0xFF343836u : 0xFFD91E3Cu,
			slotLine, 382, 316, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 7, 0xFF526074u,
			"抽選後はSELECTで詳細確認し、1匹選んで受け取ります",
			382, 334, mALIGN_LEFT | mALIGN_VCENTER);

		/* Prominent Action Callout */
		bool ready = tierOpen && canAfford && hasSpace;
		DrawRoundedRectFill(&painter, 370, 356, 326, 44, 6, ready ? 0xFF1E9E76u : 0xFFCBD5E1u);
		DrawRoundedRectBorder(&painter, 370, 356, 326, 44, 6, ready ? 0xFF145C46u : 0xFF94A3B8u, 2);
		const char* btnText = !tierOpen ? "未解放のティアです"
			: (!hasSpace ? "手持ち・PC満杯のため抽選不可"
			: (!canAfford ? "お金が足りません" : "▶ Aボタンで9候補を抽選する"));
		DrawLabelBold(ext, &painter, 10, ready ? 0xFFFFFFFFu : 0xFF475569u,
			btnText, 533, 378, mALIGN_HCENTER | mALIGN_VCENTER);

		footerSpec = "[十字] ティア選択  [A] 9候補抽選  [L/R] 指名タブ  [B] 終了";
	} else if (mode == POKE_SCOUT_MODE_GACHA) {
		/* PICK9 (also background behind CONFIRM / EXIT_CONFIRM / RESULT) */
		uint8_t cur = (pkt->gachaCursor < POKE_SCOUT_CANDIDATE_COUNT) ? pkt->gachaCursor : 0u;

		/* 3x3 Candidate Grid (Left/Center: x=12..516, y=48..410) */
		for (unsigned i = 0; i < POKE_SCOUT_CANDIDATE_COUNT; ++i) {
			const struct PoketopiaScoutCard* card = &pkt->candidates[i];
			uint8_t rar = (card->rarity < 4u) ? card->rarity : 0u;
			const struct ScoutRarityVisual* rv = &sScoutRarityVisuals[rar];
			bool focused = (i == cur);
			int col = (int) (i % 3u);
			int row = (int) (i / 3u);
			int cx = 12 + col * 170;
			int cy = 48 + row * 122;
			int cw = 162;
			int ch = 114;

			uint32_t bg = focused ? 0xFFFFF7E6u : rv->cardTint;
			uint32_t border = focused ? 0xFFF06824u : rv->borderCol;
			DrawRoundedRectFill(&painter, cx, cy, cw, ch, 6, bg);
			DrawRoundedRectBorder(&painter, cx, cy, cw, ch, 6, border, focused ? 3 : 2);
			if (rar == 3u && !focused) {
				/* Subtle inner gold accent for UR cards */
				DrawRoundedRectBorder(&painter, cx + 2, cy + 2, cw - 4, ch - 4, 4, 0xFFFDE68Au, 1);
			}

			/* Card Header: Rarity Pill + Rank/Cost Badge + Lv.50 */
			DrawRoundedRectFill(&painter, cx + 6, cy + 6, 30, 18, 4, rv->badgeBg);
			DrawRoundedRectBorder(&painter, cx + 6, cy + 6, 30, 18, 4, rv->borderCol, 1);
			DrawLabelBold(ext, &painter, 7, rv->badgeFg, rv->label, cx + 21, cy + 15, mALIGN_HCENTER | mALIGN_VCENTER);

			if (card->species != 0) {
				const struct PoketopiaSpeciesRank* cRk = LookupSpeciesRank(store, card->species);
				if (cRk) {
					DrawRankCostBadge(ext, &painter, cx + 40, cy + 6, 74, 18, cRk, true);
				}
			}

			char lvBuf[16];
			snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) card->level);
			DrawLabelBold(ext, &painter, 7, 0xFF475569u, lvBuf, cx + cw - 8, cy + 15, mALIGN_RIGHT | mALIGN_VCENTER);

			if (card->species == 0) {
				continue;
			}

			/* Front Sprite (64x64) anchored neatly on left side of card */
			struct mImage* front = LoadCachedSprite(ext, POKE_SPRITE_FRONT, card->species);
			if (front) {
				BlitUiSprite(ext->canvas, front, cx + 2, cy + 24);
			} else {
				struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, card->species);
				if (icon) {
					BlitUiSprite(ext->canvas, icon, cx + 14, cy + 38);
				}
			}

			/* Right side of card: JP species name + type pills + ability */
			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback,
				sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				card->species, spBuf, sizeof(spBuf), "MON");
			DrawLabelBoldFit(ext, &painter, 8, 6, cw - 70, 0xFF161A22u, spName,
				cx + 66, cy + 38, mALIGN_LEFT | mALIGN_VCENTER);

			uint8_t t1 = (card->type1 <= 20u) ? card->type1 : 10u;
			uint8_t t2 = (card->type2 <= 20u) ? card->type2 : t1;
			{
				const char* n1 = sTypes[(t1 < 21u) ? t1 : 10u].name;
				uint32_t bg1 = sTypes[(t1 < 21u) ? t1 : 10u].bg;
				DrawBox(&painter, cx + 66, cy + 52, 45, 16, bg1, 0xFF1F2937u, 1);
				DrawLabelFit(&painter, 7, 5, 42, 0xFFFFFFFFu, n1,
					cx + 66 + 22, cy + 60, mALIGN_HCENTER | mALIGN_VCENTER);
				if (t2 != t1) {
					const char* n2 = sTypes[(t2 < 21u) ? t2 : 10u].name;
					uint32_t bg2 = sTypes[(t2 < 21u) ? t2 : 10u].bg;
					DrawBox(&painter, cx + 113, cy + 52, 45, 16, bg2, 0xFF1F2937u, 1);
					DrawLabelFit(&painter, 7, 5, 42, 0xFFFFFFFFu, n2,
						cx + 113 + 22, cy + 60, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			}

			char abBuf[32];
			const char* abName = LookupName(abTable, sAbilityNamesFallback,
				sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
				card->ability, abBuf, sizeof(abBuf), "AB");
			DrawLabelFit(&painter, 7, 5, cw - 70, 0xFF475569u, abName,
				cx + 66, cy + 82, mALIGN_LEFT | mALIGN_VCENTER);

			const char* natName = (card->nature < 25u) ? sNatures[card->nature].name : "---";
			DrawLabelFit(&painter, 6, 5, cw - 70, 0xFF64748Bu, natName,
				cx + 66, cy + 98, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Right Inspector Panel (x=526..708, y=48..406) */
		const struct PoketopiaScoutCard* fCard = &pkt->candidates[cur];
		uint8_t fRar = (fCard->rarity < 4u) ? fCard->rarity : 0u;
		const struct ScoutRarityVisual* fRv = &sScoutRarityVisuals[fRar];

		DrawBox(&painter, 526, 48, 182, 358, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 528, 50, 178, 30, 0xFF1F6B58u, 0, 0);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "選択中の候補", 617, 65, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Pedestal + Front Sprite */
		DrawRoundedRectFill(&painter, 569, 88, 96, 76, 8, 0xFF1B2330u);
		DrawRoundedRectBorder(&painter, 569, 88, 96, 76, 8, fRv->borderCol, 2);
		struct mImage* ped = LoadUiSprite(ext, POKE_UI_MON_PEDESTAL);
		if (ped) {
			BlitUiSprite(ext->canvas, ped, 569, 78);
		}
		if (fCard->species != 0) {
			struct mImage* fFront = LoadCachedSprite(ext, POKE_SPRITE_FRONT, fCard->species);
			if (fFront) {
				BlitUiSprite(ext->canvas, fFront, 585, 94);
			}
		}

		/* Rarity + Name */
		DrawRoundedRectFill(&painter, 536, 172, 34, 20, 4, fRv->badgeBg);
		DrawRoundedRectBorder(&painter, 536, 172, 34, 20, 4, fRv->borderCol, 1);
		DrawLabelBold(ext, &painter, 8, fRv->badgeFg, fRv->label, 553, 182, mALIGN_HCENTER | mALIGN_VCENTER);

		char fSpBuf[32];
		const char* fSpName = LookupName(spTable, sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			fCard->species, fSpBuf, sizeof(fSpBuf), "---");
		DrawLabelBoldFit(ext, &painter, 10, 7, 126, 0xFF161A22u, fSpName,
			576, 182, mALIGN_LEFT | mALIGN_VCENTER);

		/* Types + Tera */
		uint8_t ft1 = (fCard->type1 <= 20u) ? fCard->type1 : 10u;
		uint8_t ft2 = (fCard->type2 <= 20u) ? fCard->type2 : ft1;
		DrawEditorTypeCapsule(ext, &painter, ext->canvas, 536, 200, 78, ft1);
		if (ft2 != ft1) {
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, 620, 200, 78, ft2);
		}

		uint8_t fTera = (fCard->teraType >= 1u && fCard->teraType <= 20u) ? fCard->teraType : ft1;
		DrawLabel(&painter, 7, 0xFF526074u, "テラス", 536, 236, mALIGN_LEFT | mALIGN_VCENTER);
		DrawEditorTypeCapsule(ext, &painter, ext->canvas, 582, 226, 116, fTera);

		/* Metadata rows: Ability, Nature, Signature Move, IVs */
		char fAbBuf[32];
		const char* fAbName = LookupName(abTable, sAbilityNamesFallback,
			sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
			fCard->ability, fAbBuf, sizeof(fAbBuf), "---");
		DrawLabel(&painter, 7, 0xFF526074u, "特性", 536, 264, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, &painter, 8, 6, 124, 0xFF161A22u, fAbName, 574, 264, mALIGN_LEFT | mALIGN_VCENTER);

		const char* fNat = (fCard->nature < 25u) ? sNatures[fCard->nature].name : "---";
		DrawLabel(&painter, 7, 0xFF526074u, "性格", 536, 286, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, &painter, 8, 6, 124, 0xFF161A22u, fNat, 574, 286, mALIGN_LEFT | mALIGN_VCENTER);

		char fMvBuf[32];
		const char* fMvName = LookupName(mvTable, sMoveNamesFallback,
			sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
			fCard->move0, fMvBuf, sizeof(fMvBuf), "---");
		DrawLabel(&painter, 7, 0xFF526074u, "主力技", 536, 308, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, &painter, 8, 6, 114, 0xFF161A22u, fMvName, 584, 308, mALIGN_LEFT | mALIGN_VCENTER);

		DrawLabelFit(&painter, 7, 5, 82, 0xFF1E9E76u,
			(fCard->flags & 2u) ? "Lv.50 5V S0" : "Lv.50 / 6V 個体",
			536, 334, mALIGN_LEFT | mALIGN_VCENTER);
		if (fCard->species != 0) {
			const struct PoketopiaSpeciesRank* fCardRk = LookupSpeciesRank(store, fCard->species);
			if (fCardRk) {
				DrawRankCostBadge(ext, &painter, 622, 326, 76, 17, fCardRk, true);
			}
		}

		DrawRoundedRectFill(&painter, 536, 352, 162, 42, 5, 0xFFE2F5EDu);
		DrawRoundedRectBorder(&painter, 536, 352, 162, 42, 5, 0xFF1E9E76u, 1);
		DrawLabelBold(ext, &painter, 8, 0xFF165B45u, "[SELECT] 詳細確認", 617, 365, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 8, 0xFF161A22u, "[A] 受け取りへ進む", 617, 383, mALIGN_HCENTER | mALIGN_VCENTER);

		footerSpec = "[十字] 候補選択  [SELECT] つよさを見る  [A] 受け取る  [B] 破棄確認";
	} else {
		/* DIRECT SCOUT CATALOG BROWSER */
		static const char* const sSortLabels[POKE_SCOUT_SORT_COUNT] = {
			"ティア順", "タイプ順", "価格安い順", "価格高い順", "コスト高い順", "コスト低い順"
		};
		uint8_t sortIdx = (pkt->directSortMode < POKE_SCOUT_SORT_COUNT) ? pkt->directSortMode : 0u;
		bool rankFiltActive = (pkt->directRankFilter >= 1u && pkt->directRankFilter <= POKE_SPECIES_MACRO_TIER_COUNT);

		/* Left Pane: Scrollable 8-row Catalog List */
		DrawBox(&painter, 12, 48, 462, 364, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 14, 50, 458, 30, 0xFF1F6B58u, 0, 0);
		char sortHdr[48];
		snprintf(sortHdr, sizeof(sortHdr), "指名カタログ  %s", sSortLabels[sortIdx]);
		DrawLabelBoldFit(ext, &painter, 8, 6, 248, 0xFFFFFFFFu, sortHdr, 24, 65, mALIGN_LEFT | mALIGN_VCENTER);

		char rfHdr[32];
		if (rankFiltActive) {
			snprintf(rfHdr, sizeof(rfHdr), "絞込:ランク%s", sSpeciesMacroTierLabels[pkt->directRankFilter - 1u]);
		} else {
			snprintf(rfHdr, sizeof(rfHdr), "絞込:全ランク");
		}
		DrawRoundedRectFill(&painter, 278, 54, 110, 22, 4, rankFiltActive ? 0xFF0C4A6Eu : 0xFF174F41u);
		DrawRoundedRectBorder(&painter, 278, 54, 110, 22, 4, rankFiltActive ? 0xFF38BDF8u : 0xFF62B48Bu, rankFiltActive ? 2 : 1);
		DrawLabelBoldFit(ext, &painter, 7, 5, 102, 0xFFFFFFFFu, rfHdr, 333, 65, mALIGN_HCENTER | mALIGN_VCENTER);

		char cntHdr[24];
		snprintf(cntHdr, sizeof(cntHdr), "%u / %u",
			(unsigned) (pkt->directTotal > 0 ? pkt->directCursor + 1u : 0u),
			(unsigned) pkt->directTotal);
		DrawLabelBoldFit(ext, &painter, 8, 6, 68, 0xFFFFE57Au, cntHdr, 464, 65, mALIGN_RIGHT | mALIGN_VCENTER);

		unsigned visCount = pkt->directVisibleCount;
		if (visCount > POKE_SCOUT_DIRECT_VISIBLE) {
			visCount = POKE_SCOUT_DIRECT_VISIBLE;
		}

		const struct PoketopiaScoutCatalogRow* focusedRow = NULL;
		for (unsigned i = 0; i < visCount; ++i) {
			const struct PoketopiaScoutCatalogRow* row = &pkt->directRows[i];
			uint16_t absIdx = (uint16_t) (pkt->directScroll + i);
			bool sel = (absIdx == pkt->directCursor);
			if (sel) {
				focusedRow = row;
			}
			uint8_t rar = (row->rarity < 4u) ? row->rarity : 0u;
			const struct ScoutRarityVisual* rv = &sScoutRarityVisuals[rar];
			bool open = (row->unlocked != 0);
			int ry = 84 + (int) i * 40;

			DrawRoundedRectFill(&painter, 20, ry, 446, 36, 4,
				sel ? 0xFFFFF7E6u : (open ? 0xFFFFFFFFu : 0xFFE8EEF5u));
			DrawRoundedRectBorder(&painter, 20, ry, 446, 36, 4,
				sel ? 0xFFF06824u : 0xFFCBD5E1u, sel ? 2 : 1);

			/* Rarity pill */
			DrawRoundedRectFill(&painter, 26, ry + 8, 28, 20, 4, rv->badgeBg);
			DrawRoundedRectBorder(&painter, 26, ry + 8, 28, 20, 4, rv->borderCol, 1);
			DrawLabelBold(ext, &painter, 7, rv->badgeFg, rv->label, 40, ry + 18, mALIGN_HCENTER | mALIGN_VCENTER);

			/* Icon */
			struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, row->species);
			if (icon) {
				BlitUiSprite(ext->canvas, icon, 58, ry + 2);
			}

			/* Species name */
			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback,
				sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				row->species, spBuf, sizeof(spBuf), "MON");
			DrawLabelBoldFit(ext, &painter, 9, 6, 108, open ? 0xFF161A22u : 0xFF7B879Cu,
				spName, 94, ry + 18, mALIGN_LEFT | mALIGN_VCENTER);

			/* Rank + Cost badge */
			const struct PoketopiaSpeciesRank* rowRk = LookupSpeciesRank(store, row->species);
			if (rowRk) {
				DrawRankCostBadge(ext, &painter, 206, ry + 9, 50, 18, rowRk, true);
			}

			/* Types */
			uint8_t t1 = (row->type1 <= 20u) ? row->type1 : 10u;
			uint8_t t2 = (row->type2 <= 20u) ? row->type2 : t1;
			DrawTypeBadge(&painter, 260, ry + 10, 44, 16, t1, NULL, 0);
			if (t2 != t1) {
				DrawTypeBadge(&painter, 307, ry + 10, 44, 16, t2, NULL, 0);
			}

			/* Price or Lock tag */
			if (!open) {
				char lockTxt[24];
				snprintf(lockTxt, sizeof(lockTxt), "未解放 T%u", (unsigned) row->requiredTier + 1u);
				DrawRoundedRectFill(&painter, 360, ry + 7, 98, 22, 4, 0xFFD5DCE6u);
				DrawLabelBold(ext, &painter, 7, 0xFF526074u, lockTxt, 409, ry + 18, mALIGN_HCENTER | mALIGN_VCENTER);
			} else {
				char pTxt[24];
				if (row->price == 0) {
					snprintf(pTxt, sizeof(pTxt), "無料");
				} else {
					FormatScoutYen(row->price, pTxt, sizeof(pTxt), true);
				}
				bool afford = (pkt->playerMoney >= row->price);
				DrawLabelBoldFit(ext, &painter, 9, 7, 100,
					afford ? 0xFF1F6B58u : 0xFFD91E3Cu,
					pTxt, 458, ry + 18, mALIGN_RIGHT | mALIGN_VCENTER);
			}
		}

		/* Right Pane: Focused Direct Catalog Inspector */
		DrawBox(&painter, 484, 48, 224, 364, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 486, 50, 220, 30, 0xFF1F6B58u, 0, 0);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, "指名対象プレビュー", 596, 65, mALIGN_HCENTER | mALIGN_VCENTER);

		if (focusedRow != NULL) {
			uint8_t fr = (focusedRow->rarity < 4u) ? focusedRow->rarity : 0u;
			const struct ScoutRarityVisual* frv = &sScoutRarityVisuals[fr];
			bool open = (focusedRow->unlocked != 0);
			bool afford = (pkt->playerMoney >= focusedRow->price);

			DrawRoundedRectFill(&painter, 548, 90, 96, 76, 8, 0xFF1B2330u);
			DrawRoundedRectBorder(&painter, 548, 90, 96, 76, 8, frv->borderCol, 2);
			struct mImage* front = LoadCachedSprite(ext, POKE_SPRITE_FRONT, focusedRow->species);
			if (front) {
				BlitUiSprite(ext->canvas, front, 564, 96);
			}

			DrawRoundedRectFill(&painter, 496, 174, 34, 20, 4, frv->badgeBg);
			DrawRoundedRectBorder(&painter, 496, 174, 34, 20, 4, frv->borderCol, 1);
			DrawLabelBold(ext, &painter, 8, frv->badgeFg, frv->label, 513, 184, mALIGN_HCENTER | mALIGN_VCENTER);

			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback,
				sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				focusedRow->species, spBuf, sizeof(spBuf), "MON");
			DrawLabelBoldFit(ext, &painter, 10, 7, 160, 0xFF161A22u, spName, 536, 184, mALIGN_LEFT | mALIGN_VCENTER);

			uint8_t t1 = (focusedRow->type1 <= 20u) ? focusedRow->type1 : 10u;
			uint8_t t2 = (focusedRow->type2 <= 20u) ? focusedRow->type2 : t1;
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, 496, 202, 96, t1);
			if (t2 != t1) {
				DrawEditorTypeCapsule(ext, &painter, ext->canvas, 598, 202, 96, t2);
			}

			char abBuf[32];
			const char* abName = LookupName(abTable, sAbilityNamesFallback,
				sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
				focusedRow->ability, abBuf, sizeof(abBuf), "---");
			DrawLabel(&painter, 7, 0xFF526074u, "既定特性", 496, 232, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabelBoldFit(ext, &painter, 8, 6, 144, 0xFF161A22u, abName, 556, 232, mALIGN_LEFT | mALIGN_VCENTER);

			const char* nat = (focusedRow->nature < 25u) ? sNatures[focusedRow->nature].name : "---";
			DrawLabel(&painter, 7, 0xFF526074u, "既定性格", 496, 250, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabelBoldFit(ext, &painter, 8, 6, 144, 0xFF161A22u, nat, 556, 250, mALIGN_LEFT | mALIGN_VCENTER);

			const struct PoketopiaSpeciesRank* fRowRk = LookupSpeciesRank(store, focusedRow->species);
			if (fRowRk) {
				DrawLabel(&painter, 7, 0xFF526074u, "ランク帯", 496, 268, mALIGN_LEFT | mALIGN_VCENTER);
				DrawRankCostBadge(ext, &painter, 556, 260, 86, 17, fRowRk, true);
			}

			/* Unlock & Price Box */
			DrawRoundedRectFill(&painter, 494, 286, 204, 68, 5, 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, 494, 286, 204, 68, 5, open ? 0xFFA7C7B7u : 0xFFE5B4B4u, 1);
			uint8_t reqT = (focusedRow->requiredTier < 4u) ? focusedRow->requiredTier : 0u;
			DrawLabelFit(&painter, 7, 6, 192, open ? 0xFF1E9E76u : 0xFFB91C1Cu,
				open ? "解放済み（指名可能）" : sScoutTierMeta[reqT].unlockCond,
				502, 302, mALIGN_LEFT | mALIGN_VCENTER);

			char priceLine[40];
			char pVal[24];
			if (focusedRow->price == 0) {
				snprintf(priceLine, sizeof(priceLine), "指名価格：無料");
			} else {
				FormatScoutYen(focusedRow->price, pVal, sizeof(pVal), true);
				snprintf(priceLine, sizeof(priceLine), "指名価格：%s", pVal);
			}
			DrawLabelBoldFit(ext, &painter, 9, 7, 192, afford ? 0xFF161A22u : 0xFFD91E3Cu,
				priceLine, 502, 323, mALIGN_LEFT | mALIGN_VCENTER);

			char slotBuf[32];
			snprintf(slotBuf, sizeof(slotBuf), "空き枠：%u枠 / Lv.50 6V", (unsigned) pkt->freeSlots);
			DrawLabel(&painter, 7, 0xFF526074u, slotBuf, 502, 342, mALIGN_LEFT | mALIGN_VCENTER);

			bool ready = open && afford && pkt->freeSlots > 0;
			DrawRoundedRectFill(&painter, 494, 362, 204, 40, 6, ready ? 0xFF1E9E76u : 0xFFCBD5E1u);
			DrawRoundedRectBorder(&painter, 494, 362, 204, 40, 6, ready ? 0xFF145C46u : 0xFF94A3B8u, 2);
			DrawLabelBold(ext, &painter, 9, ready ? 0xFFFFFFFFu : 0xFF475569u,
				!open ? "未解放" : (!afford ? "お金不足" : "▶ Aで指名スカウト"),
				596, 382, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		footerSpec = "[上下]選択 [左右]頁 [ZL/ZR]高速 [X]ランク絞込 [Y/SEL]並替 [A]指名 [L/R]ガチャ [B]終了";
	}

	/* =====================================================================
	 * Status Toast Band (y = 416..442) + Unified Button Chip Footer
	 * ===================================================================== */
	if (pkt->statusUtf8[0] != '\0') {
		bool isErr = (pkt->statusCode != 0);
		DrawRoundedRectFill(&painter, 12, 416, 696, 26, 4, isErr ? 0xFFFEE2E2u : 0xFFEFF7F1u);
		DrawRoundedRectBorder(&painter, 12, 416, 696, 26, 4, isErr ? 0xFFDC2626u : 0xFF62B48Bu, 1);
		DrawLabelBoldFit(ext, &painter, 8, 6, 676, isErr ? 0xFFB91C1Cu : 0xFF1F6B58u,
			(const char*) pkt->statusUtf8, 360, 429, mALIGN_HCENTER | mALIGN_VCENTER);
	}
	DrawStadiumFooterGuide(&painter, footerSpec);

	/* =====================================================================
	 * Modals: CONFIRM / EXIT_CONFIRM / RESULT
	 * ===================================================================== */
	if (phase == POKE_SCOUT_PHASE_CONFIRM
	 || phase == POKE_SCOUT_PHASE_EXIT_CONFIRM
	 || phase == POKE_SCOUT_PHASE_RESULT) {
		DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0x9C0D121Cu, 0, 0);
		int dx = 130, dy = 118, dw = 460, dh = 236;
		DrawRoundedRectFill(&painter, dx, dy, dw, dh, 8, 0xFFF8FAFCu);
		DrawRoundedRectBorder(&painter, dx, dy, dw, dh, 8, 0xFF1F6B58u, 3);

		if (phase == POKE_SCOUT_PHASE_EXIT_CONFIRM) {
			DrawBox(&painter, dx + 3, dy + 3, dw - 6, 38, 0xFFB91C1Cu, 0, 0);
			DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu, "未受け取り終了の確認",
				dx + dw / 2, dy + 22, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBold(ext, &painter, 10, 0xFF161A22u, "ポケモンを受け取らずに候補を破棄しますか？",
				dx + dw / 2, dy + 80, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabel(&painter, 9, 0xFFB91C1Cu, "支払ったお金は返金されません。",
				dx + dw / 2, dy + 108, mALIGN_HCENTER | mALIGN_VCENTER);

			int bx0 = dx + 38, bx1 = dx + 242, by = dy + 142, bw = 180, bh = 46;
			/* Left = いいえ (safe default cursor == 0) */
			bool noSel = (pkt->confirmCursor == 0);
			DrawRoundedRectFill(&painter, bx0, by, bw, bh, 6, noSel ? 0xFFE2F5EDu : 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, bx0, by, bw, bh, 6, noSel ? 0xFF1E9E76u : 0xFF94A3B8u, noSel ? 3 : 2);
			DrawLabelBold(ext, &painter, 11, 0xFF161A22u, noSel ? "▶ いいえ（戻る）" : "いいえ（戻る）",
				bx0 + bw / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);

			/* Right = はい（破棄） (crimson warning when cursor == 1) */
			bool yesSel = (pkt->confirmCursor != 0);
			DrawRoundedRectFill(&painter, bx1, by, bw, bh, 6, yesSel ? 0xFFE62845u : 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, bx1, by, bw, bh, 6, yesSel ? 0xFFF6C038u : 0xFF94A3B8u, yesSel ? 3 : 2);
			DrawLabelBold(ext, &painter, 11, yesSel ? 0xFFFFFFFFu : 0xFF161A22u,
				yesSel ? "▶ はい（破棄）" : "はい（破棄）",
				bx1 + bw / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);

			DrawBox(&painter, dx + 3, dy + dh - 30, dw - 6, 27, 0xFF222834u, 0, 0);
			DrawUiChipGuide(&painter, "[◀/▶] 切替  [A] 決定  [B] 候補へ戻る",
				dx + 12, dy + dh - 17, dx + dw - 12, 0xFFE2EAF4u, 7, mALIGN_HCENTER, NULL, NULL);
		} else if (phase == POKE_SCOUT_PHASE_CONFIRM) {
			uint16_t sp = 0;
			uint8_t rar = 0;
			if (mode == POKE_SCOUT_MODE_GACHA) {
				uint8_t cur = (pkt->gachaCursor < POKE_SCOUT_CANDIDATE_COUNT) ? pkt->gachaCursor : 0u;
				sp = pkt->candidates[cur].species;
				rar = pkt->candidates[cur].rarity;
			} else {
				unsigned rel = (pkt->directCursor >= pkt->directScroll) ? (unsigned) (pkt->directCursor - pkt->directScroll) : 0u;
				if (rel < pkt->directVisibleCount && rel < POKE_SCOUT_DIRECT_VISIBLE) {
					sp = pkt->directRows[rel].species;
					rar = pkt->directRows[rel].rarity;
				}
			}
			const struct ScoutRarityVisual* rv = &sScoutRarityVisuals[(rar < 4u) ? rar : 0u];

			DrawBox(&painter, dx + 3, dy + 3, dw - 6, 38, 0xFF1F6B58u, 0, 0);
			DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu,
				mode == POKE_SCOUT_MODE_GACHA ? "受け取り確認" : "指名スカウト確認",
				dx + dw / 2, dy + 22, mALIGN_HCENTER | mALIGN_VCENTER);

			struct mImage* front = LoadCachedSprite(ext, POKE_SPRITE_FRONT, sp);
			if (front) {
				BlitUiSprite(ext->canvas, front, dx + 34, dy + 54);
			}
			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback,
				sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				sp, spBuf, sizeof(spBuf), "MON");

			DrawRoundedRectFill(&painter, dx + 114, dy + 60, 34, 20, 4, rv->badgeBg);
			DrawRoundedRectBorder(&painter, dx + 114, dy + 60, 34, 20, 4, rv->borderCol, 1);
			DrawLabelBold(ext, &painter, 8, rv->badgeFg, rv->label, dx + 131, dy + 70, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBoldFit(ext, &painter, 12, 8, 280, 0xFF161A22u, spName, dx + 156, dy + 70, mALIGN_LEFT | mALIGN_VCENTER);

			if (mode == POKE_SCOUT_MODE_GACHA) {
				DrawLabel(&painter, 9, 0xFF343836u, "このポケモンを受け取りますか？（Lv.50）",
					dx + 114, dy + 102, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				char pMsg[64];
				char pVal[24];
				if (pkt->activeCost == 0) {
					snprintf(pMsg, sizeof(pMsg), "指名価格：無料（Lv.50）");
				} else {
					FormatScoutYen(pkt->activeCost, pVal, sizeof(pVal), true);
					snprintf(pMsg, sizeof(pMsg), "%s を支払ってスカウトしますか？", pVal);
				}
				DrawLabelBoldFit(ext, &painter, 9, 7, 320, 0xFF1F6B58u, pMsg, dx + 114, dy + 102, mALIGN_LEFT | mALIGN_VCENTER);
			}

			int bx0 = dx + 38, bx1 = dx + 242, by = dy + 142, bw = 180, bh = 46;
			bool yesSel = (pkt->confirmCursor != 0);
			bool noSel = (pkt->confirmCursor == 0);
			DrawRoundedRectFill(&painter, bx0, by, bw, bh, 6, yesSel ? 0xFF1E9E76u : 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, bx0, by, bw, bh, 6, yesSel ? 0xFFF6C038u : 0xFF94A3B8u, yesSel ? 3 : 2);
			DrawLabelBold(ext, &painter, 11, yesSel ? 0xFFFFFFFFu : 0xFF161A22u,
				yesSel ? "▶ はい（決定）" : "はい（決定）",
				bx0 + bw / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);

			DrawRoundedRectFill(&painter, bx1, by, bw, bh, 6, noSel ? 0xFFE2F5EDu : 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, bx1, by, bw, bh, 6, noSel ? 0xFF1E9E76u : 0xFF94A3B8u, noSel ? 3 : 2);
			DrawLabelBold(ext, &painter, 11, 0xFF161A22u,
				noSel ? "▶ いいえ" : "いいえ",
				bx1 + bw / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);

			DrawBox(&painter, dx + 3, dy + dh - 30, dw - 6, 27, 0xFF222834u, 0, 0);
			DrawUiChipGuide(&painter, "[◀/▶] 切替  [A] 決定  [B] キャンセル",
				dx + 12, dy + dh - 17, dx + dw - 12, 0xFFE2EAF4u, 7, mALIGN_HCENTER, NULL, NULL);
		} else {
			/* RESULT celebration modal */
			const struct ScoutRarityVisual* rv = &sScoutRarityVisuals[(pkt->resultRarity < 4u) ? pkt->resultRarity : 0u];
			DrawBox(&painter, dx + 3, dy + 3, dw - 6, 38, 0xFFF6C038u, 0, 0);
			DrawLabelBold(ext, &painter, 11, 0xFF161A22u, "★ スカウト完了！ ★",
				dx + dw / 2, dy + 22, mALIGN_HCENTER | mALIGN_VCENTER);

			struct mImage* front = LoadCachedSprite(ext, POKE_SPRITE_FRONT, pkt->resultSpecies);
			if (front) {
				BlitUiSprite(ext->canvas, front, dx + 38, dy + 60);
			}
			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback,
				sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				pkt->resultSpecies, spBuf, sizeof(spBuf), "MON");

			DrawRoundedRectFill(&painter, dx + 118, dy + 66, 34, 20, 4, rv->badgeBg);
			DrawRoundedRectBorder(&painter, dx + 118, dy + 66, 34, 20, 4, rv->borderCol, 1);
			DrawLabelBold(ext, &painter, 8, rv->badgeFg, rv->label, dx + 135, dy + 76, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBoldFit(ext, &painter, 13, 9, 280, 0xFF161A22u, spName, dx + 160, dy + 76, mALIGN_LEFT | mALIGN_VCENTER);

			char destBuf[64];
			if (pkt->resultDest == 1u) {
				snprintf(destBuf, sizeof(destBuf), "Lv.50 で手持ちに加わりました！");
			} else if (pkt->resultDest == 2u) {
				snprintf(destBuf, sizeof(destBuf), "Lv.50 でPCボックス %u に送りました！", (unsigned) pkt->resultBoxId + 1u);
			} else {
				snprintf(destBuf, sizeof(destBuf), "スカウトが完了しました！");
			}
			DrawLabelBold(ext, &painter, 9, 0xFF1F6B58u, destBuf, dx + 118, dy + 110, mALIGN_LEFT | mALIGN_VCENTER);

			char balBuf[48];
			char balVal[24];
			FormatScoutYen(pkt->playerMoney, balVal, sizeof(balVal), true);
			snprintf(balBuf, sizeof(balBuf), "残りのお金：%s", balVal);
			DrawLabel(&painter, 9, 0xFF475569u, balBuf, dx + 118, dy + 138, mALIGN_LEFT | mALIGN_VCENTER);

			DrawBox(&painter, dx + 3, dy + dh - 30, dw - 6, 27, 0xFF222834u, 0, 0);
			DrawUiChipGuide(&painter, "[A/B] スカウト画面へ戻る",
				dx + 12, dy + dh - 17, dx + dw - 12, 0xFFE2EAF4u, 7, mALIGN_HCENTER, NULL, NULL);
		}
	}
}

/* =========================================================================
 * HPT9 v1 720x480 HD Party Screen Renderer (Field Emerald + Battle Stadium)
 * ========================================================================= */

/*
 * Composites a pixel-art sprite using exact integer nearest-neighbor scaling
 * (1x/2x), optional global opacity, and optional desaturated dimming for unseen
 * opponent preview slots.
 */
static void CompositeImageNearestScaledAlpha(
	struct mImage* dst, const struct mImage* src,
	int dstX, int dstY, int scale, float alpha, bool desaturate) {
	if (!dst || !src || scale <= 0 || alpha <= 0.0f) {
		return;
	}
	if (alpha > 1.0f) {
		alpha = 1.0f;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int pDstX = dstX * S;
	int pDstY = dstY * S;
	int pScale = scale * S;
	for (unsigned sy = 0; sy < src->height; ++sy) {
		for (unsigned sx = 0; sx < src->width; ++sx) {
			uint32_t sp = mImageGetPixel(src, sx, sy);
			uint32_t sa = (sp >> 24) & 0xFFu;
			if (sa == 0u) {
				continue;
			}
			uint32_t sr = (sp >> 16) & 0xFFu;
			uint32_t sg = (sp >> 8) & 0xFFu;
			uint32_t sb = sp & 0xFFu;
			if (desaturate) {
				uint32_t lum = (sr * 77u + sg * 150u + sb * 29u) >> 8;
				sr = (lum * 55u) / 100u;
				sg = (lum * 58u) / 100u;
				sb = (lum * 65u) / 100u;
			}
			uint32_t outA = (uint32_t) (sa * alpha + 0.5f);
			if (outA == 0u) {
				continue;
			}
			uint32_t sc = (outA << 24) | (sr << 16) | (sg << 8) | sb;
			int baseY = pDstY + (int) sy * pScale;
			int baseX = pDstX + (int) sx * pScale;
			for (int py = 0; py < pScale; ++py) {
				int y = baseY + py;
				if (y < 0 || y >= (int) dst->height) {
					continue;
				}
				for (int px = 0; px < pScale; ++px) {
					int x = baseX + px;
					if (x < 0 || x >= (int) dst->width) {
						continue;
					}
					uint32_t dp = mImageGetPixel(dst, (unsigned) x, (unsigned) y);
					mImageSetPixel(dst, (unsigned) x, (unsigned) y, mColorMixARGB8(sc, dp));
				}
			}
		}
	}
}

/*
 * Computes the tight non-transparent bounding box of a sprite so 32x32 icons
 * and 64x64 front sprites center cleanly without top/bottom whitespace drift.
 */
static void CompositeSpriteTrimmedCentered(
	struct mImage* dst, const struct mImage* src,
	int cx, int cy, int scale, float alpha, bool desaturate) {
	if (!dst || !src || scale <= 0) {
		return;
	}
	int minX = (int) src->width;
	int minY = (int) src->height;
	int maxX = -1;
	int maxY = -1;
	for (unsigned y = 0; y < src->height; ++y) {
		for (unsigned x = 0; x < src->width; ++x) {
			if (((mImageGetPixel(src, x, y) >> 24) & 0xFFu) != 0u) {
				if ((int) x < minX) minX = (int) x;
				if ((int) y < minY) minY = (int) y;
				if ((int) x > maxX) maxX = (int) x;
				if ((int) y > maxY) maxY = (int) y;
			}
		}
	}
	int trimCenterX = (maxX >= minX) ? ((minX + maxX + 1) * scale) / 2 : ((int) src->width * scale) / 2;
	int trimCenterY = (maxY >= minY) ? ((minY + maxY + 1) * scale) / 2 : ((int) src->height * scale) / 2;
	CompositeImageNearestScaledAlpha(dst, src, cx - trimCenterX, cy - trimCenterY, scale, alpha, desaturate);
}

static void DrawPartySegmentedHpBar(struct mPainter* p, int x, int y, int w, int h, float ratio, bool fainted) {
	DrawRoundedRectFill(p, x, y, w, h, 3, 0xFFD6E0DCu);
	DrawRoundedRectBorder(p, x, y, w, h, 3, 0xFF2D3734u, 1);
	if (!fainted && ratio > 0.0f) {
		if (ratio > 1.0f) ratio = 1.0f;
		int fw = (int) ((w - 2) * ratio + 0.5f);
		if (fw < 2) fw = 2;
		if (fw > w - 2) fw = w - 2;
		uint32_t col = (ratio <= 0.22f) ? 0xFFE03E44u : ((ratio <= 0.50f) ? 0xFFEAB226u : 0xFF22A876u);
		DrawRoundedRectFill(p, x + 1, y + 1, fw, h - 2, 2, col);
	}
	for (int seg = 1; seg <= 3; ++seg) {
		int tx = x + (w * seg) / 4;
		DrawBox(p, tx, y + 1, 1, h - 2, 0x70FFFFFFu, 0, 0);
	}
}

static void DrawPartySwshMoveCard(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	int x, int y, int w, int h,
	uint16_t moveId, const char* moveName, uint8_t typeId, uint8_t category,
	uint8_t ppCur, uint8_t ppMax,
	bool isBattle, bool isDoubles, uint8_t effPacked) {
	if (moveId == 0) {
		DrawRoundedRectFill(p, x, y, w, h, 7, 0xFFE8EEF0u);
		DrawRoundedRectBorder(p, x, y, w, h, 7, 0xFFB8C6C0u, 1);
		DrawLabel(p, 8, 0xFF7B8A84u, "---", x + w / 2, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		return;
	}

	uint8_t tIdx = (typeId < 21u) ? typeId : 10u;
	uint32_t tBg = sTypes[tIdx].bg;
	bool noPp = (ppCur == 0u);
	uint32_t washCol = TintColorTowardWhite(tBg, noPp ? 86u : 82u);
	uint32_t capBg = noPp ? 0xFF7F1D1Du : 0xFF161A22u;
	int splitTop = (w * 74) / 100;
	int slant = 12;

	DrawRoundedRectFill(p, x + 1, y + 2, w, h, 7, 0x450A0E14u);
	for (int row = 0; row < h; ++row) {
		int ins = RoundedCornerInset(row, h, 7);
		int lx = ins;
		int rx = w - 1 - ins;
		if (rx < lx) {
			continue;
		}
		int slashX = splitTop - (row * slant) / (h - 1);
		int edgeEnd = (6 < slashX) ? 6 : slashX;
		if (edgeEnd > lx) {
			DrawBox(p, x + lx, y + row, edgeEnd - lx, 1, tBg, 0, 0);
		}
		int bodyStart = (edgeEnd > lx) ? edgeEnd : lx;
		if (slashX > bodyStart) {
			DrawBox(p, x + bodyStart, y + row, slashX - bodyStart, 1, washCol, 0, 0);
		}
		if (rx >= slashX) {
			DrawBox(p, x + slashX, y + row, rx - slashX + 1, 1, capBg, 0, 0);
		}
		if (slashX >= lx && slashX <= rx) {
			DrawBox(p, x + slashX, y + row, 1, 1, 0xC8FFFFFFu, 0, 0);
		}
	}
	DrawRoundedRectBorder(p, x, y, w, h, 7, 0xD2161A22u, 1);

	/* Circular 24x24 type badge */
	DrawCircularTypeIconSized(ext, p, frameImg, tIdx, x + 9, y + (h - 24) / 2, 24);

	/* Auto-fit Bold Japanese move name */
	int textX = x + 37;
	int maxNameW = (splitTop - slant) - 40;
	if (maxNameW < 40) {
		maxNameW = 40;
	}
	DrawLabelBoldFit(ext, p, 9, 6, maxNameW, 0xFF1A201Eu, moveName, textX, y + 15, mALIGN_LEFT | mALIGN_VCENTER);

	/* Bottom sub-row: Battle effectiveness badge(s) + category icon */
	int subX = textX;
	if (isBattle) {
		uint8_t effL = effPacked & 0x0Fu;
		uint8_t effR = (effPacked >> 4) & 0x0Fu;
		if (!isDoubles) {
			if (effL != POKE_EFF_NONE && effL != POKE_EFF_NEUTRAL) {
				const char* lbl = NULL;
				uint32_t bcol = 0xFF4A76B2u;
				if (effL == POKE_EFF_QUAD) { lbl = "ばつぐん×4"; bcol = 0xFFC82428u; }
				else if (effL == POKE_EFF_SUPER) { lbl = "ばつぐん"; bcol = 0xFFE62845u; }
				else if (effL == POKE_EFF_HALF) { lbl = "いまひとつ"; bcol = 0xFF4A76B2u; }
				else if (effL == POKE_EFF_QUARTER) { lbl = "1/4"; bcol = 0xFF39557Au; }
				else if (effL == POKE_EFF_IMMUNE) { lbl = "こうかなし"; bcol = 0xFF374151u; }
				if (lbl) {
					int bw = TextWidthPxBold(ext, p, 6, lbl) + 10;
					DrawRoundedRectFill(p, subX, y + h - 18, bw, 13, 3, bcol);
					DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, lbl, subX + bw / 2, y + h - 11, mALIGN_HCENTER | mALIGN_VCENTER);
					subX += bw + 4;
				}
			}
		} else {
			/* Doubles: screen-based L/R matchup indicators (Left=high nibble effR/slot3, Right=low nibble effL/slot2). */
			static const struct { const char* s; uint32_t bg; } sDblEff[9] = {
				{ NULL, 0 },
				{ "無効", 0xFF374151u },
				{ "1/4",  0xFF39557Au },
				{ "半減", 0xFF4A76B2u },
				{ NULL, 0 },
				{ "×2",   0xFFE62845u },
				{ "×4",   0xFFC82428u },
				{ "×8",   0xFF9E1020u },
				{ "1/8",  0xFF2B4264u },
			};
			uint8_t effScreenL = effR;
			uint8_t effScreenR = effL;
			if (effScreenL < 9u && sDblEff[effScreenL].s) {
				char db[16];
				snprintf(db, sizeof(db), "左%s", sDblEff[effScreenL].s);
				int bw = TextWidthPxBold(ext, p, 6, db) + 8;
				DrawRoundedRectFill(p, subX, y + h - 18, bw, 13, 3, sDblEff[effScreenL].bg);
				DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, db, subX + bw / 2, y + h - 11, mALIGN_HCENTER | mALIGN_VCENTER);
				subX += bw + 3;
			}
			if (effScreenR < 9u && sDblEff[effScreenR].s) {
				char db[16];
				snprintf(db, sizeof(db), "右%s", sDblEff[effScreenR].s);
				int bw = TextWidthPxBold(ext, p, 6, db) + 8;
				DrawRoundedRectFill(p, subX, y + h - 18, bw, 13, 3, sDblEff[effScreenR].bg);
				DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, db, subX + bw / 2, y + h - 11, mALIGN_HCENTER | mALIGN_VCENTER);
				subX += bw + 3;
			}
		}
	}
	DrawCategoryIconSized(ext, p, frameImg, category, subX, y + h - 17, 18, 12);

	/* Right obsidian PP cap (no "PP" prefix) */
	char ppBuf[16];
	snprintf(ppBuf, sizeof(ppBuf), "%u/%u", (unsigned) ppCur, (unsigned) ppMax);
	int ppCx = x + splitTop + (w - splitTop) / 2 + 1;
	DrawLabelBoldFit(ext, p, 9, 7, w - splitTop - 4, 0xFFFFFFFFu, ppBuf, ppCx, y + h / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

static const char* PartyActionLabel(
	struct GBAPoketopiaExt* ext, uint8_t actionId, uint16_t fieldMoveId,
	char* buf, size_t bufSize) {
	switch (actionId) {
	case POKE_PARTY_ACT_SUMMARY:       return "つよさをみる";
	case POKE_PARTY_ACT_SWITCH_ORDER:  return "ならびかえ";
	case POKE_PARTY_ACT_SHIFT_IN:      return "交代する";
	case POKE_PARTY_ACT_SEND_OUT:      return "くりだす";
	case POKE_PARTY_ACT_ITEM:          return "もちもの";
	case POKE_PARTY_ACT_GIVE_ITEM:     return "もたせる";
	case POKE_PARTY_ACT_TAKE_ITEM:     return "あずかる";
	case POKE_PARTY_ACT_MOVE_ITEM:     return "うつす";
	case POKE_PARTY_ACT_MAIL:          return "メール";
	case POKE_PARTY_ACT_READ_MAIL:     return "メールをよむ";
	case POKE_PARTY_ACT_TAKE_MAIL:     return "メールをとる";
	case POKE_PARTY_ACT_CUSTOM_STATUS: return "能力編集 [ZL]";
	case POKE_PARTY_ACT_CUSTOM_MOVES:  return "わざ編集 [ZR]";
	case POKE_PARTY_ACT_CANCEL:        return "やめる";
	case POKE_PARTY_ACT_FIELD_MOVE: {
		const struct PoketopiaNameTable* mvTable = ext->assets ? &ext->assets->moveNames : NULL;
		return LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
			fieldMoveId, buf, bufSize, "わざ");
	}
	default:
		return "---";
	}
}

/*
 * Draws the 6-slot opponent reveal tracker across the top bar of the in-battle
 * HPT9 Party Screen, rendering a cobalt PAS micro-badge ONLY when the ROM packet
 * reports a revealed non-Illusion opponent passive (oppTracker[i].passiveAbility != 0).
 *
 * Params:
 *   ext      - Extension context providing fonts and cached species/UI sprites.
 *   p        - Initialized painter targeting frameImg.
 *   frameImg - Target 720x480 canvas image.
 *   pkt      - Validated HPT9 packet with oppTracker[] and oppTrackerCount.
 * Returns:
 *   None (void).
 * Preconditions:
 *   ext != NULL, p != NULL, frameImg != NULL, pkt != NULL.
 * Postconditions:
 *   Draws at most min(oppTrackerCount, 6) cards within x=160..708, y=6..50.
 * Edge cases:
 *   Conceals species/types/passive for blind or hidden-policy opponents strictly
 *   according to ROM-provided fields.
 */
static void DrawPartyBattleTopTracker(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaPartyUiPacket* pkt) {
	DrawBox(p, 0, 0, POKE_EXT_WIDTH, 58, 0xF8141820u, 0, 0);
	DrawBox(p, 0, 55, 210, 3, 0xFF1E9E76u, 0, 0);
	DrawBox(p, 210, 55, 14, 3, 0xFFF6C038u, 0, 0);
	DrawBox(p, 224, 55, POKE_EXT_WIDTH - 224, 3, 0xFFE62845u, 0, 0);

	struct mImage* emb = LoadUiSprite(ext, POKE_UI_EMBLEM_POKEMON);
	if (emb) {
		CompositeImageScaledAlpha(frameImg, emb, 10, 8, 24, 24, 1.0f);
	}
	const char* title = (pkt->flags & POKE_PARTY_FLAG_FORCED_SWITCH) ? "つぎのポケモン" : "交代えらび";
	DrawLabelBold(ext, p, 11, 0xFFFFFFFFu, title, 40, 20, mALIGN_LEFT | mALIGN_VCENTER);

	const char* sub = "相手6体（既出=活性）";
	if (pkt->oppTrackerMode == POKE_PARTY_OPP_TRAINER_BLIND) {
		sub = "相手（未登場=？）";
	} else if (pkt->oppTrackerMode == POKE_PARTY_OPP_WILD_1) {
		sub = "野生のポケモン";
	}
	DrawLabel(p, 7, 0xFFC4CED6u, sub, 12, 43, mALIGN_LEFT | mALIGN_VCENTER);

	/* 6-slot Opponent Reveal Tracker (x=160..708, y=6..50) */
	const int ox0 = 160;
	const int oy = 6;
	const int ow = 86;
	const int oh = 44;
	const int ogap = 6;

	for (unsigned i = 0; i < pkt->oppTrackerCount && i < 6u; ++i) {
		const struct PoketopiaPartyOppSlot* o = &pkt->oppTracker[i];
		int x = ox0 + (int) i * (ow + ogap);
		bool isActiveL = (o->state == POKE_PARTY_OPP_STATE_ACTIVE_LEFT);
		bool isActiveR = (o->state == POKE_PARTY_OPP_STATE_ACTIVE_RIGHT);
		bool isActive = isActiveL || isActiveR;
		bool isSeen = (o->state == POKE_PARTY_OPP_STATE_SEEN_BENCH);
		bool isFainted = (o->state == POKE_PARTY_OPP_STATE_FAINTED);
		bool isBlind = (o->state == POKE_PARTY_OPP_STATE_UNSEEN_BLIND);
		bool isUnseenPrev = (o->state == POKE_PARTY_OPP_STATE_UNSEEN_PREVIEW);

		uint32_t bg = 0xDC1A1E26u;
		uint32_t bd = 0xB4424A56u;
		int bw = 1;
		if (isActive) {
			bg = 0xFF381822u; bd = 0xFFF6C038u; bw = 2;
		} else if (isSeen) {
			bg = 0xFF222A36u; bd = 0xFF1E9E76u; bw = 2;
		} else if (isFainted) {
			bg = 0xEB221E22u; bd = 0xDC8C383Cu; bw = 1;
		}
		DrawRoundedRectFill(p, x, oy, ow, oh, 6, bg);
		DrawRoundedRectBorder(p, x, oy, ow, oh, 6, bd, bw);

		/* Left icon socket */
		if (isBlind || o->species == 0) {
			DrawPartyBallIcon(ext, p, frameImg, 1u, x + 14, oy + 15, 0.55f);
		} else {
			uint16_t spId = o->species;
			if (isUnseenPrev) {
				if (o->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN) {
					spId = POKE_SPECIES_ARCEUS_NORMAL;
				} else if (o->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY) {
					spId = POKE_SPECIES_SILVALLY_NORMAL;
				}
			}
			struct mImage* ico = LoadCachedSprite(ext, POKE_SPRITE_ICON, spId);
			if (ico) {
				float alpha = isActive || isSeen ? 1.0f : (isFainted ? 0.35f : 0.34f);
				CompositeSpriteTrimmedCentered(frameImg, ico, x + 21, oy + oh / 2, 1, alpha, isUnseenPrev);
			}
			if (isFainted) {
				DrawThickSegmentArgb(frameImg, (float) (x + 11), (float) (oy + 12), (float) (x + 31), (float) (oy + 32), 0xEBE64048u, true);
				DrawThickSegmentArgb(frameImg, (float) (x + 31), (float) (oy + 12), (float) (x + 11), (float) (oy + 32), 0xEBE64048u, true);
			}
		}

		/* Cobalt PAS micro-badge ONLY when ROM confirmed revealed & non-Illusion opponent passive. */
		if (o->passiveAbility != 0u) {
			DrawRoundedRectFill(p, x + 2, oy + 28, 22, 11, 2, 0xFF1D4ED8u);
			DrawRoundedRectBorder(p, x + 2, oy + 28, 22, 11, 2, 0xFF93C5FDu, 1);
			DrawLabelBold(ext, p, 5, 0xFFFFFFFFu, "PAS", x + 13, oy + 33, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Right upper: public type icons or '?' when hidden/blind */
		int tx = x + 42;
		if (isBlind || (isUnseenPrev && o->typeDisplayPolicy == POKE_TYPE_DISPLAY_HIDDEN)) {
			DrawRoundedRectFill(p, tx, oy + 6, 22, 14, 4, 0xFF3A4452u);
			DrawLabelBold(ext, p, 7, 0xFFE2E8F0u, "？", tx + 11, oy + 13, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (o->type1 > 0 && o->type1 < 21u) {
			float tAlpha = (isActive || isSeen) ? 1.0f : 0.38f;
			struct mImage* t1 = LoadUiSprite(ext, (enum PoketopiaUiAssetId) (POKE_UI_TYPE_SM_BASE + (o->type1 - 1u)));
			if (t1) {
				CompositeImageScaledAlpha(frameImg, t1, tx, oy + 6, 15, 15, tAlpha);
			} else {
				DrawBox(p, tx, oy + 7, 13, 13, sTypes[o->type1].bg, 0xFF161A22u, 1);
			}
			tx += 17;
			if (o->type2 > 0 && o->type2 < 21u && o->type2 != o->type1
			 && !(isUnseenPrev && o->typeDisplayPolicy == POKE_TYPE_DISPLAY_BASE_ONLY)) {
				struct mImage* t2 = LoadUiSprite(ext, (enum PoketopiaUiAssetId) (POKE_UI_TYPE_SM_BASE + (o->type2 - 1u)));
				if (t2) {
					CompositeImageScaledAlpha(frameImg, t2, tx, oy + 6, 15, 15, tAlpha);
				} else {
					DrawBox(p, tx, oy + 7, 13, 13, sTypes[o->type2].bg, 0xFF161A22u, 1);
				}
			}
		}

		/* Right lower: reveal / active / fainted badge
		 * Screen-based L/R in Doubles: ACTIVE_RIGHT (B_POSITION_OPPONENT_RIGHT, X=152) = 出場L,
		 * ACTIVE_LEFT (B_POSITION_OPPONENT_LEFT, X=200) = 出場R. */
		if (isActive) {
			const char* atxt = pkt->isDoubles ? (isActiveR ? "出場L" : "出場R") : "出場中";
			DrawRoundedRectFill(p, x + 41, oy + 24, 39, 13, 3, 0xFFE62845u);
			DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, atxt, x + 60, oy + 30, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (isFainted) {
			DrawRoundedRectFill(p, x + 41, oy + 24, 38, 13, 3, 0xFF782A2Eu);
			DrawLabelBold(ext, p, 6, 0xFFFFD2D2u, "ひんし", x + 60, oy + 30, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (isSeen && (o->revealFlags & POKE_PARTY_OPP_MEGA_REVEALED)) {
			DrawRoundedRectFill(p, x + 41, oy + 24, 26, 13, 3, 0xFFD6486Cu);
			DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, "メガ", x + 54, oy + 30, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawGimmickIconSized(ext, p, frameImg, 1u, x + ow - 17, oy + 23, 15);
		} else if (isSeen && (o->revealFlags & POKE_PARTY_OPP_TYPE_FORM_REVEALED)) {
			DrawRoundedRectFill(p, x + 41, oy + 24, 40, 13, 3, 0xFFC65C90u);
			DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, "型判明", x + 61, oy + 30, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (isSeen && (o->revealFlags & POKE_PARTY_OPP_TERA_REVEALED)) {
			DrawRoundedRectFill(p, x + 41, oy + 24, 26, 13, 3, 0xFF288FA6u);
			DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, "テラス", x + 54, oy + 30, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawGimmickIconSized(ext, p, frameImg, 5u, x + ow - 17, oy + 23, 15);
		} else if (isSeen) {
			DrawRoundedRectFill(p, x + 41, oy + 24, 36, 13, 3, 0xFF1E7E60u);
			DrawLabelBold(ext, p, 6, 0xFFFFFFFFu, "既出", x + 59, oy + 30, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (isBlind) {
			DrawLabel(p, 6, 0xFF8C9AA8u, "未判明", x + 43, oy + 30, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabel(p, 6, 0xFF848E9Au, "未登場", x + 43, oy + 30, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Subtle non-numeric HP bar along bottom edge for active/seen opponents */
		if ((isActive || isSeen) && o->hpFrac > 0) {
			float frac = (float) o->hpFrac / 255.0f;
			int barW = ow - 12;
			int fillW = (int) (barW * frac + 0.5f);
			if (fillW < 2) fillW = 2;
			uint32_t barCol = (frac <= 0.22f) ? 0xFFE62845u : ((frac <= 0.50f) ? 0xFFF6C038u : 0xFF22A876u);
			DrawBox(p, x + 6, oy + oh - 4, barW, 2, 0xFF0E1218u, 0, 0);
			DrawBox(p, x + 6, oy + oh - 4, fillW, 2, barCol, 0, 0);
		}
	}
}

/*
 * Renders the 720x480 HD Party Screen (HPT9 v1) for both Field and In-Battle
 * modes, displaying BAL/BONUS/PAS pills and the focused mon's cobalt passive
 * ability row whenever focus.passiveAbility != 0.
 *
 * Params:
 *   ext - Extension context containing partyUiPacket, fonts, assets, and canvas.
 * Returns:
 *   None (void).
 * Preconditions:
 *   ext != NULL and ext->partyUiPacket contains a validated HPT9 packet.
 * Postconditions:
 *   ext->canvas holds the rendered 720x480 party screen without overlapping moves
 *   or stats; preserves vanilla single-row ability box when passiveAbility == 0.
 * Edge cases:
 *   Returns cleanly if canvas creation fails; skips passive display for Eggs.
 */
static void RenderPartyUiOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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

	const struct PoketopiaPartyUiPacket* pkt = &ext->partyUiPacket;
	bool isBattle = (pkt->mode == POKE_PARTY_MODE_IN_BATTLE);
	const struct PoketopiaNameTable* spTable = ext->assets ? &ext->assets->speciesNames : NULL;
	const struct PoketopiaNameTable* itTable = ext->assets ? &ext->assets->itemNames : NULL;
	const struct PoketopiaNameTable* abTable = ext->assets ? &ext->assets->abilityNames : NULL;
	const struct PoketopiaNameTable* mvTable = ext->assets ? &ext->assets->moveNames : NULL;

	/* =====================================================================
	 * 1. Backdrop & Top Header (Field Emerald vs In-Battle Stadium Tracker)
	 * ===================================================================== */
	if (isBattle) {
		DrawStadiumScreenBackdrop(ext, &painter, ext->canvas);
		DrawPartyBattleTopTracker(ext, &painter, ext->canvas, pkt);
	} else {
		/* Classic Emerald HD Backdrop (#3A8B70 with subtle #348168 stripes) */
		DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xFF3A8B70u, 0, 0);
		for (int sy = 0; sy < (int) POKE_EXT_HEIGHT; sy += 16) {
			DrawBox(&painter, 0, sy, POKE_EXT_WIDTH, 7, 0xFF348168u, 0, 0);
		}
		struct mImage* wm = LoadUiSprite(ext, POKE_UI_WATERMARK_BALL);
		if (wm) {
			CompositeImageScaledAlpha(ext->canvas, wm, POKE_EXT_WIDTH - 190, POKE_EXT_HEIGHT - 210, 220, 220, 0.14f);
		}
		/* Deep Pine Header (#1F6B58 + #62B48B trim) */
		DrawBox(&painter, 0, 0, POKE_EXT_WIDTH, 38, 0xFF1F6B58u, 0, 0);
		DrawBox(&painter, 0, 35, POKE_EXT_WIDTH, 3, 0xFF62B48Bu, 0, 0);
		DrawBox(&painter, 0, 38, POKE_EXT_WIDTH, 1, 0xFF123E32u, 0, 0);
		struct mImage* emb = LoadUiSprite(ext, POKE_UI_EMBLEM_POKEMON);
		if (emb) {
			CompositeImageScaledAlpha(ext->canvas, emb, 10, 6, 26, 26, 1.0f);
		}
		DrawLabelBold(ext, &painter, 12, 0xFFFFFFFFu, "てもち", 44, 19, mALIGN_LEFT | mALIGN_VCENTER);
		if ((pkt->balanceModeMask & POKE_BALANCE_MASK_VISIBLE_PILLS) != 0u) {
			// Open header span between "てもち" (~96px) and right-aligned status (~550..706).
			DrawBalanceModePills(ext, &painter, pkt->balanceModeMask, 114, 10, 18, 140, false, 1.0f);
		}
		char hdrRight[48];
		snprintf(hdrRight, sizeof(hdrRight), "%u / 6　・　%s",
			(unsigned) pkt->partyCount,
			(pkt->subState == POKE_PARTY_SUB_REORDER) ? "ならびかえ中" : "フィールド");
		DrawLabelBold(ext, &painter, 9, 0xFFE6F5EEu, hdrRight, POKE_EXT_WIDTH - 14, 19, mALIGN_RIGHT | mALIGN_VCENTER);
	}

	/* =====================================================================
	 * 2. Left Column: 6 Equal Horizontal Party Slot Cards
	 * ===================================================================== */
	int lx = 12;
	int ly = isBattle ? 64 : 48;
	int lw = isBattle ? 286 : 276;
	int lh = isBattle ? 58 : 61;
	int gap = 6;

	for (unsigned i = 0; i < 6u; ++i) {
		int cy = ly + (int) i * (lh + gap);
		if (i >= pkt->partyCount || pkt->partySlots[i].species == 0) {
			uint32_t emptyBg = isBattle ? 0x661C222Eu : 0x552A6F58u;
			uint32_t emptyBd = isBattle ? 0x80344052u : 0x8062B48Bu;
			DrawRoundedRectFill(&painter, lx, cy, lw, lh, 7, emptyBg);
			DrawRoundedRectBorder(&painter, lx, cy, lw, lh, 7, emptyBd, 1);
			continue;
		}

		const struct PoketopiaPartySlot* sl = &pkt->partySlots[i];
		bool isEgg = (sl->slotFlags & POKE_PARTY_SLOT_EGG) != 0;
		bool faint = (sl->slotFlags & POKE_PARTY_SLOT_FAINTED) != 0;
		bool onFieldL = (sl->slotFlags & POKE_PARTY_SLOT_ON_FIELD_LEFT) != 0;
		bool onFieldR = (sl->slotFlags & POKE_PARTY_SLOT_ON_FIELD_RIGHT) != 0;
		bool onField = onFieldL || onFieldR;
		bool focused = (pkt->cursorSlot == i);
		bool reorderSrc = (pkt->subState == POKE_PARTY_SUB_REORDER && pkt->reorderSrcSlot == i);
		int ox = focused ? 4 : 0;

		uint32_t bg = isBattle ? 0xFFF5F8FCu : 0xFFF4FAF6u;
		uint32_t bd = isBattle ? 0xDC161A22u : 0xFF8EB2A2u;
		int bw = 1;
		if (focused) {
			bg = 0xFFFFFAE8u; bd = 0xFFF06824u; bw = 2;
		} else if (reorderSrc) {
			bg = 0xFFFFF3C4u; bd = 0xFFF6C038u; bw = 2;
		} else if (faint) {
			bg = isBattle ? 0xE63A424Cu : 0xEBD6DEDAu;
		} else if (onField) {
			bd = 0xFF1E9E76u; bw = 2;
		}

		DrawRoundedRectFill(&painter, lx + ox + 1, cy + 2, lw, lh, 7, 0x44122620u);
		DrawRoundedRectFill(&painter, lx + ox, cy, lw, lh, 7, bg);
		DrawRoundedRectBorder(&painter, lx + ox, cy, lw, lh, 7, bd, bw);
		if (focused) {
			DrawBox(&painter, lx + ox + 2, cy + 5, 4, lh - 10, 0xFFF06824u, 0, 0);
		} else if (reorderSrc) {
			DrawBox(&painter, lx + ox + 2, cy + 5, 4, lh - 10, 0xFFF6C038u, 0, 0);
		}

		/* Real 32x32 species icon (1x nearest-neighbor) */
		struct mImage* ico = LoadCachedSprite(ext, POKE_SPRITE_ICON, sl->species);
		if (ico) {
			CompositeSpriteTrimmedCentered(ext->canvas, ico, lx + ox + 29, cy + lh / 2, 1, faint ? 0.45f : 1.0f, false);
		}
		/* Pokeball sprite in Field mode */
		if (!isBattle) {
			struct mImage* ballImg = LoadCachedSprite(ext, POKE_SPRITE_BALL, sl->pokeball);
			if (ballImg) {
				CompositeImageAlpha(ext->canvas, ballImg, lx + ox + 7, cy + lh - 18, faint ? 0.65f : 1.0f);
			}
		}

		int nx = lx + ox + 52;
		char spBuf[32];
		const char* spName = isEgg ? "タマゴ"
			: LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				sl->species, spBuf, sizeof(spBuf), "MON");
		uint32_t nameCol = faint ? (isBattle ? 0xFFD2D7DCu : 0xFF697370u) : 0xFF18201Eu;
		DrawLabelBoldFit(ext, &painter, 10, 7, 138, nameCol, spName, nx, cy + 15, mALIGN_LEFT | mALIGN_VCENTER);

		/* Gender icon right after name */
		if (!isEgg && (sl->gender == 1u || sl->gender == 2u)) {
			int nw = TextWidthPxBold(ext, &painter, 10, spName);
			if (nw > 138) nw = 138;
			enum PoketopiaUiAssetId gid = (sl->gender == 1u) ? POKE_UI_ICON_GENDER_M : POKE_UI_ICON_GENDER_F;
			struct mImage* gImg = LoadUiSprite(ext, gid);
			if (gImg) {
				CompositeImageScaledAlpha(ext->canvas, gImg, nx + nw + 4, cy + 10, 11, 11, 1.0f);
			}
		}

		/* Top-right: On-field / Reorder badge or Lv */
		if (reorderSrc) {
			DrawRoundedRectFill(&painter, lx + ox + lw - 48, cy + 7, 40, 15, 3, 0xFFC57B00u);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "移動元", lx + ox + lw - 28, cy + 14, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (onField) {
			const char* ftxt = pkt->isDoubles ? (onFieldL ? "出場L" : "出場R") : "出場中";
			DrawRoundedRectFill(&painter, lx + ox + lw - 48, cy + 7, 40, 15, 3, 0xFF1E9E76u);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, ftxt, lx + ox + lw - 28, cy + 14, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (!isEgg) {
			char lvBuf[16];
			snprintf(lvBuf, sizeof(lvBuf), "Lv%u", (unsigned) sl->level);
			uint32_t lvCol = faint ? (isBattle ? 0xFFC8D0D8u : 0xFF7B8782u) : 0xFF566A62u;
			DrawLabelBold(ext, &painter, 8, lvCol, lvBuf, lx + ox + lw - 10, cy + 15, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* HP bar + HP/MaxHP */
		if (!isEgg) {
			float hpRatio = (sl->maxHp > 0) ? ((float) sl->hp / (float) sl->maxHp) : 0.0f;
			DrawPartySegmentedHpBar(&painter, nx, cy + 29, 130, 8, hpRatio, faint);
			char hpBuf[24];
			snprintf(hpBuf, sizeof(hpBuf), "%u/%u", (unsigned) sl->hp, (unsigned) sl->maxHp);
			uint32_t hpCol = faint ? (isBattle ? 0xFFFFA8A8u : 0xFFA53232u) : 0xFF24302Cu;
			DrawLabelBold(ext, &painter, 8, hpCol, hpBuf, nx + 136, cy + 33, mALIGN_LEFT | mALIGN_VCENTER);

			/* Bottom row: small type icons + status/fainted badge + non-overlapping hold icon */
			int tx = nx;
			if (sl->type1 >= 1u && sl->type1 <= 20u) {
				struct mImage* t1 = LoadUiSprite(ext, (enum PoketopiaUiAssetId) (POKE_UI_TYPE_SM_BASE + (sl->type1 - 1u)));
				if (t1) CompositeImageScaledAlpha(ext->canvas, t1, tx, cy + 41, 14, 14, faint ? 0.5f : 1.0f);
				tx += 17;
			}
			if (sl->type2 >= 1u && sl->type2 <= 20u && sl->type2 != sl->type1) {
				struct mImage* t2 = LoadUiSprite(ext, (enum PoketopiaUiAssetId) (POKE_UI_TYPE_SM_BASE + (sl->type2 - 1u)));
				if (t2) CompositeImageScaledAlpha(ext->canvas, t2, tx, cy + 41, 14, 14, faint ? 0.5f : 1.0f);
				tx += 17;
			}

			if (faint) {
				DrawRoundedRectFill(&painter, tx + 4, cy + 41, 36, 13, 3, 0xFFB83C3Eu);
				DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "ひんし", tx + 22, cy + 47, mALIGN_HCENTER | mALIGN_VCENTER);
			} else if (sl->statusAilment != POKE_BATTLE_STATUS_NONE) {
				uint32_t sbg = 0;
				const char* slbl = BattleUiStatusShort(sl->statusAilment, &sbg);
				if (slbl) {
					int sw = TextWidthPxBold(ext, &painter, 6, slbl) + 10;
					DrawRoundedRectFill(&painter, tx + 4, cy + 41, sw, 13, 3, sbg);
					DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, slbl, tx + 4 + sw / 2, cy + 47, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			}

			if (sl->heldItem != 0) {
				struct mImage* holdImg = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);
				if (holdImg) {
					CompositeImageNearestScaledAlpha(ext->canvas, holdImg, lx + ox + lw - 24, cy + lh - 20, 2, faint ? 0.65f : 1.0f, false);
				}
			}
		} else {
			DrawLabel(&painter, 8, 0xFF60726Bu, "タマゴ（孵化待ち）", nx, cy + 36, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}

	/* =====================================================================
	 * 3. Right Column: Live Detail / Switch Preview Pane
	 * ===================================================================== */
	int rx = isBattle ? 308 : 300;
	int ry = isBattle ? 64 : 48;
	int rw = isBattle ? 400 : 408;
	int rh = isBattle ? 378 : 396;
	DrawRoundedRectFill(&painter, rx + 2, ry + 3, rw, rh, 9, 0x4510201Cu);
	DrawRoundedRectFill(&painter, rx, ry, rw, rh, 9, isBattle ? 0xFFF7FAFCu : 0xFFFFFFFFu);
	DrawRoundedRectBorder(&painter, rx, ry, rw, rh, 9, isBattle ? 0xFF161A22u : 0xFF1F6B58u, 2);
	if (isBattle) {
		DrawBox(&painter, rx + 2, ry + 2, 258, 4, 0xFF1E9E76u, 0, 0);
		DrawBox(&painter, rx + 260, ry + 2, rw - 262, 4, 0xFFE62845u, 0, 0);
		if ((pkt->balanceModeMask & POKE_BALANCE_MASK_VISIBLE_PILLS) != 0u) {
			// Align mode pills flush-right opposite "交代プレビュー" (x=450..542) inside the 146px open gap.
			DrawBalanceModePills(ext, &painter, pkt->balanceModeMask, rx + rw - 14, ry + 14, 16, 146, true, 1.0f);
		}
	} else {
		DrawBox(&painter, rx + 2, ry + 2, rw - 4, 4, 0xFF1F6B58u, 0, 0);
	}

	const struct PoketopiaPartyFocusDetail* fd = &pkt->focus;
	if (fd->species == 0) {
		DrawLabelBold(ext, &painter, 10, 0xFF64748Bu, "ポケモンがいません", rx + rw / 2, ry + rh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (fd->isEgg) {
		struct mImage* ped = LoadUiSprite(ext, POKE_UI_MON_PEDESTAL);
		if (ped) {
			CompositeImageScaledAlpha(ext->canvas, ped, rx + rw / 2 - 54, ry + 86, 108, 108, 1.0f);
		}
		struct mImage* front = LoadCachedSprite(ext, POKE_SPRITE_FRONT, fd->species);
		if (front) {
			CompositeSpriteTrimmedCentered(ext->canvas, front, rx + rw / 2, ry + 128, 2, 1.0f, false);
		}
		DrawLabelBold(ext, &painter, 14, 0xFF202826u, "ポケモンのタマゴ", rx + rw / 2, ry + 224, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabel(&painter, 9, 0xFF60726Bu, "バトルには 出せません", rx + rw / 2, ry + 252, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		/* Pedestal + 2x Nearest-Neighbor Real 64x64 Front Sprite (128x128) */
		struct mImage* ped = LoadUiSprite(ext, POKE_UI_MON_PEDESTAL);
		if (ped) {
			CompositeImageScaledAlpha(ext->canvas, ped, rx + 18, ry + (isBattle ? 50 : 54), 108, 108, 1.0f);
		}
		struct mImage* front = LoadCachedSprite(ext, POKE_SPRITE_FRONT, fd->species);
		if (front) {
			CompositeSpriteTrimmedCentered(ext->canvas, front, rx + 74, ry + (isBattle ? 88 : 92), 2, 1.0f, false);
		}
		if (fd->isShiny) {
			DrawEditorMicroIcon(ext, &painter, ext->canvas, POKE_UI_ICON_SHINY, rx + 114, ry + 20, 0xFFF6C038u, "*");
		}

		/* Header info block */
		int ix = rx + 142;
		char spBuf[32], abBuf[32], itBuf[32];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			fd->species, spBuf, sizeof(spBuf), "MON");
		const char* abName = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
			fd->ability, abBuf, sizeof(abBuf), "特性");
		const char* itName = (fd->heldItem != 0)
			? LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
				fd->heldItem, itBuf, sizeof(itBuf), "道具")
			: "なし";

		int nameY = isBattle ? (ry + 44) : (ry + 30);
		if (isBattle) {
			DrawRoundedRectFill(&painter, ix, ry + 14, 92, 16, 4, 0xFF161A22u);
			DrawLabelBold(ext, &painter, 7, 0xFFF6C038u, "交代プレビュー", ix + 46, ry + 22, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			struct mImage* ballImg = LoadCachedSprite(ext, POKE_SPRITE_BALL, fd->pokeball);
			if (ballImg) {
				BlitUiSprite(ext->canvas, ballImg, ix, ry + 22);
			}
		}

		int spDrawX = isBattle ? ix : (ix + 20);
		DrawLabelBoldFit(ext, &painter, 14, 10, 175, 0xFF18201Eu, spName, spDrawX, nameY, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->cursorSlot < pkt->partyCount) {
			char lvBuf[16];
			snprintf(lvBuf, sizeof(lvBuf), "Lv%u", (unsigned) pkt->partySlots[pkt->cursorSlot].level);
			DrawLabelBold(ext, &painter, 10, 0xFF4A625Au, lvBuf, rx + rw - 16, nameY, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Type capsules + Tera badge */
		int typeY = isBattle ? (ry + 62) : (ry + 52);
		int tx = ix;
		if (pkt->cursorSlot < pkt->partyCount) {
			uint8_t t1 = pkt->partySlots[pkt->cursorSlot].type1;
			uint8_t t2 = pkt->partySlots[pkt->cursorSlot].type2;
			if (t1 >= 1u && t1 <= 20u) {
				DrawEditorTypeCapsule(ext, &painter, ext->canvas, tx, typeY, 80, t1);
				tx += 85;
			}
			if (t2 >= 1u && t2 <= 20u && t2 != t1) {
				DrawEditorTypeCapsule(ext, &painter, ext->canvas, tx, typeY, 80, t2);
				tx += 85;
			}
		}
		if (fd->teraType >= 1u && fd->teraType <= 20u && fd->teraType != 10u) {
			DrawGimmickIconSized(ext, &painter, ext->canvas, 5u, tx + 2, typeY + 1, 18);
			DrawEditorSmallTypeIcon(ext, &painter, ext->canvas, fd->teraType, tx + 22, typeY + 1);
		}

		/* Ability (& optional Passive) + Held Item boxes */
		bool hasPassive = (fd->passiveAbility != 0u);
		int abY = isBattle ? (hasPassive ? (ry + 84) : (ry + 88)) : (hasPassive ? (ry + 78) : (ry + 80));
		int abH = hasPassive ? (isBattle ? 34 : 36) : 27;
		int itY = isBattle ? (hasPassive ? (ry + 121) : (ry + 120)) : (hasPassive ? (ry + 118) : (ry + 116));
		int itH = hasPassive ? 28 : 30;
		uint32_t boxBg = isBattle ? 0xFFE8EEF4u : 0xFFEFF7F1u;
		uint32_t boxBd = isBattle ? 0xFFB4C0CCu : 0xFFA7C7B7u;

		DrawRoundedRectFill(&painter, ix, abY, rx + rw - 14 - ix, abH, 5, boxBg);
		DrawRoundedRectBorder(&painter, ix, abY, rx + rw - 14 - ix, abH, 5, boxBd, 1);
		if (hasPassive) {
			char pasBuf[32], progBuf[24];
			bool pasUnlocked = true;
			const char* pasName = LookupName(abTable, sAbilityNamesFallback,
				sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
				fd->passiveAbility, pasBuf, sizeof(pasBuf), "特性");
			FormatPassiveProgressTag(fd->passiveFlags, fd->passiveExp, fd->passiveExpReq,
				progBuf, sizeof(progBuf), &pasUnlocked);
			int pasRowY = isBattle ? (abY + 25) : (abY + 26);
			int pasBadgeH = isBattle ? 13 : 14;
			int boxRight = rx + rw - 14;
			DrawLabelBold(ext, &painter, 7, 0xFF566C64u, "とくせい", ix + 8, abY + 9, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabelBoldFit(ext, &painter, 8, 6, boxRight - (ix + 64), 0xFF18201Eu, abName, ix + 60, abY + 9, mALIGN_LEFT | mALIGN_VCENTER);
			DrawRoundedRectFill(&painter, ix + 6, pasRowY - pasBadgeH / 2, 48, pasBadgeH, 3, pasUnlocked ? 0xFF1D4ED8u : 0xFF64748Bu);
			DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, pasUnlocked ? "パッシブ" : "未解放", ix + 30, pasRowY, mALIGN_HCENTER | mALIGN_VCENTER);
			int pasNameW = boxRight - (ix + 64) - ((progBuf[0] != '\0') ? 70 : 0);
			DrawLabelBoldFit(ext, &painter, 8, 6, pasNameW > 40 ? pasNameW : 40, pasUnlocked ? 0xFF1E3A8Au : 0xFF475569u, pasName, ix + 60, pasRowY, mALIGN_LEFT | mALIGN_VCENTER);
			if (progBuf[0] != '\0') {
				DrawRoundedRectFill(&painter, boxRight - 66, pasRowY - pasBadgeH / 2, 62, pasBadgeH, 3, pasUnlocked ? 0xFF1E9E76u : 0xFF475569u);
				DrawLabelBoldFit(ext, &painter, 6, 5, 58, 0xFFFFFFFFu, progBuf, boxRight - 35, pasRowY, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		} else {
			DrawLabelBold(ext, &painter, 7, 0xFF566C64u, "とくせい", ix + 8, abY + 14, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabelBoldFit(ext, &painter, 9, 7, rx + rw - 14 - (ix + 64), 0xFF18201Eu, abName, ix + 60, abY + 14, mALIGN_LEFT | mALIGN_VCENTER);
		}

		DrawRoundedRectFill(&painter, ix, itY, rx + rw - 14 - ix, itH, 5, boxBg);
		DrawRoundedRectBorder(&painter, ix, itY, rx + rw - 14 - ix, itH, 5, boxBd, 1);
		if (fd->heldItem != 0) {
			struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, fd->heldItem);
			if (itemImg) {
				BlitUiSprite(ext->canvas, itemImg, ix + 5, itY + (itH - 24) / 2);
			}
			DrawLabelBoldFit(ext, &painter, 9, 7, rx + rw - 14 - (ix + 38), 0xFF18201Eu, itName, ix + 34, itY + itH / 2, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabel(&painter, 8, 0xFF6B7B74u, "もちもの：なし", ix + 10, itY + itH / 2, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Moves Section (2x2 SwSh slanted two-zone cards) */
		int mvHdrY = isBattle ? (ry + 162) : (ry + 166);
		const char* mvHdr = isBattle ? "わざ（場に出ている相手の公開タイプ相性）" : "おぼえているわざ";
		DrawLabelBold(ext, &painter, 8, 0xFF425A52u, mvHdr, rx + 16, mvHdrY, mALIGN_LEFT | mALIGN_VCENTER);

		int mw = isBattle ? 182 : 186;
		int mh = isBattle ? 46 : 48;
		int mgx = 8;
		int mgy = isBattle ? 7 : 8;
		int mx0 = rx + 14;
		int my0 = mvHdrY + 12;
		for (unsigned m = 0; m < 4u; ++m) {
			char mvBuf[32];
			const char* mvName = (fd->moves[m] != 0)
				? LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
					fd->moves[m], mvBuf, sizeof(mvBuf), "わざ")
				: "---";
			int cx = mx0 + (int) (m % 2u) * (mw + mgx);
			int cy = my0 + (int) (m / 2u) * (mh + mgy);
			DrawPartySwshMoveCard(
				ext, &painter, ext->canvas, cx, cy, mw, mh,
				fd->moves[m], mvName, fd->moveTypes[m], fd->moveCategories[m],
				fd->movePp[m], fd->moveMaxPp[m],
				isBattle, (pkt->isDoubles != 0), fd->moveEffVsOpp[m]);
		}

		/* 6-Stat Mini Bar Strip with Nature Up/Down & Battle Speed Highlight */
		int stY = isBattle ? (ry + 286) : (ry + 334);
		int stH = isBattle ? 44 : 48;
		if (!isBattle) {
			uint8_t natIdx = (fd->nature < 25u) ? fd->nature : 0u;
			char stHdr[64];
			snprintf(stHdr, sizeof(stHdr), "のうりょく実数値（%s）", sNatures[natIdx].name);
			DrawLabelBold(ext, &painter, 8, 0xFF425A52u, stHdr, rx + 16, ry + 320, mALIGN_LEFT | mALIGN_VCENTER);
		}
		static const char* const sStatKeys[6] = { "H", "A", "B", "C", "D", "S" };
		uint8_t natIdx = (fd->nature < 25u) ? fd->nature : 0u;
		uint8_t upStat = sNatures[natIdx].upStat;
		uint8_t dnStat = sNatures[natIdx].downStat;
		int stGap = 5;
		int stW = (rw - 28 - stGap * 5) / 6;
		for (unsigned st = 0; st < 6u; ++st) {
			int bx = rx + 14 + (int) st * (stW + stGap);
			bool hlSpeed = (isBattle && st == 5u);
			uint32_t sBg = hlSpeed ? 0xFFFFF8DFu : 0xFFEFF7F1u;
			uint32_t sBd = hlSpeed ? 0xFFF06824u : 0xFFA7C7B7u;
			DrawRoundedRectFill(&painter, bx, stY, stW, stH, 5, sBg);
			DrawRoundedRectBorder(&painter, bx, stY, stW, stH, 5, sBd, hlSpeed ? 2 : 1);

			uint32_t kCol = 0xFF60726Bu;
			if (st > 0 && st == upStat) kCol = 0xFFD94A2Eu;
			else if (st > 0 && st == dnStat) kCol = 0xFF3474C8u;
			else if (hlSpeed) kCol = 0xFFC44E18u;

			DrawLabelBold(ext, &painter, 8, kCol, sStatKeys[st], bx + stW / 2, stY + 10, mALIGN_HCENTER | mALIGN_VCENTER);
			char vBuf[12];
			snprintf(vBuf, sizeof(vBuf), "%u", (unsigned) fd->stats[st]);
			DrawLabelBold(ext, &painter, 10, 0xFF1E2623u, vBuf, bx + stW / 2, stY + 25, mALIGN_HCENTER | mALIGN_VCENTER);

			float ratio = (float) fd->stats[st] / 210.0f;
			if (ratio > 1.0f) ratio = 1.0f;
			int barW = stW - 10;
			int fw = (int) (barW * ratio + 0.5f);
			if (fw < 3) fw = 3;
			uint32_t fCol = hlSpeed ? 0xFFF06824u : (isBattle ? 0xFF1E9E76u : 0xFF217A63u);
			DrawRoundedRectFill(&painter, bx + 5, stY + stH - 8, barW, 4, 2, 0xFFD2E0DAu);
			DrawRoundedRectFill(&painter, bx + 5, stY + stH - 8, fw, 4, 2, fCol);
		}

		/* Battle Switch Bottom CTA Bar */
		if (isBattle) {
			bool blocked = (pkt->flags & POKE_PARTY_FLAG_SWITCH_BLOCKED) != 0;
			uint32_t ctaBg = blocked ? 0xFF475569u : 0xFF1E9E76u;
			DrawRoundedRectFill(&painter, rx + 14, ry + 337, rw - 28, 31, 6, ctaBg);
			DrawRoundedRectBorder(&painter, rx + 14, ry + 337, rw - 28, 31, 6, 0xFF161A22u, 2);
			char ctaBuf[64];
			if (blocked) {
				const struct PoketopiaPartySlot* curSl = (pkt->cursorSlot < pkt->partyCount) ? &pkt->partySlots[pkt->cursorSlot] : NULL;
				if (curSl && (curSl->slotFlags & (POKE_PARTY_SLOT_ON_FIELD_LEFT | POKE_PARTY_SLOT_ON_FIELD_RIGHT))) {
					snprintf(ctaBuf, sizeof(ctaBuf), "%sは 現在出場中", spName);
				} else if (curSl && (curSl->slotFlags & POKE_PARTY_SLOT_FAINTED)) {
					snprintf(ctaBuf, sizeof(ctaBuf), "%sは ひんしのため交代不可", spName);
				} else {
					snprintf(ctaBuf, sizeof(ctaBuf), "現在は交代できません");
				}
				DrawLabelBold(ext, &painter, 10, 0xFFE2E8F0u, ctaBuf, rx + rw / 2, ry + 352, mALIGN_HCENTER | mALIGN_VCENTER);
			} else {
				snprintf(ctaBuf, sizeof(ctaBuf), "[A] %sに交代する", spName);
				DrawUiChipGuide(&painter, ctaBuf, rx + 24, ry + 352, rx + rw - 24, 0xFFFFFFFFu, 10, mALIGN_HCENTER, NULL, NULL);
			}
		}
	}

	/* =====================================================================
	 * 4. Floating HD Action Popup / Message Banner / YesNo Overlay
	 * ===================================================================== */
	if ((pkt->subState == POKE_PARTY_SUB_ACTION_MENU || pkt->subState == POKE_PARTY_SUB_ITEM_MENU)
	 && pkt->actionCount > 0) {
		int rowH = 26;
		int pw = 178;
		int ph = 28 + (int) pkt->actionCount * rowH + 8;
		int px = POKE_EXT_WIDTH - pw - 16;
		int py = POKE_EXT_HEIGHT - 34 - ph;
		if (py < 52) py = 52;

		DrawRoundedRectFill(&painter, px + 3, py + 4, pw, ph, 8, 0x80080C12u);
		DrawRoundedRectFill(&painter, px, py, pw, ph, 8, 0xFF161C27u);
		DrawRoundedRectBorder(&painter, px, py, pw, ph, 8, 0xFFF6C038u, 2);
		const char* pHdr = (pkt->subState == POKE_PARTY_SUB_ITEM_MENU) ? "もちもの操作" : "どうする？";
		DrawLabelBold(ext, &painter, 8, 0xFFF6C038u, pHdr, px + 12, py + 14, mALIGN_LEFT | mALIGN_VCENTER);
		DrawBox(&painter, px + 8, py + 24, pw - 16, 1, 0xFF334155u, 0, 0);

		for (unsigned a = 0; a < pkt->actionCount && a < 8u; ++a) {
			int ay = py + 28 + (int) a * rowH;
			bool sel = (a == pkt->actionCursor);
			char actBuf[40];
			const char* lbl = PartyActionLabel(ext, pkt->actionIds[a], pkt->actionMoveIds[a], actBuf, sizeof(actBuf));
			if (sel) {
				DrawRoundedRectFill(&painter, px + 8, ay + 1, pw - 16, rowH - 2, 5, 0xFFF06824u);
				DrawLabelBold(ext, &painter, 9, 0xFFFFFFFFu, "▶", px + 14, ay + rowH / 2, mALIGN_LEFT | mALIGN_VCENTER);
				DrawLabelBoldFit(ext, &painter, 9, 7, pw - 40, 0xFFFFFFFFu, lbl, px + 30, ay + rowH / 2, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				DrawLabelBoldFit(ext, &painter, 9, 7, pw - 36, 0xFFE2E8F0u, lbl, px + 26, ay + rowH / 2, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}
	} else if (pkt->subState == POKE_PARTY_SUB_BANNER || pkt->subState == POKE_PARTY_SUB_YESNO) {
		int bw = 540;
		int bh = (pkt->subState == POKE_PARTY_SUB_YESNO) ? 74 : 46;
		int bx = (POKE_EXT_WIDTH - bw) / 2;
		int by = POKE_EXT_HEIGHT - 36 - bh;
		char msgBuf[128];
		char spBuf[32], itBuf[32];
		const char* sp = (pkt->bannerSpeciesId != 0)
			? LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				pkt->bannerSpeciesId, spBuf, sizeof(spBuf), "ポケモン")
			: "ポケモン";
		const char* it = (pkt->bannerItemId != 0)
			? LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
				pkt->bannerItemId, itBuf, sizeof(itBuf), "どうぐ")
			: "どうぐ";

		switch (pkt->messageId) {
		case POKE_PARTY_MSG_ALREADY_IN_BATTLE:
			snprintf(msgBuf, sizeof(msgBuf), "%sは すでに ばに でています！", sp);
			break;
		case POKE_PARTY_MSG_NO_ENERGY:
			snprintf(msgBuf, sizeof(msgBuf), "%sには たたかう げんきが のこっていない！", sp);
			break;
		case POKE_PARTY_MSG_EGG_CANT_BATTLE:
			snprintf(msgBuf, sizeof(msgBuf), "タマゴは バトルに だせません！");
			break;
		case POKE_PARTY_MSG_CANT_SWITCH_OUT:
			snprintf(msgBuf, sizeof(msgBuf), "いまは 交代することが できない！");
			break;
		case POKE_PARTY_MSG_ALREADY_SELECTED:
			snprintf(msgBuf, sizeof(msgBuf), "%sは すでに 交代先に えらばれています！", sp);
			break;
		case POKE_PARTY_MSG_TOOK_ITEM:
			snprintf(msgBuf, sizeof(msgBuf), "%sから %sを あずかった！", sp, it);
			break;
		case POKE_PARTY_MSG_NO_HELD_ITEM:
			snprintf(msgBuf, sizeof(msgBuf), "%sは もちものを もっていない。", sp);
			break;
		case POKE_PARTY_MSG_BAG_FULL:
			snprintf(msgBuf, sizeof(msgBuf), "バッグが いっぱいで あずかれない！");
			break;
		case POKE_PARTY_MSG_ALREADY_HOLDING:
			snprintf(msgBuf, sizeof(msgBuf), "すでに %sを もっています。とりかえますか？", it);
			break;
		default:
			snprintf(msgBuf, sizeof(msgBuf), "メッセージを確認してください（A/Bで続ける）");
			break;
		}

		DrawRoundedRectFill(&painter, bx + 2, by + 3, bw, bh, 8, 0x90080C12u);
		DrawRoundedRectFill(&painter, bx, by, bw, bh, 8, 0xF5161C27u);
		DrawRoundedRectBorder(&painter, bx, by, bw, bh, 8, 0xFFF6C038u, 2);
		DrawLabelBoldFit(ext, &painter, 10, 8, bw - 32, 0xFFFFFFFFu, msgBuf, bx + bw / 2, by + 23, mALIGN_HCENTER | mALIGN_VCENTER);

		if (pkt->subState == POKE_PARTY_SUB_YESNO) {
			bool noSel = (pkt->flags & POKE_PARTY_FLAG_YESNO_CURSOR_NO) != 0;
			int yx = bx + bw / 2 - 110;
			int nx = bx + bw / 2 + 10;
			int yy = by + 40;
			DrawRoundedRectFill(&painter, yx, yy, 100, 26, 5, !noSel ? 0xFF1E9E76u : 0xFF283242u);
			DrawRoundedRectBorder(&painter, yx, yy, 100, 26, 5, !noSel ? 0xFFF6C038u : 0xFF475569u, !noSel ? 2 : 1);
			DrawLabelBold(ext, &painter, 9, 0xFFFFFFFFu, "はい", yx + 50, yy + 13, mALIGN_HCENTER | mALIGN_VCENTER);

			DrawRoundedRectFill(&painter, nx, yy, 100, 26, 5, noSel ? 0xFFF06824u : 0xFF283242u);
			DrawRoundedRectBorder(&painter, nx, yy, 100, 26, 5, noSel ? 0xFFF6C038u : 0xFF475569u, noSel ? 2 : 1);
			DrawLabelBold(ext, &painter, 9, 0xFFFFFFFFu, "いいえ", nx + 50, yy + 13, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}

	/* =====================================================================
	 * 5. Bottom Footer Controller Chip Guide
	 * ===================================================================== */
	const char* footer = NULL;
	if (pkt->subState == POKE_PARTY_SUB_ACTION_MENU || pkt->subState == POKE_PARTY_SUB_ITEM_MENU) {
		footer = "[上下] 選択  [A] けってい  [B] もどる";
	} else if (pkt->subState == POKE_PARTY_SUB_REORDER) {
		footer = "[上下] 移動先をえらぶ  [A] いれかえる  [B] キャンセル";
	} else if (isBattle) {
		if (pkt->flags & POKE_PARTY_FLAG_FORCED_SWITCH) {
			footer = "[上下]選択 [A]くりだす [X]つよさ [ZL]場の状態 [START/ZR]図鑑";
		} else {
			footer = "[上下]選択 [A]交代する [B]もどる [X]つよさ [ZL]場の状態 [START/ZR]図鑑";
		}
	} else {
		if ((pkt->flags & POKE_PARTY_FLAG_CAN_STATUS_HPT3) && (pkt->flags & POKE_PARTY_FLAG_CAN_MOVES_HPT4)) {
			footer = "[A] メニュー  [B] もどる  [Y] ならびかえ  [X] つよさ  [ZL] 能力編集  [ZR] わざ編集";
		} else {
			footer = "[A] メニュー  [B] もどる  [Y] ならびかえ  [X] つよさ";
		}
	}

	if (isBattle) {
		DrawStadiumFooterGuide(&painter, footer);
	} else {
		DrawFooterGuide(&painter, footer);
	}
}

/* =========================================================================
 * HPTC v1 720x480 HD Poketopia Home Hub Dashboard Renderer
 * ========================================================================= */

static unsigned CountMaskBits8(uint8_t mask) {
	unsigned n = 0;
	for (unsigned i = 0; i < 8u; ++i) {
		if (mask & (1u << i)) {
			n++;
		}
	}
	return n;
}

/*
 * Aspect-preserving box compositor for heterogeneous UI emblems (14px..76px),
 * centering smaller icons 1:1 and smoothly downsampling oversized emblems into
 * a uniform card badge box without overlapping adjacent text.
 */
static void CompositeImageFitBox(
	struct mImage* dst, const struct mImage* src,
	int boxX, int boxY, int boxW, int boxH) {
	if (!dst || !src || src->width == 0 || src->height == 0 || boxW <= 0 || boxH <= 0) {
		return;
	}
	if ((int) src->width <= boxW && (int) src->height <= boxH) {
		int ox = boxX + (boxW - (int) src->width) / 2;
		int oy = boxY + (boxH - (int) src->height) / 2;
		BlitUiSprite(dst, src, ox, oy);
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int pBoxX = boxX * S, pBoxY = boxY * S, pBoxW = boxW * S, pBoxH = boxH * S;
	int drawW = pBoxW;
	int drawH = pBoxH;
	if ((int) src->width * pBoxH > (int) src->height * pBoxW) {
		drawH = (int) ((src->height * (unsigned) pBoxW) / src->width);
		if (drawH < 1) drawH = 1;
	} else {
		drawW = (int) ((src->width * (unsigned) pBoxH) / src->height);
		if (drawW < 1) drawW = 1;
	}
	int ox = pBoxX + (pBoxW - drawW) / 2;
	int oy = pBoxY + (pBoxH - drawH) / 2;
	for (int dy = 0; dy < drawH; ++dy) {
		int ty = oy + dy;
		if (ty < 0 || ty >= (int) dst->height) continue;
		unsigned sy0 = ((unsigned) dy * src->height) / (unsigned) drawH;
		unsigned sy1 = (((unsigned) dy + 1u) * src->height) / (unsigned) drawH;
		if (sy1 <= sy0) sy1 = sy0 + 1u;
		if (sy1 > src->height) sy1 = src->height;
		for (int dx = 0; dx < drawW; ++dx) {
			int tx = ox + dx;
			if (tx < 0 || tx >= (int) dst->width) continue;
			unsigned sx0 = ((unsigned) dx * src->width) / (unsigned) drawW;
			unsigned sx1 = (((unsigned) dx + 1u) * src->width) / (unsigned) drawW;
			if (sx1 <= sx0) sx1 = sx0 + 1u;
			if (sx1 > src->width) sx1 = src->width;
			uint32_t accA = 0, accR = 0, accG = 0, accB = 0, cnt = 0;
			for (unsigned sy = sy0; sy < sy1; ++sy) {
				for (unsigned sx = sx0; sx < sx1; ++sx) {
					uint32_t sp = mImageGetPixel(src, sx, sy);
					uint32_t sa = (sp >> 24) & 0xFFu;
					accA += sa;
					accR += ((sp >> 16) & 0xFFu) * sa;
					accG += ((sp >> 8) & 0xFFu) * sa;
					accB += (sp & 0xFFu) * sa;
					cnt++;
				}
			}
			if (accA == 0 || cnt == 0) continue;
			uint32_t outA = accA / cnt;
			uint32_t outR = accR / accA;
			uint32_t outG = accG / accA;
			uint32_t outB = accB / accA;
			uint32_t dp = mImageGetPixel(dst, (unsigned) tx, (unsigned) ty);
			uint32_t dr = (dp >> 16) & 0xFFu;
			uint32_t dg = (dp >> 8) & 0xFFu;
			uint32_t db = dp & 0xFFu;
			uint32_t invA = 255u - outA;
			uint32_t rr = (outR * outA + dr * invA) / 255u;
			uint32_t gg = (outG * outA + dg * invA) / 255u;
			uint32_t bb = (outB * outA + db * invA) / 255u;
			mImageSetPixel(dst, (unsigned) tx, (unsigned) ty, 0xFF000000u | (rr << 16) | (gg << 8) | bb);
		}
	}
}

/* =========================================================================
 * HPTC v1 720x480 2-Tier Poketopia Home Hub Renderer (WCS Competitive Anime Sports)
 * ========================================================================= */

#define HOME_COL_CHARCOAL      0xFF232D3Fu /* Editorial refined slate-charcoal */
#define HOME_COL_CHARCOAL_SUB  0xFF334155u /* Elevated slate surface */
#define HOME_COL_INK           0xFF18202Cu /* Primary dark ink on cool white */
#define HOME_COL_INK_SUB       0xFF526071u /* Secondary muted ink */
#define HOME_COL_BORDER_SUBTLE 0xFFCBD5E1u /* Crisp hairline border on light UI */
#define HOME_COL_CRIMSON       0xFFE11D48u /* WCS Championship Crimson-Rose */
#define HOME_COL_CRIMSON_ERR   0xFFBE123Cu /* Alert toast crimson */
#define HOME_COL_COBALT        0xFF0284C7u /* Tournament Cobalt-Cyan */
#define HOME_COL_AMBER         0xFFD97706u /* Championship Amber-Gold */
#define HOME_COL_AMBER_HI      0xFFF59E0Bu /* High-visibility claimable gold */
#define HOME_COL_TEAL          0xFF0D9488u /* Modern Stadium Teal */
#define HOME_COL_JADE          0xFF10B981u /* Clean emerald HP / currency */

struct HomeThemePalette {
	enum PoketopiaUiAssetId bgAsset;
	enum PoketopiaUiAssetId panelAsset;
	uint32_t bgBase;
	uint32_t bgStripe;
	uint32_t accent;
	uint32_t accentHi;
	uint32_t accentSoft;
	uint32_t panelFallbackLeft;
	uint32_t panelFallbackRight;
};

static const struct HomeThemePalette sHomeThemes[POKE_HOME_TOP_COUNT] = {
	/* [0] COLOSSEUM — Cool White x Slate-Charcoal + WCS Crimson-Rose */
	{
		POKE_UI_HOME_BG_COLOSSEUM, POKE_UI_HOME_PANEL_COLOSSEUM,
		0xFFF3F6FAu, 0xFFE6ECF4u, HOME_COL_CRIMSON, 0xFFFB7185u, 0xFFFFE4E6u,
		0xFF253043u, 0xFF374862u,
	},
	/* [1] PREP — Cool Ice-White x Slate-Charcoal + Tournament Cobalt-Cyan */
	{
		POKE_UI_HOME_BG_PREP, POKE_UI_HOME_PANEL_PREP,
		0xFFF1F7FCu, 0xFFE3EFF8u, HOME_COL_COBALT, 0xFF38BDF8u, 0xFFE0F2FEu,
		0xFF232F42u, 0xFF2E5278u,
	},
	/* [2] QUEST — Cool Warm-Silver x Slate-Charcoal + Championship Amber-Gold */
	{
		POKE_UI_HOME_BG_QUEST, POKE_UI_HOME_PANEL_QUEST,
		0xFFF7F5F0u, 0xFFEDE9DFu, HOME_COL_AMBER, 0xFFFBBF24u, 0xFFFEF3C7u,
		0xFF2E2A28u, 0xFF4F3E28u,
	},
	/* [3] OTHER — Cool Mist-Slate x Slate-Charcoal + Modern Stadium Teal */
	{
		POKE_UI_HOME_BG_OTHER, POKE_UI_HOME_PANEL_OTHER,
		0xFFF1F6F8u, 0xFFE3EDF0u, HOME_COL_TEAL, 0xFF2DD4BFu, 0xFFCCFBF1u,
		0xFF23303Cu, 0xFF2B505Bu,
	},
};

/*
 * Draws bold typography with a crisp 1px dark drop shadow (modern broadcast
 * readability without heavy cartoon outlines).
 */
static void DrawLabelCrispShadow(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	int size,
	uint32_t fg,
	const char* text,
	int x,
	int y,
	int align) {
	DrawLabelBold(ext, painter, size, 0x99060910u, text, x + 1, y + 1, align);
	DrawLabelBold(ext, painter, size, fg, text, x, y, align);
}

/*
 * Composites an RGBA image using exact integer nearest-neighbor scaling (scale >= 1)
 * so GBA pixel-art Pokemon sprites stay crisp without bilinear blur.
 */
static void CompositeImageNearestInt(struct mImage* dst, const struct mImage* src, int dx, int dy, int scale) {
	if (!dst || !src || scale < 1) {
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int pDx = dx * S;
	int pDy = dy * S;
	int pScale = scale * S;
	int dw = (int) dst->width;
	int dh = (int) dst->height;
	int sw = (int) src->width;
	int sh = (int) src->height;
	for (int sy = 0; sy < sh; ++sy) {
		for (int sx = 0; sx < sw; ++sx) {
			uint32_t sp = mImageGetPixel(src, (unsigned) sx, (unsigned) sy);
			uint32_t sa = (sp >> 24) & 0xFFu;
			if (sa == 0u) {
				continue;
			}
			uint32_t sr = (sp >> 16) & 0xFFu;
			uint32_t sg = (sp >> 8) & 0xFFu;
			uint32_t sb = sp & 0xFFu;
			int baseY = pDy + sy * pScale;
			int baseX = pDx + sx * pScale;
			for (int oy = 0; oy < pScale; ++oy) {
				int ty = baseY + oy;
				if (ty < 0 || ty >= dh) {
					continue;
				}
				for (int ox = 0; ox < pScale; ++ox) {
					int tx = baseX + ox;
					if (tx < 0 || tx >= dw) {
						continue;
					}
					if (sa == 255u) {
						mImageSetPixel(dst, (unsigned) tx, (unsigned) ty, sp);
					} else {
						uint32_t dp = mImageGetPixel(dst, (unsigned) tx, (unsigned) ty);
						uint32_t dr = (dp >> 16) & 0xFFu;
						uint32_t dg = (dp >> 8) & 0xFFu;
						uint32_t db = dp & 0xFFu;
						uint32_t inv = 255u - sa;
						uint32_t rr = (sr * sa + dr * inv) / 255u;
						uint32_t gg = (sg * sa + dg * inv) / 255u;
						uint32_t bb = (sb * sa + db * inv) / 255u;
						mImageSetPixel(dst, (unsigned) tx, (unsigned) ty, 0xFF000000u | (rr << 16) | (gg << 8) | bb);
					}
				}
			}
		}
	}
}

/*
 * Alpha-blends a filled axis-aligned ellipse onto dst for stadium grounding
 * shadows and crisp spotlight accents (rendered directly at 2x HiDPI).
 */
static void DrawFilledEllipseAlpha(struct mImage* dst, int cx, int cy, int rx, int ry, uint32_t argb) {
	if (!dst || rx <= 0 || ry <= 0) {
		return;
	}
	uint32_t sa = (argb >> 24) & 0xFFu;
	if (sa == 0u) {
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int pcx = cx * S, pcy = cy * S, prx = rx * S, pry = ry * S;
	uint32_t sr = (argb >> 16) & 0xFFu;
	uint32_t sg = (argb >> 8) & 0xFFu;
	uint32_t sb = argb & 0xFFu;
	int dw = (int) dst->width;
	int dh = (int) dst->height;
	int64_t rx2 = (int64_t) prx * prx;
	int64_t ry2 = (int64_t) pry * pry;
	int64_t limit = rx2 * ry2;
	for (int dy = -pry; dy <= pry; ++dy) {
		int ty = pcy + dy;
		if (ty < 0 || ty >= dh) {
			continue;
		}
		int64_t yTerm = (int64_t) dy * dy * rx2;
		for (int dx = -prx; dx <= prx; ++dx) {
			int tx = pcx + dx;
			if (tx < 0 || tx >= dw) {
				continue;
			}
			if ((int64_t) dx * dx * ry2 + yTerm <= limit) {
				if (sa == 255u) {
					mImageSetPixel(dst, (unsigned) tx, (unsigned) ty, argb);
				} else {
					uint32_t dp = mImageGetPixel(dst, (unsigned) tx, (unsigned) ty);
					uint32_t dr = (dp >> 16) & 0xFFu;
					uint32_t dg = (dp >> 8) & 0xFFu;
					uint32_t db = dp & 0xFFu;
					uint32_t inv = 255u - sa;
					uint32_t rr = (sr * sa + dr * inv) / 255u;
					uint32_t gg = (sg * sa + dg * inv) / 255u;
					uint32_t bb = (sb * sa + db * inv) / 255u;
					mImageSetPixel(dst, (unsigned) tx, (unsigned) ty, 0xFF000000u | (rr << 16) | (gg << 8) | bb);
				}
			}
		}
	}
}

/*
 * Draws a restrained editorial drop shadow beneath elevated cards.
 */
static void DrawCardDropShadow(struct mPainter* painter, int x, int y, int w, int h, int radius, bool strong) {
	int ox = strong ? 4 : 2;
	int oy = strong ? 5 : 2;
	uint32_t col = strong ? 0x480B1120u : 0x200B1120u;
	DrawRoundedRectFill(painter, x + ox, y + oy, w, h, radius, col);
}

/*
 * Draws a sleek anime-illustrated panel card at (x, y, w, h) with graceful
 * zero-PNG fallback and calm charcoal veil when unfocused so focused panels pop.
 */
static void DrawHomeArtPanel(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	uint8_t themeIdx,
	int x, int y, int w, int h, int radius,
	bool focused,
	uint32_t unfocusedVeilArgb) {
	const struct HomeThemePalette* th = &sHomeThemes[(themeIdx < POKE_HOME_TOP_COUNT) ? themeIdx : 0u];
	DrawCardDropShadow(painter, x, y, w, h, radius, focused);

	struct mImage* panelImg = LoadUiSprite(ext, th->panelAsset);
	if (panelImg) {
		if ((int) panelImg->width == w && (int) panelImg->height == h) {
			CompositeImageAlpha(ext->canvas, panelImg, x, y, 1.0f);
		} else {
			CompositeImageScaledAlpha(ext->canvas, panelImg, x, y, w, h, 1.0f);
		}
	} else {
		/* Editorial WCS charcoal + category accent fallback when PNGs are absent. */
		DrawRoundedRectFill(painter, x, y, w, h, radius, th->panelFallbackRight);
		DrawRoundedRectFill(painter, x, y, (w * 48) / 100, h, radius, th->panelFallbackLeft);
		DrawBox(painter, x + (w * 48) / 100, y + 2, 2, h - 4, th->accent, 0, 0);
	}

	if (!focused && ((unfocusedVeilArgb >> 24) & 0xFFu) > 0u) {
		DrawRoundedRectFill(painter, x, y, w, h, radius, unfocusedVeilArgb);
	}

	/* Razor-sharp left category accent edge bar (vivid when focused, subtle when resting) */
	DrawBox(painter, x + 2, y + 2, focused ? 5 : 3, h - 4, focused ? th->accent : th->accentHi, 0, 0);
}

/*
 * Resolves the active Home Hub visual theme index [0..3]:
 *   TOP   -> follows cursor (Colosseum=0, Prep=1, Quest=2, Other=3)
 *   PREP  -> locked to Cobalt Prep theme (1)
 *   OTHER -> locked to Teal Other theme (3)
 */
static uint8_t ResolveActiveHomeTheme(uint8_t pageMode, uint8_t topCursor) {
	if (pageMode == POKE_HOME_PAGE_PREP) {
		return POKE_HOME_TOP_PREP;
	}
	if (pageMode == POKE_HOME_PAGE_OTHER) {
		return POKE_HOME_TOP_OTHER;
	}
	return (topCursor < POKE_HOME_TOP_COUNT) ? topCursor : POKE_HOME_TOP_COLOSSEUM;
}

/*
 * Draws the bright daylight WCS / Kirby Air Ride cool white cursor-linked
 * geometric background and crisp pure-white top bar with category accent rule.
 */
static void DrawHomeWcsChrome(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	const struct PoketopiaHomePacket* pkt,
	uint8_t pageMode,
	uint8_t themeIdx) {
	const struct HomeThemePalette* th = &sHomeThemes[(themeIdx < POKE_HOME_TOP_COUNT) ? themeIdx : 0u];

	/* 1. Bright crisp daylight cursor-linked full-screen 720x480 BG */
	struct mImage* bgImg = LoadUiSprite(ext, th->bgAsset);
	if (bgImg) {
		if ((int) bgImg->width == POKE_EXT_WIDTH && (int) bgImg->height == POKE_EXT_HEIGHT) {
			CompositeImageAlpha(ext->canvas, bgImg, 0, 0, 1.0f);
		} else {
			CompositeImageScaledAlpha(ext->canvas, bgImg, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 1.0f);
		}
	} else {
		DrawBox(painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, th->bgBase, 0, 0);
		for (int sy = 42; sy < 454; sy += 28) {
			DrawBox(painter, 0, sy, POKE_EXT_WIDTH, 1, th->bgStripe, 0, 0);
		}
	}

	/* 2. Crisp pure-white daylight top header bar (720x38) with razor category rule */
	DrawBox(painter, 0, 0, POKE_EXT_WIDTH, 38, 0xFAFFFFFFu, 0, 0);
	DrawBox(painter, 0, 0, 6, 38, th->accent, 0, 0);
	DrawBox(painter, 0, 36, POKE_EXT_WIDTH, 2, th->accent, 0, 0);

	const char* hdrTitle = "POKETOPIA";
	if (pageMode == POKE_HOME_PAGE_PREP) {
		hdrTitle = "HOME  ›  準備";
	} else if (pageMode == POKE_HOME_PAGE_OTHER) {
		hdrTitle = "HOME  ›  その他";
	}
	DrawLabelBold(ext, painter, 11, HOME_COL_INK, hdrTitle, 18, 18, mALIGN_LEFT | mALIGN_VCENTER);

	/* Crisp minimal status readout on white: Rank | Money | BP */
	static const char* const sRankNames[7] = {
		"ビギナー", "ルーキー", "チャレンジャー", "ベテラン",
		"エキスパート", "マスター", "Gチャンピオン"
	};
	uint8_t rTier = (pkt->poketopiaRankTier < 7u) ? pkt->poketopiaRankTier : 6u;
	char rankHdr[40];
	snprintf(rankHdr, sizeof(rankHdr), "%s %upt", sRankNames[rTier], (unsigned) pkt->poketopiaRating);
	DrawLabelBoldFit(ext, painter, 9, 7, 174, HOME_COL_INK_SUB, rankHdr, 434, 18, mALIGN_RIGHT | mALIGN_VCENTER);

	DrawBox(painter, 448, 10, 1, 16, 0xFFCBD5E1u, 0, 0);

	char moneyHdr[32];
	FormatScoutYen(pkt->playerMoney, moneyHdr, sizeof(moneyHdr), false);
	DrawLabelBoldFit(ext, painter, 9, 7, 118, 0xFF047857u, moneyHdr, 574, 18, mALIGN_RIGHT | mALIGN_VCENTER);

	DrawBox(painter, 588, 10, 1, 16, 0xFFCBD5E1u, 0, 0);

	char bpHdr[24];
	snprintf(bpHdr, sizeof(bpHdr), "BP %u", (unsigned) pkt->playerBp);
	DrawLabelBoldFit(ext, painter, 10, 8, 102, 0xFFB45309u, bpHdr, 702, 18, mALIGN_RIGHT | mALIGN_VCENTER);
}

/*
 * Picks the lead present Pokemon species from previewMons[0..5] for the hero
 * 3x pixel-art showcase on TOP (returns 0 when the active roster is empty).
 */
static uint16_t ResolveLeadPreviewSpecies(const struct PoketopiaHomePacket* pkt) {
	if (!pkt) {
		return 0u;
	}
	for (unsigned i = 0; i < 6u; ++i) {
		if (pkt->previewMons[i].species != 0u) {
			return pkt->previewMons[i].species;
		}
	}
	return 0u;
}

/*
 * Renders the WCS competitive anime-styled 4-slot Home Hub TOP page (y = 50..404):
 *   Left Hero (434x354): [0] Twilight anime battle arena + 3x lead Pokemon + 6 Pokeballs
 *   Right Stack (focused tile slides left -8px, lights up with crisp accent frame):
 *     [1] Prep Lounge / [2] Challenge Gallery / [3] Sky-Lounge System
 */
static void RenderHomeTopPage(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	const struct PoketopiaHomePacket* pkt,
	uint8_t topCursor) {
	unsigned unlockedCups = CountMaskBits8(pkt->cupsUnlockedMask);
	bool heroSel = (topCursor == POKE_HOME_TOP_COLOSSEUM);

	/* =====================================================================
	 * [0] Left Primary Hero Panel: Twilight Championship Arena (x=18..452, y=50..404)
	 * ===================================================================== */
	int hx = 18, hy = 50, hw = 434, hh = 354;
	DrawHomeArtPanel(ext, painter, POKE_HOME_TOP_COLOSSEUM, hx, hy, hw, hh, 5, heroSel, 0x26F8FAFCu);

	/* Crisp ground contact shadow + 3x nearest-neighbor lead Pokemon on daytime court */
	int pedCx = hx + 314;
	int pedCy = hy + 282;
	DrawFilledEllipseAlpha(ext->canvas, pedCx, pedCy, 50, 11, 0x520F172Au);

	uint16_t leadSpecies = ResolveLeadPreviewSpecies(pkt);
	struct mImage* leadFront = (leadSpecies != 0u)
		? LoadCachedSprite(ext, POKE_SPRITE_FRONT, leadSpecies)
		: NULL;
	if (leadFront) {
		int scale = (leadFront->width <= 64u && leadFront->height <= 64u) ? 3 : 2;
		int spW = (int) leadFront->width * scale;
		int spH = (int) leadFront->height * scale;
		int spX = pedCx - spW / 2;
		int spY = pedCy - spH + 28;
		CompositeImageNearestInt(ext->canvas, leadFront, spX, spY, scale);
	} else {
		/* Minimalist monochrome+crimson Pokeball ring fallback on court */
		DrawFilledEllipseAlpha(ext->canvas, pedCx, pedCy - 66, 44, 44, 0x55FFFFFFu);
		DrawFilledEllipseAlpha(ext->canvas, pedCx, pedCy - 66, 36, 36, HOME_COL_CRIMSON);
		DrawBox(painter, pedCx - 36, pedCy - 70, 72, 8, HOME_COL_CHARCOAL, 0, 0);
		DrawFilledEllipseAlpha(ext->canvas, pedCx, pedCy - 66, 11, 11, 0xFFF8FAFCu);
	}

	/* Sharp editorial focus frame */
	if (heroSel) {
		DrawRoundedRectBorder(painter, hx, hy, hw, hh, 5, HOME_COL_CRIMSON, 3);
		DrawRoundedRectBorder(painter, hx + 3, hy + 3, hw - 6, hh - 6, 3, 0xCCFFFFFFu, 1);
	} else {
		DrawRoundedRectBorder(painter, hx, hy, hw, hh, 5, 0xFF94A3B8u, 1);
	}

	/* Clean WCS Broadcast Typography inside cool steel-slate left zone */
	DrawLabelBold(ext, painter, 7, heroSel ? 0xFFFDA4AFu : 0xFFE2E8F0u,
		"BATTLE STADIUM", hx + 22, hy + 24, mALIGN_LEFT | mALIGN_VCENTER);

	DrawLabelCrispShadow(ext, painter, heroSel ? 17 : 16,
		0xFFFFFFFFu,
		heroSel ? "▶ コロシアム" : "コロシアム",
		hx + 20, hy + 52, mALIGN_LEFT | mALIGN_VCENTER);

	/* Sleek Modern Tournament CTA Button */
	int ctaX = hx + 22;
	int ctaY = hy + 88;
	int ctaW = 136;
	int ctaH = 38;
	if (heroSel) {
		DrawRoundedRectFill(painter, ctaX, ctaY, ctaW, ctaH, 4, HOME_COL_CRIMSON);
		DrawRoundedRectBorder(painter, ctaX, ctaY, ctaW, ctaH, 4, 0xFFFECDD3u, 1);
		DrawLabelBold(ext, painter, 11, 0xFFFFFFFFu,
			"▶ 挑戦する", ctaX + ctaW / 2, ctaY + ctaH / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		DrawRoundedRectFill(painter, ctaX, ctaY, ctaW, ctaH, 4, 0xEBFFFFFFu);
		DrawRoundedRectBorder(painter, ctaX, ctaY, ctaW, ctaH, 4, 0xFFCBD5E1u, 1);
		DrawLabelBold(ext, painter, 10, HOME_COL_INK,
			"7連戦へ", ctaX + ctaW / 2, ctaY + ctaH / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Compact 2-line progression counters */
	char cupStat[32];
	snprintf(cupStat, sizeof(cupStat), "解放 %u / 8 施設", unlockedCups);
	DrawLabelCrispShadow(ext, painter, 10, 0xFFFEF08Au,
		cupStat, hx + 22, hy + 154, mALIGN_LEFT | mALIGN_VCENTER);

	char winStat[36];
	snprintf(winStat, sizeof(winStat), "%u勝  /  %u連勝",
		(unsigned) pkt->totalWins, (unsigned) pkt->currentStreak);
	DrawLabelCrispShadow(ext, painter, 10, 0xFFFFFFFFu,
		winStat, hx + 22, hy + 178, mALIGN_LEFT | mALIGN_VCENTER);

	/* Subtle hairline divider before bottom roster strip */
	DrawBox(painter, hx + 22, hy + 266, 126, 1, 0x55FFFFFFu, 0, 0);

	char rosterLbl[32];
	if (pkt->previewSource == 0) {
		snprintf(rosterLbl, sizeof(rosterLbl), "手持ち  [L/R]");
	} else {
		snprintf(rosterLbl, sizeof(rosterLbl), "チーム %u  [L/R]", (unsigned) pkt->previewSource);
	}
	DrawLabelCrispShadow(ext, painter, 8, 0xFFE2E8F0u,
		rosterLbl, hx + 22, hy + 284, mALIGN_LEFT | mALIGN_VCENTER);

	for (unsigned i = 0; i < 6u; ++i) {
		int bx = hx + 22 + (int) i * 19;
		int by = hy + 302;
		const struct PoketopiaHomeMonSlot* slot = &pkt->previewMons[i];
		enum PoketopiaUiAssetId ballId = POKE_UI_BALL_EMPTY;
		uint32_t fbCol = 0xFF64748Bu;
		if (slot->species != 0u) {
			if (slot->hpPercent == 0u) {
				ballId = POKE_UI_BALL_FAINTED;
				fbCol = 0xFF475569u;
			} else if (slot->status1Code != 0u) {
				ballId = POKE_UI_BALL_STATUS;
				fbCol = HOME_COL_AMBER_HI;
			} else {
				ballId = POKE_UI_BALL_ALIVE;
				fbCol = 0xFFF8FAFCu;
			}
		}
		struct mImage* ballImg = LoadUiSprite(ext, ballId);
		if (ballImg) {
			CompositeImageFitBox(ext->canvas, ballImg, bx, by, 16, 16);
		} else {
			DrawFilledEllipseAlpha(ext->canvas, bx + 7, by + 7, 6, 6, HOME_COL_CHARCOAL);
			DrawFilledEllipseAlpha(ext->canvas, bx + 7, by + 7, 4, 4, fbCol);
		}
	}

	/* =====================================================================
	 * Right Column: 3 Anime Spatial Panels (Prep Lounge, Quest Gallery, Sky-Lounge)
	 * Focused panel slides left -8px, lifts charcoal dimming, adds crisp accent frame.
	 * ===================================================================== */
	{
		/* [1] Prep Panel (Bright Tournament Cobalt + Ice-Silver, y = 50..194) */
		bool sel = (topCursor == POKE_HOME_TOP_PREP);
		int rx = sel ? 462 : 470;
		int rw = sel ? 240 : 232;
		int ry = 50, rh = 144;
		DrawHomeArtPanel(ext, painter, POKE_HOME_TOP_PREP, rx, ry, rw, rh, 5, sel, 0x26F8FAFCu);
		if (sel) {
			DrawRoundedRectBorder(painter, rx, ry, rw, rh, 5, HOME_COL_COBALT, 3);
			DrawRoundedRectBorder(painter, rx + 3, ry + 3, rw - 6, rh - 6, 3, 0xCCFFFFFFu, 1);
		} else {
			DrawRoundedRectBorder(painter, rx, ry, rw, rh, 5, 0xFF94A3B8u, 1);
		}

		DrawLabelBold(ext, painter, 7, 0xFFBAE6FDu,
			"PREPARATION", rx + 18, ry + 22, mALIGN_LEFT | mALIGN_VCENTER);

		DrawLabelCrispShadow(ext, painter, 15, 0xFFFFFFFFu,
			sel ? "▶ 準備" : "準備",
			rx + 16, ry + 50, mALIGN_LEFT | mALIGN_VCENTER);

		char prepNum[32];
		snprintf(prepNum, sizeof(prepNum), "PC %u / T %u",
			(unsigned) pkt->pcMonCount, (unsigned) pkt->teamCountConfigured);
		DrawRoundedRectFill(painter, rx + 16, ry + 100, 88, 23, 3, 0xF5FFFFFFu);
		DrawRoundedRectBorder(painter, rx + 16, ry + 100, 88, 23, 3, 0xFF0369A1u, 1);
		DrawLabelBoldFit(ext, painter, 8, 7, 80, 0xFF0369A1u,
			prepNum, rx + 60, ry + 111, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	{
		/* [2] Quest Panel (Bright Championship Amber + Sunlit Ivory, y = 208..326) */
		bool sel = (topCursor == POKE_HOME_TOP_QUEST);
		bool hasClaimable = (pkt->questActiveTotal > 0 && pkt->questClaimableCount > 0);
		int rx = sel ? 462 : 470;
		int rw = sel ? 240 : 232;
		int ry = 208, rh = 118;
		DrawHomeArtPanel(ext, painter, POKE_HOME_TOP_QUEST, rx, ry, rw, rh, 5,
			sel, hasClaimable ? 0x12F8FAFCu : 0x26F8FAFCu);
		if (sel) {
			DrawRoundedRectBorder(painter, rx, ry, rw, rh, 5, HOME_COL_AMBER, 3);
			DrawRoundedRectBorder(painter, rx + 3, ry + 3, rw - 6, rh - 6, 3, 0xCCFFFFFFu, 1);
		} else {
			DrawRoundedRectBorder(painter, rx, ry, rw, rh, 5,
				hasClaimable ? HOME_COL_AMBER : 0xFF94A3B8u, hasClaimable ? 2 : 1);
		}

		DrawLabelBold(ext, painter, 7, 0xFFFEF3C7u,
			"CHALLENGES", rx + 18, ry + 18, mALIGN_LEFT | mALIGN_VCENTER);

		DrawLabelCrispShadow(ext, painter, 14, 0xFFFFFFFFu,
			sel ? "▶ クエスト" : "クエスト",
			rx + 16, ry + 41, mALIGN_LEFT | mALIGN_VCENTER);

		if (hasClaimable) {
			char clmBuf[28];
			snprintf(clmBuf, sizeof(clmBuf), "[!] 受取 %u件", (unsigned) pkt->questClaimableCount);
			DrawRoundedRectFill(painter, rx + 16, ry + 63, 92, 22, 3, 0xFFFFFFFFu);
			DrawRoundedRectBorder(painter, rx + 16, ry + 63, 92, 22, 3, 0xFF92400Eu, 1);
			DrawLabelBoldFit(ext, painter, 8, 6, 84, HOME_COL_INK,
				clmBuf, rx + 62, ry + 74, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if (pkt->questActiveTotal > 0) {
			char cntBuf[24];
			snprintf(cntBuf, sizeof(cntBuf), "%u / %u",
				(unsigned) pkt->questCompletedCount, (unsigned) pkt->questActiveTotal);
			DrawRoundedRectFill(painter, rx + 16, ry + 63, 74, 22, 3, 0xF5FFFFFFu);
			DrawLabelBold(ext, painter, 8, 0xFF92400Eu, cntBuf, rx + 53, ry + 74, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Crisp progress bar on warm amber left zone */
		int barW = 96;
		DrawRoundedRectFill(painter, rx + 16, ry + 95, barW, 6, 3, 0x9978350Fu);
		if (pkt->questActiveTotal > 0 && pkt->questCompletedCount > 0) {
			unsigned fillW = ((unsigned) barW * pkt->questCompletedCount) / pkt->questActiveTotal;
			if (fillW < 14u) {
				fillW = 14u;
			}
			if (fillW > (unsigned) barW) {
				fillW = (unsigned) barW;
			}
			DrawRoundedRectFill(painter, rx + 16, ry + 95, (int) fillW, 6, 3, 0xFFFFFFFFu);
		}
	}

	{
		/* [3] Other Panel (Bright Modern Teal-Slate + Mist-Mint, y = 340..404) */
		bool sel = (topCursor == POKE_HOME_TOP_OTHER);
		int rx = sel ? 462 : 470;
		int rw = sel ? 240 : 232;
		int ry = 340, rh = 64;
		DrawHomeArtPanel(ext, painter, POKE_HOME_TOP_OTHER, rx, ry, rw, rh, 5, sel, 0x26F8FAFCu);
		if (sel) {
			DrawRoundedRectBorder(painter, rx, ry, rw, rh, 5, HOME_COL_TEAL, 3);
			DrawRoundedRectBorder(painter, rx + 3, ry + 3, rw - 6, rh - 6, 3, 0xCCFFFFFFu, 1);
		} else {
			DrawRoundedRectBorder(painter, rx, ry, rw, rh, 5, 0xFF94A3B8u, 1);
		}

		DrawLabelBold(ext, painter, 7, 0xFFCCFBF1u,
			"SYSTEM", rx + 18, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);

		DrawLabelCrispShadow(ext, painter, 13, 0xFFFFFFFFu,
			sel ? "▶ その他" : "その他",
			rx + 16, ry + 42, mALIGN_LEFT | mALIGN_VCENTER);
	}
}

/*
 * Renders the PREP sub-page (y = 48..404) in the editorial White x Deep Charcoal
 * Cobalt theme:
 *   Left  (x = 16..342): Equal 5-row vertical action list (charcoal focus + cobalt edge)
 *   Right (x = 358..704): Detailed 6-mon preview (name, level, item, types, tera, HP)
 */
static void RenderHomePrepPage(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	const struct PoketopiaHomePacket* pkt,
	uint8_t subCursor,
	uint16_t unlockedMask) {
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;

	struct HomePrepRowMeta {
		uint8_t itemId;
		const char* title;
		int emblemId;
	};
	static const struct HomePrepRowMeta sPrepRows[POKE_HOME_PREP_COUNT] = {
		{ POKE_HOME_ITEM_SCOUT,    "スカウト",     POKE_UI_EMBLEM_POKEMON },
		{ POKE_HOME_ITEM_TRAINING, "トレーニング", POKE_UI_EMBLEM_STATUS },
		{ POKE_HOME_ITEM_TEAMS,    "バトルチーム", POKE_UI_EMBLEM_MOVES },
		{ POKE_HOME_ITEM_ORGANIZE, "ポケモン整理", POKE_UI_EMBLEM_BAG },
		{ POKE_HOME_ITEM_SHOP,     "BP 交換",      POKE_UI_TAB_ICON_GIMMICK },
		{ POKE_HOME_ITEM_POKEDEX,  "ポケモン図鑑", POKE_UI_EMBLEM_POKEMON },
	};

	bool pickingMon = (pkt->trainingPickActive != 0);

	for (unsigned r = 0; r < POKE_HOME_PREP_COUNT; ++r) {
		int ry = 46 + (int) r * 60;
		bool sel = (!pickingMon && subCursor == r);
		bool pickOrigin = (pickingMon && subCursor == r);
		bool unlocked = ((unlockedMask & (1u << sPrepRows[r].itemId)) != 0);
		uint32_t bg = unlocked
			? (sel ? HOME_COL_COBALT : (pickOrigin ? 0xFFE0F2FEu : 0xFFFFFFFFu))
			: (sel ? 0xFF475569u : 0xFFEDF2F7u);
		uint32_t bd = sel
			? (unlocked ? 0xFF0369A1u : 0xFF64748Bu)
			: (pickOrigin ? HOME_COL_COBALT : HOME_COL_BORDER_SUBTLE);
		uint32_t titleFg = sel ? 0xFFFFFFFFu : (unlocked ? HOME_COL_INK : 0xFF64748Bu);

		DrawCardDropShadow(painter, 16, ry, 326, 54, 4, sel);
		DrawRoundedRectFill(painter, 16, ry, 326, 54, 4, bg);
		DrawRoundedRectBorder(painter, 16, ry, 326, 54, 4, bd, sel ? 3 : (pickOrigin ? 2 : 1));
		if (sel) {
			DrawRoundedRectBorder(painter, 19, ry + 3, 320, 48, 2, 0xAAFFFFFFu, 1);
			DrawBox(painter, 18, ry + 3, 4, 48, unlocked ? 0xFF7DD3FCu : 0xFFCBD5E1u, 0, 0);
		}

		if (!unlocked) {
			DrawRoundedRectFill(painter, 30, ry + 13, 28, 28, 3, sel ? 0xFF64748Bu : 0xFFCBD5E1u);
			DrawLabelBold(ext, painter, 8, sel ? 0xFFFFFFFFu : HOME_COL_INK_SUB, "鍵", 44, ry + 27, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			struct mImage* emb = LoadUiSprite(ext, (enum PoketopiaUiAssetId) sPrepRows[r].emblemId);
			DrawRoundedRectFill(painter, 28, ry + 11, 32, 32, 4, sel ? 0xFFFFFFFFu : 0xFFF0F9FFu);
			if (sPrepRows[r].emblemId == POKE_UI_TAB_ICON_GIMMICK) {
				if (emb) {
					CompositeImageFitBox(ext->canvas, emb, 35, ry + 18, 18, 18);
				} else {
					DrawLabelBold(ext, painter, 9, HOME_COL_COBALT, "BP", 44, ry + 27, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			} else if (emb) {
				CompositeImageFitBox(ext->canvas, emb, 31, ry + 14, 26, 26);
			}
		}

		char titleBuf[64];
		snprintf(titleBuf, sizeof(titleBuf), "%s%s", sel ? "▶ " : "", sPrepRows[r].title);
		DrawLabelBoldFit(ext, painter, 11, 9, 148, titleFg,
			titleBuf, 70, ry + 27, mALIGN_LEFT | mALIGN_VCENTER);

		char badge[64];
		if (!unlocked) {
			snprintf(badge, sizeof(badge), "3勝/初制覇で解放");
		} else if (sPrepRows[r].itemId == POKE_HOME_ITEM_SCOUT) {
			if ((pkt->freeFlagsMask & 1u) != 0) {
				snprintf(badge, sizeof(badge), "T%u / 無料中", (unsigned) pkt->scoutUnlockedTier + 1u);
			} else {
				snprintf(badge, sizeof(badge), "ティア %u 解放", (unsigned) pkt->scoutUnlockedTier + 1u);
			}
		} else if (sPrepRows[r].itemId == POKE_HOME_ITEM_TRAINING) {
			snprintf(badge, sizeof(badge), ((pkt->freeFlagsMask & 6u) == 6u) ? "無料モード" : "能力・技・テラス");
		} else if (sPrepRows[r].itemId == POKE_HOME_ITEM_TEAMS) {
			snprintf(badge, sizeof(badge), "登録 %u / 6", (unsigned) pkt->teamCountConfigured);
		} else if (sPrepRows[r].itemId == POKE_HOME_ITEM_ORGANIZE) {
			snprintf(badge, sizeof(badge), "PC %u体", (unsigned) pkt->pcMonCount);
		} else if (sPrepRows[r].itemId == POKE_HOME_ITEM_POKEDEX) {
			snprintf(badge, sizeof(badge), "全種・調整差分");
		} else {
			if ((pkt->freeFlagsMask & 8u) != 0) {
				snprintf(badge, sizeof(badge), "パック無料中");
			} else {
				snprintf(badge, sizeof(badge), "%u BP", (unsigned) pkt->playerBp);
			}
		}
		uint32_t pillBg = !unlocked
			? (sel ? 0xFF64748Bu : 0xFFD5DDE6u)
			: (sel ? 0xFFFFFFFFu : 0xFFE0F2FEu);
		uint32_t pillFg = !unlocked
			? (sel ? 0xFFFFFFFFu : HOME_COL_INK_SUB)
			: 0xFF0369A1u;
		DrawRoundedRectFill(painter, 224, ry + 14, 108, 26, 3, pillBg);
		DrawLabelBoldFit(ext, painter, 8, 7, 98, pillFg,
			badge, 278, ry + 27, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Right Pane: Crisp White Card + Bright Cobalt (or Amber when picking Training target) Header for 6-Mon Preview */
	DrawCardDropShadow(painter, 358, 48, 346, 356, 4, pickingMon);
	DrawRoundedRectFill(painter, 358, 48, 346, 356, 4, 0xFFFFFFFFu);
	DrawRoundedRectBorder(painter, 358, 48, 346, 356, 4, pickingMon ? 0xFFF06824u : HOME_COL_BORDER_SUBTLE, pickingMon ? 3 : 1);
	DrawBox(painter, 359, 49, 344, 34, pickingMon ? 0xFFF06824u : HOME_COL_COBALT, 0, 0);
	DrawBox(painter, 359, 49, 4, 34, pickingMon ? 0xFFFDE68Au : 0xFF7DD3FCu, 0, 0);

	uint8_t deckSrc = (pkt->previewSource == 0) ? 0u : 1u;
	uint8_t deckIdx = (pkt->previewSource == 0) ? 0u : (uint8_t) (pkt->previewSource - 1u);
	DrawEntrySourceBadge(ext, painter, 370, 57, 48, 18, deckSrc, deckIdx);

	char deckTitle[64];
	if (pickingMon) {
		if (pkt->previewSource == 0) {
			snprintf(deckTitle, sizeof(deckTitle), "育てるポケモンを選択（手持ち）");
		} else {
			snprintf(deckTitle, sizeof(deckTitle), "育てるポケモンを選択（BT%u）", (unsigned) pkt->previewSource);
		}
	} else if (pkt->previewSource == 0) {
		snprintf(deckTitle, sizeof(deckTitle), "手持ちポケモン（%u/6）", (unsigned) pkt->previewCount);
	} else {
		snprintf(deckTitle, sizeof(deckTitle), "バトルチーム %u（%u/6）",
			(unsigned) pkt->previewSource, (unsigned) pkt->previewCount);
	}
	DrawLabelBoldFit(ext, painter, 9, 7, 196, 0xFFFFFFFFu, deckTitle, 424, 66, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabelBold(ext, painter, 8, 0xFFE0F2FEu, "[L/R] 切替", 694, 66, mALIGN_RIGHT | mALIGN_VCENTER);

	for (unsigned i = 0; i < 6u; ++i) {
		int col = (int) (i % 2u);
		int row = (int) (i / 2u);
		int cx = 368 + col * 166;
		int cy = 92 + row * 102;
		const struct PoketopiaHomeMonSlot* slot = &pkt->previewMons[i];
		bool present = (slot->species != 0);
		bool pickSel = (pickingMon && pkt->trainingPickCursor == i);

		DrawRoundedRectFill(painter, cx, cy, 160, 94, 4,
			pickSel ? 0xFFFFF7EDu : (present ? 0xFFF8FAFCu : 0xFFF1F5F9u));
		DrawRoundedRectBorder(painter, cx, cy, 160, 94, 4,
			pickSel ? 0xFFF06824u : 0xFFE2E8F0u, pickSel ? 3 : 1);
		if (pickSel) {
			DrawBox(painter, cx + 2, cy + 2, 4, 90, 0xFFF6C038u, 0, 0);
			DrawLabelBold(ext, painter, 8, 0xFFF06824u, "▶", cx + 148, cy + 50, mALIGN_RIGHT | mALIGN_VCENTER);
		}
		if (!present) {
			DrawLabel(painter, 8, 0xFF94A3B8u, "—", cx + 80, cy + 47, mALIGN_HCENTER | mALIGN_VCENTER);
			continue;
		}

		struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, slot->species);
		if (icon) {
			BlitUiSprite(ext->canvas, icon, cx + 6, cy + 4);
		}
		if (slot->heldItem != 0) {
			struct mImage* holdImg = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);
			if (holdImg) {
				BlitUiSprite(ext->canvas, holdImg, cx + 38, cy + 28);
			}
		}
		if (slot->isShiny != 0) {
			struct mImage* shinyImg = LoadUiSprite(ext, POKE_UI_ICON_SHINY);
			if (shinyImg) {
				BlitUiSprite(ext->canvas, shinyImg, cx + 40, cy + 6);
			}
		}

		char lvBuf[16];
		snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) slot->level);
		DrawLabelBold(ext, painter, 8, HOME_COL_INK_SUB, lvBuf, cx + 152, cy + 13, mALIGN_RIGHT | mALIGN_VCENTER);

		if (slot->teraType > 0 && slot->teraType < 21u) {
			DrawGimmickIconSized(ext, painter, ext->canvas, 5u, cx + 82, cy + 25, 13);
			DrawTypeBadge(painter, cx + 98, cy + 24, 54, 15, slot->teraType, NULL, 0);
		}

		char spBuf[32];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			slot->species, spBuf, sizeof(spBuf), "MON");
		DrawLabelBoldFit(ext, painter, 9, 7, 148, HOME_COL_INK, spName, cx + 8, cy + 50, mALIGN_LEFT | mALIGN_VCENTER);

		if (slot->type2 != slot->type1 && slot->type2 != 0) {
			DrawTypeBadge(painter, cx + 8, cy + 62, 68, 15, slot->type1, NULL, 0);
			DrawTypeBadge(painter, cx + 80, cy + 62, 68, 15, slot->type2, NULL, 0);
		} else {
			DrawTypeBadge(painter, cx + 8, cy + 62, 74, 15, slot->type1, NULL, 0);
		}

		uint8_t hpPct = (slot->hpPercent > 100u) ? 100u : slot->hpPercent;
		uint32_t hpCol = (hpPct > 50u) ? HOME_COL_JADE : ((hpPct > 20u) ? HOME_COL_AMBER_HI : HOME_COL_CRIMSON);
		DrawRoundedRectFill(painter, cx + 8, cy + 83, 144, 5, 2, 0xFFE2E8F0u);
		if (hpPct > 0) {
			int fillW = (int) ((144u * hpPct + 99u) / 100u);
			if (fillW < 4) {
				fillW = 4;
			}
			DrawRoundedRectFill(painter, cx + 8, cy + 83, fillW, 5, 2, hpCol);
		}
	}
}

/*
 * Renders the OTHER sub-page (y = 48..404) in the editorial White x Deep Charcoal
 * Teal theme:
 *   Top strip (y = 48..110): Trainer name, play time, record summary, mode pill
 *   Main grid (y = 124..404): Uniform 2x2 grid (Records, Options, Save, Field)
 */
static void RenderHomeOtherPage(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	const struct PoketopiaHomePacket* pkt,
	uint8_t subCursor,
	uint16_t unlockedMask) {
	DrawCardDropShadow(painter, 16, 48, 688, 62, 4, false);
	DrawRoundedRectFill(painter, 16, 48, 688, 62, 4, 0xFFFFFFFFu);
	DrawRoundedRectBorder(painter, 16, 48, 688, 62, 4, HOME_COL_BORDER_SUBTLE, 1);
	DrawBox(painter, 17, 49, 4, 60, HOME_COL_TEAL, 0, 0);

	const char* tName = (pkt->trainerNameUtf8[0] != '\0') ? (const char*) pkt->trainerNameUtf8 : "POKE";
	char trainerLine[96];
	snprintf(trainerLine, sizeof(trainerLine), "トレーナー：%s    プレイ時間 %u:%02u",
		tName, (unsigned) pkt->playTimeHours, (unsigned) pkt->playTimeMinutes);
	DrawLabelBoldFit(ext, painter, 10, 8, 360, HOME_COL_INK, trainerLine, 34, 70, mALIGN_LEFT | mALIGN_VCENTER);

	char statLine[96];
	snprintf(statLine, sizeof(statLine), "通算 %u勝 / 連勝 %u / 施設制覇 %u回 / PC %u体",
		(unsigned) pkt->totalWins, (unsigned) pkt->currentStreak,
		(unsigned) pkt->totalClears, (unsigned) pkt->pcMonCount);
	DrawLabel(painter, 8, HOME_COL_INK_SUB, statLine, 34, 93, mALIGN_LEFT | mALIGN_VCENTER);

	if (pkt->sandboxUnlocked != 0) {
		DrawRoundedRectFill(painter, 558, 64, 130, 30, 3, HOME_COL_AMBER_HI);
		DrawLabelBold(ext, painter, 9, HOME_COL_CHARCOAL, "全解放モード", 623, 79, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (pkt->omniRingOwned != 0) {
		DrawRoundedRectFill(painter, 558, 64, 130, 30, 3, HOME_COL_CHARCOAL);
		DrawBox(painter, 558, 64, 4, 30, HOME_COL_COBALT, 0, 0);
		DrawGimmickIconSized(ext, painter, ext->canvas, 5u, 568, 71, 16);
		DrawLabelBold(ext, painter, 9, 0xFFF8FAFCu, "全ギミック可", 638, 79, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	struct HomeOtherCardMeta {
		uint8_t itemId;
		const char* title;
		int emblemId;
	};
	static const struct HomeOtherCardMeta sOtherCards[POKE_HOME_OTHER_COUNT] = {
		{ POKE_HOME_ITEM_RECORDS, "戦績",           POKE_UI_EMBLEM_BATTLE_HUD },
		{ POKE_HOME_ITEM_OPTIONS, "オプション設定", POKE_UI_EMBLEM_STATUS },
		{ POKE_HOME_ITEM_SAVE,    "レポート",       POKE_UI_EMBLEM_REPORT },
		{ POKE_HOME_ITEM_FIELD,   "フィールドへ",   POKE_UI_EMBLEM_POKEMON },
	};

	for (unsigned idx = 0; idx < POKE_HOME_OTHER_COUNT; ++idx) {
		int col = (int) (idx % 2u);
		int row = (int) (idx / 2u);
		int cx = 16 + col * 352;
		int cy = 124 + row * 147;
		bool sel = (subCursor == idx);
		bool unlocked = ((unlockedMask & (1u << sOtherCards[idx].itemId)) != 0);
		uint32_t bg = unlocked
			? (sel ? HOME_COL_TEAL : 0xFFFFFFFFu)
			: (sel ? 0xFF475569u : 0xFFEDF2F7u);
		uint32_t bd = sel
			? (unlocked ? 0xFF0F766Eu : 0xFF64748Bu)
			: HOME_COL_BORDER_SUBTLE;
		uint32_t titleFg = sel ? 0xFFFFFFFFu : (unlocked ? HOME_COL_INK : 0xFF64748Bu);

		DrawCardDropShadow(painter, cx, cy, 336, 133, 4, sel);
		DrawRoundedRectFill(painter, cx, cy, 336, 133, 4, bg);
		DrawRoundedRectBorder(painter, cx, cy, 336, 133, 4, bd, sel ? 3 : 1);
		if (sel) {
			DrawRoundedRectBorder(painter, cx + 3, cy + 3, 330, 127, 2, 0xAAFFFFFFu, 1);
			DrawBox(painter, cx + 2, cy + 3, 4, 127, unlocked ? 0xFF5EEAD4u : 0xFFCBD5E1u, 0, 0);
		}

		if (!unlocked) {
			DrawRoundedRectFill(painter, cx + 22, cy + 24, 32, 32, 3, sel ? 0xFF64748Bu : 0xFFCBD5E1u);
			DrawLabelBold(ext, painter, 9, sel ? 0xFFFFFFFFu : HOME_COL_INK_SUB, "鍵", cx + 38, cy + 40, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			struct mImage* emb = LoadUiSprite(ext, (enum PoketopiaUiAssetId) sOtherCards[idx].emblemId);
			DrawRoundedRectFill(painter, cx + 20, cy + 22, 36, 36, 4, sel ? 0xFFFFFFFFu : 0xFFF0FDFAu);
			if (emb) {
				CompositeImageFitBox(ext->canvas, emb, cx + 24, cy + 26, 28, 28);
			}
		}

		char titleBuf[64];
		snprintf(titleBuf, sizeof(titleBuf), "%s%s", sel ? "▶ " : "", sOtherCards[idx].title);
		DrawLabelBold(ext, painter, 13, titleFg, titleBuf, cx + 68, cy + 40, mALIGN_LEFT | mALIGN_VCENTER);

		char detail[96];
		if (!unlocked) {
			snprintf(detail, sizeof(detail),
				(sOtherCards[idx].itemId == POKE_HOME_ITEM_FIELD)
					? "解放条件：コロシアム 3勝 / 初制覇"
					: "解放条件：コロシアム 1勝");
		} else if (sOtherCards[idx].itemId == POKE_HOME_ITEM_RECORDS) {
			snprintf(detail, sizeof(detail), "通算 %u勝  /  施設制覇 %u回",
				(unsigned) pkt->totalWins, (unsigned) pkt->totalClears);
		} else if (sOtherCards[idx].itemId == POKE_HOME_ITEM_OPTIONS) {
			snprintf(detail, sizeof(detail), "[START] 速度・難易度・無料モード");
		} else if (sOtherCards[idx].itemId == POKE_HOME_ITEM_SAVE) {
			snprintf(detail, sizeof(detail), "[X] レポートに現在の記録を書きこむ");
		} else {
			snprintf(detail, sizeof(detail), "ホウエン地方のポケトピアロビーへ");
		}
		uint32_t pillBg = !unlocked
			? (sel ? 0xFF64748Bu : 0xFFD5DDE6u)
			: (sel ? 0xFFFFFFFFu : 0xFFF1F5F9u);
		uint32_t pillFg = !unlocked
			? (sel ? 0xFFFFFFFFu : HOME_COL_INK_SUB)
			: (sel ? 0xFF0F766Eu : HOME_COL_INK);
		DrawRoundedRectFill(painter, cx + 22, cy + 78, 292, 34, 3, pillBg);
		DrawLabelBoldFit(ext, painter, 9, 7, 276, pillFg,
			detail, cx + 168, cy + 95, mALIGN_HCENTER | mALIGN_VCENTER);
	}
}

/*
 * Blends a single ARGB pixel onto dst at (x, y) using standard source-over alpha.
 * Out-of-bounds coordinates and fully transparent pixels are safe no-ops.
 */
static inline void BlendPixelArgb(struct mImage* dst, int x, int y, uint32_t argb) {
	if (!dst || x < 0 || y < 0 || x >= (int) dst->width || y >= (int) dst->height) {
		return;
	}
	uint32_t sa = (argb >> 24) & 0xFFu;
	if (sa == 0u) {
		return;
	}
	if (sa == 255u) {
		mImageSetPixel(dst, (unsigned) x, (unsigned) y, argb);
		return;
	}
	uint32_t sr = (argb >> 16) & 0xFFu;
	uint32_t sg = (argb >> 8) & 0xFFu;
	uint32_t sb = argb & 0xFFu;
	uint32_t dp = mImageGetPixel(dst, (unsigned) x, (unsigned) y);
	uint32_t dr = (dp >> 16) & 0xFFu;
	uint32_t dg = (dp >> 8) & 0xFFu;
	uint32_t db = dp & 0xFFu;
	uint32_t ia = 255u - sa;
	uint32_t or_ = (sr * sa + dr * ia + 127u) / 255u;
	uint32_t og_ = (sg * sa + dg * ia + 127u) / 255u;
	uint32_t ob_ = (sb * sa + db * ia + 127u) / 255u;
	mImageSetPixel(dst, (unsigned) x, (unsigned) y, 0xFF000000u | (or_ << 16) | (og_ << 8) | ob_);
}

/*
 * Draws a horizontal alpha-blended scanline clipped to [clipX0, clipX1) inside dst.
 */
static void DrawClippedHLineAlpha(struct mImage* dst, int x0, int x1, int y, int clipX0, int clipX1, uint32_t argb) {
	if (!dst || y < 0 || y >= (int) dst->height) {
		return;
	}
	if (x0 < clipX0) {
		x0 = clipX0;
	}
	if (x1 > clipX1) {
		x1 = clipX1;
	}
	for (int x = x0; x < x1; ++x) {
		BlendPixelArgb(dst, x, y, argb);
	}
}

/*
 * Draws a Sword & Shield style slanted parallelogram / trapezoid clipped strictly
 * to [clipX0, clipX1) x [clipY0, clipY1) so angled League stripes never bleed past borders.
 */
static void DrawClippedSlantedBand(
	struct mImage* dst,
	int topX0, int topX1, int botX0, int botX1,
	int y0, int y1,
	int clipX0, int clipY0, int clipX1, int clipY1,
	uint32_t argb) {
	if (!dst || y1 <= y0) {
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int pTopX0 = topX0 * S, pTopX1 = topX1 * S, pBotX0 = botX0 * S, pBotX1 = botX1 * S;
	int py0 = y0 * S, py1 = y1 * S;
	int pcX0 = clipX0 * S, pcY0 = clipY0 * S, pcX1 = clipX1 * S, pcY1 = clipY1 * S;
	int span = py1 - py0;
	int sy0 = (py0 < pcY0) ? pcY0 : py0;
	int sy1 = (py1 > pcY1) ? pcY1 : py1;
	for (int y = sy0; y < sy1; ++y) {
		int t = y - py0;
		int lx = pTopX0 + ((pBotX0 - pTopX0) * t) / span;
		int rx = pTopX1 + ((pBotX1 - pTopX1) * t) / span;
		DrawClippedHLineAlpha(dst, lx, rx, y, pcX0, pcX1, argb);
	}
}

/*
 * Draws a subtle wireframe Pokeball watermark clipped to the League Card interior.
 */
static void DrawClippedPokeballWatermark(
	struct mImage* dst, int cx, int cy, int r, int ringW,
	int clipX0, int clipY0, int clipX1, int clipY1, uint32_t argb) {
	if (!dst || r <= ringW) {
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int pcx = cx * S, pcy = cy * S, pr = r * S, pRingW = ringW * S;
	int pcX0 = clipX0 * S, pcY0 = clipY0 * S, pcX1 = clipX1 * S, pcY1 = clipY1 * S;
	int innerR = (pr * 32) / 100;
	int rOuter2 = pr * pr;
	int rInner2 = (pr - pRingW) * (pr - pRingW);
	int cOuter2 = innerR * innerR;
	int cInner2 = (innerR > pRingW) ? (innerR - pRingW) * (innerR - pRingW) : 0;
	int halfBar = (pRingW + 1) / 2;
	int sy0 = (pcy - pr < pcY0) ? pcY0 : (pcy - pr);
	int sy1 = (pcy + pr > pcY1) ? pcY1 : (pcy + pr);
	int sx0 = (pcx - pr < pcX0) ? pcX0 : (pcx - pr);
	int sx1 = (pcx + pr > pcX1) ? pcX1 : (pcx + pr);
	for (int y = sy0; y < sy1; ++y) {
		int dy = y - pcy;
		int dy2 = dy * dy;
		bool onBar = (dy >= -halfBar && dy <= halfBar);
		for (int x = sx0; x < sx1; ++x) {
			int dx = x - pcx;
			int d2 = dx * dx + dy2;
			bool onOuter = (d2 <= rOuter2 && d2 >= rInner2);
			bool onCenter = (d2 <= cOuter2 && d2 >= cInner2);
			bool onSplit = (onBar && d2 <= rOuter2 && d2 > cOuter2);
			if (onOuter || onCenter || onSplit) {
				BlendPixelArgb(dst, x, y, argb);
			}
		}
	}
}

/*
 * Draws an octagonal Colosseum Conquest medal at (cx, cy) with radius r.
 *   state == 0 : uncleared etched outline
 *   state == 1 : Standard clear (cup accent rim + teal faceted body + white diamond)
 *   state == 2 : Master clear (deep amber rim + gold faceted body + gleam highlight)
 */
static void DrawReportOctagonBadge(struct mImage* dst, int cx, int cy, int r, uint8_t state, uint32_t cupAccent) {
	if (!dst || r < 4) {
		return;
	}
	const int S = (int) POKE_EXT_UI_SCALE;
	int pcx = cx * S, pcy = cy * S, pr = r * S;
	uint32_t rimCol = (state == 2u) ? 0xFFD97706u : ((state == 1u) ? cupAccent : 0xFFCBD5E1u);
	uint32_t fillCol = (state == 2u) ? 0xFFFBBF24u : ((state == 1u) ? 0xFF14B8A6u : 0xFFF1F5F9u);
	uint32_t outLine = (state == 2u) ? 0xFF92400Eu : ((state == 1u) ? 0xFF0F766Eu : 0xFF94A3B8u);
	int diagOuter = (pr * 142) / 100;
	int rInner = pr - 3 * S;
	int diagInner = (rInner * 142) / 100;
	int rBorder = pr - S;
	int diagBorder = (rBorder * 142) / 100;
	for (int dy = -pr; dy <= pr; ++dy) {
		int ady = (dy < 0) ? -dy : dy;
		for (int dx = -pr; dx <= pr; ++dx) {
			int adx = (dx < 0) ? -dx : dx;
			if (adx > pr || ady > pr || adx + ady > diagOuter) {
				continue;
			}
			uint32_t col = outLine;
			if (adx <= rInner && ady <= rInner && adx + ady <= diagInner) {
				col = fillCol;
				if (state >= 1u) {
					int sum = dx + dy;
					if (adx + ady <= 3 * S) {
						col = 0xFFFFFFFFu;
					} else if (sum >= -6 * S && sum <= -3 * S && dy < 4 * S) {
						col = (state == 2u) ? 0xFFFEF3C7u : 0xFFCCFBF1u;
					}
				}
			} else if (adx <= rBorder && ady <= rBorder && adx + ady <= diagBorder) {
				col = rimCol;
			}
			BlendPixelArgb(dst, pcx + dx, pcy + dy, col);
		}
	}
}

/*
 * Draws a circular status badge with a crisp checkmark (ok == true) or '!' (ok == false).
 */
static void DrawReportStatusCircle(struct mImage* dst, struct mPainter* painter, int cx, int cy, int r, bool ok) {
	uint32_t bg = ok ? 0xFF059669u : 0xFFDC2626u;
	DrawFilledEllipseAlpha(dst, cx, cy, r, r, bg);
	if (ok) {
		/* Crisp 3px checkmark stroke */
		for (int t = 0; t <= 5; ++t) {
			int px = cx - 7 + t;
			int py = cy + t;
			DrawBox(painter, px, py - 1, 2, 3, 0xFFFFFFFFu, 0, 0);
		}
		for (int t = 0; t <= 9; ++t) {
			int px = cx - 2 + t;
			int py = cy + 5 - t;
			DrawBox(painter, px, py - 1, 2, 3, 0xFFFFFFFFu, 0, 0);
		}
	} else {
		DrawBox(painter, cx - 2, cy - 8, 4, 10, 0xFFFFFFFFu, 0, 0);
		DrawBox(painter, cx - 2, cy + 4, 4, 4, 0xFFFFFFFFu, 0, 0);
	}
}

/*
 * Renders the 720x480 Sword & Shield inspired full-size Poketopia Report Sheet
 * covering SAVE_CONFIRM (1), SAVE_WRITING (4), SAVE_DONE (5), and SAVE_ERROR (6).
 *
 * Precondition: ext/painter/pkt are non-NULL and pkt->modalKind is one of the four
 * Report modal states. All displayed metrics come strictly from HPTC v1 (464 B ABI).
 */
static void RenderHomeReportSheet(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	const struct PoketopiaHomePacket* pkt) {
	static const struct {
		const char* name;
		uint32_t accent;
	} sCupInfo[8] = {
		{ "ゲート",     0xFF0D9488u },
		{ "サンセット", 0xFFEA580Cu },
		{ "ファクトリ", 0xFF0284C7u },
		{ "キャッスル", 0xFF7C3AEDu },
		{ "スタービュー", 0xFFDB2777u },
		{ "リバース",   0xFF4F46E5u },
		{ "サバイバル", 0xFF059669u },
		{ "ネオン",     0xFFE11D48u },
	};
	static const char* const sRankLabels[7] = {
		"ビギナー", "ルーキー", "チャレンジャー", "ベテラン",
		"エキスパート", "マスター", "Gチャンピオン"
	};

	uint8_t mk = pkt->modalKind;
	bool isWriting = (mk == POKE_HOME_MODAL_SAVE_WRITING);
	bool isDone = (mk == POKE_HOME_MODAL_SAVE_DONE);
	bool isErr = (mk == POKE_HOME_MODAL_SAVE_ERROR);
	bool isFemale = (pkt->trainerGender != 0u);

	uint32_t stateAccent = 0xFF0D9488u;
	uint32_t stateAccentHi = 0xFF14B8A6u;
	const char* statePill = "記録の確認";
	if (isWriting) {
		stateAccent = 0xFFD97706u;
		stateAccentHi = 0xFFF59E0Bu;
		statePill = "書きこみ中…";
	} else if (isDone) {
		stateAccent = 0xFF059669u;
		stateAccentHi = 0xFF10B981u;
		statePill = "書きこみ完了";
	} else if (isErr) {
		stateAccent = 0xFFDC2626u;
		stateAccentHi = 0xFFEF4444u;
		statePill = "書きこみ失敗";
	}

	/* 1. Full-screen frosted dark scrim + crisp white Report Sheet chassis */
	DrawBox(painter, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xB80B1220u, 0, 0);

	int sx = 20, sy = 18, sw = 680, sh = 444;
	DrawCardDropShadow(painter, sx, sy, sw, sh, 8, true);
	DrawRoundedRectFill(painter, sx, sy, sw, sh, 8, 0xFFFFFFFFu);

	/* 2. Sword & Shield Diagonal Sports Header Band (y = 20..68) */
	int hh = 50;
	DrawBox(painter, sx + 2, sy + 2, sw - 4, hh - 2, 0xFFF1F5F9u, 0, 0);
	DrawClippedSlantedBand(ext->canvas,
		sx + 2, sx + 382, sx + 2, sx + 356,
		sy + 2, sy + hh,
		sx + 2, sy + 2, sx + sw - 2, sy + hh,
		0xFF0F172Au);
	DrawClippedSlantedBand(ext->canvas,
		sx + 388, sx + 404, sx + 362, sx + 378,
		sy + 2, sy + hh,
		sx + 2, sy + 2, sx + sw - 2, sy + hh,
		stateAccent);
	DrawClippedSlantedBand(ext->canvas,
		sx + 409, sx + 416, sx + 383, sx + 390,
		sy + 2, sy + hh,
		sx + 2, sy + 2, sx + sw - 2, sy + hh,
		stateAccentHi);
	DrawBox(painter, sx + 2, sy + hh, sw - 4, 1, 0xFFCBD5E1u, 0, 0);

	struct mImage* reportEmblem = LoadUiSprite(ext, POKE_UI_EMBLEM_REPORT);
	if (reportEmblem) {
		CompositeImageScaledAlpha(ext->canvas, reportEmblem, sx + 16, sy + 9, 34, 34, 1.0f);
	} else {
		DrawRoundedRectFill(painter, sx + 18, sy + 11, 30, 30, 5, stateAccent);
		DrawLabelBold(ext, painter, 10, 0xFFFFFFFFu, "R", sx + 33, sy + 26, mALIGN_HCENTER | mALIGN_VCENTER);
	}
	DrawLabelBold(ext, painter, 14, 0xFFFFFFFFu, "レポート", sx + 58, sy + 25, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabel(painter, 7, 0xFF94A3B8u, "ADVENTURE REPORT", sx + 148, sy + 27, mALIGN_LEFT | mALIGN_VCENTER);

	DrawLabelBold(ext, painter, 9, 0xFF334155u, "ポケトピア ホーム", sx + 528, sy + 26, mALIGN_RIGHT | mALIGN_VCENTER);
	DrawRoundedRectFill(painter, sx + 542, sy + 13, 120, 26, 12, stateAccent);
	DrawLabelBoldFit(ext, painter, 9, 8, 108, 0xFFFFFFFFu,
		statePill, sx + 602, sy + 26, mALIGN_HCENTER | mALIGN_VCENTER);

	/* 3. Left Column: Sword & Shield League Card Portrait (x=34, y=78, w=206, h=202) */
	int lx = 34, ly = 78, lw = 206, lh = 202;
	int portH = 150;
	DrawRoundedRectFill(painter, lx, ly, lw, lh, 7, 0xFFF8FAFCu);

	/* Clipped diagonal League sash matching protagonist: Red (crimson) / Blue (cerulean) */
	uint32_t sashLight = isFemale ? 0xFFE0F2FEu : 0xFFFEE2E2u;
	uint32_t sashMid   = isFemale ? 0x6038BDF8u : 0x5A443F5Eu;
	uint32_t sashBold  = isFemale ? 0xDC0284C7u : 0xDCE11D48u;
	if (!isFemale) {
		sashMid = 0x5AF43F5Eu;
	}
	DrawClippedSlantedBand(ext->canvas,
		lx + lw, lx + lw + 160, lx, lx + lw,
		ly + 1, ly + portH,
		lx + 1, ly + 1, lx + lw - 1, ly + portH,
		sashLight);
	DrawClippedSlantedBand(ext->canvas,
		lx + lw - 16, lx + lw + 36, lx - 24, lx + 28,
		ly + 36, ly + portH,
		lx + 1, ly + 1, lx + lw - 1, ly + portH,
		sashMid);
	DrawClippedSlantedBand(ext->canvas,
		lx + lw - 4, lx + lw + 12, lx - 10, lx + 8,
		ly + 108, ly + portH,
		lx + 1, ly + 1, lx + lw - 1, ly + portH,
		sashBold);
	DrawClippedPokeballWatermark(ext->canvas,
		lx + lw - 34, ly + 44, 44, 4,
		lx + 1, ly + 1, lx + lw - 1, ly + portH,
		0x180F172Au);

	/* Subtle studio shadow + 2x integer-scaled FRLG protagonist pixel sprite */
	DrawFilledEllipseAlpha(ext->canvas, lx + lw / 2, ly + 134, 48, 8, 0x260F172Au);
	struct mImage* trImg = LoadUiSprite(ext, isFemale ? POKE_UI_TRAINER_LEAF : POKE_UI_TRAINER_RED);
	if (trImg) {
		int scale = (trImg->width <= 64u && trImg->height <= 64u) ? 2 : 1;
		int tw = (int) trImg->width * scale;
		int th = (int) trImg->height * scale;
		CompositeImageNearestInt(ext->canvas, trImg, lx + (lw - tw) / 2, ly + 16 + (128 - th) / 2, scale);
	} else {
		/* Graceful zero-PNG geometric trainer emblem fallback */
		DrawFilledEllipseAlpha(ext->canvas, lx + lw / 2, ly + 78, 36, 36, isFemale ? 0xFF0284C7u : 0xFFE11D48u);
		DrawLabelBold(ext, painter, 14, 0xFFFFFFFFu, isFemale ? "BLUE" : "RED",
			lx + lw / 2, ly + 78, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Rank + Rating corner chips on League Card */
	uint8_t rTier = (pkt->poketopiaRankTier < 7u) ? pkt->poketopiaRankTier : 6u;
	uint32_t rankBg = (rTier >= 5u) ? 0xFFD97706u : ((rTier >= 3u) ? 0xFFE11D48u : 0xFF0284C7u);
	DrawRoundedRectFill(painter, lx + 8, ly + 8, 86, 18, 4, rankBg);
	DrawLabelBoldFit(ext, painter, 8, 6, 78, 0xFFFFFFFFu,
		sRankLabels[rTier], lx + 51, ly + 17, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawRoundedRectFill(painter, lx + lw - 66, ly + 8, 58, 18, 4, 0xDC0F172Au);
	char rateTxt[24];
	snprintf(rateTxt, sizeof(rateTxt), "R%u", (unsigned) pkt->poketopiaRating);
	DrawLabelBoldFit(ext, painter, 8, 6, 52, 0xFFF8FAFCu,
		rateTxt, lx + lw - 37, ly + 17, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Trainer Identity Footer inside League Card */
	int fy = ly + portH;
	DrawBox(painter, lx + 1, fy, lw - 2, lh - portH - 1, 0xFFFFFFFFu, 0, 0);
	DrawBox(painter, lx + 1, fy, lw - 2, 1, 0xFFCBD5E1u, 0, 0);
	const char* tName = (pkt->trainerNameUtf8[0] != '\0')
		? (const char*) pkt->trainerNameUtf8
		: (isFemale ? "ブルー" : "レッド");
	DrawLabelBoldFit(ext, painter, 11, 8, 118, HOME_COL_INK,
		tName, lx + 12, fy + 16, mALIGN_LEFT | mALIGN_VCENTER);
	DrawLabel(painter, 7, 0xFF64748Bu,
		isFemale ? "KANTO BLUE" : "KANTO RED",
		lx + lw - 10, fy + 16, mALIGN_RIGHT | mALIGN_VCENTER);
	DrawLabel(painter, 8, 0xFF64748Bu, "プレイ時間", lx + 12, fy + 38, mALIGN_LEFT | mALIGN_VCENTER);
	char ptBuf[24];
	snprintf(ptBuf, sizeof(ptBuf), "%u:%02u", (unsigned) pkt->playTimeHours, (unsigned) pkt->playTimeMinutes);
	DrawLabelBold(ext, painter, 10, HOME_COL_INK, ptBuf, lx + lw - 12, fy + 38, mALIGN_RIGHT | mALIGN_VCENTER);
	DrawRoundedRectBorder(painter, lx, ly, lw, lh, 7, 0xFFCBD5E1u, 1);

	/* 4. Right Top Metrics: Quest Completion % + BP/Money + Wins/PC (x=254, y=78, w=432, h=60) */
	int rx = 254, ry = 78, rw = 432;
	int qw = 208, qh = 60;
	unsigned qPct = (pkt->questCompletionPercent <= 100u) ? (unsigned) pkt->questCompletionPercent : 100u;
	bool isQ100 = (pkt->questActiveTotal > 0u && qPct >= 100u);
	DrawRoundedRectFill(painter, rx, ry, qw, qh, 6, isQ100 ? 0xFFFFFBEBu : 0xFFF8FAFCu);
	DrawRoundedRectBorder(painter, rx, ry, qw, qh, 6, isQ100 ? 0xFFD97706u : 0xFFCBD5E1u, isQ100 ? 2 : 1);
	DrawRoundedRectFill(painter, rx + 3, ry + 8, 4, qh - 16, 2, 0xFFD97706u);
	DrawLabelBold(ext, painter, 8, isQ100 ? 0xFF78350Fu : 0xFF475569u,
		"クエスト達成率", rx + 14, ry + 13, mALIGN_LEFT | mALIGN_VCENTER);
	char qCnt[24];
	snprintf(qCnt, sizeof(qCnt), "%u/%u", (unsigned) pkt->questCompletedCount, (unsigned) pkt->questActiveTotal);
	DrawLabel(painter, 8, 0xFF64748Bu, qCnt, rx + qw - 10, ry + 13, mALIGN_RIGHT | mALIGN_VCENTER);
	char qPctBuf[16];
	snprintf(qPctBuf, sizeof(qPctBuf), "%u%%", qPct);
	DrawLabelBold(ext, painter, 15, isQ100 ? 0xFFB45309u : HOME_COL_INK,
		qPctBuf, rx + 14, ry + 34, mALIGN_LEFT | mALIGN_VCENTER);
	if (isQ100) {
		DrawRoundedRectFill(painter, rx + 88, ry + 25, 78, 17, 8, 0xFFD97706u);
		DrawLabelBold(ext, painter, 7, 0xFFFFFFFFu, "COMPLETE", rx + 127, ry + 33, mALIGN_HCENTER | mALIGN_VCENTER);
	}
	int pbx = rx + 14, pby = ry + 48, pbw = qw - 24;
	DrawRoundedRectFill(painter, pbx, pby, pbw, 5, 2, 0xFFE2E8F0u);
	if (qPct > 0u) {
		int fw = (int) ((pbw * qPct) / 100u);
		if (fw < 4) {
			fw = 4;
		}
		DrawRoundedRectFill(painter, pbx, pby, fw, 5, 2, isQ100 ? 0xFFF59E0Bu : 0xFFD97706u);
	}

	int mx1 = rx + qw + 8, mw = 104;
	DrawRoundedRectFill(painter, mx1, ry, mw, qh, 6, 0xFFF8FAFCu);
	DrawRoundedRectBorder(painter, mx1, ry, mw, qh, 6, 0xFFCBD5E1u, 1);
	DrawLabel(painter, 7, 0xFF64748Bu, "BP / お金", mx1 + 10, ry + 13, mALIGN_LEFT | mALIGN_VCENTER);
	char bpBuf[24];
	snprintf(bpBuf, sizeof(bpBuf), "%u BP", (unsigned) pkt->playerBp);
	DrawLabelBoldFit(ext, painter, 10, 8, mw - 18, 0xFF0284C7u,
		bpBuf, mx1 + 10, ry + 32, mALIGN_LEFT | mALIGN_VCENTER);
	char monBuf[32];
	FormatScoutYen(pkt->playerMoney, monBuf, sizeof(monBuf), false);
	DrawLabelFit(painter, 8, 7, mw - 18, 0xFF334155u,
		monBuf, mx1 + 10, ry + 49, mALIGN_LEFT | mALIGN_VCENTER);

	int mx2 = mx1 + mw + 8;
	DrawRoundedRectFill(painter, mx2, ry, mw, qh, 6, 0xFFF8FAFCu);
	DrawRoundedRectBorder(painter, mx2, ry, mw, qh, 6, 0xFFCBD5E1u, 1);
	DrawLabel(painter, 7, 0xFF64748Bu, "通算 / PC", mx2 + 10, ry + 13, mALIGN_LEFT | mALIGN_VCENTER);
	char winBuf[24];
	snprintf(winBuf, sizeof(winBuf), "%u勝", (unsigned) pkt->totalWins);
	DrawLabelBoldFit(ext, painter, 10, 8, mw - 18, HOME_COL_INK,
		winBuf, mx2 + 10, ry + 32, mALIGN_LEFT | mALIGN_VCENTER);
	char pcBuf[24];
	snprintf(pcBuf, sizeof(pcBuf), "PC %u匹", (unsigned) pkt->pcMonCount);
	DrawLabelFit(painter, 8, 7, mw - 18, 0xFF334155u,
		pcBuf, mx2 + 10, ry + 49, mALIGN_LEFT | mALIGN_VCENTER);

	/* 5. Right Bottom: 8 Colosseum Conquest Badges Case (x=254, y=146, w=432, h=134) */
	int by0 = ry + qh + 8, bh0 = 134;
	DrawRoundedRectFill(painter, rx, by0, rw, bh0, 6, 0xFFF8FAFCu);
	DrawRoundedRectBorder(painter, rx, by0, rw, bh0, 6, 0xFFCBD5E1u, 1);
	DrawLabelBold(ext, painter, 8, 0xFF1E293Bu, "コロシアム制覇バッジ", rx + 12, by0 + 15, mALIGN_LEFT | mALIGN_VCENTER);

	unsigned stdCnt = CountMaskBits8((uint8_t) (pkt->cupsClearedStdMask | pkt->cupsClearedMasterMask));
	unsigned mstCnt = CountMaskBits8(pkt->cupsClearedMasterMask);
	char stdBuf[24], mstBuf[24];
	snprintf(stdBuf, sizeof(stdBuf), "通常 %u/8", stdCnt);
	snprintf(mstBuf, sizeof(mstBuf), "マスター %u/8", mstCnt);
	DrawRoundedRectFill(painter, rx + rw - 178, by0 + 6, 80, 18, 9, 0xFFCCFBF1u);
	DrawLabelBoldFit(ext, painter, 8, 7, 72, 0xFF0F766Eu, stdBuf, rx + rw - 138, by0 + 15, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawRoundedRectFill(painter, rx + rw - 92, by0 + 6, 82, 18, 9, 0xFFFEF3C7u);
	DrawLabelBoldFit(ext, painter, 8, 7, 74, 0xFFB45309u, mstBuf, rx + rw - 51, by0 + 15, mALIGN_HCENTER | mALIGN_VCENTER);

	int cw = 98, ch = 44, gx = 6, gy = 6;
	int gridX0 = rx + 11, gridY0 = by0 + 30;
	for (unsigned idx = 0; idx < 8u; ++idx) {
		int cx0 = gridX0 + (int) (idx % 4u) * (cw + gx);
		int cy0 = gridY0 + (int) (idx / 4u) * (ch + gy);
		uint8_t bit = (uint8_t) (1u << idx);
		uint8_t cState = 0u;
		if ((pkt->cupsClearedMasterMask & bit) != 0u) {
			cState = 2u;
		} else if ((pkt->cupsClearedStdMask & bit) != 0u) {
			cState = 1u;
		}
		uint32_t tbg = (cState == 2u) ? 0xFFFFFBEBu : ((cState == 1u) ? 0xFFFFFFFFu : 0xFFF1F5F9u);
		uint32_t tbd = (cState == 2u) ? 0xFFD97706u : ((cState == 1u) ? 0xFF0D9488u : 0xFFE2E8F0u);
		uint32_t lcol = (cState == 2u) ? 0xFF78350Fu : ((cState == 1u) ? HOME_COL_INK : 0xFF94A3B8u);
		uint32_t scol = (cState == 2u) ? 0xFFB45309u : ((cState == 1u) ? 0xFF0D9488u : 0xFF94A3B8u);
		const char* subTxt = (cState == 2u) ? "MASTER" : ((cState == 1u) ? "CLEAR" : "---");

		DrawRoundedRectFill(painter, cx0, cy0, cw, ch, 5, tbg);
		DrawRoundedRectBorder(painter, cx0, cy0, cw, ch, 5, tbd, 1);
		DrawReportOctagonBadge(ext->canvas, cx0 + 18, cy0 + ch / 2, 11, cState, sCupInfo[idx].accent);
		DrawLabelBoldFit(ext, painter, 8, 6, 58, lcol,
			sCupInfo[idx].name, cx0 + 34, cy0 + 15, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(painter, 7, scol, subTxt, cx0 + 34, cy0 + 31, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* 6. Middle Full-Width Party Showcase (x=34, y=290, w=652, h=86) */
	int px = 34, py = 290, pw = 652, ph = 86;
	DrawRoundedRectFill(painter, px, py, pw, ph, 7, 0xFFF8FAFCu);
	DrawRoundedRectBorder(painter, px, py, pw, ph, 7, 0xFFCBD5E1u, 1);
	DrawRoundedRectFill(painter, px + 1, py + 1, 28, ph - 2, 6, 0xFF0F172Au);
	DrawBox(painter, px + 20, py + 1, 9, ph - 2, 0xFF0F172Au, 0, 0);
	static const char* const sPartyVert[3] = { "手", "持", "ち" };
	for (int k = 0; k < 3; ++k) {
		DrawLabelBold(ext, painter, 9, 0xFFF8FAFCu, sPartyVert[k],
			px + 15, py + 20 + k * 21, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	int slotW = 96, slotH = 70, slotGap = 7;
	int sx0 = px + 38, sy0 = py + 8;
	for (unsigned i = 0; i < 6u; ++i) {
		int tx = sx0 + (int) i * (slotW + slotGap);
		const struct PoketopiaHomeMonSlot* mon = &pkt->previewMons[i];
		DrawRoundedRectFill(painter, tx, sy0, slotW, slotH, 6, 0xFFFFFFFFu);
		DrawClippedSlantedBand(ext->canvas,
			tx + slotW - 1, tx + slotW - 1, tx + 52, tx + slotW - 1,
			sy0 + 34, sy0 + slotH - 1,
			tx + 1, sy0 + 1, tx + slotW - 1, sy0 + slotH - 1,
			0xFFF1F5F9u);
		DrawRoundedRectBorder(painter, tx, sy0, slotW, slotH, 6, 0xFFCBD5E1u, 1);

		if (mon->species != 0u) {
			struct mImage* frontImg = LoadCachedSprite(ext, POKE_SPRITE_FRONT, mon->species);
			if (frontImg) {
				/* Shift sprite slightly right so wide wings clear top-left Lv pill cleanly */
				CompositeSpriteTrimmedCentered(ext->canvas, frontImg, tx + 54, sy0 + 31, 1, 1.0f, mon->hpPercent == 0u);
			} else {
				DrawFilledEllipseAlpha(ext->canvas, tx + 54, sy0 + 34, 14, 14, 0xFFE2E8F0u);
			}
			DrawRoundedRectFill(painter, tx + 4, sy0 + 4, 34, 14, 3, 0xE01E293Bu);
			char lvBuf[16];
			snprintf(lvBuf, sizeof(lvBuf), "Lv%u", (unsigned) mon->level);
			DrawLabelBoldFit(ext, painter, 7, 6, 30, 0xFFFFFFFFu,
				lvBuf, tx + 21, sy0 + 11, mALIGN_HCENTER | mALIGN_VCENTER);
			if (mon->heldItem != 0u) {
				DrawFilledEllipseAlpha(ext->canvas, tx + slotW - 9, sy0 + 10, 4, 4, 0xFFF59E0Bu);
			}
			/* HP bar */
			int hbx = tx + 8, hby = sy0 + slotH - 8, hbw = slotW - 16;
			DrawRoundedRectFill(painter, hbx, hby, hbw, 4, 2, 0xFFE2E8F0u);
			unsigned hpPct = (mon->hpPercent <= 100u) ? (unsigned) mon->hpPercent : 100u;
			if (hpPct > 0u) {
				int hfw = (int) ((hbw * hpPct) / 100u);
				if (hfw < 3) {
					hfw = 3;
				}
				uint32_t hpCol = (hpPct > 50u) ? 0xFF10B981u : ((hpPct > 20u) ? 0xFFF59E0Bu : 0xFFEF4444u);
				DrawRoundedRectFill(painter, hbx, hby, hfw, 4, 2, hpCol);
			}
		} else {
			DrawClippedPokeballWatermark(ext->canvas,
				tx + slotW / 2, sy0 + slotH / 2, 16, 2,
				tx + 2, sy0 + 2, tx + slotW - 2, sy0 + slotH - 2,
				0x3094A3B8u);
		}
	}

	/* 7. Bottom Action / Feedback Area (y = 386..462) */
	int ay = 386;
	int gyBot = sy + sh - 22;
	DrawBox(painter, sx + 2, ay, sw - 4, gyBot - ay, 0xFFF8FAFCu, 0, 0);
	DrawBox(painter, sx + 2, ay, sw - 4, 1, 0xFFCBD5E1u, 0, 0);

	const char* guideSpec = "";
	if (isWriting) {
		DrawRoundedRectFill(painter, sx + 20, ay + 10, 464, 34, 6, 0xFFFFFBEBu);
		DrawRoundedRectBorder(painter, sx + 20, ay + 10, 464, 34, 6, 0xFFF59E0Bu, 1);
		DrawLabelBoldFit(ext, painter, 9, 8, 444, 0xFF92400Eu,
			"レポートに 書きこんでいます… でんげんを きらないで ください",
			sx + 34, ay + 27, mALIGN_LEFT | mALIGN_VCENTER);
		DrawRoundedRectFill(painter, sx + 500, ay + 10, 162, 34, 6, 0xFFD97706u);
		DrawLabelBold(ext, painter, 10, 0xFFFFFFFFu, "● ● ○  SAVING",
			sx + 581, ay + 27, mALIGN_HCENTER | mALIGN_VCENTER);
		guideSpec = "Flash セーブデータへ書きこみ中…";
	} else if (isDone || isErr) {
		DrawReportStatusCircle(ext->canvas, painter, sx + 36, ay + 27, 16, isDone);
		char resLine[128];
		if (isDone) {
			snprintf(resLine, sizeof(resLine), "%sは レポートに しっかり かきこんだ！", tName);
		} else {
			snprintf(resLine, sizeof(resLine), "レポートの 書きこみに 失敗しました（Flash保存エラー）");
		}
		DrawLabelBoldFit(ext, painter, 11, 8, 446, isDone ? 0xFF065F46u : 0xFF991B1Bu,
			resLine, sx + 64, ay + 19, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelFit(painter, 8, 7, 446, 0xFF475569u,
			isDone ? "現在の手持ち・制覇記録・クエスト進捗の保存が完了しました" : "セーブ領域の書き込みを確認してから再度お試しください",
			sx + 64, ay + 39, mALIGN_LEFT | mALIGN_VCENTER);
		int bx = sx + 524, by = ay + 7, bw = 138, bh = 40;
		DrawRoundedRectFill(painter, bx, by, bw, bh, 6, stateAccent);
		DrawRoundedRectBorder(painter, bx, by, bw, bh, 6, isDone ? 0xFF047857u : 0xFF991B1Bu, 2);
		DrawRoundedRectBorder(painter, bx + 2, by + 2, bw - 4, bh - 4, 4, 0xB0FFFFFFu, 1);
		DrawLabelBold(ext, painter, 10, 0xFFFFFFFFu, "▶ もどる",
			bx + bw / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
		guideSpec = "[A] / [B] ホーム画面へもどる";
	} else {
		/* SAVE_CONFIRM */
		DrawLabelBoldFit(ext, painter, 10, 8, 354, HOME_COL_INK,
			"これまでの かつやくを レポートに 書きこみますか？",
			sx + 20, ay + 19, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelFit(painter, 8, 7, 354, 0xFF64748Bu,
			"手持ち・PC・BP・お金・制覇記録をセーブデータへ保存します",
			sx + 20, ay + 39, mALIGN_LEFT | mALIGN_VCENTER);

		int b0x = sx + 386, b0y = ay + 7, b0w = 166, b0h = 40;
		bool sel0 = (pkt->modalCursor == 0u);
		DrawRoundedRectFill(painter, b0x, b0y, b0w, b0h, 6, sel0 ? 0xFF0D9488u : 0xFFFFFFFFu);
		DrawRoundedRectBorder(painter, b0x, b0y, b0w, b0h, 6, sel0 ? 0xFF0F766Eu : 0xFFCBD5E1u, sel0 ? 2 : 1);
		if (sel0) {
			DrawRoundedRectBorder(painter, b0x + 2, b0y + 2, b0w - 4, b0h - 4, 4, 0xB0FFFFFFu, 1);
		}
		DrawLabelBoldFit(ext, painter, 10, 8, b0w - 16, sel0 ? 0xFFFFFFFFu : 0xFF1E293Bu,
			sel0 ? "▶ レポートを書く" : "レポートを書く",
			b0x + b0w / 2, b0y + b0h / 2, mALIGN_HCENTER | mALIGN_VCENTER);

		int b1x = sx + 562, b1y = ay + 7, b1w = 102, b1h = 40;
		bool sel1 = (pkt->modalCursor != 0u);
		DrawRoundedRectFill(painter, b1x, b1y, b1w, b1h, 6, sel1 ? 0xFF334155u : 0xFFFFFFFFu);
		DrawRoundedRectBorder(painter, b1x, b1y, b1w, b1h, 6, sel1 ? 0xFF1E293Bu : 0xFFCBD5E1u, sel1 ? 2 : 1);
		if (sel1) {
			DrawRoundedRectBorder(painter, b1x + 2, b1y + 2, b1w - 4, b1h - 4, 4, 0xB0FFFFFFu, 1);
		}
		DrawLabelBoldFit(ext, painter, 10, 8, b1w - 14, sel1 ? 0xFFFFFFFFu : 0xFF475569u,
			sel1 ? "▶ やめる" : "やめる",
			b1x + b1w / 2, b1y + b1h / 2, mALIGN_HCENTER | mALIGN_VCENTER);

		guideSpec = "[◀/▶] 選択  [A] 決定  [B] やめる  [L/R] 主人公切替(レッド/ブルー)";
	}

	/* Bottom dark key-guide strip inside Report Sheet */
	DrawBox(painter, sx + 2, gyBot, sw - 4, (sy + sh - 2) - gyBot, 0xFF0F172Au, 0, 0);
	DrawUiChipGuide(painter, guideSpec,
		sx + 12, gyBot + 10, sx + sw - 12, 0xFFE2E8F0u, 7, mALIGN_HCENTER, NULL, NULL);

	/* Crisp state-colored outer focus frame + 1px inner white hairline */
	DrawRoundedRectBorder(painter, sx, sy, sw, sh, 8, stateAccent, 2);
	DrawRoundedRectBorder(painter, sx + 2, sy + 2, sw - 4, sh - 4, 6, 0x8CFFFFFFu, 1);
}

/*
 * Draws the centered confirmation modal (Organize / Field) or dispatches the
 * Sword & Shield full-size Report Sheet for all Save modal states.
 */
static void RenderHomeModal(
	struct GBAPoketopiaExt* ext,
	struct mPainter* painter,
	const struct PoketopiaHomePacket* pkt) {
	if (pkt->modalKind == POKE_HOME_MODAL_SAVE_CONFIRM
		|| pkt->modalKind == POKE_HOME_MODAL_SAVE_WRITING
		|| pkt->modalKind == POKE_HOME_MODAL_SAVE_DONE
		|| pkt->modalKind == POKE_HOME_MODAL_SAVE_ERROR) {
		RenderHomeReportSheet(ext, painter, pkt);
		return;
	}
	DrawBox(painter, 0, 38, POKE_EXT_WIDTH, 416, 0x990B101Bu, 0, 0);

	int dx = 148, dy = 134, dw = 424, dh = 204;
	bool isFieldWarn = (pkt->modalKind == POKE_HOME_MODAL_FIELD_CONFIRM);
	uint32_t headerAcc = isFieldWarn ? HOME_COL_CRIMSON : HOME_COL_COBALT;
	DrawCardDropShadow(painter, dx, dy, dw, dh, 5, true);
	DrawRoundedRectFill(painter, dx, dy, dw, dh, 5, 0xFFFFFFFFu);
	DrawRoundedRectBorder(painter, dx, dy, dw, dh, 5, headerAcc, 2);
	DrawBox(painter, dx + 2, dy + 2, dw - 4, 38, headerAcc, 0, 0);

	const char* mTitle = "";
	const char* mBody1 = "";
	const char* mBody2 = "";
	const char* btn0 = "";
	const char* btn1 = "";
	uint32_t btn0Accent = HOME_COL_COBALT;
	uint32_t btn1Accent = 0xFF64748Bu;

	if (pkt->modalKind == POKE_HOME_MODAL_SAVE_CONFIRM) {
		mTitle = "レポートに 書きこみますか？";
		mBody1 = "現在の手持ち・PC・BP・お金・制覇記録を";
		mBody2 = "Flashセーブデータへ保存します。";
		btn0 = "はい（レポート）";
		btn1 = "いいえ";
	} else if (pkt->modalKind == POKE_HOME_MODAL_ORGANIZE_PICK) {
		mTitle = "ポケモン整理 — 開く画面を選択";
		mBody1 = "手持ちの並び替え・持ち物確認（HPT9）か、";
		mBody2 = "PCボックスの移動・整理を選んでください。";
		btn0 = "手持ち (HPT9)";
		btn1 = "PCボックス";
		btn1Accent = HOME_COL_COBALT;
	} else {
		mTitle = "[!] フィールドモードへ移動しますか？";
		mBody1 = "ポケトピアロビーへ降りて探索・施設移動できます。";
		mBody2 = "STARTメニューの「HOME」からいつでも戻れます。";
		btn0 = "いいえ";
		btn1 = "フィールドへ行く";
		btn0Accent = 0xFF64748Bu;
		btn1Accent = HOME_COL_CRIMSON;
	}

	DrawLabelBold(ext, painter, 10, 0xFFF8FAFCu, mTitle, dx + dw / 2, dy + 20, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabel(painter, 9, HOME_COL_INK, mBody1, dx + dw / 2, dy + 70, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabel(painter, 9, HOME_COL_INK_SUB, mBody2, dx + dw / 2, dy + 94, mALIGN_HCENTER | mALIGN_VCENTER);

	for (unsigned b = 0; b < 2u; ++b) {
		int bx = dx + 26 + (int) b * 192;
		int by = dy + 120;
		bool sel = (pkt->modalCursor == b);
		uint32_t acc = (b == 0u) ? btn0Accent : btn1Accent;
		DrawRoundedRectFill(painter, bx, by, 180, 44, 4, sel ? acc : 0xFFF1F5F9u);
		DrawRoundedRectBorder(painter, bx, by, 180, 44, 4,
			sel ? (isFieldWarn && b == 1u ? HOME_COL_CRIMSON_ERR : 0xFF0369A1u) : HOME_COL_BORDER_SUBTLE, sel ? 2 : 1);
		if (sel) {
			DrawRoundedRectBorder(painter, bx + 2, by + 2, 176, 40, 2, 0x99FFFFFFu, 1);
		}
		char btnLbl[64];
		snprintf(btnLbl, sizeof(btnLbl), "%s%s", sel ? "▶ " : "", (b == 0u) ? btn0 : btn1);
		DrawLabelBoldFit(ext, painter, 9, 8, 162, sel ? 0xFFFFFFFFu : HOME_COL_INK,
			btnLbl, bx + 92, by + 22, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	DrawBox(painter, dx + 2, dy + dh - 28, dw - 4, 26, HOME_COL_CHARCOAL, 0, 0);
	DrawUiChipGuide(painter, "[◀] [▶] 切替  [A] 決定  [B] キャンセル",
		dx + 12, dy + dh - 15, dx + dw - 12, 0xFFE2E8F0u, 7, mALIGN_HCENTER, NULL, NULL);
}

/*
 * Renders the 720x480 2-tier Poketopia Home Hub (HPTC v1) in a WCS / Twilight Wings
 * inspired cool white x deep charcoal competitive anime sports aesthetic.
 */
static void RenderHomeOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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

	const struct PoketopiaHomePacket* pkt = &ext->homePacket;
	uint8_t pageMode = (pkt->pageMode < POKE_HOME_PAGE_COUNT) ? pkt->pageMode : POKE_HOME_PAGE_TOP;
	uint8_t topCursor = (pkt->cursor < POKE_HOME_TOP_COUNT) ? pkt->cursor : POKE_HOME_TOP_COLOSSEUM;
	uint8_t themeIdx = ResolveActiveHomeTheme(pageMode, topCursor);
	const struct HomeThemePalette* th = &sHomeThemes[themeIdx];
	uint16_t unlockedMask = (pkt->unlockedItemsMask != 0)
		? pkt->unlockedItemsMask
		: (uint16_t) ((1u << POKE_HOME_ITEM_COUNT) - 1u);

	DrawHomeWcsChrome(ext, &painter, pkt, pageMode, themeIdx);

	/* Context help copy follows J13 rules: never repeat menu labels verbatim. */
	const char* helpText = "";
	const char* footerSpec = "";
	if (pageMode == POKE_HOME_PAGE_PREP) {
		static const char* const sPrepHints[POKE_HOME_PREP_COUNT] = {
			"賞金で新しいLv50の仲間をガチャや指名からむかえます",
			"BPを使って能力ポイント・性格・特性・テラス・わざを整えます",
			"ボックスのポケモンから最大6組の対戦パーティを登録します",
			"手持ちと全14ボックスを移動・ならべかえ・しぼりこみします",
			"ためたBPで対戦用の道具パックや上位施設の招待状と交換します",
			"全ポケモンの種族値差分・特性・パッシブ・覚える技・ランク帯を確認します",
		};
		uint8_t sub = (pkt->subCursor < POKE_HOME_PREP_COUNT) ? pkt->subCursor : 0u;
		RenderHomePrepPage(ext, &painter, pkt, sub, unlockedMask);
		if (pkt->trainingPickActive != 0) {
			helpText = "十字キーで育てるポケモンを選び、[A]で育成画面を開きます（画面内は[ZR]/[ZL]能力⇄わざ・[START]図鑑）";
			footerSpec = "[十字]ポケモン選択 [A]育成開始 [L/R]手持ち/チーム [B]メニューへ";
		} else {
			helpText = sPrepHints[sub];
			footerSpec = "[▲/▼]移動 [A]決定 [B]トップへ [L/R]切替 [SELECT]手持ち [ZR]図鑑 [Y]全回復";
		}
	} else if (pageMode == POKE_HOME_PAGE_OTHER) {
		static const char* const sOtherHints[POKE_HOME_OTHER_COUNT] = {
			"各施設の制覇ランク・通算の勝率・連勝のきろくを見ます",
			"バトルの速さ・経験値・無料モード・バランス設定を切りかえます",
			"いまの手持ち・ボックス・BP・お金・記録をレポートに書きこみます",
			"ホウエン地方のロビーへおります（STARTのHOMEから戻れます）",
		};
		uint8_t sub = (pkt->subCursor < POKE_HOME_OTHER_COUNT) ? pkt->subCursor : 0u;
		RenderHomeOtherPage(ext, &painter, pkt, sub, unlockedMask);
		helpText = sOtherHints[sub];
		footerSpec = "[十字]移動 [A]決定 [B]トップへ [X]レポート [START]設定";
	} else {
		static const char* const sTopHints[POKE_HOME_TOP_COUNT] = {
			"8つの施設で7連戦にいどみ、BPと賞金をかせぎます",
			"仲間をふやす・育てる・チームを組む・ボックスを整理します",
			"目標の進みぐあいをたしかめ、たまった報酬を受け取ります",
			"これまでの戦績・ゲーム設定・レポート保存・フィールド移動を開きます",
		};
		RenderHomeTopPage(ext, &painter, pkt, topCursor);
		if (topCursor == POKE_HOME_TOP_COLOSSEUM && pkt->totalWins == 0u) {
			helpText = "まずはゲートコロシアムへ（1〜2戦目は入門向け・BPと賞金を獲得）";
		} else {
			helpText = sTopHints[topCursor];
		}
		footerSpec = "[十字]移動 [A]決定 [L/R]相棒切替 [ZL]クエスト [ZR]図鑑 [X]レポート [Y]全回復 [START]設定";
	}

	/* Single-line Context Help / Toast Strip (crisp daylight white + category accent bar) */
	if (pkt->statusUtf8[0] != '\0') {
		bool isErr = (pkt->statusCode == POKE_HOME_STATUS_ERR);
		DrawRoundedRectFill(&painter, 16, 414, 688, 32, 3, isErr ? HOME_COL_CRIMSON : 0xFAFFFFFFu);
		DrawRoundedRectBorder(&painter, 16, 414, 688, 32, 3, isErr ? HOME_COL_CRIMSON_ERR : HOME_COL_BORDER_SUBTLE, 1);
		DrawBox(&painter, 16, 415, 5, 30, isErr ? 0xFFFFFFFFu : HOME_COL_AMBER_HI, 0, 0);
		char toastBuf[128];
		if (isErr) {
			snprintf(toastBuf, sizeof(toastBuf), "[!] %s", (const char*) pkt->statusUtf8);
		} else {
			snprintf(toastBuf, sizeof(toastBuf), "%s", (const char*) pkt->statusUtf8);
		}
		DrawLabelBoldFit(ext, &painter, 9, 8, 660, isErr ? 0xFFFFFFFFu : HOME_COL_INK,
			toastBuf, 32, 430, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		DrawRoundedRectFill(&painter, 16, 414, 688, 32, 3, 0xFAFFFFFFu);
		DrawRoundedRectBorder(&painter, 16, 414, 688, 32, 3, HOME_COL_BORDER_SUBTLE, 1);
		DrawBox(&painter, 16, 415, 5, 30, th->accent, 0, 0);
		DrawLabelBoldFit(ext, &painter, 9, 8, 660, HOME_COL_INK,
			helpText, 32, 430, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Bottom crisp dark footer guide bar (y = 454..480) */
	DrawStadiumFooterGuide(&painter, footerSpec);

	if (pkt->modalKind != POKE_HOME_MODAL_NONE) {
		RenderHomeModal(ext, &painter, pkt);
	}
}

/* =========================================================================
 * HPTD v1 720x480 HD Pokemon Box & Party Organizer Renderer (Phase B)
 * ========================================================================= */

static const char* const sBoxFilterAttrLabels[POKE_BOX_FILTER_ATTR_COUNT] = {
	"すべて",
	"チーム登録中",
	"もちものあり",
	"色違い",
	"テラス変更済",
	"伝説・幻・特殊",
};

static const char* const sBoxSortModeLabels[POKE_BOX_SORT_COUNT] = {
	"全国図鑑 No順",
	"レベル高い順",
	"タイプ順",
	"種族値(合計)順",
	"色違い・チーム優先",
	"コスト高い順",
	"コスト低い順",
};

static void FormatTeamMaskTag(uint8_t mask, char* dst, size_t dstSize) {
	unsigned count = 0;
	unsigned first = 0;
	for (unsigned t = 0; t < 6u; ++t) {
		if (mask & (1u << t)) {
			if (count == 0) {
				first = t + 1u;
			}
			count++;
		}
	}
	if (count == 0) {
		dst[0] = '\0';
	} else if (count == 1u) {
		snprintf(dst, dstSize, "T%u", first);
	} else {
		snprintf(dst, dstSize, "T%u+", first);
	}
}

static void RenderBoxUiOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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

	const struct PoketopiaBoxUiPacket* pkt = &ext->boxUiPacket;
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	const struct PoketopiaNameTable* abTable = store ? &store->abilityNames : NULL;
	const struct PoketopiaNameTable* itTable = store ? &store->itemNames : NULL;
	const struct PoketopiaNameTable* mvTable = store ? &store->moveNames : NULL;
	bool hasRankFilter = (pkt->filterRank >= 1u && pkt->filterRank <= POKE_SPECIES_MACRO_TIER_COUNT);
	bool filterActive = (pkt->filterType != 0 || pkt->filterAttr != POKE_BOX_FILTER_ALL || hasRankFilter);
	uint8_t boxCount = (pkt->boxCount > 0 && pkt->boxCount <= 14u) ? pkt->boxCount : 14u;
	uint8_t activeBox = (pkt->boxId < boxCount) ? pkt->boxId : 0u;

	/* Scheme C Stadium Backdrop + Obsidian Top Bar */
	DrawStadiumScreenBackdrop(ext, &painter, ext->canvas);
	DrawLabelBold(ext, &painter, 10, 0xFFFFFFFFu, "ポケトピア・ボックス整理", 14, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* Active Box Switcher Pill */
	char boxHdr[40];
	const char* bName = (pkt->boxNameUtf8[0] != '\0') ? (const char*) pkt->boxNameUtf8 : "BOX";
	snprintf(boxHdr, sizeof(boxHdr), "◀ %s (%u/30) ▶", bName, (unsigned) pkt->boxOccupiedCount);
	DrawRoundedRectFill(&painter, 198, 7, 156, 28, 4, 0xFF232B3Au);
	DrawRoundedRectBorder(&painter, 198, 7, 156, 28, 4, 0xFFF6C038u, 1);
	DrawLabelBoldFit(ext, &painter, 8, 6, 144, 0xFFFFE57Au, boxHdr, 276, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Filter Summary Pill (Colorblind Fix #2: high-contrast cyan-on-navy + [ON] tag) */
	char filtHdr[80];
	if (!filterActive) {
		snprintf(filtHdr, sizeof(filtHdr), "絞り込み: なし ([X]設定)");
	} else {
		char parts[64];
		size_t pos = 0;
		parts[0] = '\0';
		if (pkt->filterType != 0) {
			const char* tLbl = (pkt->filterType < 21u) ? sTypes[pkt->filterType].name : "全タイプ";
			int n = snprintf(parts + pos, sizeof(parts) - pos, "%s", tLbl);
			if (n > 0) {
				size_t rem = sizeof(parts) - 1u - pos;
				pos += ((size_t) n < rem) ? (size_t) n : rem;
			}
		}
		if (pkt->filterAttr != POKE_BOX_FILTER_ALL && pos + 1u < sizeof(parts)) {
			const char* aLbl = (pkt->filterAttr < POKE_BOX_FILTER_ATTR_COUNT) ? sBoxFilterAttrLabels[pkt->filterAttr] : "すべて";
			int n = snprintf(parts + pos, sizeof(parts) - pos, "%s%s", pos > 0u ? "×" : "", aLbl);
			if (n > 0) {
				size_t rem = sizeof(parts) - 1u - pos;
				pos += ((size_t) n < rem) ? (size_t) n : rem;
			}
		}
		if (hasRankFilter && pos + 1u < sizeof(parts)) {
			snprintf(parts + pos, sizeof(parts) - pos, "%sランク%s", pos > 0u ? "×" : "", sSpeciesMacroTierLabels[pkt->filterRank - 1u]);
		}
		snprintf(filtHdr, sizeof(filtHdr), "[ON] %s (%u体)", parts, (unsigned) pkt->totalMatchedMons);
	}
	DrawRoundedRectFill(&painter, 362, 7, 190, 28, 4, filterActive ? 0xFF0C4A6Eu : 0xFF232B3Au);
	DrawRoundedRectBorder(&painter, 362, 7, 190, 28, 4, filterActive ? 0xFF38BDF8u : 0xFF475569u, filterActive ? 2 : 1);
	DrawLabelBoldFit(ext, &painter, 8, 6, 178, filterActive ? 0xFFFFFFFFu : 0xFFCBD5E1u,
		filtHdr, 457, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Total Storage Pill */
	char totHdr[40];
	snprintf(totHdr, sizeof(totHdr), "手持ち %u/6  PC %u体", (unsigned) pkt->partyCount, (unsigned) pkt->totalPcMons);
	DrawRoundedRectFill(&painter, 560, 7, 148, 28, 4, 0xFF232B3Au);
	DrawRoundedRectBorder(&painter, 560, 7, 148, 28, 4, 0xFF62B48Bu, 1);
	DrawLabelBoldFit(ext, &painter, 8, 6, 136, 0xFFA7F3D0u, totHdr, 634, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* =====================================================================
	 * 14-Box Quick Overview Strip (y = 46..66, x = 12..708)
	 * ===================================================================== */
	for (unsigned b = 0; b < 14u; ++b) {
		int bx = 12 + (int) b * 50;
		bool cur = (b == activeBox);
		bool hasMatch = (pkt->boxMatchMask & (1u << b)) != 0;
		uint32_t bg = cur ? 0xFFF6C038u : ((filterActive && hasMatch) ? 0xFF0C4A6Eu : 0xFF232B3Au);
		uint32_t bd = cur ? 0xFFC57B00u : ((filterActive && hasMatch) ? 0xFF38BDF8u : 0xFF3A475Eu);
		uint32_t fg = cur ? 0xFF161A22u : ((filterActive && hasMatch) ? 0xFFFFFFFFu : (filterActive ? 0xFF64748Bu : 0xFFCBD5E1u));
		DrawRoundedRectFill(&painter, bx, 46, 46, 20, 4, bg);
		DrawRoundedRectBorder(&painter, bx, 46, 46, 20, 4, bd, 1);
		char bLbl[8];
		snprintf(bLbl, sizeof(bLbl), "B%u", b + 1u);
		DrawLabelBold(ext, &painter, 7, fg, bLbl, bx + 23, 56, mALIGN_HCENTER | mALIGN_VCENTER);
		if (filterActive && hasMatch && !cur) {
			DrawBox(&painter, bx + 38, 49, 4, 4, 0xFF38BDF8u, 0, 0);
		}
	}

	/* =====================================================================
	 * Left Column (x = 12..148, y = 70..414): 6-Slot Party Column
	 * ===================================================================== */
	bool partyFocused = (pkt->pane == POKE_BOX_PANE_PARTY);
	DrawBox(&painter, 12, 70, 136, 344, 0xFFF8FAFCu, partyFocused ? 0xFF1E9E76u : 0xFF2A3346u, 2);
	DrawBox(&painter, 14, 72, 132, 22, 0xFF161A22u, 0, 0);
	DrawBox(&painter, 14, 92, 132, 2, partyFocused ? 0xFF1E9E76u : 0xFF475569u, 0, 0);
	char pTitle[24];
	snprintf(pTitle, sizeof(pTitle), "てもち (%u/6)", (unsigned) pkt->partyCount);
	// Bound left header to x=20..86 so it never collides with totCostHdr (x=86..142).
	DrawLabelBoldFit(ext, &painter, 8, 6, 66, 0xFFFFFFFFu, pTitle, 20, 83, mALIGN_LEFT | mALIGN_VCENTER);

	uint32_t partyCostQ = 0;
	for (unsigned i = 0; i < 6u; ++i) {
		const struct PoketopiaBoxCell* pcell = &pkt->partyCells[i];
		if (pcell->species != 0 && !(pcell->flags & POKE_BOX_CELL_FLAG_EGG)) {
			const struct PoketopiaSpeciesRank* prk = LookupSpeciesRank(store, pcell->species);
			if (prk) {
				partyCostQ += prk->costQuarter;
			}
		}
	}
	if (store && store->speciesRankLoaded && partyCostQ > 0u) {
		char costBuf[16], totCostHdr[24];
		FormatCostQuarter(partyCostQ, costBuf, sizeof(costBuf));
		snprintf(totCostHdr, sizeof(totCostHdr), "計%s", costBuf);
		DrawLabelBoldFit(ext, &painter, 7, 5, 56, 0xFFFFE57Au, totCostHdr, 142, 83, mALIGN_RIGHT | mALIGN_VCENTER);
	}

	for (unsigned i = 0; i < 6u; ++i) {
		int cx = 18;
		int cy = 98 + (int) i * 52;
		const struct PoketopiaBoxCell* cell = &pkt->partyCells[i];
		bool present = (cell->species != 0);
		bool sel = (partyFocused && pkt->partyCursor == i);
		bool isHoldSrc = (cell->flags & POKE_BOX_CELL_FLAG_HOLDING_SRC) != 0;
		bool dimmed = (present && filterActive && (cell->flags & POKE_BOX_CELL_FLAG_FILTER_MATCH) == 0);

		uint32_t bg = sel ? 0xFFFFF7EEu
			: (isHoldSrc ? 0xFFFEF3C7u
			: (dimmed ? 0xFFE2E8F0u
			: (present ? 0xFFFFFFFFu : 0xFFEDF2F7u)));
		uint32_t bd = sel ? (pkt->holdingActive ? 0xFFE62845u : 0xFFF06824u)
			: (isHoldSrc ? 0xFFD97706u
			: ((present && filterActive && !dimmed) ? 0xFF1E9E76u : 0xFFCBD5E1u));

		DrawRoundedRectFill(&painter, cx, cy, 124, 48, 4, bg);
		DrawRoundedRectBorder(&painter, cx, cy, 124, 48, 4, bd, sel ? 2 : 1);
		if (sel) {
			DrawBox(&painter, cx, cy + 2, 4, 44, pkt->holdingActive ? 0xFFE62845u : 0xFFF06824u, 0, 0);
		}

		if (present) {
			struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, cell->species);
			if (icon) {
				if (dimmed) {
					CompositeImageNearestScaledAlpha(ext->canvas, icon, cx + 4, cy + 8, 1, 0.35f, true);
				} else {
					BlitUiSprite(ext->canvas, icon, cx + 4, cy + 8);
				}
			}
			if (cell->heldItem != 0) {
				struct mImage* holdImg = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);
				if (holdImg) {
					BlitUiSprite(ext->canvas, holdImg, cx + 26, cy + 32);
				}
			}
			if (cell->flags & POKE_BOX_CELL_FLAG_SHINY) {
				struct mImage* shImg = LoadUiSprite(ext, POKE_UI_ICON_SHINY);
				if (shImg) {
					BlitUiSprite(ext->canvas, shImg, cx + 4, cy + 2);
				}
			}
			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback,
				sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				cell->species, spBuf, sizeof(spBuf), "MON");
			DrawLabelBoldFit(ext, &painter, 8, 6, 80, dimmed ? 0xFF64748Bu : 0xFF161A22u,
				spName, cx + 38, cy + 15, mALIGN_LEFT | mALIGN_VCENTER);

			char lvBuf[16];
			snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) cell->level);
			DrawLabel(&painter, 7, dimmed ? 0xFF94A3B8u : 0xFF475569u, lvBuf, cx + 38, cy + 34, mALIGN_LEFT | mALIGN_VCENTER);

			if (cell->teraType > 0 && cell->teraType < 21u) {
				DrawTypeBadge(&painter, cx + 76, cy + 28, 42, 13, cell->teraType, NULL, 0);
			}
		} else {
			DrawLabel(&painter, 7, 0xFF94A3B8u, "---", cx + 62, cy + 24, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		if (sel && pkt->holdingActive) {
			DrawRoundedRectFill(&painter, cx + 82, cy + 3, 38, 14, 3, 0xFFE62845u);
			DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, present ? "入替" : "配置",
				cx + 101, cy + 10, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}

	/* =====================================================================
	 * Center Column (x = 154..490, y = 70..414): 5x6 PC Box Grid
	 * ===================================================================== */
	bool boxFocused = (pkt->pane == POKE_BOX_PANE_BOX);
	DrawBox(&painter, 154, 70, 336, 344, 0xFFF8FAFCu, boxFocused ? 0xFFF06824u : 0xFF2A3346u, 2);
	DrawBox(&painter, 156, 72, 332, 22, 0xFF161A22u, 0, 0);
	DrawBox(&painter, 156, 92, 332, 2, boxFocused ? 0xFFF06824u : 0xFF475569u, 0, 0);

	char gridHdr[48];
	snprintf(gridHdr, sizeof(gridHdr), "%s  (%u/30)", bName, (unsigned) pkt->boxOccupiedCount);
	DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, gridHdr, 164, 83, mALIGN_LEFT | mALIGN_VCENTER);

	if (pkt->holdingActive && pkt->holdingSpecies != 0) {
		char holdBuf[48], hSp[24];
		const char* hName = LookupName(spTable, sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			pkt->holdingSpecies, hSp, sizeof(hSp), "MON");
		snprintf(holdBuf, sizeof(holdBuf), "移動中: %s", hName);
		DrawRoundedRectFill(&painter, 326, 74, 156, 17, 3, 0xFFF6C038u);
		DrawLabelBoldFit(ext, &painter, 7, 6, 146, 0xFF161A22u, holdBuf, 404, 82, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (filterActive) {
		char mBuf[32];
		snprintf(mBuf, sizeof(mBuf), "このBOX該当: %u体", (unsigned) pkt->boxMatchCount);
		DrawLabelBold(ext, &painter, 7, 0xFFA7F3D0u, mBuf, 480, 83, mALIGN_RIGHT | mALIGN_VCENTER);
	} else {
		DrawUiChipGuide(&painter, "[L/R] BOX切替", 360, 83, 482, 0xFFCBD5E1u, 7, mALIGN_RIGHT, NULL, NULL);
	}

	for (unsigned i = 0; i < POKE_EDITOR_BOX_SLOTS; ++i) {
		int col = (int) (i % 6u);
		int row = (int) (i / 6u);
		int cx = 162 + col * 54;
		int cy = 100 + row * 62;
		const struct PoketopiaBoxCell* cell = &pkt->boxCells[i];
		bool present = (cell->species != 0);
		bool sel = (boxFocused && pkt->boxCursor == i);
		bool isHoldSrc = (cell->flags & POKE_BOX_CELL_FLAG_HOLDING_SRC) != 0;
		bool dimmed = (present && filterActive && (cell->flags & POKE_BOX_CELL_FLAG_FILTER_MATCH) == 0);

		uint32_t bg = sel ? (pkt->holdingActive ? 0xFFFFF4D1u : 0xFFFFF7EEu)
			: (isHoldSrc ? 0xFFFEF3C7u
			: (dimmed ? 0xFFE2E8F0u
			: ((present && filterActive) ? 0xFFE0F2FEu
			: (present ? 0xFFFFFFFFu : 0xFFEDF2F7u))));
		uint32_t bd = sel ? (pkt->holdingActive ? 0xFF0F172Au : 0xFFF06824u)
			: (isHoldSrc ? 0xFFD97706u
			: ((present && filterActive && !dimmed) ? 0xFF0284C7u : 0xFFCBD5E1u));

		DrawRoundedRectFill(&painter, cx, cy, 50, 58, 4, bg);
		DrawRoundedRectBorder(&painter, cx, cy, 50, 58, 4, bd, sel ? (pkt->holdingActive ? 3 : 2) : 1);
		if (sel && pkt->holdingActive) {
			/* Colorblind/Grayscale Fix #4: high-contrast navy + gold corner brackets & drop tag */
			DrawRoundedRectBorder(&painter, cx + 2, cy + 2, 46, 54, 3, 0xFFF6C038u, 2);
		}

		if (present) {
			/* Battle Team registration badge (top-left) */
			if (cell->teamMask != 0) {
				char tTag[8];
				FormatTeamMaskTag(cell->teamMask, tTag, sizeof(tTag));
				DrawRoundedRectFill(&painter, cx + 2, cy + 2, 18, 11, 2, 0xFF6D28D9u);
				DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, tTag, cx + 11, cy + 7, mALIGN_HCENTER | mALIGN_VCENTER);
			} else if (cell->flags & POKE_BOX_CELL_FLAG_SHINY) {
				struct mImage* shImg = LoadUiSprite(ext, POKE_UI_ICON_SHINY);
				if (shImg) {
					BlitUiSprite(ext->canvas, shImg, cx + 2, cy + 2);
				} else {
					DrawLabelBold(ext, &painter, 6, 0xFFD97706u, "★", cx + 7, cy + 7, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			}

			char lvStr[8];
			snprintf(lvStr, sizeof(lvStr), "%u", (unsigned) cell->level);
			DrawLabel(&painter, 6, dimmed ? 0xFF94A3B8u : 0xFF475569u, lvStr, cx + 47, cy + 7, mALIGN_RIGHT | mALIGN_VCENTER);

			struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, cell->species);
			if (icon) {
				int ix = cx + (50 - (int) icon->width) / 2;
				int iy = cy + 13;
				if (dimmed) {
					CompositeImageNearestScaledAlpha(ext->canvas, icon, ix, iy, 1, 0.30f, true);
				} else {
					BlitUiSprite(ext->canvas, icon, ix, iy);
				}
			} else {
				/* Zero-PNG fallback: compact species code */
				char spShort[16];
				const char* spN = LookupName(spTable, sSpeciesNamesFallback,
					sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
					cell->species, spShort, sizeof(spShort), "MON");
				DrawLabelBoldFit(ext, &painter, 6, 5, 44, dimmed ? 0xFF94A3B8u : 0xFF161A22u,
					spN, cx + 25, cy + 32, mALIGN_HCENTER | mALIGN_VCENTER);
			}

			/* Bottom-left Tera dot + center Rank chip + bottom-right Held item indicator */
			if (cell->teraType > 0 && cell->teraType < 21u) {
				DrawRoundedRectFill(&painter, cx + 4, cy + 48, 12, 6, 2, sTypes[cell->teraType].bg);
			}
			if (!(cell->flags & POKE_BOX_CELL_FLAG_EGG)) {
				const struct PoketopiaSpeciesRank* cellRk = LookupSpeciesRank(store, cell->species);
				if (cellRk) {
					DrawRankCostBadge(ext, &painter, cx + 17, cy + 46, 20, 10, cellRk, false);
				}
			}
			if (cell->heldItem != 0) {
				struct mImage* holdImg = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);
				if (holdImg) {
					BlitUiSprite(ext->canvas, holdImg, cx + 38, cy + 46);
				} else {
					DrawRoundedRectFill(&painter, cx + 38, cy + 48, 8, 6, 2, 0xFFF59E0Bu);
				}
			}
		}

		if (sel && pkt->holdingActive) {
			DrawRoundedRectFill(&painter, cx + 5, cy + 1, 40, 12, 2, 0xFF0F172Au);
			DrawLabelBold(ext, &painter, 6, 0xFFFFE57Au, present ? "▼入替" : "▼配置",
				cx + 25, cy + 7, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}

	/* =====================================================================
	 * Right Column (x = 496..708, y = 70..414): Focused Pokemon Full Detail
	 * ===================================================================== */
	DrawBox(&painter, 496, 70, 212, 344, 0xFFF8FAFCu, 0xFF2A3346u, 2);
	DrawBox(&painter, 498, 72, 208, 22, 0xFF161A22u, 0, 0);
	DrawBox(&painter, 498, 92, 208, 2, 0xFFF6C038u, 0, 0);

	char locBuf[32];
	if (partyFocused) {
		snprintf(locBuf, sizeof(locBuf), "手持ち 枠 %u", (unsigned) pkt->partyCursor + 1u);
	} else {
		snprintf(locBuf, sizeof(locBuf), "BOX %u - 枠 %u", (unsigned) activeBox + 1u, (unsigned) pkt->boxCursor + 1u);
	}
	DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, locBuf, 504, 83, mALIGN_LEFT | mALIGN_VCENTER);

	if (pkt->focusedTeamMask != 0) {
		char tmBuf[24];
		size_t pos = 0;
		for (unsigned t = 0; t < 6u && pos + 3u < sizeof(tmBuf); ++t) {
			if (pkt->focusedTeamMask & (1u << t)) {
				pos += (size_t) snprintf(tmBuf + pos, sizeof(tmBuf) - pos, "T%u ", t + 1u);
			}
		}
		DrawLabelBold(ext, &painter, 7, 0xFFC4B5FDu, tmBuf, 700, 83, mALIGN_RIGHT | mALIGN_VCENTER);
	}

	if (pkt->focusedMon.species == 0) {
		DrawLabelBold(ext, &painter, 10, 0xFF94A3B8u, "空きスロット", 602, 222, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFF64748Bu,
			pkt->holdingActive ? "[A/Y] ここへ配置できます" : "ポケモンを選ぶと詳細表示",
			602, 248, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		const struct PoketopiaPreviewMon* fm = &pkt->focusedMon;
		/* Sprite Pedestal Box (502..572, y = 98..166) */
		DrawRoundedRectFill(&painter, 502, 98, 70, 68, 5, 0xFFEEF3F8u);
		DrawRoundedRectBorder(&painter, 502, 98, 70, 68, 5, 0xFFCBD5E1u, 1);
		struct mImage* front = LoadCachedSprite(ext, POKE_SPRITE_FRONT, fm->species);
		if (front) {
			CompositeImageFitBox(ext->canvas, front, 505, 100, 64, 64);
		} else {
			DrawLabelBold(ext, &painter, 9, 0xFF64748Bu, "NO IMG", 537, 132, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Species + Gender + Shiny + Level + Types + Tera */
		char spBuf[32], nameLine[44];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			fm->species, spBuf, sizeof(spBuf), "MON");
		const char* gStr = (pkt->focusedGender == 0u) ? "♂" : ((pkt->focusedGender == 1u) ? "♀" : "");
		const char* shStr = (pkt->focusedFlags & POKE_BOX_FOCUS_FLAG_SHINY) ? "★" : "";
		snprintf(nameLine, sizeof(nameLine), "%s%s%s", shStr, spName, gStr);
		DrawLabelBoldFit(ext, &painter, 10, 7, 126, 0xFF161A22u, nameLine, 578, 108, mALIGN_LEFT | mALIGN_VCENTER);

		char lvLine[16];
		snprintf(lvLine, sizeof(lvLine), "Lv.%u", (unsigned) fm->level);
		DrawLabelBold(ext, &painter, 8, 0xFF475569u, lvLine, 578, 125, mALIGN_LEFT | mALIGN_VCENTER);
		if (!(pkt->focusedFlags & POKE_BOX_FOCUS_FLAG_EGG)) {
			const struct PoketopiaSpeciesRank* fmRk = LookupSpeciesRank(store, fm->species);
			if (fmRk) {
				DrawRankCostBadge(ext, &painter, 618, 117, 84, 16, fmRk, true);
			}
		}

		if (fm->type2 != fm->type1 && fm->type2 != 0) {
			DrawTypeBadge(&painter, 578, 135, 58, 14, fm->type1, NULL, 0);
			DrawTypeBadge(&painter, 640, 135, 58, 14, fm->type2, NULL, 0);
		} else {
			DrawTypeBadge(&painter, 578, 135, 64, 14, fm->type1, NULL, 0);
		}

		if (fm->teraType > 0 && fm->teraType < 21u) {
			DrawGimmickIconSized(ext, &painter, ext->canvas, 5u, 578, 152, 13);
			DrawTypeBadge(&painter, 594, 152, 54, 14, fm->teraType, NULL, 0);
		}

		/* Traits Card (y = 172..226) */
		DrawRoundedRectFill(&painter, 502, 172, 200, 54, 4, 0xFFFFFFFFu);
		DrawRoundedRectBorder(&painter, 502, 172, 200, 54, 4, 0xFFCBD5E1u, 1);

		char abBuf[32], itBuf[32], natLine[44];
		const char* abName = LookupName(abTable, sAbilityNamesFallback,
			sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
			fm->ability, abBuf, sizeof(abBuf), "AB");
		const char* natName = (pkt->focusedNature < 25u) ? sNatures[pkt->focusedNature].name : "---";
		if (pkt->focusedEvMode == 0u) {
			snprintf(natLine, sizeof(natLine), "%s  Pt:%u/66", natName, (unsigned) pkt->focusedEvTotal);
		} else {
			snprintf(natLine, sizeof(natLine), "%s  EV:%u", natName, (unsigned) pkt->focusedEvTotal);
		}
		const char* itName = (fm->item != 0)
			? LookupName(itTable, sItemNamesFallback,
				sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
				fm->item, itBuf, sizeof(itBuf), "ITEM")
			: "なし";

		DrawLabel(&painter, 7, 0xFF64748Bu, "特性", 508, 182, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, &painter, 8, 6, 158, 0xFF161A22u, abName, 536, 182, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 7, 0xFF64748Bu, "性格", 508, 199, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, &painter, 8, 6, 158, 0xFF161A22u, natLine, 536, 199, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 7, 0xFF64748Bu, "持物", 508, 216, mALIGN_LEFT | mALIGN_VCENTER);
		if (fm->item != 0) {
			struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, fm->item);
			if (itemImg) {
				CompositeImageFitBox(ext->canvas, itemImg, 534, 208, 16, 16);
				DrawLabelBoldFit(ext, &painter, 8, 6, 144, 0xFF161A22u, itName, 552, 216, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				DrawLabelBoldFit(ext, &painter, 8, 6, 158, 0xFF161A22u, itName, 536, 216, mALIGN_LEFT | mALIGN_VCENTER);
			}
		} else {
			DrawLabel(&painter, 8, 0xFF94A3B8u, itName, 536, 216, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* 6 Real Stats (2x3 grid, y = 230..294) with Mint-aware nature coloring */
		static const char* const sStatShort[6] = { "HP", "攻撃", "防御", "特攻", "特防", "素早" };
		uint8_t upStat = POKE_PREVIEW_NATURE_UP(fm->typeDisplayPolicy);
		uint8_t dnStat = POKE_PREVIEW_NATURE_DOWN(fm->typeDisplayPolicy);
		for (unsigned s = 0; s < 6u; ++s) {
			int sc = (int) (s % 2u);
			int sr = (int) (s / 2u);
			int sx = 502 + sc * 102;
			int sy = 230 + sr * 22;
			bool isUp = (s > 0 && upStat == s);
			bool isDn = (s > 0 && dnStat == s);
			/* Colorblind Fix #5b: high-contrast dark crimson vs deep blue + clear pill on modified stats */
			uint32_t valCol = isUp ? 0xFF991B1Bu : (isDn ? 0xFF1D4ED8u : 0xFF161A22u);
			DrawRoundedRectFill(&painter, sx, sy, 98, 19, 3, isUp ? 0xFFFEF2F2u : (isDn ? 0xFFEFF6FFu : 0xFFFFFFFFu));
			DrawRoundedRectBorder(&painter, sx, sy, 98, 19, 3, isUp ? 0xFF991B1Bu : (isDn ? 0xFF1D4ED8u : 0xFFCBD5E1u), 1);
			char lbl[16], valStr[16];
			snprintf(lbl, sizeof(lbl), "%s%s", sStatShort[s], isUp ? "▲" : (isDn ? "▼" : ""));
			snprintf(valStr, sizeof(valStr), "%u", (unsigned) fm->stats[s]);
			DrawLabelBold(ext, &painter, 7, isUp ? 0xFF991B1Bu : (isDn ? 0xFF1D4ED8u : 0xFF475569u),
				lbl, sx + 6, sy + 9, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabelBold(ext, &painter, 8, valCol, valStr, sx + 92, sy + 9, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* 4 Moves Strip (y = 298..384) */
		for (unsigned m = 0; m < 4u; ++m) {
			int my = 298 + (int) m * 22;
			uint16_t moveId = fm->moves[m];
			DrawRoundedRectFill(&painter, 502, my, 200, 19, 3, moveId ? 0xFFFFFFFFu : 0xFFEEF2F7u);
			DrawRoundedRectBorder(&painter, 502, my, 200, 19, 3, 0xFFCBD5E1u, 1);
			if (moveId != 0) {
				uint32_t accent = 0xFF64748Bu;
				struct PoketopiaMoveMeta effMeta;
				if (ResolveEffectiveMoveMeta(ext, moveId, pkt->balanceModeMask, &effMeta)) {
					if (effMeta.type < 21u) {
						accent = sTypes[effMeta.type].bg;
					}
				}
				DrawBox(&painter, 503, my + 1, 5, 17, accent, 0, 0);
				char mvBuf[32];
				const char* mvName = LookupName(mvTable, sMoveNamesFallback,
					sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
					moveId, mvBuf, sizeof(mvBuf), "MOVE");
				DrawLabelBoldFit(ext, &painter, 8, 6, 182, 0xFF161A22u, mvName, 513, my + 9, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				DrawLabel(&painter, 7, 0xFF94A3B8u, "---", 514, my + 9, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}

		/* Quick Direct Training Strip (y = 388..410) */
		DrawRoundedRectFill(&painter, 502, 388, 200, 22, 4, 0xFF161A22u);
		DrawUiChipGuide(&painter, "[ZL]能力育成  [ZR]技編集", 506, 399, 698, 0xFFE2E8F0u, 7, mALIGN_HCENTER, NULL, NULL);
	}

	/* =====================================================================
	 * Context Hint / Toast Strip (y = 420..448)
	 * ===================================================================== */
	if (pkt->statusUtf8[0] != '\0') {
		bool isErr = (pkt->statusCode == POKE_BOX_STATUS_ERR);
		DrawRoundedRectFill(&painter, 12, 420, 696, 28, 4, isErr ? 0xFFFEECEEu : 0xFF161A22u);
		DrawRoundedRectBorder(&painter, 12, 420, 696, 28, 4, isErr ? 0xFFE62845u : 0xFF1E9E76u, 1);
		DrawLabelBoldFit(ext, &painter, 8, 6, 676, isErr ? 0xFFB01C32u : 0xFFA7F3D0u,
			(const char*) pkt->statusUtf8, 22, 434, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		const char* hint = pkt->holdingActive
			? "移動先へカーソルを合わせて [A] / [Y] で配置・入替（[L/R]で別BOXへ運べます・[B]で取消）"
			: "[Y]即移動 [SELECT]送迎 [X]並替・絞込 [START]おまかせ編成・1戦試運転 [ZL/ZR]育成";
		DrawRoundedRectFill(&painter, 12, 420, 696, 28, 4, 0xFF161A22u);
		DrawRoundedRectBorder(&painter, 12, 420, 696, 28, 4, 0xFF334155u, 1);
		DrawLabelBoldFit(ext, &painter, 8, 6, 676, 0xFFE2E8F0u, hint, 22, 434, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Bottom Stadium Footer Guide Bar */
	DrawStadiumFooterGuide(&painter,
		"[A]メニュー [Y]移動 [SEL]送迎 [X]並替 [START]おまかせ [ZL/ZR]育成 [B]戻る");

	/* =====================================================================
	 * Centered Modal Overlays (Action Menu / Sort-Filter / Release Confirm)
	 * ===================================================================== */
	if (pkt->modalKind == POKE_BOX_MODAL_ACTION_MENU) {
		DrawBox(&painter, 0, 42, POKE_EXT_WIDTH, 412, 0x990C1018u, 0, 0);
		int dx = 216, dy = 98, dw = 288, dh = 282;
		DrawRoundedRectFill(&painter, dx, dy, dw, dh, 8, 0xFFF8FAFCu);
		DrawRoundedRectBorder(&painter, dx, dy, dw, dh, 8, 0xFFF6C038u, 2);
		DrawBox(&painter, dx + 2, dy + 2, dw - 4, 34, 0xFF161A22u, 0, 0);

		char spBuf[32], mTitle[48];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			pkt->focusedMon.species, spBuf, sizeof(spBuf), "MON");
		snprintf(mTitle, sizeof(mTitle), "%s  Lv.%u", spName, (unsigned) pkt->focusedMon.level);
		DrawLabelBoldFit(ext, &painter, 10, 8, 260, 0xFFFFFFFFu, mTitle, dx + dw / 2, dy + 19, mALIGN_HCENTER | mALIGN_VCENTER);

		bool canRelease = (pkt->focusedFlags & POKE_BOX_FOCUS_FLAG_CAN_RELEASE) != 0;
		const char* items[POKE_BOX_ACT_COUNT] = {
			"いどう・いれかえ",
			partyFocused ? "ボックスへ預ける" : "手持ちへ引き出す",
			"能力・テラス育成 [ZL]",
			"技の編集 [ZR]",
			"図鑑を見る",
			canRelease ? "にがす" : "にがす（ロック中）",
		};
		for (unsigned a = 0; a < POKE_BOX_ACT_COUNT; ++a) {
			int ry = dy + 44 + (int) a * 34;
			bool sel = (pkt->modalCursor == a);
			bool isDanger = (a == POKE_BOX_ACT_RELEASE);
			uint32_t bg = sel ? (isDanger ? (canRelease ? 0xFFE62845u : 0xFF94A3B8u) : 0xFF1E9E76u) : 0xFFFFFFFFu;
			uint32_t bd = sel ? 0xFFF6C038u : 0xFFCBD5E1u;
			uint32_t fg = sel ? 0xFFFFFFFFu : ((isDanger && !canRelease) ? 0xFF94A3B8u : (isDanger ? 0xFFB01C32u : 0xFF161A22u));
			DrawRoundedRectFill(&painter, dx + 14, ry, dw - 28, 30, 5, bg);
			DrawRoundedRectBorder(&painter, dx + 14, ry, dw - 28, 30, 5, bd, sel ? 2 : 1);
			DrawLabelBold(ext, &painter, 9, fg, items[a], dx + 26, ry + 15, mALIGN_LEFT | mALIGN_VCENTER);
		}

		DrawBox(&painter, dx + 2, dy + dh - 26, dw - 4, 24, 0xFF222834u, 0, 0);
		DrawUiChipGuide(&painter, "[▲/▼]選択  [A]決定  [B]閉じる",
			dx + 10, dy + dh - 14, dx + dw - 10, 0xFFE2EAF4u, 7, mALIGN_HCENTER, NULL, NULL);
	} else if (pkt->modalKind == POKE_BOX_MODAL_SORT_FILTER) {
		DrawBox(&painter, 0, 42, POKE_EXT_WIDTH, 412, 0x990C1018u, 0, 0);
		int dx = 140, dy = 82, dw = 440, dh = 310;
		DrawRoundedRectFill(&painter, dx, dy, dw, dh, 8, 0xFFF8FAFCu);
		DrawRoundedRectBorder(&painter, dx, dy, dw, dh, 8, 0xFFF6C038u, 2);
		DrawBox(&painter, dx + 2, dy + 2, dw - 4, 36, 0xFF161A22u, 0, 0);
		DrawLabelBold(ext, &painter, 10, 0xFFFFFFFFu, "ソート・絞り込み設定", dx + dw / 2, dy + 20, mALIGN_HCENTER | mALIGN_VCENTER);

		for (unsigned r = 0; r < 5u; ++r) {
			int ry = dy + 46 + (int) r * 45;
			bool sel = (pkt->modalCursor == r);
			DrawRoundedRectFill(&painter, dx + 16, ry, dw - 32, 38, 5, sel ? 0xFFFFF7EEu : 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, dx + 16, ry, dw - 32, 38, 5, sel ? 0xFFF06824u : 0xFFCBD5E1u, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, dx + 16, ry + 2, 4, 34, 0xFFF06824u, 0, 0);
			}

			if (r == 0u) {
				DrawLabelBold(ext, &painter, 8, 0xFF334155u, "タイプ絞り込み", dx + 28, ry + 19, mALIGN_LEFT | mALIGN_VCENTER);
				if (pkt->filterType > 0 && pkt->filterType < 21u) {
					DrawLabel(&painter, 8, 0xFF475569u, "<", dx + 240, ry + 19, mALIGN_HCENTER | mALIGN_VCENTER);
					DrawTypeBadge(&painter, dx + 256, ry + 10, 104, 18, pkt->filterType, NULL, 0);
					DrawLabel(&painter, 8, 0xFF475569u, ">", dx + 376, ry + 19, mALIGN_HCENTER | mALIGN_VCENTER);
				} else {
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, "< すべて >", dx + 308, ry + 19, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			} else if (r == 1u) {
				DrawLabelBold(ext, &painter, 8, 0xFF334155u, "条件絞り込み", dx + 28, ry + 19, mALIGN_LEFT | mALIGN_VCENTER);
				char aVal[40];
				const char* aLbl = (pkt->filterAttr < POKE_BOX_FILTER_ATTR_COUNT) ? sBoxFilterAttrLabels[pkt->filterAttr] : "すべて";
				snprintf(aVal, sizeof(aVal), "< %s >", aLbl);
				DrawLabelBoldFit(ext, &painter, 9, 7, 176, 0xFF161A22u, aVal, dx + 308, ry + 19, mALIGN_HCENTER | mALIGN_VCENTER);
			} else if (r == 2u) {
				DrawLabelBold(ext, &painter, 8, 0xFF334155u, "ランク帯絞り込み", dx + 28, ry + 19, mALIGN_LEFT | mALIGN_VCENTER);
				if (hasRankFilter) {
					uint8_t macroIdx = (uint8_t) (pkt->filterRank - 1u);
					char rDesc[48];
					snprintf(rDesc, sizeof(rDesc), "ランク%s (%s)", sSpeciesMacroTierLabels[macroIdx], sSpeciesMacroTierRanges[macroIdx]);
					DrawLabel(&painter, 8, 0xFF475569u, "<", dx + 216, ry + 19, mALIGN_HCENTER | mALIGN_VCENTER);
					DrawMacroRankBadge(ext, &painter, dx + 228, ry + 10, 32, 18, macroIdx);
					DrawLabelBoldFit(ext, &painter, 8, 6, 128, 0xFF161A22u, rDesc, dx + 266, ry + 19, mALIGN_LEFT | mALIGN_VCENTER);
					DrawLabel(&painter, 8, 0xFF475569u, ">", dx + 402, ry + 19, mALIGN_HCENTER | mALIGN_VCENTER);
				} else {
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, "< すべて >", dx + 308, ry + 19, mALIGN_HCENTER | mALIGN_VCENTER);
				}
			} else if (r == 3u) {
				DrawLabelBold(ext, &painter, 8, 0xFF165B45u, "現在BOXを並替", dx + 28, ry + 19, mALIGN_LEFT | mALIGN_VCENTER);
				char sVal[48];
				const char* sLbl = (pkt->sortMode < POKE_BOX_SORT_COUNT) ? sBoxSortModeLabels[pkt->sortMode] : "図鑑No順";
				snprintf(sVal, sizeof(sVal), "< %s >", sLbl);
				DrawLabelBoldFit(ext, &painter, 8, 6, 168, 0xFF161A22u, sVal, dx + 266, ry + 19, mALIGN_HCENTER | mALIGN_VCENTER);
				DrawRoundedRectFill(&painter, dx + 356, ry + 8, 58, 22, 4, 0xFF0F172Au);
				DrawRoundedRectBorder(&painter, dx + 356, ry + 8, 58, 22, 4, 0xFF38BDF8u, 1);
				DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "A:実行", dx + 385, ry + 19, mALIGN_HCENTER | mALIGN_VCENTER);
			} else {
				DrawLabelBold(ext, &painter, 9, sel ? 0xFFE62845u : 0xFF475569u,
					"絞り込み条件をすべてリセットする", dx + dw / 2, ry + 19, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		DrawBox(&painter, dx + 2, dy + dh - 28, dw - 4, 26, 0xFF222834u, 0, 0);
		DrawUiChipGuide(&painter, "[▲/▼]項目  [◀/▶]切替  [A]適用・並替実行  [B]閉じる",
			dx + 10, dy + dh - 15, dx + dw - 10, 0xFFE2EAF4u, 7, mALIGN_HCENTER, NULL, NULL);
	} else if (pkt->modalKind == POKE_BOX_MODAL_RELEASE_CONFIRM) {
		/* Colorblind Fix #3: high-contrast [!] warning emblem + caution top stripe */
		DrawBox(&painter, 0, 42, POKE_EXT_WIDTH, 412, 0xAA0C1018u, 0, 0);
		int dx = 152, dy = 134, dw = 416, dh = 204;
		DrawRoundedRectFill(&painter, dx, dy, dw, dh, 8, 0xFFF8FAFCu);
		DrawRoundedRectBorder(&painter, dx, dy, dw, dh, 8, 0xFF0F172Au, 3);
		DrawBox(&painter, dx + 2, dy + 2, dw - 4, 38, 0xFF9E162Cu, 0, 0);
		DrawBox(&painter, dx + 2, dy + 2, dw - 4, 4, 0xFFF6C038u, 0, 0);
		DrawRoundedRectFill(&painter, dx + 14, dy + 10, 26, 22, 4, 0xFFF6C038u);
		DrawRoundedRectBorder(&painter, dx + 14, dy + 10, 26, 22, 4, 0xFF0F172Au, 1);
		DrawLabelBold(ext, &painter, 10, 0xFF0F172Au, "!", dx + 27, dy + 21, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 10, 0xFFFFFFFFu, "危険: ほんとうに にがしますか？", dx + dw / 2 + 12, dy + 22, mALIGN_HCENTER | mALIGN_VCENTER);

		struct mImage* front = LoadCachedSprite(ext, POKE_SPRITE_FRONT, pkt->focusedMon.species);
		if (front) {
			CompositeImageFitBox(ext->canvas, front, dx + 26, dy + 48, 56, 56);
		}
		char spBuf[32], msg1[64];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			pkt->focusedMon.species, spBuf, sizeof(spBuf), "MON");
		snprintf(msg1, sizeof(msg1), "%s（Lv.%u）を逃がします。", spName, (unsigned) pkt->focusedMon.level);
		DrawLabelBoldFit(ext, &painter, 9, 7, 290, 0xFF161A22u, msg1, dx + 96, dy + 66, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabel(&painter, 8, 0xFFB01C32u, "逃がしたポケモンは元に戻せません。", dx + 96, dy + 90, mALIGN_LEFT | mALIGN_VCENTER);

		for (unsigned b = 0; b < 2u; ++b) {
			int bx = dx + 26 + (int) b * 188;
			int by = dy + 122;
			bool sel = (pkt->modalCursor == b);
			uint32_t acc = (b == 0u) ? 0xFF475569u : 0xFFE62845u;
			DrawRoundedRectFill(&painter, bx, by, 176, 40, 6, sel ? acc : 0xFFE2E8F0u);
			DrawRoundedRectBorder(&painter, bx, by, 176, 40, 6, sel ? 0xFFF6C038u : 0xFF94A3B8u, sel ? 2 : 1);
			DrawLabelBold(ext, &painter, 9, sel ? 0xFFFFFFFFu : 0xFF334155u,
				(b == 0u) ? "いいえ（やめる）" : "にがす",
				bx + 88, by + 20, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		DrawBox(&painter, dx + 2, dy + dh - 28, dw - 4, 26, 0xFF222834u, 0, 0);
		DrawUiChipGuide(&painter, "[◀/▶] 切替  [A] 決定  [B] キャンセル",
			dx + 10, dy + dh - 15, dx + dw - 10, 0xFFE2EAF4u, 7, mALIGN_HCENTER, NULL, NULL);
	} else if (pkt->modalKind == POKE_BOX_MODAL_ASSIST) {
		/* Phase B.5 [START] Assist Modal: Auto-Party presets + 1-Press Sparring (C21) */
		DrawBox(&painter, 0, 42, POKE_EXT_WIDTH, 412, 0x990C1018u, 0, 0);
		int dx = 128, dy = 96, dw = 464, dh = 282;
		DrawRoundedRectFill(&painter, dx, dy, dw, dh, 8, 0xFFF8FAFCu);
		DrawRoundedRectBorder(&painter, dx, dy, dw, dh, 8, 0xFFF6C038u, 2);
		DrawBox(&painter, dx + 2, dy + 2, dw - 4, 38, 0xFF0F172Au, 0, 0);
		DrawBox(&painter, dx + 2, dy + 38, dw - 4, 2, 0xFF38BDF8u, 0, 0);
		DrawLabelBold(ext, &painter, 10, 0xFFFFFFFFu, "編成アシスト・1戦スパーリング試運転", dx + dw / 2, dy + 21, mALIGN_HCENTER | mALIGN_VCENTER);

		static const char* const sAssistTitles[POKE_BOX_ASSIST_COUNT] = {
			"おまかせ編成（バランス重視）",
			"おまかせ編成（種族値・主力重視）",
			"カントー初期6体を呼び戻す",
			"1戦スパーリング試運転（ペナルティなし）",
		};
		static const char* const sAssistDescs[POKE_BOX_ASSIST_COUNT] = {
			"手持ち＋全BOXからタイプ被りの少ない6体を自動編成",
			"手持ち＋全BOXから種族値・実力上位6体を自動編成",
			"ライチュウ〜ラプラスの初期6体を手持ちへ集約",
			"現在の手持ちで即1戦テスト（勝敗・BP・連勝無影響）",
		};

		for (unsigned r = 0; r < POKE_BOX_ASSIST_COUNT; ++r) {
			int ry = dy + 48 + (int) r * 50;
			bool sel = (pkt->modalCursor == r);
			DrawRoundedRectFill(&painter, dx + 16, ry, dw - 32, 44, 5, sel ? 0xFF0F172Au : 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, dx + 16, ry, dw - 32, 44, 5, sel ? 0xFFF6C038u : 0xFFCBD5E1u, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, dx + 16, ry + 2, 4, 40, 0xFFF6C038u, 0, 0);
			}
			DrawLabelBoldFit(ext, &painter, 9, 7, 290, sel ? 0xFFFFE57Au : 0xFF0F172Au,
				sAssistTitles[r], dx + 28, ry + 15, mALIGN_LEFT | mALIGN_VCENTER);
			DrawLabelFit(&painter, 7, 6, 412, sel ? 0xFFE2E8F0u : 0xFF475569u,
				sAssistDescs[r], dx + 28, ry + 33, mALIGN_LEFT | mALIGN_VCENTER);

			if (r == POKE_BOX_ASSIST_SPARRING) {
				const char* fStr = pkt->sparringFormat ? "◀ ダブル 4v4 ▶" : "◀ シングル 3v3 ▶";
				DrawRoundedRectFill(&painter, dx + 322, ry + 5, 114, 20, 4, sel ? 0xFF38BDF8u : 0xFF0C4A6Eu);
				DrawLabelBold(ext, &painter, 7, sel ? 0xFF0F172Au : 0xFFFFFFFFu,
					fStr, dx + 379, ry + 15, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		DrawBox(&painter, dx + 2, dy + dh - 28, dw - 4, 26, 0xFF222834u, 0, 0);
		DrawUiChipGuide(&painter, "[▲/▼]選択  [◀/▶]試運転形式  [A]実行  [B]閉じる",
			dx + 10, dy + dh - 15, dx + dw - 10, 0xFFE2EAF4u, 7, mALIGN_HCENTER, NULL, NULL);
	}
}

/* =========================================================================
 * HPTE v1 (0x000E) 720x480 HD Poketopia Quest Board Renderer (Phase D)
 * ========================================================================= */

static const char* const sQuestCatNames[5] = {
	"メイン", "施設別", "育成・編成", "チャレンジ", "達成度"
};

static const uint32_t sQuestCatAccents[5] = {
	0xFF2563EBu, /* Main: cobalt blue */
	0xFFD97706u, /* Facility: amber gold */
	0xFF0D9488u, /* Training: emerald teal */
	0xFFDC2626u, /* Challenge: crimson */
	0xFF7C3AEDu, /* Milestone: royal violet */
};

static const char* const sQuestTabLabels[POKE_QUEST_UI_TAB_COUNT] = {
	"未受取", "すべて", "メイン", "施設別", "育成", "挑戦", "達成度"
};

static const char* FormatQuestUnlockLabel(uint32_t unlockBit) {
	switch (unlockBit) {
	case (1u << 0): return "称号「五施設制覇者」";
	case (1u << 1): return "称号「無補給生還者」";
	case (1u << 2): return "特別枠「全8施設制覇」";
	case (1u << 3): return "称号「全8施設マスター」";
	case (1u << 4): return "称号「カントーの絆」";
	case (1u << 5): return "特別枠「悪魔の釜Lv.4」";
	case (1u << 6): return "特別レンタル構築解放";
	case (1u << 7): return "特別スカウト枠解放";
	case (1u << 8): return "最終称号「グランドコンプリート」";
	default:        return NULL;
	}
}

static void RenderQuestUiOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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

	const struct PoketopiaQuestUiPacket* pkt = &ext->questUiPacket;
	const struct PoketopiaAssetStore* store = ext->assets;
	uint8_t activeTab = (pkt->tab < POKE_QUEST_UI_TAB_COUNT) ? pkt->tab : (uint8_t) POKE_QUEST_TAB_ALL;

	/* Scheme C Stadium Backdrop + Obsidian Top Header */
	DrawStadiumScreenBackdrop(ext, &painter, ext->canvas);
	DrawLabelBoldFit(ext, &painter, 10, 8, 176, 0xFFFFFFFFu, "QUEST クエスト", 14, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* Overall Completion Rate Gauge Pill (x = 198..372) */
	DrawRoundedRectFill(&painter, 198, 7, 174, 28, 4, 0xFF0F172Au);
	DrawRoundedRectBorder(&painter, 198, 7, 174, 28, 4, 0xFF38BDF8u, 1);
	char compHdr[36];
	snprintf(compHdr, sizeof(compHdr), "達成 %u/%u (%u%%)",
		(unsigned) pkt->totalCompleted, (unsigned) pkt->totalActiveQuests, (unsigned) pkt->completionPercent);
	DrawLabelBoldFit(ext, &painter, 7, 6, 162, 0xFFFFFFFFu, compHdr, 285, 15, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawRoundedRectFill(&painter, 206, 24, 158, 6, 2, 0xFF1E293Bu);
	uint8_t pctClamp = (pkt->completionPercent > 100u) ? 100u : pkt->completionPercent;
	if (pctClamp > 0) {
		int barW = (158 * (int) pctClamp) / 100;
		if (barW < 4) {
			barW = 4;
		}
		DrawRoundedRectFill(&painter, 206, 24, barW, 6, 2, (pctClamp == 100u) ? 0xFFF6C038u : 0xFF1E9E76u);
	}

	/* Claim-All CTA Badge or Money/BP Balance Pills */
	if (pkt->totalClaimable > 0) {
		char claimHdr[36];
		snprintf(claimHdr, sizeof(claimHdr), "[X] 一括受取 (%u件)", (unsigned) pkt->totalClaimable);
		DrawRoundedRectFill(&painter, 378, 7, 126, 28, 4, 0xFFF6C038u);
		DrawRoundedRectBorder(&painter, 378, 7, 126, 28, 4, 0xFFFFFFFFu, 2);
		DrawLabelBoldFit(ext, &painter, 7, 6, 116, 0xFF0F172Au, claimHdr, 441, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		DrawRoundedRectFill(&painter, 378, 7, 126, 28, 4, 0xFF232B3Au);
		DrawRoundedRectBorder(&painter, 378, 7, 126, 28, 4, 0xFF475569u, 1);
		DrawLabelBold(ext, &painter, 7, 0xFF94A3B8u, "未受取 0件", 441, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	char moneyHdr[32];
	FormatScoutYen(pkt->playerMoney, moneyHdr, sizeof(moneyHdr), false);
	DrawRoundedRectFill(&painter, 510, 7, 102, 28, 4, 0xFF232B3Au);
	DrawRoundedRectBorder(&painter, 510, 7, 102, 28, 4, 0xFF62B48Bu, 1);
	DrawLabelBoldFit(ext, &painter, 8, 6, 92, 0xFFA7F3D0u, moneyHdr, 561, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	char bpHdr[24];
	snprintf(bpHdr, sizeof(bpHdr), "BP: %u", (unsigned) pkt->playerBp);
	DrawRoundedRectFill(&painter, 618, 7, 90, 28, 4, 0xFF232B3Au);
	DrawRoundedRectBorder(&painter, 618, 7, 90, 28, 4, 0xFFF6C038u, 1);
	DrawLabelBoldFit(ext, &painter, 8, 6, 80, 0xFFFFE57Au, bpHdr, 663, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* =====================================================================
	 * Category Tab Strip (y = 44..72, 7 equal-spaced tabs)
	 * ===================================================================== */
	int tabW = 96;
	for (unsigned t = 0; t < POKE_QUEST_UI_TAB_COUNT; ++t) {
		int tx = 12 + (int) t * 100;
		bool sel = (t == activeTab);
		bool isClaimHighlight = (t == POKE_QUEST_TAB_CLAIMABLE && pkt->tabCounts[0] > 0);
		uint32_t bg = sel ? 0xFFFFF7EEu : (isClaimHighlight ? 0xFF3A2A08u : 0xFF1E293Bu);
		uint32_t bd = sel ? 0xFFF6C038u : (isClaimHighlight ? 0xFFF6C038u : 0xFF475569u);
		uint32_t fg = sel ? 0xFF0F172Au : (isClaimHighlight ? 0xFFFFE57Au : 0xFFE2E8F0u);

		DrawRoundedRectFill(&painter, tx, 44, tabW, 28, 4, bg);
		DrawRoundedRectBorder(&painter, tx, 44, tabW, 28, 4, bd, sel ? 2 : 1);
		if (sel) {
			DrawBox(&painter, tx + 4, 69, tabW - 8, 3, 0xFFF6C038u, 0, 0);
		}
		char tabText[32];
		snprintf(tabText, sizeof(tabText), "%s(%u)", sQuestTabLabels[t], (unsigned) pkt->tabCounts[t]);
		DrawLabelBoldFit(ext, &painter, 7, 6, tabW - 8, fg, tabText, tx + tabW / 2, 58, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* =====================================================================
	 * Left Pane (x = 12..354, y = 78..410): 7-Row Scrollable Quest List
	 * ===================================================================== */
	DrawBox(&painter, 12, 78, 342, 332, 0xFFF1F5F9u, 0xFF2A3346u, 2);

	if (pkt->visibleCount == 0 || pkt->filteredTotal == 0) {
		DrawRoundedRectFill(&painter, 28, 178, 310, 112, 6, 0xFFFFFFFFu);
		DrawRoundedRectBorder(&painter, 28, 178, 310, 112, 6, 0xFFCBD5E1u, 1);
		if (activeTab == POKE_QUEST_TAB_CLAIMABLE) {
			DrawLabelBold(ext, &painter, 9, 0xFF1E293Bu, "未受取の報酬はありません", 183, 218, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabel(&painter, 7, 0xFF475569u, "[L/R] で「すべて」や施設別クエストを確認できます", 183, 248, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawLabelBold(ext, &painter, 9, 0xFF1E293Bu, "該当するクエストはありません", 183, 234, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	} else {
		for (unsigned i = 0; i < pkt->visibleCount; ++i) {
			const struct PoketopiaQuestRow* row = &pkt->rows[i];
			const struct PoketopiaQuestMeta* meta = LookupQuestMeta(store, row->questId);
			bool focused = ((unsigned) pkt->scrollOffset + i == (unsigned) pkt->cursor);
			int rx = 18;
			int ry = 84 + (int) i * 46;
			int rw = (pkt->filteredTotal > POKE_QUEST_UI_VISIBLE_ROWS) ? 320 : 330;

			uint32_t rowBg = focused ? 0xFFFFFBF0u
				: (row->state == POKE_QUEST_STATE_CLAIMABLE ? 0xFFFFF8E1u
				: (row->state == POKE_QUEST_STATE_LOCKED ? 0xFFE2E8F0u : 0xFFFFFFFFu));
			uint32_t rowBd = focused ? 0xFF0F172Au
				: (row->state == POKE_QUEST_STATE_CLAIMABLE ? 0xFFD97706u : 0xFFCBD5E1u);

			DrawRoundedRectFill(&painter, rx, ry, rw, 42, 5, rowBg);
			DrawRoundedRectBorder(&painter, rx, ry, rw, 42, 5, rowBd, focused ? 2 : 1);
			if (focused) {
				DrawBox(&painter, rx + 2, ry + 3, 5, 36, 0xFFF6C038u, 0, 0);
			}

			/* CVD/Grayscale-safe State Icon Badge (distinct symbol + luminance) */
			const char* stGlyph = "▶";
			uint32_t stBg = 0xFF0C4A6Eu;
			uint32_t stFg = 0xFFFFFFFFu;
			if (row->state == POKE_QUEST_STATE_CLAIMABLE) {
				stGlyph = "！";
				stBg = 0xFFF6C038u;
				stFg = 0xFF0F172Au;
			} else if (row->state == POKE_QUEST_STATE_COMPLETED) {
				stGlyph = "済";
				stBg = 0xFF166534u;
				stFg = 0xFFFFFFFFu;
			} else if (row->state == POKE_QUEST_STATE_LOCKED) {
				stGlyph = "鍵";
				stBg = 0xFF475569u;
				stFg = 0xFFE2E8F0u;
			}
			DrawRoundedRectFill(&painter, rx + 11, ry + 9, 24, 24, 4, stBg);
			DrawRoundedRectBorder(&painter, rx + 11, ry + 9, 24, 24, 4, 0xFF0F172Au, 1);
			DrawLabelBold(ext, &painter, 8, stFg, stGlyph, rx + 23, ry + 21, mALIGN_HCENTER | mALIGN_VCENTER);

			/* Quest ID + Name */
			char nameBuf[96];
			if (meta && meta->name) {
				snprintf(nameBuf, sizeof(nameBuf), "Q%02u %s", (unsigned) row->questId + 1u, meta->name);
			} else {
				snprintf(nameBuf, sizeof(nameBuf), "Q%02u クエスト", (unsigned) row->questId + 1u);
			}
			uint32_t nameCol = (row->state == POKE_QUEST_STATE_LOCKED) ? 0xFF475569u : 0xFF0F172Au;
			DrawLabelBoldFit(ext, &painter, 8, 6, rw - 118, nameCol, nameBuf, rx + 41, ry + 15, mALIGN_LEFT | mALIGN_VCENTER);

			/* Sub-line: Category tag + Pin indicator */
			const char* catName = (row->category < 5u) ? sQuestCatNames[row->category] : "他";
			char subBuf[48];
			snprintf(subBuf, sizeof(subBuf), "%s  +%uBP%s",
				catName, (unsigned) row->rewardBp, row->isPinned ? "  [PIN]" : "");
			DrawLabel(&painter, 6, row->isPinned ? 0xFF0C4A6Eu : 0xFF64748Bu,
				subBuf, rx + 41, ry + 31, mALIGN_LEFT | mALIGN_VCENTER);

			/* Right Progress / Status Pill */
			char progText[24];
			uint32_t progBg = 0xFFE2E8F0u;
			uint32_t progFg = 0xFF1E293Bu;
			if (row->state == POKE_QUEST_STATE_CLAIMABLE) {
				snprintf(progText, sizeof(progText), "受取可!");
				progBg = 0xFFF6C038u;
				progFg = 0xFF0F172Au;
			} else if (row->state == POKE_QUEST_STATE_COMPLETED) {
				snprintf(progText, sizeof(progText), "完了");
				progBg = 0xFF166534u;
				progFg = 0xFFFFFFFFu;
			} else if (row->state == POKE_QUEST_STATE_LOCKED) {
				snprintf(progText, sizeof(progText), "未解放");
				progBg = 0xFFCBD5E1u;
				progFg = 0xFF475569u;
			} else {
				snprintf(progText, sizeof(progText), "%u/%u",
					(unsigned) row->currentValue, (unsigned) row->targetValue);
				progBg = 0xFF0F172Au;
				progFg = 0xFFFFFFFFu;
			}
			DrawRoundedRectFill(&painter, rx + rw - 68, ry + 10, 62, 22, 4, progBg);
			DrawLabelBoldFit(ext, &painter, 7, 6, 56, progFg, progText, rx + rw - 37, ry + 21, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Right Scrollbar when more than 7 entries */
		if (pkt->filteredTotal > POKE_QUEST_UI_VISIBLE_ROWS) {
			int sbX = 342;
			int sbY = 84;
			int sbH = 318;
			DrawRoundedRectFill(&painter, sbX, sbY, 6, sbH, 3, 0xFFCBD5E1u);
			int thumbH = (sbH * (int) POKE_QUEST_UI_VISIBLE_ROWS) / (int) pkt->filteredTotal;
			if (thumbH < 24) {
				thumbH = 24;
			}
			int maxScroll = (int) pkt->filteredTotal - (int) POKE_QUEST_UI_VISIBLE_ROWS;
			int thumbY = sbY + ((sbH - thumbH) * (int) pkt->scrollOffset) / (maxScroll > 0 ? maxScroll : 1);
			DrawRoundedRectFill(&painter, sbX, thumbY, 6, thumbH, 3, 0xFF0F172Au);
		}
	}

	/* =====================================================================
	 * Right Pane (x = 362..708, y = 78..410): Focused Quest Detail Card
	 * ===================================================================== */
	DrawBox(&painter, 362, 78, 346, 332, 0xFFF8FAFCu, 0xFF2A3346u, 2);
	const struct PoketopiaQuestDetail* det = &pkt->focused;

	if (det->questId == 0xFFu) {
		DrawLabelBold(ext, &painter, 9, 0xFF475569u, "クエストを選択してください", 535, 240, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		const struct PoketopiaQuestMeta* meta = LookupQuestMeta(store, det->questId);
		uint8_t cat = (det->category < 5u) ? det->category : 0u;

		/* Top Detail Banner */
		DrawBox(&painter, 364, 80, 342, 56, 0xFF161A22u, 0, 0);
		DrawBox(&painter, 364, 80, 342, 4, sQuestCatAccents[cat], 0, 0);

		char qNumChip[28];
		snprintf(qNumChip, sizeof(qNumChip), "Q%02u・%s", (unsigned) det->questId + 1u, sQuestCatNames[cat]);
		DrawRoundedRectFill(&painter, 374, 89, 108, 19, 3, sQuestCatAccents[cat]);
		DrawLabelBoldFit(ext, &painter, 7, 6, 100, 0xFFFFFFFFu, qNumChip, 428, 98, mALIGN_HCENTER | mALIGN_VCENTER);

		if (det->isPinned) {
			DrawRoundedRectFill(&painter, 488, 89, 76, 19, 3, 0xFF0C4A6Eu);
			DrawRoundedRectBorder(&painter, 488, 89, 76, 19, 3, 0xFF38BDF8u, 1);
			DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "ホーム固定中", 526, 98, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		const char* stText = "挑戦中";
		uint32_t stBadgeBg = 0xFF0C4A6Eu;
		uint32_t stBadgeFg = 0xFFFFFFFFu;
		if (det->state == POKE_QUEST_STATE_CLAIMABLE) {
			stText = "！報酬受取可";
			stBadgeBg = 0xFFF6C038u;
			stBadgeFg = 0xFF0F172Au;
		} else if (det->state == POKE_QUEST_STATE_COMPLETED) {
			stText = "済 達成済み";
			stBadgeBg = 0xFF166534u;
			stBadgeFg = 0xFFFFFFFFu;
		} else if (det->state == POKE_QUEST_STATE_LOCKED) {
			stText = "鍵 未解放";
			stBadgeBg = 0xFF475569u;
			stBadgeFg = 0xFFE2E8F0u;
		}
		DrawRoundedRectFill(&painter, 608, 89, 90, 19, 3, stBadgeBg);
		DrawLabelBoldFit(ext, &painter, 7, 6, 84, stBadgeFg, stText, 653, 98, mALIGN_HCENTER | mALIGN_VCENTER);

		const char* qTitle = (meta && meta->name) ? meta->name : "クエスト";
		DrawLabelBoldFit(ext, &painter, 11, 8, 322, 0xFFFFFFFFu, qTitle, 374, 122, mALIGN_LEFT | mALIGN_VCENTER);

		/* Explicit Completion Condition Box ("どうやって達成するか") */
		DrawRoundedRectFill(&painter, 372, 144, 326, 82, 5, 0xFFFFFDF5u);
		DrawRoundedRectBorder(&painter, 372, 144, 326, 82, 5, 0xFF0F172Au, 2);
		DrawBox(&painter, 374, 146, 5, 78, 0xFFF6C038u, 0, 0);
		DrawLabelBold(ext, &painter, 7, 0xFF92400Eu, "達成条件（どうやって達成するか）", 386, 156, mALIGN_LEFT | mALIGN_VCENTER);

		const char* condText = (meta && meta->condition)
			? meta->condition
			: "クエスト条件データ（quests_ja.tsv）が未読込です。";
		struct DetailLayoutLine wrapped[4];
		int lineCount = 0;
		AppendWrappedDetailLines(&painter, 8, condText, 304,
			DETAIL_LINE_PRIMARY, DETAIL_LINE_PRIMARY, wrapped, &lineCount, 4);
		for (int li = 0; li < lineCount; ++li) {
			DrawLabelBold(ext, &painter, 8, 0xFF0F172Au, wrapped[li].text,
				386, 175 + li * 16, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Progress Bar Section (y = 232..278) */
		DrawRoundedRectFill(&painter, 372, 232, 326, 46, 5, 0xFFFFFFFFu);
		DrawRoundedRectBorder(&painter, 372, 232, 326, 46, 5, 0xFFCBD5E1u, 1);
		DrawLabelBold(ext, &painter, 7, 0xFF475569u, "現在進捗", 382, 245, mALIGN_LEFT | mALIGN_VCENTER);

		char progLine[48];
		if (det->state == POKE_QUEST_STATE_CLAIMABLE) {
			snprintf(progLine, sizeof(progLine), "条件達成！ (%u/%u)  [A]で受取",
				(unsigned) det->currentValue, (unsigned) det->targetValue);
		} else if (det->state == POKE_QUEST_STATE_COMPLETED) {
			snprintf(progLine, sizeof(progLine), "完了済み (%u/%u・100%%)",
				(unsigned) det->currentValue, (unsigned) det->targetValue);
		} else {
			unsigned remain = (det->targetValue > det->currentValue)
				? (unsigned) (det->targetValue - det->currentValue) : 0u;
			snprintf(progLine, sizeof(progLine), "%u / %u（あと %u）",
				(unsigned) det->currentValue, (unsigned) det->targetValue, remain);
		}
		DrawLabelBoldFit(ext, &painter, 8, 6, 230,
			(det->state == POKE_QUEST_STATE_CLAIMABLE) ? 0xFFB45309u : 0xFF0F172Au,
			progLine, 688, 245, mALIGN_RIGHT | mALIGN_VCENTER);

		DrawRoundedRectFill(&painter, 382, 260, 306, 10, 4, 0xFFE2E8F0u);
		uint8_t dPct = (det->percent > 100u) ? 100u : det->percent;
		if (dPct > 0) {
			int fillW = (306 * (int) dPct) / 100;
			if (fillW < 6) {
				fillW = 6;
			}
			uint32_t barCol = (det->state == POKE_QUEST_STATE_CLAIMABLE) ? 0xFFF6C038u
				: ((det->state == POKE_QUEST_STATE_COMPLETED) ? 0xFF166534u : 0xFF0C4A6Eu);
			DrawRoundedRectFill(&painter, 382, 260, fillW, 10, 4, barCol);
		}

		/* Prerequisite Section (y = 284..316) */
		DrawRoundedRectFill(&painter, 372, 284, 326, 32, 5, 0xFFF1F5F9u);
		DrawRoundedRectBorder(&painter, 372, 284, 326, 32, 5, 0xFFCBD5E1u, 1);
		char prereqBuf[96];
		if (det->prereqQuestId == 0xFFu) {
			snprintf(prereqBuf, sizeof(prereqBuf), "前提: なし（最初から自動カウント）");
		} else {
			const struct PoketopiaQuestMeta* preMeta = LookupQuestMeta(store, det->prereqQuestId);
			snprintf(prereqBuf, sizeof(prereqBuf), "前提: Q%02u「%s」[%s]",
				(unsigned) det->prereqQuestId + 1u,
				(preMeta && preMeta->name) ? preMeta->name : "前提クエスト",
				det->prereqCompleted ? "済" : "未達");
		}
		DrawLabelBoldFit(ext, &painter, 7, 6, 308,
			(det->state == POKE_QUEST_STATE_LOCKED) ? 0xFFB91C1Cu : 0xFF334155u,
			prereqBuf, 382, 300, mALIGN_LEFT | mALIGN_VCENTER);

		/* Rewards & Claim CTA Box (y = 322..404) */
		DrawRoundedRectFill(&painter, 372, 322, 326, 82, 5,
			(det->state == POKE_QUEST_STATE_CLAIMABLE) ? 0xFF1E293Bu : 0xFFFFFFFFu);
		DrawRoundedRectBorder(&painter, 372, 322, 326, 82, 5,
			(det->state == POKE_QUEST_STATE_CLAIMABLE) ? 0xFFF6C038u : 0xFFCBD5E1u,
			(det->state == POKE_QUEST_STATE_CLAIMABLE) ? 2 : 1);

		DrawLabelBold(ext, &painter, 7,
			(det->state == POKE_QUEST_STATE_CLAIMABLE) ? 0xFFFFE57Au : 0xFF475569u,
			"達成報酬", 382, 335, mALIGN_LEFT | mALIGN_VCENTER);

		char yenPill[32];
		FormatScoutYen((uint32_t) det->rewardMoneyHundred * 100u, yenPill, sizeof(yenPill), false);
		DrawRoundedRectFill(&painter, 382, 348, 102, 24, 4, 0xFF14532Du);
		DrawRoundedRectBorder(&painter, 382, 348, 102, 24, 4, 0xFF62B48Bu, 1);
		DrawLabelBoldFit(ext, &painter, 8, 6, 92, 0xFFA7F3D0u, yenPill, 433, 360, mALIGN_HCENTER | mALIGN_VCENTER);

		char bpPill[24];
		snprintf(bpPill, sizeof(bpPill), "+%u BP", (unsigned) det->rewardBp);
		DrawRoundedRectFill(&painter, 490, 348, 84, 24, 4, 0xFF78350Fu);
		DrawRoundedRectBorder(&painter, 490, 348, 84, 24, 4, 0xFFF6C038u, 1);
		DrawLabelBold(ext, &painter, 8, 0xFFFFE57Au, bpPill, 532, 360, mALIGN_HCENTER | mALIGN_VCENTER);

		const char* unlockText = FormatQuestUnlockLabel(det->rewardUnlockBit);
		if (unlockText) {
			DrawRoundedRectFill(&painter, 580, 348, 110, 24, 4, 0xFF4C1D95u);
			DrawRoundedRectBorder(&painter, 580, 348, 110, 24, 4, 0xFFC4B5FDu, 1);
			DrawLabelBoldFit(ext, &painter, 7, 6, 102, 0xFFFFFFFFu, unlockText, 635, 360, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		if (det->state == POKE_QUEST_STATE_CLAIMABLE) {
			DrawRoundedRectFill(&painter, 382, 378, 306, 20, 4, 0xFFF6C038u);
			DrawLabelBold(ext, &painter, 7, 0xFF0F172Au,
				"▶ [A] この報酬を受け取る   /   [X] まとめて全部受取",
				535, 388, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			char lifeBuf[64];
			char lifeMoney[32];
			FormatScoutYen(pkt->lifetimeQuestMoney, lifeMoney, sizeof(lifeMoney), false);
			snprintf(lifeBuf, sizeof(lifeBuf), "クエスト累計獲得: %s / %u BP",
				lifeMoney, (unsigned) pkt->lifetimeQuestBp);
			DrawLabel(&painter, 7, 0xFF64748Bu, lifeBuf, 382, 389, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}

	/* =====================================================================
	 * Status / Claim Celebration Strip (y = 416..448)
	 * ===================================================================== */
	if (pkt->statusUtf8[0] != '\0') {
		bool isClaim = (pkt->statusCode == POKE_QUEST_UI_STATUS_CLAIM);
		bool isErr = (pkt->statusCode == POKE_QUEST_UI_STATUS_ERR);
		uint32_t bg = isClaim ? 0xFF2B1F06u : (isErr ? 0xFFFEECEEu : 0xFF161A22u);
		uint32_t bd = isClaim ? 0xFFF6C038u : (isErr ? 0xFFE62845u : 0xFF1E9E76u);
		uint32_t fg = isClaim ? 0xFFFFE57Au : (isErr ? 0xFFB01C32u : 0xFFA7F3D0u);
		DrawRoundedRectFill(&painter, 12, 416, 696, 32, 4, bg);
		DrawRoundedRectBorder(&painter, 12, 416, 696, 32, 4, bd, isClaim ? 2 : 1);
		DrawLabelBoldFit(ext, &painter, 9, 6, 672, fg,
			(const char*) pkt->statusUtf8, 24, 432, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		DrawRoundedRectFill(&painter, 12, 416, 696, 32, 4, 0xFF161A22u);
		DrawRoundedRectBorder(&painter, 12, 416, 696, 32, 4, 0xFF334155u, 1);
		DrawLabelBoldFit(ext, &painter, 8, 6, 672, 0xFFE2E8F0u,
			"全クエストは自動並行判定です。条件を満たすと右上に連続通知され、ここで報酬を受け取れます。",
			24, 432, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Bottom Stadium Footer Guide Bar */
	DrawStadiumFooterGuide(&painter,
		"[▲/▼]選択 [L/R]タブ [A]受取 [X/START]一括受取 [Y/SELECT]ホーム固定 [B]戻る");
}

/* =========================================================================
 * HPTH v1 (0x0011) — 720x480 Japanese HD Option Menu Overlay
 * ========================================================================= */

/*
 * Formats a localized Japanese choice string for an HPTH Option Menu item ID
 * (0..28, matching emerald-poketopia enum CustomOptionId).
 *
 * Params:
 *   optId   - Option identifier in [0..28] (27 = PASSIVE_ABILITY, 28 = CLOSE).
 *   choice  - Active choice index for optId (0 = ON for binary toggles).
 *   out     - Output UTF-8 buffer.
 *   outSize - Capacity of out in bytes.
 * Returns:
 *   None (void).
 * Preconditions:
 *   out != NULL and outSize > 0.
 * Postconditions:
 *   out holds a NUL-terminated Japanese choice label.
 * Edge cases:
 *   Falls back to "ON"/"OFF" for unrecognized binary IDs and clamps out-of-range choice indices.
 */
static void FormatOptionChoiceJa(uint8_t optId, uint8_t choice, char* out, size_t outSize) {
	static const char* const sSpeed[4] = { "おそい", "ふつう", "はやい", "しゅんかん" };
	static const char* const sScene[2] = { "みる", "みない" };
	static const char* const sSound[2] = { "モノラル", "ステレオ" };
	static const char* const sBtn[3] = { "ノーマル", "LR", "L=A" };
	static const char* const sEv[2] = { "チャンピオンズ式", "従来式 (0-252)" };
	static const char* const sSurr[3] = { "確認ダイアログ", "長押し", "長押し+確認" };

	switch (optId) {
	case 0: /* TEXT_SPEED */
		snprintf(out, outSize, "%s", (choice < 4u) ? sSpeed[choice] : "ふつう");
		return;
	case 1: /* BATTLE_SCENE */
		snprintf(out, outSize, "%s", (choice < 2u) ? sScene[choice] : "みる");
		return;
	case 2: /* SOUND */
		snprintf(out, outSize, "%s", (choice < 2u) ? sSound[choice] : "ステレオ");
		return;
	case 3: /* BUTTON_MODE */
		snprintf(out, outSize, "%s", (choice < 3u) ? sBtn[choice] : "ノーマル");
		return;
	case 4: /* FRAME_TYPE */
		snprintf(out, outSize, "タイプ %u", (unsigned) choice + 1u);
		return;
	case 9: /* EV_MODE */
		snprintf(out, outSize, "%s", (choice < 2u) ? sEv[choice] : sEv[0]);
		return;
	case 10: /* IV_FIXED */
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON（31固定）" : "OFF（自由編集）");
		return;
	case 11: /* LEVEL_FIXED */
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON（Lv50固定）" : "OFF（Lv1〜100）");
		return;
	case 14: /* BATTLE_BAG */
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON（通常モード）" : "OFF（対戦特化）");
		return;
	case 17: /* SURRENDER_MODE */
		snprintf(out, outSize, "%s", (choice < 3u) ? sSurr[choice] : sSurr[0]);
		return;
	case 18: /* SCOUT_FREE */
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON（0円）" : "OFF");
		return;
	case 19: /* MOVE_EDIT_FREE */
	case 20: /* STATE_EDIT_FREE */
	case 21: /* ITEM_PACK_FREE */
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON（0BP）" : "OFF");
		return;
	case 22: /* CHAMPIONS_MODE */
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON（既定）" : "OFF（従来）");
		return;
	case 23: /* BALANCE_STATS_TYPES */
	case 24: /* BALANCE_ABILITIES */
	case 25: /* BALANCE_ITEMS */
	case 26: /* BALANCE_MOVES */
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON（調整あり）" : "OFF（原作準拠）");
		return;
	case 27: /* BONUS_MOVES */
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON（+4技解禁）" : "OFF");
		return;
	case 28: /* PASSIVE_ABILITY */
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON（第2特性有効）" : "OFF");
		return;
	case 29: /* PASSIVE_ALL_UNLOCKED */
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON（全種族解放）" : "OFF（個別解放）");
		return;
	case 30: /* CLOSE */
		snprintf(out, outSize, "保存して戻る");
		return;
	default:
		snprintf(out, outSize, "%s", (choice == 0u) ? "ON" : "OFF");
		return;
	}
}

/*
 * Renders the 720x480 Japanese HD Option Menu (HPTH v1) supporting all 30 option
 * IDs (0..28 settings including Champions Mode, 4-way split balance & Passive Ability + 29 Save & Exit).
 *
 * Params:
 *   ext - Extension context holding optionPacket, fonts, assets, and canvas.
 * Returns:
 *   None (void).
 * Preconditions:
 *   ext != NULL and ext->optionPacket contains a validated HPTH packet.
 * Postconditions:
 *   Draws category tabs, 8 visible option rows, scrollbar, and 2-line description.
 * Edge cases:
 *   Returns cleanly on canvas allocation failure; clamps unknown optId >= 30 to fallback text.
 */
static void RenderOptionMenuOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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

	const struct PoketopiaOptionPacket* pkt = &ext->optionPacket;

	static const char* const sOptionLabels[31] = {
		"メッセージ速度",
		"戦闘アニメ",
		"サウンド出力",
		"ボタン操作モード",
		"ウィンドウ枠（GBA側）",
		"対戦前の選出画面（720×480）",
		"トレーナー戦後の自動回復",
		"野生エンカウント無効",
		"獲得アイテムの無限使用",
		"努力値・能力ポイント方式",
		"個体値 31 固定（6V）",
		"レベル 50 固定",
		"コロシアム全解放（サンドボックス）",
		"ホーム全メニュー即開放",
		"バトル中のバッグ表示",
		"なかよしアシスト（補正有効）",
		"入れ替えアシスト（シングル）",
		"降参ボタンの操作方式",
		"スカウト無料化（0円）",
		"技編集の無料化（0BP）",
		"ステータス編集の無料化（0BP）",
		"BP道具パック無料化（0BP）",
		"チャンピオンズモード",
		"バランス調整：種族値・タイプ",
		"バランス調整：特性",
		"バランス調整：どうぐ",
		"バランス調整：わざ",
		"追加タマゴ技（ボーナス技）",
		"パッシブ特性（第2特性）",
		"パッシブ全解放（ブースト）",
		"設定を保存して閉じる",
	};
	static const char* const sOptionDescs[31] = {
		"バトルや会話メッセージの表示速度を変更します。「しゅんかん」は最速表示になります。",
		"バトル中の技アニメーション演出を「みる / みない」で切り替えます。",
		"音声出力を「モノラル / ステレオ」で切り替えます（変更すると即時反映されます）。",
		"GBA標準のL/Rボタン割り当て（ノーマル / LR / L=A）を切り替えます。",
		"通常GBAウィンドウの枠デザイン（タイプ1〜20）を切り替えます。",
		"対戦前に720×480の6体選出画面（HPT1）を自動で開くか切り替えます。",
		"トレーナー戦に勝利したあと、手持ちポケモンのHP・PP・状態異常を自動で全回復します。",
		"フィールド移動中のランダムな野生ポケモンとのエンカウントを無効にします。",
		"一度入手した対戦用持ち物やきのみを消費せず、複数体に自由に持たせられます。",
		"「チャンピオンズ式（0〜32pt / 合計66）」と「従来式（0〜252 / 合計510）」を切り替えます。",
		"ONにすると育成画面で全個体値を31（6V）に固定します。OFFにすると0〜31を自由に調整できます。",
		"ONにすると育成画面のレベルをLv50に固定します。OFFにするとLv1〜100を変更できます。",
		"すべてのコロシアム・達人ランク・レンタル構築を即座に解放します（検証・フリー対戦向け）。",
		"ホーム画面の段階解放をスキップして、バトルチームやフィールドなど全10項目を即開放します。",
		"OFFは「戦う / ポケモン」のみの対戦特化UI、ONはバトル中バッグも開ける通常UIになります。",
		"なかよし度による急所・回避・耐えなどの補助効果を有効にします（既定は競技向けのOFF）。",
		"シングルバトルで相手を倒したときに交代するか確認します（既定は競技向けの「かちぬき」）。",
		"バトル画面左上の降参ボタンの誤爆防止方式（確認ダイアログ / 長押し / 長押し+確認）を選びます。",
		"ONにするとガチャ・指名スカウトの費用がすべて0円になります。",
		"ONにすると技編集画面（HPT4）での技習得・編集の消費BPがすべて0になります。",
		"ONにするとステータス編集画面（HPT3）での性格・特性・能力・テラス変更の消費BPが0になります。",
		"ONにするとコロシアムBP交換所の道具パック交換が0BPになります。",
		"技PPを4段階（8/12/16/20・PPアップなし）に固定し、チャンピオンズ準拠の威力・命中・追加効果を適用します（既定ON）。",
		"ポケモンの種族値・タイプの独自バランス調整を有効にします（既定は原作準拠のOFF）。",
		"ポケモンの通常・隠れ特性の独自バランス調整を有効にします（既定は原作準拠のOFF）。",
		"対戦用持ち物（専用玉1.3倍・かるいし・ねらいのまと等）のバランス調整を有効にします（既定はOFF）。",
		"技の威力・命中・PP・タイプ・優先度の独自バランス調整を有効にします（既定は原作準拠のOFF）。",
		"種族ごとの追加タマゴ技（最大4種）を技編集・対戦で使用可能にします（既定はOFF）。",
		"通常特性に加えて全種族へ第2特性（パッシブ特性）を有効化します。OFF時は完全バニラ挙動になります。",
		"ONにするとパッシブEXPに関わらず全種族のパッシブを即解放します。OFFは対戦勝利で種族ごとに解放します。",
		"変更した設定をすべてセーブデータへ反映し、元の画面へ戻ります（B / STARTでも保存して戻れます）。",
	};

	DrawStadiumScreenBackdrop(ext, &painter, ext->canvas);
	DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu, "オプション設定", 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* 3 Category Tabs (ALL / GAME / CUSTOM) */
	static const char* const sCatTabs[3] = { "すべて", "ゲーム設定", "ポケトピア設定" };
	static const int sTabW[3] = { 76, 102, 124 };
	int tx = 176;
	for (unsigned t = 0; t < 3u; ++t) {
		bool sel = (pkt->category == t);
		DrawRoundedRectFill(&painter, tx, 8, sTabW[t], 26, 4, sel ? 0xFFF6C038u : 0xFF232B3Au);
		DrawRoundedRectBorder(&painter, tx, 8, sTabW[t], 26, 4, sel ? 0xFFC57B00u : 0xFF475569u, 1);
		if (sel) {
			DrawLabelBold(ext, &painter, 8, 0xFF161A22u, sCatTabs[t], tx + sTabW[t] / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawLabel(&painter, 8, 0xFFE2E8F0u, sCatTabs[t], tx + sTabW[t] / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		tx += sTabW[t] + 6;
	}

	if (pkt->flags & POKE_OPTION_FLAG_DIRTY) {
		DrawRoundedRectFill(&painter, 514, 8, 92, 26, 4, 0xFF78350Fu);
		DrawRoundedRectBorder(&painter, 514, 8, 92, 26, 4, 0xFFF6C038u, 1);
		DrawLabelBold(ext, &painter, 7, 0xFFFFE57Au, "変更あり", 560, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	char cntBuf[24];
	snprintf(cntBuf, sizeof(cntBuf), "%u / %u",
		(unsigned) (pkt->itemCount > 0 ? pkt->cursor + 1u : 0u),
		(unsigned) pkt->itemCount);
	DrawRoundedRectFill(&painter, 614, 8, 94, 26, 4, 0xFF232B3Au);
	DrawRoundedRectBorder(&painter, 614, 8, 94, 26, 4, 0xFF62B48Bu, 1);
	DrawLabelBold(ext, &painter, 8, 0xFFA7F3D0u, cntBuf, 661, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Main 8-Row Option Viewport (x=14..706, y=50..366) */
	DrawBox(&painter, 14, 50, 692, 316, 0xFFF8FAFCu, 0xFF2A3346u, 2);

	unsigned visRows = (pkt->visibleRows > 0 && pkt->visibleRows <= POKE_OPTION_HD_VISIBLE_ROWS)
		? pkt->visibleRows : POKE_OPTION_HD_VISIBLE_ROWS;
	bool hasScroll = (pkt->itemCount > visRows);
	int rowW = hasScroll ? 658 : 676;

	for (unsigned r = 0; r < visRows; ++r) {
		unsigned idx = (unsigned) pkt->scrollOffset + r;
		if (idx >= pkt->itemCount || idx >= POKE_OPTION_MAX_ITEMS) {
			break;
		}
		uint8_t optId = pkt->entryIds[idx];
		uint8_t choice = pkt->choices[idx];
		uint8_t choiceCount = pkt->choiceCounts[idx];
		uint8_t entryCat = pkt->categories[idx];
		bool sel = (idx == pkt->cursor);
		bool isClose = (choiceCount == 0u || optId == 30u);

		int ry = 58 + (int) r * 38;
		uint32_t bg = sel ? (isClose ? 0xFF161A22u : 0xFFFFF7EEu) : (isClose ? 0xFFEEF3F8u : 0xFFFFFFFFu);
		uint32_t bd = sel ? (isClose ? 0xFFF6C038u : 0xFFF06824u) : 0xFFCBD5E1u;
		DrawRoundedRectFill(&painter, 22, ry, rowW, 34, 5, bg);
		DrawRoundedRectBorder(&painter, 22, ry, rowW, 34, 5, bd, sel ? 2 : 1);
		if (sel) {
			DrawBox(&painter, 22, ry + 3, 5, 28, isClose ? 0xFFF6C038u : 0xFFE62845u, 0, 0);
		}

		/* Category tag pill */
		const char* catLabel = isClose ? "完了" : ((entryCat == 1u) ? "ゲーム" : "ポケトピア");
		uint32_t catBg = isClose ? 0xFF1E9E76u : ((entryCat == 1u) ? 0xFF2563EBu : 0xFF7C3AEDu);
		DrawRoundedRectFill(&painter, 32, ry + 7, 68, 20, 4, catBg);
		DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, catLabel, 66, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);

		const char* name = (optId < 31u) ? sOptionLabels[optId] : "設定項目";
		DrawLabelBoldFit(ext, &painter, 9, 7, 340,
			(sel && isClose) ? 0xFFFFE57Au : 0xFF161A22u,
			name, 110, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);

		char valBuf[48];
		FormatOptionChoiceJa(optId, choice, valBuf, sizeof(valBuf));
		int vx = 22 + rowW - 196;
		if (isClose) {
			DrawRoundedRectFill(&painter, vx, ry + 5, 186, 24, 4, sel ? 0xFFF6C038u : 0xFF1E9E76u);
			DrawLabelBold(ext, &painter, 8, sel ? 0xFF161A22u : 0xFFFFFFFFu,
				"▶ A / B で保存して戻る", vx + 93, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			bool isPositiveOn = (choiceCount == 2u && choice == 0u && optId != 1u && optId != 2u);
			uint32_t pillBg = sel ? 0xFF161A22u : (isPositiveOn ? 0xFFE6F6F0u : 0xFFEEF3F8u);
			uint32_t pillBd = sel ? 0xFFF6C038u : (isPositiveOn ? 0xFF1E9E76u : 0xFFCBD5E1u);
			uint32_t pillFg = sel ? 0xFFFFE57Au : (isPositiveOn ? 0xFF14654Bu : 0xFF334155u);
			DrawRoundedRectFill(&painter, vx, ry + 5, 186, 24, 4, pillBg);
			DrawRoundedRectBorder(&painter, vx, ry + 5, 186, 24, 4, pillBd, 1);
			char wrappedVal[64];
			snprintf(wrappedVal, sizeof(wrappedVal), "◀  %s  ▶", valBuf);
			DrawLabelBoldFit(ext, &painter, 8, 6, 174, pillFg,
				wrappedVal, vx + 93, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}

	/* Vertical Scrollbar when itemCount > visibleRows */
	if (hasScroll) {
		int trackX = 688;
		int trackY = 58;
		int trackH = 300;
		DrawRoundedRectFill(&painter, trackX, trackY, 10, trackH, 4, 0xFFE2E8F0u);
		int thumbH = (trackH * (int) visRows) / (int) pkt->itemCount;
		if (thumbH < 24) thumbH = 24;
		int maxScroll = (int) pkt->itemCount - (int) visRows;
		int thumbY = trackY + ((maxScroll > 0) ? ((trackH - thumbH) * (int) pkt->scrollOffset) / maxScroll : 0);
		DrawRoundedRectFill(&painter, trackX + 1, thumbY, 8, thumbH, 3, 0xFF1E9E76u);
	}

	/* Bottom 2-Line Japanese Description Card (x=14..706, y=374..444) */
	DrawRoundedRectFill(&painter, 14, 374, 692, 70, 6, 0xFF161E2Eu);
	DrawRoundedRectBorder(&painter, 14, 374, 692, 70, 6, 0xFF38BDF8u, 1);
	DrawBox(&painter, 16, 382, 5, 54, 0xFFF6C038u, 0, 0);

	uint8_t curOptId = (pkt->cursor < pkt->itemCount && pkt->cursor < POKE_OPTION_MAX_ITEMS)
		? pkt->entryIds[pkt->cursor] : 0u;
	const char* curTitle = (curOptId < 31u) ? sOptionLabels[curOptId] : "オプション";
	const char* curDesc = (curOptId < 31u) ? sOptionDescs[curOptId] : "";
	DrawLabelBold(ext, &painter, 9, 0xFFFFE57Au, curTitle, 30, 391, mALIGN_LEFT | mALIGN_VCENTER);

	struct DetailLayoutLine dLines[3];
	int dCount = 0;
	AppendWrappedDetailLines(&painter, 8, curDesc, 660, DETAIL_LINE_PRIMARY, DETAIL_LINE_PRIMARY, dLines, &dCount, 2);
	for (int li = 0; li < dCount; ++li) {
		DrawLabel(&painter, 8, 0xFFE2E8F0u, dLines[li].text, 30, 413 + li * 19, mALIGN_LEFT | mALIGN_VCENTER);
	}

	DrawStadiumFooterGuide(&painter,
		"[L/R]タブ切替 [▲/▼]項目選択 [◀/▶/A]設定変更 [B/START]保存して戻る");
}

/* =========================================================================
 * HPTI v1 (0x0012) — 720x480 Japanese HD Pokemon Summary Screen Overlay
 * ========================================================================= */

/*
 * Renders the 720x480 Japanese HD Pokemon Summary Screen (HPTI v1) across Page 0
 * (Info/Stats) and Page 1 (Moves), including compacted header tabs with
 * BAL/BONUS/PAS pills and split normal + cobalt passive ability display on Page 0.
 *
 * Params:
 *   ext - Extension context holding summaryPacket, fonts, assets, and canvas.
 * Returns:
 *   None (void).
 * Preconditions:
 *   ext != NULL and ext->summaryPacket contains a validated HPTI packet.
 * Postconditions:
 *   Preserves original 2-line normal ability description and 130px tab layout
 *   when passiveAbility == 0 and no balance mode pills are active.
 * Edge cases:
 *   Returns cleanly on canvas allocation failure; hides passive section for Eggs
 *   and uses Japanese fallback text when ability description data is missing.
 */
static const char* LookupAbilityDescWithMode(
	const struct PoketopiaAssetStore* store,
	uint16_t abId,
	uint8_t balanceModeMask);

static void RenderSummaryUiOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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

	const struct PoketopiaSummaryPacket* pkt = &ext->summaryPacket;
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	const struct PoketopiaNameTable* itTable = store ? &store->itemNames : NULL;
	const struct PoketopiaNameTable* abTable = store ? &store->abilityNames : NULL;
	const struct PoketopiaNameTable* mvTable = store ? &store->moveNames : NULL;

	uint8_t page = (pkt->page < 2u) ? pkt->page : 0u;
	uint8_t effNat = (pkt->effectiveNature < 25u) ? pkt->effectiveNature : 0u;
	uint8_t birthNat = (pkt->birthNature < 25u) ? pkt->birthNature : effNat;
	const struct NatureVisual* natVis = &sNatures[effNat];
	bool isMinted = (effNat != birthNat);
	bool isChampEv = (pkt->flags & POKE_SUMMARY_FLAG_CHAMPIONS_EV) != 0;
	bool canReorder = (pkt->flags & POKE_SUMMARY_FLAG_CAN_REORDER) != 0;
	bool isShiny = (pkt->flags & POKE_SUMMARY_FLAG_IS_SHINY) != 0;
	bool isEgg = (pkt->flags & POKE_SUMMARY_FLAG_IS_EGG) != 0;

	DrawStadiumScreenBackdrop(ext, &painter, ext->canvas);
	DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu, "ポケモンのつよさ", 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* 2 Page Tabs (compact when BAL/BONUS/PAS pills are active to open a 94px gap before Rank Pill) */
	bool hasBalPills = ((pkt->balanceModeMask & POKE_BALANCE_MASK_VISIBLE_PILLS) != 0u);
	static const char* const sSumTabs[2] = { "基本・能力", "おぼえているわざ" };
	int tabX0 = hasBalPills ? 166 : 186;
	int tabStep = hasBalPills ? 108 : 138;
	int tabW = hasBalPills ? 102 : 130;
	for (unsigned t = 0; t < 2u; ++t) {
		int tx = tabX0 + (int) t * tabStep;
		bool sel = (page == t);
		DrawRoundedRectFill(&painter, tx, 8, tabW, 26, 4, sel ? 0xFFF6C038u : 0xFF232B3Au);
		DrawRoundedRectBorder(&painter, tx, 8, tabW, 26, 4, sel ? 0xFFC57B00u : 0xFF475569u, 1);
		if (sel) {
			DrawLabelBoldFit(ext, &painter, 8, 6, tabW - 8, 0xFF161A22u, sSumTabs[t], tx + tabW / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawLabelFit(&painter, 8, 6, tabW - 8, 0xFFE2E8F0u, sSumTabs[t], tx + tabW / 2, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}
	if (hasBalPills) {
		// Reclaimed gap between Tab 1 right edge (376) and Rank Pill left edge (470).
		DrawBalanceModePills(ext, &painter, pkt->balanceModeMask, 464, 12, 18, 84, true, 1.0f);
	}

	/* Species Rank & Cost Pill (prefer ROM-authoritative packet fields, fallback to TSV) */
	if (!isEgg) {
		const struct PoketopiaSpeciesRank* rInfo = LookupSpeciesRank(store, pkt->species);
		uint8_t costQ = (pkt->speciesCostQuarter > 0u) ? pkt->speciesCostQuarter : (rInfo ? rInfo->costQuarter : 0u);
		uint8_t tier = (pkt->speciesCostQuarter > 0u)
			? ((pkt->speciesRankTier < POKE_SPECIES_TIER_COUNT) ? pkt->speciesRankTier : SpeciesRankTierFromCost(costQ))
			: (rInfo ? rInfo->tier : 0u);
		if (costQ > 0u && tier < POKE_SPECIES_TIER_COUNT) {
			char costStr[16];
			FormatCostQuarter(costQ, costStr, sizeof(costStr));
			char rkBuf[32];
			snprintf(rkBuf, sizeof(rkBuf), "ランク%s  コスト%s", sSpeciesTierLabels[tier], costStr);
			DrawRoundedRectFill(&painter, 470, 8, 138, 26, 4, 0xFF1E293Bu);
			DrawRoundedRectBorder(&painter, 470, 8, 138, 26, 4, 0xFF38BDF8u, 1);
			DrawLabelBoldFit(ext, &painter, 7, 6, 128, 0xFFE0F2FEu, rkBuf, 539, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}

	/* Ordinal Pill (1 / 6体) */
	char ordBuf[24];
	snprintf(ordBuf, sizeof(ordBuf), "%u / %u体",
		(unsigned) (pkt->monOrdinal > 0 ? pkt->monOrdinal : 1u),
		(unsigned) (pkt->monCount > 0 ? pkt->monCount : 1u));
	DrawRoundedRectFill(&painter, 616, 8, 92, 26, 4, 0xFF232B3Au);
	DrawRoundedRectBorder(&painter, 616, 8, 92, 26, 4, 0xFF62B48Bu, 1);
	DrawLabelBold(ext, &painter, 8, 0xFFA7F3D0u, ordBuf, 662, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	char spBuf[32];
	const char* spName = isEgg ? "タマゴ" : LookupName(spTable, sSpeciesNamesFallback,
		sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
		pkt->species, spBuf, sizeof(spBuf), "POKEMON");

	if (page == POKE_SUMMARY_PAGE_INFO) {
		/* =================================================================
		 * Page 0 — Left Profile Column (x=12..246, y=50..442)
		 * ================================================================= */
		DrawBox(&painter, 12, 50, 234, 392, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 14, 52, 230, 30, 0xFF161A22u, 0, 0);
		DrawBox(&painter, 14, 80, 230, 2, 0xFF1E9E76u, 0, 0);

		struct mImage* ballImg = LoadCachedSprite(ext, POKE_SPRITE_BALL, pkt->pokeball);
		if (ballImg) {
			CompositeImageScaledAlpha(ext->canvas, ballImg, 20, 58, 16, 16, 1.0f);
		}
		char dexBuf[24];
		snprintf(dexBuf, sizeof(dexBuf), "No.%04u", (unsigned) pkt->dexNum);
		DrawLabelBold(ext, &painter, 8, 0xFFCBD5E1u, dexBuf, 42, 66, mALIGN_LEFT | mALIGN_VCENTER);

		if (isShiny) {
			struct mImage* shImg = LoadUiSprite(ext, POKE_UI_ICON_SHINY);
			if (shImg) {
				CompositeImageScaledAlpha(ext->canvas, shImg, 148, 59, 14, 14, 1.0f);
			}
		}
		char lvBuf[16];
		snprintf(lvBuf, sizeof(lvBuf), "Lv.%u", (unsigned) pkt->level);
		DrawRoundedRectFill(&painter, 170, 56, 66, 20, 4, 0xFF1E9E76u);
		DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, lvBuf, 203, 66, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Holographic Stage & 2x Front Sprite */
		DrawBox(&painter, 18, 86, 222, 134, 0xFF131B2Au, 0xFF2B3A52u, 1);
		struct mImage* ped = LoadUiSprite(ext, POKE_UI_MON_PEDESTAL_SM);
		if (ped) {
			CompositeImageScaledAlpha(ext->canvas, ped, 45, 178, 168, 36, 0.9f);
		} else {
			DrawRoundedRectFill(&painter, 55, 194, 148, 18, 8, 0xFF1E3348u);
		}
		if (!isEgg) {
			struct mImage* front = LoadCachedSprite(ext, POKE_SPRITE_FRONT, pkt->species);
			if (front) {
				CompositeSpriteTrimmedCentered(ext->canvas, front, 129, 149, 2, 1.0f, false);
			}
		}

		/* Name + Gender + Custom Nickname */
		int nameX = 24;
		DrawLabelBoldFit(ext, &painter, 12, 8, 186, 0xFF161A22u, spName, nameX, 238, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->gender == 1u || pkt->gender == 2u) {
			struct mImage* gImg = LoadUiSprite(ext,
				(pkt->gender == 1u) ? POKE_UI_ICON_GENDER_M : POKE_UI_ICON_GENDER_F);
			if (gImg) {
				CompositeImageScaledAlpha(ext->canvas, gImg, 218, 231, 14, 14, 1.0f);
			}
		}
		if (pkt->nicknameUtf8[0] != '\0') {
			char nnBuf[40];
			snprintf(nnBuf, sizeof(nnBuf), "NN: %s", (const char*) pkt->nicknameUtf8);
			DrawLabelFit(&painter, 7, 6, 210, 0xFF64748Bu, nnBuf, 24, 257, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Types + Tera Type Row */
		int typeY = 269;
		if (!isEgg) {
			if (pkt->type2 != pkt->type1 && pkt->type2 != 0u) {
				DrawTypeBadge(&painter, 22, typeY, 64, 18, pkt->type1, NULL, 0);
				DrawTypeBadge(&painter, 90, typeY, 64, 18, pkt->type2, NULL, 0);
			} else {
				DrawTypeBadge(&painter, 22, typeY, 72, 18, pkt->type1, NULL, 0);
			}
			if (pkt->teraType > 0u && pkt->teraType < 21u) {
				DrawGimmickIconSized(ext, &painter, ext->canvas, 5u, 160, typeY + 1, 16);
				DrawTypeBadge(&painter, 178, typeY, 58, 18, pkt->teraType, NULL, 0);
			}
		}

		/* Compact HP & Trainer Meta Box (y=298..434) */
		DrawRoundedRectFill(&painter, 20, 298, 218, 136, 5, 0xFFFFFFFFu);
		DrawRoundedRectBorder(&painter, 20, 298, 218, 136, 5, 0xFFCBD5E1u, 1);

		/* HP Bar */
		char hpTxt[32];
		snprintf(hpTxt, sizeof(hpTxt), "HP  %u / %u", (unsigned) pkt->hp, (unsigned) pkt->maxHp);
		DrawLabelBold(ext, &painter, 8, 0xFF1E293Bu, hpTxt, 30, 313, mALIGN_LEFT | mALIGN_VCENTER);
		float hpRatio = (pkt->maxHp > 0u) ? ((float) pkt->hp / (float) pkt->maxHp) : 0.0f;
		if (hpRatio > 1.0f) hpRatio = 1.0f;
		uint32_t hpCol = (hpRatio > 0.5f) ? 0xFF1E9E76u : ((hpRatio > 0.2f) ? 0xFFF59E0Bu : 0xFFE62845u);
		DrawRoundedRectFill(&painter, 30, 325, 198, 8, 3, 0xFFE2E8F0u);
		if (hpRatio > 0.0f) {
			int fw = (int) (198.0f * hpRatio);
			if (fw < 4) fw = 4;
			DrawRoundedRectFill(&painter, 30, 325, fw, 8, 3, hpCol);
		}

		char otLine[48], expLine[48], metLine[48];
		const char* otStr = (pkt->otNameUtf8[0] != '\0') ? (const char*) pkt->otNameUtf8 : "POKE";
		snprintf(otLine, sizeof(otLine), "おや: %s   ID: %05u", otStr, (unsigned) (pkt->otId & 0xFFFFu));
		if (pkt->level >= 100u) {
			snprintf(expLine, sizeof(expLine), "経験値: %u（最大Lv）", (unsigned) pkt->experience);
		} else {
			snprintf(expLine, sizeof(expLine), "次のLvまで: %u", (unsigned) pkt->expToNextLevel);
		}
		if (pkt->metLevel == 0u) {
			snprintf(metLine, sizeof(metLine), "タマゴからかえった  なつき: %u", (unsigned) pkt->friendship);
		} else {
			snprintf(metLine, sizeof(metLine), "出会ったLv.%u  なつき: %u",
				(unsigned) pkt->metLevel, (unsigned) pkt->friendship);
		}
		DrawLabelFit(&painter, 7, 6, 200, 0xFF334155u, otLine, 30, 352, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelFit(&painter, 7, 6, 200, 0xFF475569u, expLine, 30, 374, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelFit(&painter, 7, 6, 200, 0xFF475569u, metLine, 30, 396, mALIGN_LEFT | mALIGN_VCENTER);

		if (pkt->dynamaxLevel > 0u || (pkt->flags & POKE_SUMMARY_FLAG_GMAX_FACTOR)) {
			char dmLine[40];
			snprintf(dmLine, sizeof(dmLine), "%sダイマックス Lv.%u",
				(pkt->flags & POKE_SUMMARY_FLAG_GMAX_FACTOR) ? "★キョダイ / " : "",
				(unsigned) pkt->dynamaxLevel);
			DrawLabelBoldFit(ext, &painter, 7, 6, 200, 0xFFE62845u, dmLine, 30, 418, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabel(&painter, 7, 0xFF64748Bu,
				(pkt->flags & POKE_SUMMARY_FLAG_IS_BOX_MON) ? "保管場所: PCボックス" : "保管場所: 手持ち",
				30, 418, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* =================================================================
		 * Page 0 — Right Top: Ability (with Japanese desc!) + Item + Nature
		 * ================================================================= */
		DrawBox(&painter, 256, 50, 452, 92, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 258, 52, 448, 28, 0xFF161A22u, 0, 0);
		DrawBox(&painter, 258, 78, 448, 2, 0xFF38BDF8u, 0, 0);

		DrawRoundedRectFill(&painter, 266, 57, 56, 18, 4, 0xFF0C4A6Eu);
		DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "とくせい", 294, 66, mALIGN_HCENTER | mALIGN_VCENTER);

		char abBuf[32];
		const char* abName = LookupName(abTable, sAbilityNamesFallback,
			sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
			pkt->abilityId, abBuf, sizeof(abBuf), "---");
		DrawLabelBoldFit(ext, &painter, 10, 8, 280, 0xFFFFFFFFu, abName, 330, 66, mALIGN_LEFT | mALIGN_VCENTER);

		if (pkt->abilitySlot == 2u) {
			DrawRoundedRectFill(&painter, 636, 57, 64, 18, 4, 0xFF7C3AEDu);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "隠れ特性", 668, 66, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		const char* abDesc = LookupAbilityDescWithMode(store, pkt->abilityId, pkt->balanceModeMask);
		if (!abDesc) {
			abDesc = "特性の詳細説明データがありません。";
		}
		if (pkt->passiveAbility != 0u && !isEgg) {
			// Split the 92px Ability Card into normal 1-line desc + divider + cobalt passive row + 1-line desc.
			DrawLabelFit(&painter, 7, 6, 432, 0xFF1E293Bu, abDesc, 266, 90, mALIGN_LEFT | mALIGN_VCENTER);
			DrawBox(&painter, 264, 100, 436, 1, 0xFFCBD5E1u, 0, 0);

			char pasBuf[32], progBuf[24];
			bool pasUnlocked = true;
			const char* pasName = LookupName(abTable, sAbilityNamesFallback,
				sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
				pkt->passiveAbility, pasBuf, sizeof(pasBuf), "---");
			FormatPassiveProgressTag(pkt->passiveFlags, pkt->passiveExp, pkt->passiveExpReq,
				progBuf, sizeof(progBuf), &pasUnlocked);
			DrawRoundedRectFill(&painter, 266, 104, 56, 16, 4, pasUnlocked ? 0xFF1D4ED8u : 0xFF64748Bu);
			DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, pasUnlocked ? "パッシブ" : "未解放", 294, 112, mALIGN_HCENTER | mALIGN_VCENTER);
			int nameW = (progBuf[0] != '\0') ? 280 : 368;
			DrawLabelBoldFit(ext, &painter, 9, 7, nameW, pasUnlocked ? 0xFF1E3A8Au : 0xFF475569u, pasName, 330, 112, mALIGN_LEFT | mALIGN_VCENTER);
			if (progBuf[0] != '\0') {
				DrawRoundedRectFill(&painter, 616, 104, 82, 16, 4, pasUnlocked ? 0xFF1E9E76u : 0xFF475569u);
				DrawLabelBoldFit(ext, &painter, 7, 5, 76, 0xFFFFFFFFu, progBuf, 657, 112, mALIGN_HCENTER | mALIGN_VCENTER);
			}

			const char* pasDesc = LookupAbilityDescWithMode(store, pkt->passiveAbility, pkt->balanceModeMask);
			if (!pasDesc) {
				pasDesc = "パッシブ特性の説明データがありません。";
			}
			DrawLabelFit(&painter, 7, 6, 432, 0xFF334155u, pasDesc, 266, 131, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			struct DetailLayoutLine abLines[3];
			int abLineCnt = 0;
			AppendWrappedDetailLines(&painter, 8, abDesc, 430, DETAIL_LINE_PRIMARY, DETAIL_LINE_PRIMARY, abLines, &abLineCnt, 2);
			for (int li = 0; li < abLineCnt; ++li) {
				DrawLabel(&painter, 8, 0xFF1E293Bu, abLines[li].text, 266, 98 + li * 20, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}

		/* Held Item Card (x=256..472, y=148..216) */
		DrawBox(&painter, 256, 148, 216, 68, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 258, 150, 212, 22, 0xFF1E293Bu, 0, 0);
		DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "もちもの", 268, 161, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->heldItem != 0u) {
			struct mImage* itemImg = LoadCachedSprite(ext, POKE_SPRITE_ITEM, pkt->heldItem);
			if (itemImg) {
				CompositeImageScaledAlpha(ext->canvas, itemImg, 264, 181, 24, 24, 1.0f);
			}
			char itBuf[32];
			const char* itName = LookupName(itTable, sItemNamesFallback,
				sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
				pkt->heldItem, itBuf, sizeof(itBuf), "ITEM");
			DrawLabelBoldFit(ext, &painter, 9, 7, 170, 0xFF161A22u, itName, 294, 193, mALIGN_LEFT | mALIGN_VCENTER);
		} else {
			DrawLabel(&painter, 9, 0xFF64748Bu, "なし", 270, 193, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Mint-Aware Effective Nature Card (x=480..708, y=148..216) */
		DrawBox(&painter, 480, 148, 228, 68, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 482, 150, 224, 22, 0xFF1E293Bu, 0, 0);
		DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "せいかく（実効補正）", 492, 161, mALIGN_LEFT | mALIGN_VCENTER);
		if (isMinted) {
			DrawRoundedRectFill(&painter, 636, 153, 66, 16, 3, 0xFF1E9E76u);
			DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "ミント適用", 669, 161, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		DrawLabelBold(ext, &painter, 10, 0xFF161A22u, natVis->name, 492, 188, mALIGN_LEFT | mALIGN_VCENTER);
		static const char* const sStatShort[6] = { "HP", "攻撃", "防御", "特攻", "特防", "素早" };
		if (natVis->upStat > 0u && natVis->upStat < 6u && natVis->downStat > 0u && natVis->downStat < 6u) {
			char upTag[16], dnTag[16];
			snprintf(upTag, sizeof(upTag), "%s▲", sStatShort[natVis->upStat]);
			snprintf(dnTag, sizeof(dnTag), "%s▼", sStatShort[natVis->downStat]);
			DrawRoundedRectFill(&painter, 594, 178, 50, 19, 3, 0xFF991B1Bu);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, upTag, 619, 187, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawRoundedRectFill(&painter, 648, 178, 50, 19, 3, 0xFF1D4ED8u);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, dnTag, 673, 187, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			DrawLabel(&painter, 7, 0xFF64748Bu, "補正なし", 698, 188, mALIGN_RIGHT | mALIGN_VCENTER);
		}
		if (isMinted) {
			char birthLine[40];
			snprintf(birthLine, sizeof(birthLine), "生まれ: %s", sNatures[birthNat].name);
			DrawLabel(&painter, 7, 0xFF475569u, birthLine, 492, 206, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* =================================================================
		 * Page 0 — Right Bottom: Compact Dark-Glass Hex Stat Radar + Table
		 * ================================================================= */
		DrawBox(&painter, 256, 224, 196, 218, 0xFF131B2Au, 0xFF2A3346u, 2);
		DrawBox(&painter, 258, 226, 192, 24, 0xFF161A22u, 0, 0);
		DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "能力チャート", 266, 238, mALIGN_LEFT | mALIGN_VCENTER);
		DrawBox(&painter, 344, 235, 7, 7, 0xFF4AD4A6u, 0xFF0F172Au, 1);
		DrawLabel(&painter, 6, 0xFFCBD5E1u, "実数", 354, 238, mALIGN_LEFT | mALIGN_VCENTER);
		DrawBox(&painter, 386, 235, 7, 7, 0xFFF6C038u, 0xFF0F172Au, 1);
		DrawLabel(&painter, 6, 0xFFFDE68Au, isChampEv ? "能力Pt" : "努力値", 396, 238, mALIGN_LEFT | mALIGN_VCENTER);
		{
			static const float sHexUx[6] = {  0.0000000f,  0.8660254f,  0.8660254f,  0.0000000f, -0.8660254f, -0.8660254f };
			static const float sHexUy[6] = { -1.0000000f, -0.5000000f,  0.5000000f,  1.0000000f,  0.5000000f, -0.5000000f };
			static const uint8_t sHexStatIdx[6] = { 0u, 1u, 2u, 5u, 4u, 3u };
			const int rcx = 354;
			const int rcy = 346;
			const float rad = 52.0f;
			uint16_t evMax = isChampEv ? 32u : 252u;
			float maxScale = (pkt->level > 60u) ? 450.0f : 250.0f;
			float bgX[6], bgY[6], midX[6], midY[6], statX[6], statY[6], evX[6], evY[6];
			bool anyEv = false;
			for (int k = 0; k < 6; ++k) {
				uint8_t s = sHexStatIdx[k];
				bgX[k] = (float) rcx + rad * sHexUx[k];
				bgY[k] = (float) rcy + rad * sHexUy[k];
				midX[k] = (float) rcx + (rad * 0.5f) * sHexUx[k];
				midY[k] = (float) rcy + (rad * 0.5f) * sHexUy[k];

				float frac = (float) pkt->stats[s] / maxScale;
				if (frac < 0.16f) frac = 0.16f;
				if (frac > 1.00f) frac = 1.00f;
				statX[k] = (float) rcx + rad * frac * sHexUx[k];
				statY[k] = (float) rcy + rad * frac * sHexUy[k];

				float evFrac = 0.06f;
				if (pkt->evs[s] > 0u && evMax > 0u) {
					anyEv = true;
					evFrac = (float) pkt->evs[s] / (float) evMax;
					if (evFrac < 0.15f) evFrac = 0.15f;
					if (evFrac > 1.00f) evFrac = 1.00f;
				}
				evX[k] = (float) rcx + rad * evFrac * sHexUx[k];
				evY[k] = (float) rcy + rad * evFrac * sHexUy[k];
			}
			FillPolygon6Alpha(ext->canvas, bgX, bgY, 0xEE1B2638u);
			for (int k = 0; k < 6; ++k) {
				int n = (k + 1) % 6;
				DrawThickSegmentArgb(ext->canvas, bgX[k], bgY[k], bgX[n], bgY[n], 0xFF2B9E7Au, true);
				DrawThickSegmentArgb(ext->canvas, midX[k], midY[k], midX[n], midY[n], 0xAA255E50u, false);
				DrawThickSegmentArgb(ext->canvas, (float) rcx, (float) rcy, bgX[k], bgY[k], 0x88334155u, false);
			}
			FillPolygon6Alpha(ext->canvas, statX, statY, 0x7A1E9E76u);
			for (int k = 0; k < 6; ++k) {
				int n = (k + 1) % 6;
				DrawThickSegmentArgb(ext->canvas, statX[k], statY[k], statX[n], statY[n], 0xFF4AD4A6u, true);
			}
			if (anyEv) {
				FillPolygon6Alpha(ext->canvas, evX, evY, 0x80F6C038u);
				for (int k = 0; k < 6; ++k) {
					int n = (k + 1) % 6;
					DrawThickSegmentArgb(ext->canvas, evX[k], evY[k], evX[n], evY[n], 0xFFF6C038u, true);
				}
			}
			for (int k = 0; k < 6; ++k) {
				uint8_t s = sHexStatIdx[k];
				int vx = (int) (statX[k] + 0.5f);
				int vy = (int) (statY[k] + 0.5f);
				if (pkt->evs[s] > 0u) {
					DrawRadarVertexDot(ext->canvas, vx, vy, 3, 0xFFF6C038u, 0xFF161A22u);
				} else {
					DrawRadarVertexDot(ext->canvas, vx, vy, 2, 0xFF4AD4A6u, 0xFF161A22u);
				}
			}
			static const int sLblDx[6] = { 0, 50, 50, 0, -50, -50 };
			static const int sLblDy[6] = { -68, -30, 30, 68, 30, -30 };
			static const enum mAlignment sLblAlign[6] = {
				mALIGN_HCENTER | mALIGN_VCENTER,
				mALIGN_LEFT | mALIGN_VCENTER,
				mALIGN_LEFT | mALIGN_VCENTER,
				mALIGN_HCENTER | mALIGN_VCENTER,
				mALIGN_RIGHT | mALIGN_VCENTER,
				mALIGN_RIGHT | mALIGN_VCENTER,
			};
			for (int k = 0; k < 6; ++k) {
				uint8_t s = sHexStatIdx[k];
				bool isUp = (s > 0u && natVis->upStat == s);
				bool isDn = (s > 0u && natVis->downStat == s);
				char vLbl[16];
				snprintf(vLbl, sizeof(vLbl), "%s%s", sStatShort[s], isUp ? "▲" : (isDn ? "▼" : ""));
				uint32_t col = isUp ? 0xFFFCA5A5u : (isDn ? 0xFF93C5FDu : 0xFFE2E8F0u);
				DrawLabelBold(ext, &painter, 7, col, vLbl, rcx + sLblDx[k], rcy + sLblDy[k], sLblAlign[k]);
			}
		}

		/* Stats / Base / EV(Pt) / IV Table (x=460..708, y=224..442) */
		DrawBox(&painter, 460, 224, 248, 218, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 462, 226, 244, 24, 0xFF161A22u, 0, 0);
		DrawLabelBold(ext, &painter, 7, 0xFFE2E8F0u, "能力", 476, 238, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 7, 0xFF94A3B8u, "種族", 542, 238, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "実数", 588, 238, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 7, 0xFFFFE57Au, isChampEv ? "能力Pt" : "努力値", 636, 238, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelBold(ext, &painter, 7, 0xFF7DD3FCu, "個体", 684, 238, mALIGN_HCENTER | mALIGN_VCENTER);

		unsigned bst = 0;
		for (unsigned s = 0; s < 6u; ++s) {
			int ry = 254 + (int) s * 27;
			bool isUp = (s > 0u && natVis->upStat == s);
			bool isDn = (s > 0u && natVis->downStat == s);
			DrawBox(&painter, 464, ry, 240, 25, (s & 1u) ? 0xFFEEF3F8u : 0xFFFFFFFFu, 0, 0);

			char sLbl[16];
			snprintf(sLbl, sizeof(sLbl), "%s%s", sStatShort[s], isUp ? "▲" : (isDn ? "▼" : ""));
			uint32_t lblCol = isUp ? 0xFFB91C1Cu : (isDn ? 0xFF1D4ED8u : 0xFF1E293Bu);
			DrawLabelBold(ext, &painter, 8, lblCol, sLbl, 472, ry + 12, mALIGN_LEFT | mALIGN_VCENTER);

			char bBuf[12], rBuf[12], eBuf[12], iBuf[12];
			snprintf(bBuf, sizeof(bBuf), "%u", (unsigned) pkt->baseStats[s]);
			snprintf(rBuf, sizeof(rBuf), "%u", (unsigned) pkt->stats[s]);
			snprintf(eBuf, sizeof(eBuf), "%u", (unsigned) pkt->evs[s]);
			snprintf(iBuf, sizeof(iBuf), "%u", (unsigned) pkt->ivs[s]);
			bst += pkt->baseStats[s];

			DrawLabel(&painter, 8, 0xFF64748Bu, bBuf, 542, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBold(ext, &painter, 9, lblCol, rBuf, 588, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBold(ext, &painter, 8, (pkt->evs[s] > 0u) ? 0xFFB45309u : 0xFF94A3B8u,
				eBuf, 636, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
			DrawLabelBold(ext, &painter, 8, (pkt->ivs[s] >= 31u) ? 0xFF0F766Eu : 0xFF64748Bu,
				iBuf, 684, ry + 12, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		DrawBox(&painter, 462, 417, 244, 23, 0xFF1E293Bu, 0, 0);
		char sumLine[64];
		snprintf(sumLine, sizeof(sumLine), "合計種族値 %u   /   %s %u/%u",
			bst, isChampEv ? "能力Pt" : "努力値",
			(unsigned) pkt->evTotal, isChampEv ? 66u : 510u);
		DrawLabelBoldFit(ext, &painter, 7, 6, 234, 0xFFFFE57Au, sumLine, 584, 428, mALIGN_HCENTER | mALIGN_VCENTER);

		DrawStadiumFooterGuide(&painter,
			"[L/R/◀/▶]わざ詳細へ [▲/▼]ポケモン切替 [B]もどる");
	} else {
		/* =================================================================
		 * Page 1 — Left: Mon Mini Header + 4 Move Cards (x=12..306)
		 * ================================================================= */
		DrawBox(&painter, 12, 50, 294, 392, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 14, 52, 290, 56, 0xFF161A22u, 0, 0);
		DrawBox(&painter, 14, 106, 290, 2, 0xFF1E9E76u, 0, 0);

		struct mImage* miniIcon = LoadCachedSprite(ext, POKE_SPRITE_ICON, pkt->species);
		if (miniIcon) {
			BlitUiSprite(ext->canvas, miniIcon, 18, 62);
		}
		DrawLabelBoldFit(ext, &painter, 10, 8, 160, 0xFFFFFFFFu, spName, 56, 70, mALIGN_LEFT | mALIGN_VCENTER);
		char lvMini[16];
		snprintf(lvMini, sizeof(lvMini), "Lv.%u", (unsigned) pkt->level);
		DrawLabelBold(ext, &painter, 8, 0xFFA7F3D0u, lvMini, 294, 70, mALIGN_RIGHT | mALIGN_VCENTER);
		if (!isEgg) {
			DrawTypeBadge(&painter, 56, 84, 54, 15, pkt->type1, NULL, 0);
			if (pkt->type2 != pkt->type1 && pkt->type2 != 0u) {
				DrawTypeBadge(&painter, 114, 84, 54, 15, pkt->type2, NULL, 0);
			}
			if (pkt->teraType > 0u && pkt->teraType < 21u) {
				DrawGimmickIconSized(ext, &painter, ext->canvas, 5u, 224, 84, 15);
				DrawTypeBadge(&painter, 242, 84, 52, 15, pkt->teraType, NULL, 0);
			}
		}

		/* Swap hint strip */
		DrawRoundedRectFill(&painter, 20, 114, 278, 22, 4,
			(pkt->swapSrcSlot < 4u) ? 0xFFFFF4D1u : 0xFFEEF3F8u);
		DrawRoundedRectBorder(&painter, 20, 114, 278, 22, 4,
			(pkt->swapSrcSlot < 4u) ? 0xFFD97706u : 0xFFCBD5E1u, 1);
		const char* swapGuide = !canReorder
			? "技の入れ替えはロック中です"
			: ((pkt->swapSrcSlot < 4u) ? "入れ替え先を選んで [A] 確定（[B]キャンセル）" : "[A] で技の順番を入れ替えられます");
		DrawLabelBoldFit(ext, &painter, 7, 6, 266,
			(pkt->swapSrcSlot < 4u) ? 0xFF92400Eu : 0xFF475569u,
			swapGuide, 159, 125, mALIGN_HCENTER | mALIGN_VCENTER);

		for (unsigned m = 0; m < 4u; ++m) {
			const struct PoketopiaSummaryMove* mv = &pkt->moves[m];
			int cy = 144 + (int) m * 73;
			bool hasMove = (mv->moveId != 0u);
			bool sel = (m == pkt->moveCursor);
			bool isSwapSrc = (m == pkt->swapSrcSlot);
			uint32_t tCol = (mv->moveType < 21u) ? sTypes[mv->moveType].bg : 0xFF64748Bu;

			uint32_t bg = !hasMove ? 0xFFE8EEF5u : (isSwapSrc ? 0xFFFFF4D1u : (sel ? 0xFFFFF7EEu : 0xFFFFFFFFu));
			uint32_t bd = isSwapSrc ? 0xFFD97706u : (sel ? 0xFFF06824u : 0xFFCBD5E1u);
			DrawRoundedRectFill(&painter, 20, cy, 278, 66, 6, bg);
			DrawRoundedRectBorder(&painter, 20, cy, 278, 66, 6, bd, (sel || isSwapSrc) ? 2 : 1);
			if (!hasMove) {
				DrawLabel(&painter, 8, 0xFF94A3B8u, "---", 159, cy + 33, mALIGN_HCENTER | mALIGN_VCENTER);
				continue;
			}
			DrawBox(&painter, 22, cy + 4, 6, 58, tCol, 0, 0);

			if (mv->moveType > 0u && mv->moveType < 21u) {
				struct mImage* tImg = LoadUiSprite(ext, (enum PoketopiaUiAssetId) (POKE_UI_TYPE_SM_BASE + (mv->moveType - 1u)));
				if (tImg) {
					CompositeImageScaledAlpha(ext->canvas, tImg, 34, cy + 12, 18, 18, 1.0f);
				}
			}
			char mvBuf[40];
			const char* mvName = LookupName(mvTable, sMoveNamesFallback,
				sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
				mv->moveId, mvBuf, sizeof(mvBuf), "MOVE");
			DrawLabelBoldFit(ext, &painter, 10, 7, 162, 0xFF161A22u, mvName, 58, cy + 21, mALIGN_LEFT | mALIGN_VCENTER);

			/* Dark PP Wedge */
			DrawRoundedRectFill(&painter, 224, cy + 8, 68, 50, 5, 0xFF161A22u);
			DrawLabel(&painter, 6, 0xFF94A3B8u, "PP", 258, cy + 20, mALIGN_HCENTER | mALIGN_VCENTER);
			char ppStr[20];
			snprintf(ppStr, sizeof(ppStr), "%u/%u", (unsigned) mv->pp, (unsigned) mv->maxPp);
			DrawLabelBold(ext, &painter, 9, 0xFFFFFFFFu, ppStr, 258, cy + 40, mALIGN_HCENTER | mALIGN_VCENTER);

			/* Category + Power/Acc compact row (ROM DamageCategory: 1=Phys, 2=Spec, 3=Status) */
			enum PoketopiaUiAssetId catId = (mv->category == POKE_MOVE_CAT_PHYSICAL) ? POKE_UI_CAT_PHYSICAL
				: ((mv->category == POKE_MOVE_CAT_SPECIAL) ? POKE_UI_CAT_SPECIAL : POKE_UI_CAT_STATUS);
			struct mImage* cImg = LoadUiSprite(ext, catId);
			if (cImg) {
				CompositeImageScaledAlpha(ext->canvas, cImg, 34, cy + 39, 26, 16, 1.0f);
			}
			char statLine[36];
			if (mv->power > 0u && mv->accuracy > 0u) {
				snprintf(statLine, sizeof(statLine), "威力%u  命中%u%%", (unsigned) mv->power, (unsigned) mv->accuracy);
			} else if (mv->power > 0u) {
				snprintf(statLine, sizeof(statLine), "威力%u  必中", (unsigned) mv->power);
			} else if (mv->accuracy > 0u) {
				snprintf(statLine, sizeof(statLine), "変化  命中%u%%", (unsigned) mv->accuracy);
			} else {
				snprintf(statLine, sizeof(statLine), "変化  必中");
			}
			DrawLabel(&painter, 7, 0xFF475569u, statLine, 66, cy + 47, mALIGN_LEFT | mALIGN_VCENTER);

			if (isSwapSrc) {
				DrawRoundedRectFill(&painter, 174, cy + 38, 44, 18, 3, 0xFFD97706u);
				DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "入替元", 196, cy + 47, mALIGN_HCENTER | mALIGN_VCENTER);
			}
		}

		/* =================================================================
		 * Page 1 — Right: Full Japanese Move Detail (moves_detail.tsv)
		 * ================================================================= */
		DrawBox(&painter, 316, 50, 392, 392, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		uint8_t selSlot = (pkt->moveCursor < 4u) ? pkt->moveCursor : 0u;
		const struct PoketopiaSummaryMove* curMv = &pkt->moves[selSlot];

		if (curMv->moveId == 0u) {
			DrawLabel(&painter, 9, 0xFF64748Bu, "技が選択されていません", 512, 240, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			uint32_t tCol = (curMv->moveType < 21u) ? sTypes[curMv->moveType].bg : 0xFF64748Bu;
			DrawBox(&painter, 318, 52, 388, 52, 0xFF161A22u, 0, 0);
			DrawBox(&painter, 318, 102, 388, 3, tCol, 0, 0);
			DrawBox(&painter, 318, 52, 8, 50, tCol, 0, 0);

			if (curMv->moveType > 0u && curMv->moveType < 21u) {
				struct mImage* tImg = LoadUiSprite(ext, (enum PoketopiaUiAssetId) (POKE_UI_TYPE_SM_BASE + (curMv->moveType - 1u)));
				if (tImg) {
					CompositeImageScaledAlpha(ext->canvas, tImg, 334, 67, 22, 22, 1.0f);
				}
			}
			char dMvBuf[40];
			const char* dMvName = LookupName(mvTable, sMoveNamesFallback,
				sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
				curMv->moveId, dMvBuf, sizeof(dMvBuf), "MOVE");
			DrawLabelBoldFit(ext, &painter, 12, 8, 220, 0xFFFFFFFFu, dMvName, 362, 78, mALIGN_LEFT | mALIGN_VCENTER);

			static const char* const sCatNames[3] = { "物理", "特殊", "変化" };
			static const uint32_t sCatBgs[3] = { 0xFF991B1Bu, 0xFF1D4ED8u, 0xFF475569u };
			uint8_t cIdx = (curMv->category == POKE_MOVE_CAT_PHYSICAL) ? 0u
				: ((curMv->category == POKE_MOVE_CAT_SPECIAL) ? 1u : 2u);
			DrawRoundedRectFill(&painter, 636, 65, 60, 24, 4, sCatBgs[cIdx]);
			DrawLabelBold(ext, &painter, 8, 0xFFFFFFFFu, sCatNames[cIdx], 666, 77, mALIGN_HCENTER | mALIGN_VCENTER);

			/* Stats bar: Power / Accuracy / PP */
			DrawRoundedRectFill(&painter, 328, 114, 368, 28, 4, 0xFF1E293Bu);
			char specLine[64];
			char pwrStr[12], accStr[12];
			if (curMv->power > 0u) snprintf(pwrStr, sizeof(pwrStr), "%u", (unsigned) curMv->power);
			else snprintf(pwrStr, sizeof(pwrStr), "—");
			if (curMv->accuracy > 0u) snprintf(accStr, sizeof(accStr), "%u%%", (unsigned) curMv->accuracy);
			else snprintf(accStr, sizeof(accStr), "必中");
			snprintf(specLine, sizeof(specLine), "威力 %s     命中 %s     PP %u / %u",
				pwrStr, accStr, (unsigned) curMv->pp, (unsigned) curMv->maxPp);
			DrawLabelBold(ext, &painter, 9, 0xFFFFFFFFu, specLine, 512, 128, mALIGN_HCENTER | mALIGN_VCENTER);

			/* Property Tags from moves_detail.tsv / champions_moves_detail.tsv */
			const struct PoketopiaMoveDetailEntry* det = ResolveEffectiveMoveDetail(store, curMv->moveId, pkt->balanceModeMask);
			int px = 328, py = 152, pRow = 0;
			if (det && det->target && det->target[0]) {
				char tgtTag[40];
				snprintf(tgtTag, sizeof(tgtTag), "対象: %s", det->target);
				DrawMoveDetailTagPill(ext, &painter, &px, &py, 328, 696, 2, &pRow,
					0xFFE8EEF5u, 0xFF94A3B8u, 0xFF1E293Bu, tgtTag);
			}
			if (det && det->contact != 2u) {
				bool isContact = (det->contact == 1u);
				DrawMoveDetailTagPill(ext, &painter, &px, &py, 328, 696, 2, &pRow,
					isContact ? 0xFFFEECEEu : 0xFFEFF6FFu,
					isContact ? 0xFFE62845u : 0xFF60A5FAu,
					isContact ? 0xFF9E162Cu : 0xFF1D4ED8u,
					isContact ? "直接攻撃" : "非接触");
			}
			bool isStab = (curMv->category != POKE_MOVE_CAT_STATUS && curMv->category != 0u && curMv->moveType != 0u
				&& (curMv->moveType == pkt->type1 || curMv->moveType == pkt->type2));
			if (isStab) {
				DrawMoveDetailTagPill(ext, &painter, &px, &py, 328, 696, 2, &pRow,
					0xFFE6F6F0u, 0xFF1E9E76u, 0xFF14654Bu, "タイプ一致 ×1.5");
			}
			if (det && det->tags && det->tags[0]) {
				char tCopy[128];
				snprintf(tCopy, sizeof(tCopy), "%s", det->tags);
				char* tok = tCopy;
				while (tok && *tok && pRow < 2) {
					char* sep = strchr(tok, '|');
					if (sep) *sep = '\0';
					if (*tok) {
						DrawMoveDetailTagPill(ext, &painter, &px, &py, 328, 696, 2, &pRow,
							0xFFF3E8FFu, 0xFFA855F7u, 0xFF581C87u, tok);
					}
					tok = sep ? (sep + 1) : NULL;
				}
			}

			/* Main Description + Detailed Notes Box */
			int bodyY = (pRow > 0) ? (py + 26) : 182;
			int bodyH = 434 - bodyY;
			DrawRoundedRectFill(&painter, 328, bodyY, 368, bodyH, 5, 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, 328, bodyY, 368, bodyH, 5, 0xFFCBD5E1u, 1);
			DrawBox(&painter, 330, bodyY + 4, 4, bodyH - 8, tCol, 0, 0);

			struct DetailLayoutLine mLines[12];
			int mCnt = 0;
			const char* summaryStr = (det && det->effect && det->effect[0])
				? det->effect : "技の効果説明データがありません。";
			AppendWrappedDetailLines(&painter, 9, summaryStr, 344,
				DETAIL_LINE_PRIMARY, DETAIL_LINE_PRIMARY, mLines, &mCnt, 6);

			if (det && det->notes && det->notes[0] && mCnt + 2 < 12) {
				mLines[mCnt].kind = DETAIL_LINE_DIVIDER;
				snprintf(mLines[mCnt].text, sizeof(mLines[mCnt].text), "細かい仕様・条件");
				mCnt++;
				char nCopy[512];
				snprintf(nCopy, sizeof(nCopy), "%s", det->notes);
				char* nTok = nCopy;
				while (nTok && *nTok && mCnt < 12) {
					char* sep = strchr(nTok, '|');
					if (sep) *sep = '\0';
					if (*nTok) {
						char bStr[256];
						snprintf(bStr, sizeof(bStr), "・%s", nTok);
						AppendWrappedDetailLines(&painter, 7, bStr, 344,
							DETAIL_LINE_BULLET_FIRST, DETAIL_LINE_BULLET_CONT, mLines, &mCnt, 12);
					}
					nTok = sep ? (sep + 1) : NULL;
				}
			}

			int curY = bodyY + 14;
			for (int li = 0; li < mCnt; ++li) {
				if (curY > 422) break;
				if (mLines[li].kind == DETAIL_LINE_PRIMARY) {
					DrawLabelBold(ext, &painter, 9, 0xFF161A22u, mLines[li].text, 342, curY, mALIGN_LEFT | mALIGN_VCENTER);
					curY += 22;
				} else if (mLines[li].kind == DETAIL_LINE_DIVIDER) {
					curY += 4;
					DrawLabelBold(ext, &painter, 7, 0xFF0F766Eu, mLines[li].text, 342, curY, mALIGN_LEFT | mALIGN_VCENTER);
					curY += 17;
				} else {
					int lx = (mLines[li].kind == DETAIL_LINE_BULLET_CONT) ? 352 : 342;
					DrawLabel(&painter, 7, 0xFF334155u, mLines[li].text, lx, curY, mALIGN_LEFT | mALIGN_VCENTER);
					curY += 17;
				}
			}
		}

		DrawStadiumFooterGuide(&painter, canReorder
			? "[L/R/◀/▶]基本・能力へ [▲/▼]技選択 [A]技の順番入替 [B]もどる"
			: "[L/R/◀/▶]基本・能力へ [▲/▼]技選択 [B]もどる");
	}
}

/* =========================================================================
 * HPTF v1 (0x000F) Non-Blocking Top-Right Cascade Quest Toast Overlay
 * Renders on TOP of EVERY screen without ever blocking player input.
 * ========================================================================= */

static void DrawQuestToastOverlay(struct GBAPoketopiaExt* ext, mColor* out720x480, size_t outStride) {
	if (!ext || ext->questToastCount == 0u || !out720x480 || outStride < POKE_EXT_OUT_WIDTH) {
		return;
	}
#ifdef USE_FREETYPE
	EnsureFontLoaded(ext);
#endif
	EnsureAssetsLoaded(ext);

	const struct PoketopiaQuestToastItem* item = &ext->questToastQueue[ext->questToastHead];
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaQuestMeta* meta = LookupQuestMeta(store, item->questId);

	/* Dynamic hold: 50F in rapid chain mode (total 64F matching GBA SE), 100F solo (total 114F). */
	const unsigned slideInF = 8u;
	const unsigned holdF = (ext->questToastCount > 1u || item->chainTotal > 1u) ? 50u : 100u;
	const unsigned slideOutF = 6u;
	const unsigned totalF = slideInF + holdF + slideOutF;
	unsigned t = (unsigned) ext->questToastTimer;

	const int cardW = 276;
	const int cardH = 74;
	const int targetX = POKE_EXT_WIDTH - cardW - 8; /* x = 436..712 */
	const int cardY = 44;                           /* cleanly below 40px Stadium header & 27px HPT8 top bar */

	int slideOffX = 0;
	if (t < slideInF) {
		/* Cubic ease-out slide from off-screen right */
		unsigned rem = slideInF - t;
		slideOffX = (int) (((cardW + 20u) * rem * rem) / (slideInF * slideInF));
	} else if (t >= slideInF + holdF) {
		unsigned outT = t - (slideInF + holdF);
		slideOffX = (int) (((cardW + 20u) * outT * outT) / (slideOutF * slideOutF));
	}
	int x = targetX + slideOffX;

	struct mImage frameImg = {
		.data = out720x480,
		.palette = NULL,
		.width = POKE_EXT_OUT_WIDTH,
		.height = POKE_EXT_OUT_HEIGHT,
		.stride = (unsigned) outStride,
		.depth = BYTES_PER_PIXEL,
		.palSize = 0,
		.format = mCOLOR_NATIVE,
	};
	struct mPainter painter;
	mPainterInit(&painter, &frameImg);
	painter.blend = true;
	painter.font = ext->font;

	/* Solid dark drop shadow + opaque obsidian card + double outline (zero bleed-through over any screen) */
	DrawRoundedRectFill(&painter, x + 3, cardY + 3, cardW, cardH, 7, 0xFF06080Eu);

	bool arrivalFlash = (t < 14u);
	bool isPassiveToast = (item->category == POKE_TOAST_CAT_PASSIVE_UNLOCK);
	uint8_t cat = (item->category < 5u) ? item->category : 0u;
	DrawRoundedRectFill(&painter, x, cardY, cardW, cardH, 6, 0xFF121826u);
	DrawRoundedRectBorder(&painter, x - 1, cardY - 1, cardW + 2, cardH + 2, 7, 0xFF0A0E17u, 2);
	DrawRoundedRectBorder(&painter, x, cardY, cardW, cardH, 6,
		arrivalFlash ? 0xFFFFFFFFu : (isPassiveToast ? 0xFF38BDF8u : 0xFFF6C038u), 2);

	/* Top celebration header band (y = cardY+2 .. cardY+22) */
	DrawBox(&painter, x + 2, cardY + 2, cardW - 4, 20,
		arrivalFlash ? (isPassiveToast ? 0xFF0284C7u : 0xFFB45309u) : (isPassiveToast ? 0xFF0C2D48u : 0xFF2B1F06u), 0, 0);
	DrawBox(&painter, x + 2, cardY + 2, 5, cardH - 4,
		isPassiveToast ? 0xFF38BDF8u : sQuestCatAccents[cat], 0, 0);

	/* Arrival glint sweep cleanly along top rim without obscuring header text */
	if (t >= 3u && t <= 13u) {
		int sheenX = x + 10 + (int) ((t - 3u) * 22u);
		if (sheenX + 36 < x + cardW - 4) {
			DrawBox(&painter, sheenX, cardY + 2, 36, 2, isPassiveToast ? 0xFFE0F2FEu : 0xFFFFF7CCu, 0, 0);
		}
	}

	if (isPassiveToast) {
		const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
		const struct PoketopiaNameTable* abTable = store ? &store->abilityNames : NULL;
		char spBuf[32], abBuf[32];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback,
			sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			item->rewardBp, spBuf, sizeof(spBuf), "ポケモン");
		const char* abName = LookupName(abTable, sAbilityNamesFallback,
			sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
			item->rewardMoneyHundred, abBuf, sizeof(abBuf), "パッシブ特性");

		DrawLabelBold(ext, &painter, 8, 0xFF7DD3FCu, "★ パッシブ解放！", x + 13, cardY + 12, mALIGN_LEFT | mALIGN_VCENTER);
		DrawRoundedRectFill(&painter, x + cardW - 58, cardY + 4, 52, 16, 3, 0xFF0284C7u);
		DrawLabelBoldFit(ext, &painter, 6, 5, 48, 0xFFFFFFFFu, "UNLOCK", x + cardW - 32, cardY + 12, mALIGN_HCENTER | mALIGN_VCENTER);

		DrawLabelBoldFit(ext, &painter, 9, 7, 132, 0xFFFFFFFFu, spName, x + 13, cardY + 33, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, &painter, 8, 6, 122, 0xFF7DD3FCu, abName, x + cardW - 8, cardY + 33, mALIGN_RIGHT | mALIGN_VCENTER);

		DrawLabelBoldFit(ext, &painter, 6, 5, cardW - 20, 0xFFCBD5E1u, "種族パッシブの個別解放が完了しました！", x + 13, cardY + 48, mALIGN_LEFT | mALIGN_VCENTER);
		DrawBox(&painter, x + 7, cardY + 56, cardW - 9, 16, 0xFF0C2D48u, 0, 0);
		DrawLabelBoldFit(ext, &painter, 6, 5, cardW - 18, 0xFFBAE6FDu, "▶ 次の対戦からパッシブ特性が発動します", x + 12, cardY + 64, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		DrawLabelBold(ext, &painter, 8, 0xFFFFE57Au, "★ クエスト達成！", x + 13, cardY + 12, mALIGN_LEFT | mALIGN_VCENTER);

		/* Chain counter pill ("連鎖 1/5") or overall completion pill */
		char chainBuf[24];
		if (item->chainTotal > 1u) {
			snprintf(chainBuf, sizeof(chainBuf), "連鎖 %u/%u",
				(unsigned) item->chainIndex, (unsigned) item->chainTotal);
			DrawRoundedRectFill(&painter, x + cardW - 64, cardY + 4, 58, 16, 3, 0xFFF6C038u);
			DrawLabelBold(ext, &painter, 7, 0xFF0F172Au, chainBuf, x + cardW - 35, cardY + 12, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			snprintf(chainBuf, sizeof(chainBuf), "%u/%u",
				(unsigned) item->completedCount, (unsigned) item->totalActiveQuests);
			DrawRoundedRectFill(&painter, x + cardW - 50, cardY + 4, 44, 16, 3, 0xFF0C4A6Eu);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, chainBuf, x + cardW - 28, cardY + 12, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Middle Body: Quest Name + Reward Pill + Condition Confirmation */
		char titleBuf[64];
		if (meta && meta->name) {
			snprintf(titleBuf, sizeof(titleBuf), "%s", meta->name);
		} else {
			snprintf(titleBuf, sizeof(titleBuf), "クエスト Q%02u", (unsigned) item->questId + 1u);
		}
		char yenStr[24];
		FormatScoutYen((uint32_t) item->rewardMoneyHundred * 100u, yenStr, sizeof(yenStr), false);
		char rewBuf[40];
		snprintf(rewBuf, sizeof(rewBuf), "+%s / +%uBP", yenStr, (unsigned) item->rewardBp);

		DrawLabelBoldFit(ext, &painter, 9, 7, 152, 0xFFFFFFFFu, titleBuf, x + 13, cardY + 33, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, &painter, 7, 6, 102, 0xFFFFE57Au, rewBuf, x + cardW - 8, cardY + 33, mALIGN_RIGHT | mALIGN_VCENTER);

		const char* condLine = (meta && meta->condition) ? meta->condition : "達成条件をクリアしました！";
		DrawLabelBoldFit(ext, &painter, 6, 5, cardW - 20, 0xFFCBD5E1u, condLine, x + 13, cardY + 48, mALIGN_LEFT | mALIGN_VCENTER);

		/* Bottom Claim Prompt Strip */
		DrawBox(&painter, x + 7, cardY + 56, cardW - 9, 16, 0xFF132B2Eu, 0, 0);
		char promptBuf[64];
		snprintf(promptBuf, sizeof(promptBuf), "▶ ホーム[ZL]クエストで受取（未受取 %u件）",
			(unsigned) item->totalClaimable);
		DrawLabelBoldFit(ext, &painter, 6, 5, cardW - 18, 0xFFA7F3D0u, promptBuf, x + 12, cardY + 64, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Animated 8-Ray Gold/White Sparkle Burst Particles on Arrival (frames 2..18) */
	if (t >= 2u && t <= 18u) {
		static const int8_t sSparkDx[8] = { -1, 1, -2, 2, -2, 2, -1, 1 };
		static const int8_t sSparkDy[8] = { -2, -2, -1, -1, 1, 1, 2, 2 };
		int originX = x + 18;
		int originY = cardY + 12;
		int dist = (int) (t - 2u) * 2;
		uint32_t sparkCol = ((t & 2u) == 0u) ? 0xFFFFF7A0u : 0xFFFFFFFFu;
		int sz = (t < 10u) ? 4 : 3;
		for (unsigned s = 0; s < 8u; ++s) {
			int px = originX + sSparkDx[s] * dist;
			int py = originY + sSparkDy[s] * (dist / 2 + 2);
			if (px >= 0 && py >= 0 && px + sz < (int) POKE_EXT_WIDTH && py + sz < (int) POKE_EXT_HEIGHT) {
				DrawBox(&painter, px, py, sz, sz, sparkCol, 0, 0);
			}
		}
	}

	/* Advance 60fps animation timer and pop next queued toast on completion */
	ext->questToastTimer++;
	if (ext->questToastTimer >= totalF) {
		ext->questToastHead = (uint8_t) ((ext->questToastHead + 1u) % POKE_QUEST_TOAST_QUEUE_CAP);
		ext->questToastCount--;
		ext->questToastTimer = 0;
	}
}

/* =========================================================================
 * HPTJ v1 (0x0013) — 720x480 HD Colosseum Party Picker Renderer
 * ========================================================================= */

static const char* PickerRentalTierShort(uint8_t restrictedPolicy, uint32_t* outBg) {
	if (restrictedPolicy == 1u) {
		*outBg = 0xFF1E9E76u;
		return "標準";
	}
	if (restrictedPolicy == 2u) {
		*outBg = 0xFFD97706u;
		return "GS";
	}
	*outBg = 0xFF7C3AEDu;
	return "無制限";
}

/*
 * Renders the 720x480 HD Colosseum Party Picker (HPTJ) allowing side-by-side
 * comparison of Party, Battle Teams 1..6, and Rentals #1..#8 with permanent
 * role-difference guidance, 6-mon mini icons per row, and inline HPTI/HPT2/HPTD
 * launch prompts.
 */
static void RenderPartyPickerOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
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

	const struct PoketopiaPartyPickerPacket* pkt = &ext->partyPickerPacket;
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	const struct PoketopiaNameTable* itTable = store ? &store->itemNames : NULL;
	uint8_t cupIdx = (pkt->cupId < POKE_COLOSSEUM_TOTAL_CUP_COUNT) ? pkt->cupId : 0u;
	uint8_t cat = (pkt->category < 3u) ? pkt->category : 2u;
	bool rentalOnly = (pkt->flags & POKE_PICKER_FLAG_RENTAL_ONLY) != 0;
	bool ownOnly = (pkt->flags & POKE_PICKER_FLAG_OWN_ONLY) != 0;
	const struct ColosseumCupUiMeta* cupMeta = &sColosseumCupMeta[cupIdx];

	/* Scheme C Stadium Backdrop + Top Bar (y=0..42) */
	DrawStadiumScreenBackdrop(ext, &painter, ext->canvas);
	DrawLabelBold(ext, &painter, 10, 0xFFFFFFFFu, "参加パーティ選択", 14, 15, mALIGN_LEFT | mALIGN_VCENTER);
	{
		char cupSub[64];
		snprintf(cupSub, sizeof(cupSub), "%s / %s", cupMeta->name, pkt->format ? "ダブル" : "シングル");
		DrawLabelFit(&painter, 7, 6, 178, 0xFFCBD5E1u, cupSub, 14, 31, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* 3 Category Tabs (x=200..576): Party / Battle Team / Rental */
	{
		char tabLabels[3][36];
		snprintf(tabLabels[0], sizeof(tabLabels[0]), "手持ち (%u/6)", (unsigned) pkt->partyMonCount);
		snprintf(tabLabels[1], sizeof(tabLabels[1]), "バトルチーム (%u/6)", (unsigned) pkt->teamConfiguredCount);
		snprintf(tabLabels[2], sizeof(tabLabels[2]), "レンタル (%u/8)", (unsigned) pkt->rentalUsableCount);
		for (unsigned t = 0; t < 3u; ++t) {
			int tx = 200 + (int) t * 124;
			bool sel = (t == cat);
			bool disabled = (rentalOnly && t != 2u) || (ownOnly && t == 2u);
			const char* label = tabLabels[t];
			if (disabled) {
				if (t == 0u) label = "手持ち (不可)";
				else if (t == 1u) label = "BT (不可)";
				else label = "レンタル (専用施設)";
			}
			uint32_t accent = EntrySourceAccentColor((uint8_t) t);
			uint32_t bg = sel ? accent : (disabled ? 0xFF1A202Cu : 0xFF232B3Au);
			uint32_t bd = sel ? 0xFFF6C038u : (disabled ? 0xFF334155u : 0xFF475569u);
			uint32_t fg = sel ? 0xFFFFFFFFu : (disabled ? 0xFF64748Bu : 0xFFE2E8F0u);
			DrawRoundedRectFill(&painter, tx, 8, 120, 26, 4, bg);
			DrawRoundedRectBorder(&painter, tx, 8, 120, 26, 4, bd, sel ? 2 : 1);
			DrawLabelBoldFit(ext, &painter, 8, 6, 112, fg, label, tx + 60, 21, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	}

	/* Top-Right BP Pill */
	{
		char bpHdr[32];
		snprintf(bpHdr, sizeof(bpHdr), "BP: %u", (unsigned) pkt->battlePoints);
		DrawRoundedRectFill(&painter, 586, 8, 122, 26, 4, 0xFF232B3Au);
		DrawRoundedRectBorder(&painter, 586, 8, 122, 26, 4, 0xFFF6C038u, 1);
		DrawLabelBold(ext, &painter, 9, 0xFFFFE57Au, bpHdr, 647, 21, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* Slim Facility Entry Rule Strip + [SELECT] FAQ Trigger (y=46..72) */
	{
		uint32_t catAccent = EntrySourceAccentColor(cat);
		DrawRoundedRectFill(&painter, 12, 46, 696, 26, 4, 0xFF161A22u);
		DrawRoundedRectBorder(&painter, 12, 46, 696, 26, 4, catAccent, 1);
		DrawBox(&painter, 12, 47, 5, 24, catAccent, 0, 0);
		DrawEntrySourceBadge(ext, &painter, 22, 50, 56, 18, cat, pkt->listCursor);
		DrawLabelBoldFit(ext, &painter, 8, 6, 496, 0xFFE2E8F0u,
			rentalOnly
				? "ファクトリー専用：全8組から選択（選んだ帯に相手編成も連動）"
				: "手持ち・バトルチーム・適合レンタルから選択（レンタルはパッシブEXP対象外）",
			86, 59, mALIGN_LEFT | mALIGN_VCENTER);
		DrawUiChipGuide(&painter, "[SELECT] ガイド", 580, 59, 698, 0xFFFFE57Au, 7, mALIGN_RIGHT, NULL, NULL);
	}

	/* =====================================================================
	 * Left Pane (x=12..344, y=78..412): Candidate List / Own-Party Summary
	 * ===================================================================== */
	DrawBox(&painter, 12, 78, 332, 334, 0xFFF8FAFCu, 0xFF2A3346u, 2);

	if (cat == 0u) {
		/* Party Tab: Active hand card + concise status summary + [Y] edit button (no permanent tutorial wall) */
		const struct PoketopiaPartyPickerRow* r0 = &pkt->rows[0];
		bool ok = (r0->rowFlags & POKE_PICKER_ROW_FLAG_VALID) != 0;
		bool eq = (r0->rowFlags & POKE_PICKER_ROW_FLAG_EQUIPPED) != 0;
		DrawRoundedRectFill(&painter, 20, 86, 316, 82, 5, 0xFFFFF7EEu);
		DrawRoundedRectBorder(&painter, 20, 86, 316, 82, 5, 0xFFF06824u, 2);
		DrawBox(&painter, 20, 88, 5, 78, 0xFF1E9E76u, 0, 0);
		DrawEntrySourceBadge(ext, &painter, 30, 93, 52, 18, 0u, 0u);
		DrawLabelBold(ext, &painter, 9, 0xFF161A22u, "てもちのポケモン", 88, 102, mALIGN_LEFT | mALIGN_VCENTER);
		DrawRoundedRectFill(&painter, 266, 93, 62, 18, 4, eq ? 0xFFF6C038u : (ok ? 0xFF1E9E76u : 0xFFE62845u));
		DrawLabelBold(ext, &painter, 7, eq ? 0xFF161A22u : 0xFFFFFFFFu,
			eq ? "使用中" : (ok ? "出撃OK" : "条件NG"), 297, 102, mALIGN_HCENTER | mALIGN_VCENTER);

		for (unsigned m = 0; m < 6u; ++m) {
			int mx = 30 + (int) m * 49;
			int my = 118;
			DrawRoundedRectFill(&painter, mx, my, 44, 42, 4, 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, mx, my, 44, 42, 4, 0xFFCBD5E1u, 1);
			if (m < r0->monCount && r0->species[m] != 0) {
				struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, r0->species[m]);
				if (icon) {
					BlitUiSprite(ext->canvas, icon, mx + (44 - (int) icon->width) / 2, my + 5);
				}
			}
		}

		/* Concise Party Readiness Card (y=178..348) */
		DrawRoundedRectFill(&painter, 20, 178, 316, 170, 5, 0xFFEEF3F8u);
		DrawRoundedRectBorder(&painter, 20, 178, 316, 170, 5, 0xFFCBD5E1u, 1);
		DrawLabelBold(ext, &painter, 8, 0xFF161A22u, "手持ちの参加ステータス", 30, 196, mALIGN_LEFT | mALIGN_VCENTER);

		{
			char rowVal0[40], rowVal1[40], rowVal2[48];
			snprintf(rowVal0, sizeof(rowVal0), "%u / 6 体（Lv50コピーで対戦）", (unsigned) pkt->focusedMonCount);
			snprintf(rowVal1, sizeof(rowVal1), "%u / 6 体", (unsigned) pkt->focusedItemCount);
			if (pkt->teamsUnlocked) {
				snprintf(rowVal2, sizeof(rowVal2), "%u / 6 組登録済み（[L/R]で切替）", (unsigned) pkt->teamConfiguredCount);
			} else {
				snprintf(rowVal2, sizeof(rowVal2), "未解放（3勝または初制覇で解放）");
			}
			const char* labels[3] = { "参加体数", "持ち物装備", "バトルチーム" };
			const char* vals[3] = { rowVal0, rowVal1, rowVal2 };
			for (unsigned s = 0; s < 3u; ++s) {
				int sy = 212 + (int) s * 32;
				DrawRoundedRectFill(&painter, 28, sy, 300, 26, 4, 0xFFFFFFFFu);
				DrawRoundedRectBorder(&painter, 28, sy, 300, 26, 4, 0xFFCBD5E1u, 1);
				DrawLabelBold(ext, &painter, 7, 0xFF475569u, labels[s], 38, sy + 13, mALIGN_LEFT | mALIGN_VCENTER);
				DrawLabelBoldFit(ext, &painter, 7, 6, 204, 0xFF161A22u, vals[s], 320, sy + 13, mALIGN_RIGHT | mALIGN_VCENTER);
			}
		}

		/* Quiet on-demand FAQ hint bar */
		DrawRoundedRectFill(&painter, 28, 314, 300, 24, 4, 0xFFE2E8F0u);
		DrawRoundedRectBorder(&painter, 28, 314, 300, 24, 4, 0xFFCBD5E1u, 1);
		DrawUiChipGuide(&painter, "[SELECT] パーティ種別・施設ルールを確認",
			34, 326, 322, 0xFF334155u, 7, mALIGN_HCENTER, NULL, NULL);

		/* Direct Box Organizer Shortcut Banner (y=358..404) */
		bool canEdit = (pkt->flags & POKE_PICKER_FLAG_CAN_EDIT) != 0;
		DrawRoundedRectFill(&painter, 20, 358, 316, 46, 5, canEdit ? 0xFF161A22u : 0xFFE2E8F0u);
		DrawRoundedRectBorder(&painter, 20, 358, 316, 46, 5, canEdit ? 0xFF1E9E76u : 0xFF94A3B8u, 1);
		DrawLabelBoldFit(ext, &painter, 8, 6, 300, canEdit ? 0xFFFFFFFFu : 0xFF475569u,
			canEdit ? "[Y] ポケモン整理（HPTD）で手持ちを組み直す" : "フィールド経由時はホームから整理できます",
			178, 374, mALIGN_HCENTER | mALIGN_VCENTER);
		DrawLabelFit(&painter, 7, 6, 300, canEdit ? 0xFFA7F3D0u : 0xFF64748Bu,
			canEdit ? "整理を終えて閉じると自動で挑戦設定へ戻ります" : "おまかせ編成やスパーリング試運転もHPTDで利用可",
			178, 392, mALIGN_HCENTER | mALIGN_VCENTER);

	} else if (cat == 1u) {
		/* Battle Team Tab: All 6 Battle Teams with 6-mon mini icons (zero-scroll) */
		for (unsigned t = 0; t < 6u; ++t) {
			int ry = 84 + (int) t * 54;
			const struct PoketopiaPartyPickerRow* row = &pkt->rows[t];
			bool sel = (pkt->listCursor == t);
			bool ok = (row->rowFlags & POKE_PICKER_ROW_FLAG_VALID) != 0;
			bool empty = (row->rowFlags & POKE_PICKER_ROW_FLAG_EMPTY) != 0;
			bool eq = (row->rowFlags & POKE_PICKER_ROW_FLAG_EQUIPPED) != 0;

			uint32_t bg = sel ? 0xFFFFF7EEu : (empty ? 0xFFEAF0F6u : 0xFFFFFFFFu);
			uint32_t bd = sel ? 0xFFF06824u : (ok ? 0xFFCBD5E1u : 0xFFD5DCE6u);
			DrawRoundedRectFill(&painter, 18, ry, 320, 50, 4, bg);
			DrawRoundedRectBorder(&painter, 18, ry, 320, 50, 4, bd, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, 18, ry + 2, 5, 46, 0xFF7C3AEDu, 0, 0);
			}

			DrawEntrySourceBadge(ext, &painter, 26, ry + 5, 40, 17, 1u, (uint8_t) t);
			char tName[32];
			snprintf(tName, sizeof(tName), "バトルチーム %u", t + 1u);
			DrawLabelBold(ext, &painter, 8, empty ? 0xFF64748Bu : 0xFF161A22u, tName, 72, ry + 13, mALIGN_LEFT | mALIGN_VCENTER);

			char countTag[24];
			snprintf(countTag, sizeof(countTag), "%u/6体・道具%u", (unsigned) row->monCount, (unsigned) row->bpCostOrItemCount);
			DrawLabel(&painter, 7, 0xFF64748Bu, countTag, 184, ry + 13, mALIGN_LEFT | mALIGN_VCENTER);

			const char* stText = eq ? "使用中" : (ok ? "OK" : (empty ? "未登録" : "ルールNG"));
			uint32_t stBg = eq ? 0xFFF6C038u : (ok ? 0xFF1E9E76u : (empty ? 0xFFCBD5E1u : 0xFFE62845u));
			uint32_t stFg = (eq || empty) ? 0xFF161A22u : 0xFFFFFFFFu;
			DrawRoundedRectFill(&painter, 276, ry + 5, 56, 17, 4, stBg);
			DrawLabelBold(ext, &painter, 7, stFg, stText, 304, ry + 13, mALIGN_HCENTER | mALIGN_VCENTER);

			if (empty) {
				DrawLabelFit(&painter, 7, 6, 300, 0xFF8896AAu,
					pkt->teamsUnlocked
						? "未登録（[Y]でPCボックスから登録・持ち物上書き）"
						: "未登録（コロシアム3勝/初制覇でチーム編成解放）",
					28, ry + 36, mALIGN_LEFT | mALIGN_VCENTER);
			} else {
				for (unsigned m = 0; m < 6u; ++m) {
					int ix = 26 + (int) m * 28;
					int iy = ry + 24;
					DrawRoundedRectFill(&painter, ix, iy, 23, 22, 3, 0xFFF1F5F9u);
					if (m < row->monCount && row->species[m] != 0) {
						struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, row->species[m]);
						if (icon) {
							CompositeImageFitBox(ext->canvas, icon, ix + 1, iy + 1, 21, 20);
						}
					}
				}
			}
		}

	} else {
		/* Rental Tab: All 8 Curated Rentals zero-scroll with rule tier, lock status, and 6-mon mini icons */
		for (unsigned r = 0; r < 8u; ++r) {
			int ry = 82 + (int) r * 41;
			const struct PoketopiaPartyPickerRow* row = &pkt->rows[r];
			bool sel = (pkt->listCursor == r);
			bool ok = (row->rowFlags & POKE_PICKER_ROW_FLAG_VALID) != 0;
			bool locked = (row->rowFlags & POKE_PICKER_ROW_FLAG_LOCKED) != 0;
			bool inelig = (row->rowFlags & POKE_PICKER_ROW_FLAG_INELIGIBLE) != 0;
			bool eq = (row->rowFlags & POKE_PICKER_ROW_FLAG_EQUIPPED) != 0;

			uint32_t bg = sel ? 0xFFFFF7EEu : (ok ? 0xFFFFFFFFu : 0xFFE6ECF4u);
			uint32_t bd = sel ? 0xFFF06824u : (ok ? 0xFFCBD5E1u : 0xFFB8C4D4u);
			DrawRoundedRectFill(&painter, 18, ry, 320, 38, 4, bg);
			DrawRoundedRectBorder(&painter, 18, ry, 320, 38, 4, bd, sel ? 2 : 1);
			if (sel) {
				DrawBox(&painter, 18, ry + 2, 5, 34, 0xFF2563EBu, 0, 0);
			}

			char rTitle[48];
			snprintf(rTitle, sizeof(rTitle), "#%u %s", r + 1u, sColosseumRentalNames[r]);
			DrawLabelBoldFit(ext, &painter, 8, 6, 174, ok ? 0xFF161A22u : 0xFF64748Bu,
				rTitle, 28, ry + 11, mALIGN_LEFT | mALIGN_VCENTER);

			uint32_t tierBg = 0xFF1E9E76u;
			const char* tierTxt = PickerRentalTierShort(row->ruleTierOrViolation, &tierBg);
			DrawRoundedRectFill(&painter, 206, ry + 3, 44, 16, 3, tierBg);
			DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, tierTxt, 228, ry + 11, mALIGN_HCENTER | mALIGN_VCENTER);

			char stBuf[20];
			uint32_t stBg = 0xFF1E9E76u;
			uint32_t stFg = 0xFFFFFFFFu;
			if (eq && ok) {
				snprintf(stBuf, sizeof(stBuf), "使用中");
				stBg = 0xFFF6C038u;
				stFg = 0xFF161A22u;
			} else if (locked) {
				snprintf(stBuf, sizeof(stBuf), "要%uBP", (unsigned) row->bpCostOrItemCount);
				stBg = 0xFF2563EBu;
			} else if (inelig) {
				snprintf(stBuf, sizeof(stBuf), "カップ外");
				stBg = 0xFF94A3B8u;
			} else {
				snprintf(stBuf, sizeof(stBuf), "出撃OK");
				stBg = 0xFF1E9E76u;
			}
			DrawRoundedRectFill(&painter, 254, ry + 3, 78, 16, 3, stBg);
			DrawLabelBoldFit(ext, &painter, 6, 5, 72, stFg, stBuf, 293, ry + 11, mALIGN_HCENTER | mALIGN_VCENTER);

			for (unsigned m = 0; m < 6u; ++m) {
				int ix = 28 + (int) m * 24;
				int iy = ry + 19;
				if (m < row->monCount && row->species[m] != 0) {
					struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, row->species[m]);
					if (icon) {
						CompositeImageFitBox(ext->canvas, icon, ix, iy, 18, 18);
					}
				}
			}
		}
	}

	/* =====================================================================
	 * Right Pane (x=354..708, y=78..412): Focused Party Concept & 6-Mon Details
	 * ===================================================================== */
	{
		uint32_t catAccent = EntrySourceAccentColor(cat);
		DrawBox(&painter, 354, 78, 354, 334, 0xFFF8FAFCu, 0xFF2A3346u, 2);
		DrawBox(&painter, 356, 80, 350, 32, 0xFF161A22u, 0, 0);
		DrawBox(&painter, 356, 110, 350, 2, catAccent, 0, 0);
		DrawEntrySourceBadge(ext, &painter, 362, 87, 54, 18, cat, pkt->listCursor);
		DrawLabelBoldFit(ext, &painter, 9, 7, 198, 0xFFFFFFFFu,
			(const char*) pkt->focusedTitleUtf8, 422, 96, mALIGN_LEFT | mALIGN_VCENTER);
		if (pkt->totalCostQuarter > 0u) {
			char cVal[16], cHdr[32];
			FormatCostQuarter(pkt->totalCostQuarter, cVal, sizeof(cVal));
			snprintf(cHdr, sizeof(cHdr), "計コスト %s", cVal);
			DrawLabelBoldFit(ext, &painter, 7, 6, 82, 0xFFFFE57Au, cHdr, 700, 96, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* ROM-Authoritative Concept / Role Summary Box (y=116..146) */
		DrawRoundedRectFill(&painter, 362, 116, 338, 30, 4, 0xFFFFFBF0u);
		DrawRoundedRectBorder(&painter, 362, 116, 338, 30, 4, 0xFFE2D3A8u, 1);
		DrawBox(&painter, 362, 117, 4, 28, catAccent, 0, 0);
		DrawLabelBoldFit(ext, &painter, 8, 6, 322, 0xFF1E293Bu,
			(const char*) pkt->conceptUtf8, 372, 131, mALIGN_LEFT | mALIGN_VCENTER);

		/* Live Eligibility Strip (y=150..174) */
		bool ok = (pkt->focusedValid != 0);
		DrawRoundedRectFill(&painter, 362, 150, 338, 24, 4, ok ? 0xFFE6F6F0u : 0xFFFEECEEu);
		DrawRoundedRectBorder(&painter, 362, 150, 338, 24, 4, ok ? 0xFF1E9E76u : 0xFFE62845u, 1);
		char eligBuf[80];
		if (ok) {
			snprintf(eligBuf, sizeof(eligBuf), "エントリーOK（[A]でこのパーティに決定）");
		} else if (cat == 1u && pkt->focusedMonCount == 0u) {
			snprintf(eligBuf, sizeof(eligBuf),
				pkt->teamsUnlocked ? "未登録（[Y]でバトルチーム編成を開く）" : "未登録（3勝または初制覇で編成解放）");
		} else {
			snprintf(eligBuf, sizeof(eligBuf), "選択不可: %s", ColosseumViolationReason(pkt->focusedViolation));
		}
		DrawLabelBoldFit(ext, &painter, 8, 6, 326, ok ? 0xFF14654Bu : 0xFFB01C32u,
			eligBuf, 531, 162, mALIGN_HCENTER | mALIGN_VCENTER);

		/* 6-Pokemon Detailed Cards (2x3, y=180..380) */
		for (unsigned m = 0; m < 6u; ++m) {
			int col = (int) (m % 2u);
			int row = (int) (m / 2u);
			int cx = 362 + col * 172;
			int cy = 180 + row * 67;
			const struct PoketopiaPartyPickerMon* mon = &pkt->focusedMons[m];
			bool present = (m < pkt->focusedMonCount && mon->species != 0);

			DrawRoundedRectFill(&painter, cx, cy, 166, 62, 4, present ? 0xFFFFFFFFu : 0xFFE9EEF5u);
			DrawRoundedRectBorder(&painter, cx, cy, 166, 62, 4, present ? 0xFFCBD5E1u : 0xFFD5DCE6u, 1);
			if (!present) {
				DrawLabel(&painter, 7, 0xFF8896AAu, "---", cx + 83, cy + 31, mALIGN_HCENTER | mALIGN_VCENTER);
				continue;
			}

			struct mImage* icon = LoadCachedSprite(ext, POKE_SPRITE_ICON, mon->species);
			if (icon) {
				BlitUiSprite(ext->canvas, icon, cx + 3, cy + 5);
			}
			if (mon->heldItem != 0) {
				struct mImage* holdImg = LoadCachedSprite(ext, POKE_SPRITE_HOLD, 0);
				if (holdImg) {
					BlitUiSprite(ext->canvas, holdImg, cx + 27, cy + 28);
				}
			}

			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback,
				sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				mon->species, spBuf, sizeof(spBuf), "MON");
			bool hasCtxCost = (mon->speciesCostQuarter > 0u);
			DrawLabelBoldFit(ext, &painter, 8, 5, hasCtxCost ? 72 : 120, 0xFF161A22u, spName, cx + 39, cy + 13, mALIGN_LEFT | mALIGN_VCENTER);
			if (hasCtxCost) {
				struct PoketopiaSpeciesRank ctxRk = {
					mon->speciesCostQuarter,
					SpeciesRankTierFromCost(mon->speciesCostQuarter),
					0u,
					true
				};
				DrawRankCostBadge(ext, &painter, cx + 114, cy + 5, 48, 14, &ctxRk, true);
			}

			char itBuf[32];
			const char* itName = (mon->heldItem != 0)
				? LookupName(itTable, sItemNamesFallback,
					sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
					mon->heldItem, itBuf, sizeof(itBuf), "ITEM")
				: "もちものなし";
			DrawLabelFit(&painter, 7, 6, 120, 0xFF526074u, itName, cx + 39, cy + 29, mALIGN_LEFT | mALIGN_VCENTER);

			/* Bottom strip inside card: Type badges + Tera/Gimmick indicator */
			DrawTypeBadge(&painter, cx + 4, cy + 43, 42, 14, mon->type1, NULL, 0);
			if (mon->type2 != mon->type1 && mon->type2 != 0) {
				DrawTypeBadge(&painter, cx + 48, cy + 43, 42, 14, mon->type2, NULL, 0);
			}
			if ((mon->gimmickFlags & POKE_PICKER_GIMMICK_MEGA) != 0) {
				DrawGimmickIconSized(ext, &painter, ext->canvas, 1u, cx + 146, cy + 42, 16);
			} else if ((mon->gimmickFlags & POKE_PICKER_GIMMICK_Z_MOVE) != 0) {
				DrawGimmickIconSized(ext, &painter, ext->canvas, 3u, cx + 146, cy + 42, 16);
			} else if ((mon->gimmickFlags & POKE_PICKER_GIMMICK_DYNAMAX) != 0) {
				DrawGimmickIconSized(ext, &painter, ext->canvas, 4u, cx + 146, cy + 42, 16);
			} else if (mon->teraType != 0 && mon->teraType < 21u) {
				DrawGimmickIconSized(ext, &painter, ext->canvas, 5u, cx + 99, cy + 43, 14);
				DrawTypeBadge(&painter, cx + 115, cy + 43, 47, 14, mon->teraType, NULL, 0);
			}
		}

		/* Contextual Quick Action Strip (y=384..406) */
		DrawRoundedRectFill(&painter, 362, 384, 338, 22, 4, 0xFF161A22u);
		if (cat == 1u && pkt->focusedMonCount == 0u && (pkt->flags & POKE_PICKER_FLAG_CAN_EDIT) == 0) {
			DrawLabelBoldFit(ext, &painter, 7, 6, 326, 0xFFFFE57Au,
				"コロシアム3勝/初制覇（または設定）で編成解放",
				531, 395, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			const char* ctxPrompt = "[X] 技・特性・能力詳細（HPTI）";
			if (cat == 0u && (pkt->flags & POKE_PICKER_FLAG_CAN_EDIT) != 0) {
				ctxPrompt = "[X] 技・特性詳細   [Y] ポケモン整理へ";
			} else if (cat == 1u && pkt->focusedMonCount == 0u) {
				ctxPrompt = "[Y] バトルチーム編成（HPT2）で登録する";
			} else if (cat == 1u && (pkt->flags & POKE_PICKER_FLAG_CAN_EDIT) != 0) {
				ctxPrompt = "[X] 技・特性詳細   [Y] このチームを編成";
			} else if (cat == 2u && (pkt->flags & POKE_PICKER_FLAG_CAN_SHOP) != 0) {
				ctxPrompt = "[X] 技・特性詳細   [Y] BP交換を開く";
			}
			DrawUiChipGuide(&painter, ctxPrompt, 366, 395, 696, 0xFFFFE57Au, 7, mALIGN_HCENTER, NULL, NULL);
		}
	}

	/* Toast / Context Help Strip (y=418..446) */
	{
		bool hasToast = (pkt->statusUtf8[0] != '\0');
		DrawRoundedRectFill(&painter, 12, 418, 696, 28, 4, hasToast ? 0xFFFEECEEu : 0xFF161A22u);
		DrawRoundedRectBorder(&painter, 12, 418, 696, 28, 4, hasToast ? 0xFFE62845u : 0xFF334155u, 1);
		DrawLabelBoldFit(ext, &painter, 8, 6, 676, hasToast ? 0xFFB01C32u : 0xFFCBD5E1u,
			hasToast ? (const char*) pkt->statusUtf8
			         : "[X]で技・特性・実数値を確認  /  [SELECT]で参加ルール・ガイドを表示",
			24, 432, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Bottom Stadium Footer Guide Bar (y=454..480) */
	{
		const char* pickerFooter = "[L/R]種別 [上下]選択 [A]決定 [X]詳細 [SELECT]ガイド [B]戻";
		if (cat == 0u && (pkt->flags & POKE_PICKER_FLAG_CAN_EDIT) != 0) {
			pickerFooter = "[L/R]種別 [A]決定 [X]詳細 [Y]整理 [SELECT]ガイド [B]戻";
		} else if (cat == 1u && (pkt->flags & POKE_PICKER_FLAG_CAN_EDIT) != 0) {
			pickerFooter = "[L/R]種別 [上下]チーム [A]決定 [X]詳細 [Y]編成 [SELECT]ガイド [B]戻";
		} else if (cat == 2u && (pkt->flags & POKE_PICKER_FLAG_CAN_SHOP) != 0) {
			pickerFooter = "[上下]構築 [A]決定 [X]詳細 [Y]BP交換 [SELECT]ガイド [B]戻";
		} else if (rentalOnly) {
			pickerFooter = "[上下]構築 [A]決定 [X]技・特性詳細 [SELECT]ガイド [B]戻";
		}
		DrawStadiumFooterGuide(&painter, pickerFooter);
	}

	/* Centered On-Demand / First-Time Party & Facility FAQ Modal */
	if ((pkt->flags & POKE_PICKER_FLAG_FAQ_OPEN) != 0) {
		DrawPartyGuideFaqModal(ext, &painter, (pkt->flags & POKE_PICKER_FLAG_FAQ_FIRST) != 0);
	}
}

static void RenderPokedexOverlay(struct GBAPoketopiaExt* ext);

/*
 * Exact 6x integer nearest-neighbor upscale of native GBA 240x160 rows [0..srcRows)
 * into a 1440x960 (POKE_EXT_OUT_WIDTH x POKE_EXT_OUT_HEIGHT) framebuffer.
 */
static void UpscaleGbaNative6x(const mColor* native240x160, mColor* dst, size_t dstStride, unsigned srcRows) {
	const unsigned scale = 3u * POKE_EXT_UI_SCALE; /* 6x */
	const size_t rowBytes = POKE_EXT_OUT_WIDTH * sizeof(mColor);
	for (unsigned srcY = 0u; srcY < srcRows; ++srcY) {
		const mColor* srcRow = native240x160 + srcY * GBA_VIDEO_HORIZONTAL_PIXELS;
		mColor* dstRow0 = dst + (srcY * scale) * dstStride;
		for (unsigned x = 0u; x < GBA_VIDEO_HORIZONTAL_PIXELS; ++x) {
			mColor px = srcRow[x];
			mColor* d = dstRow0 + x * scale;
			d[0] = px; d[1] = px; d[2] = px;
			d[3] = px; d[4] = px; d[5] = px;
		}
		for (unsigned r = 1u; r < scale; ++r) {
			memcpy(dstRow0 + r * dstStride, dstRow0, rowBytes);
		}
	}
}

static void GBAPoketopiaRenderBaseFrame(struct GBA* gba, const mColor* native240x160, mColor* out720x480, size_t outStride) {
	if (!out720x480 || outStride < POKE_EXT_OUT_WIDTH) {
		return;
	}
	struct GBAPoketopiaExt* ext = &gba->poketopia;
	if (ext->overlayActive && ext->activeScreen == POKE_EXT_CMD_BATTLE_HUD_V1) {
		/*
		 * HPT5 ([ZL] Field State / [L] Battler Detail) renders a translucent 2-page
		 * modal over the paused battle frame. Cache the composited 1440x960 result
		 * into ext->canvas and re-render only on ext->dirty / vkey change so CPU
		 * software alpha-blending + FreeType text never causes 60fps audio underruns.
		 */
		ext->modalCacheValid = false;
		if (!ext->canvas) {
			ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
		}
		if (ext->canvas && ext->canvas->data) {
			if (ext->dirty || ext->vkeys != ext->lastRenderedVkeys) {
				mColor* dstBuf = (mColor*) ext->canvas->data;
				if (ext->battleUiPacket.magic == POKE_EXT_BATTLE_UI_MAGIC
				 && ext->battleUiPacket.active
				 && ext->battleUiPacket.phase != POKE_BATTLE_UI_PHASE_NONE) {
					UpscaleGbaNative6x(native240x160, dstBuf, POKE_EXT_OUT_WIDTH, 112u);
					memset(dstBuf + (size_t) (112u * 3u * POKE_EXT_UI_SCALE) * POKE_EXT_OUT_WIDTH, 0,
						(size_t) (POKE_EXT_OUT_HEIGHT - 112u * 3u * POKE_EXT_UI_SCALE) * POKE_EXT_OUT_WIDTH * sizeof(mColor));
					DrawBattleUiOverlay(ext, dstBuf, POKE_EXT_OUT_WIDTH);
				} else {
					UpscaleGbaNative6x(native240x160, dstBuf, POKE_EXT_OUT_WIDTH, GBA_VIDEO_VERTICAL_PIXELS);
				}
				DrawBattleHudOverlayOnFrame(ext, dstBuf, POKE_EXT_OUT_WIDTH);
				ext->lastRenderedVkeys = ext->vkeys;
				ext->dirty = false;
			}
			const mColor* src = (const mColor*) ext->canvas->data;
			for (unsigned y = 0; y < POKE_EXT_OUT_HEIGHT; ++y) {
				memcpy(out720x480 + y * outStride, src + y * POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_WIDTH * sizeof(mColor));
			}
			return;
		}
		DrawBattleHudOverlayOnFrame(ext, out720x480, outStride);
		ext->lastRenderedVkeys = ext->vkeys;
		ext->dirty = false;
		return;
	}

	if (ext->overlayActive) {
		ext->modalCacheValid = false;
		if (ext->dirty || ext->vkeys != ext->lastRenderedVkeys || !ext->canvas) {
			if (ext->activeScreen == POKE_EXT_CMD_TEAM_EDITOR_V1) {
				RenderTeamEditorOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_STATUS_EDITOR_V1) {
				RenderStatusEditorOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_MOVE_EDITOR_V1) {
				RenderMoveEditorOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_COLOSSEUM_V1) {
				RenderColosseumOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_PARTY_UI_V1) {
				RenderPartyUiOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_SCOUT_V1) {
				RenderScoutOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_HOME_V1) {
				RenderHomeOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_BOX_UI_V1) {
				RenderBoxUiOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_QUEST_UI_V1) {
				RenderQuestUiOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_OPTION_MENU_V1) {
				RenderOptionMenuOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_SUMMARY_UI_V1) {
				RenderSummaryUiOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_PARTY_PICKER_V1) {
				RenderPartyPickerOverlay(ext);
			} else if (ext->activeScreen == POKE_EXT_CMD_POKEDEX_V1) {
				RenderPokedexOverlay(ext);
			} else {
				RenderTeamPreviewOverlay(ext);
			}
			ext->lastRenderedVkeys = ext->vkeys;
			ext->dirty = false;
		}
		if (ext->canvas && ext->canvas->data) {
			const mColor* src = (const mColor*) ext->canvas->data;
			for (unsigned y = 0; y < POKE_EXT_OUT_HEIGHT; ++y) {
				memcpy(out720x480 + y * outStride, src + y * POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_WIDTH * sizeof(mColor));
			}
			/* Short 8-frame (~133ms) non-blocking celebration accent shimmer on win/reward (D04/C11). */
			if (ext->uiPopFrames > 0) {
				mColor glow = (ext->uiPopFrames > 4u) ? mColorFrom555(0x03FFu) : mColorFrom555(0x37FFu);
				unsigned barW = (POKE_EXT_OUT_WIDTH * (unsigned) ext->uiPopFrames) / 8u;
				unsigned x0 = (POKE_EXT_OUT_WIDTH - barW) / 2u;
				for (unsigned y = 41u * POKE_EXT_UI_SCALE; y < 44u * POKE_EXT_UI_SCALE; ++y) {
					mColor* row = out720x480 + y * outStride;
					for (unsigned x = x0; x < x0 + barW; ++x) {
						row[x] = glow;
					}
				}
				ext->uiPopFrames--;
			}
			return;
		}
	}

	if (ext->battleUiActive && ext->battleUiPacket.active && ext->battleUiPacket.phase != POKE_BATTLE_UI_PHASE_NONE) {
		UpdateBattleHudAnimState(ext);

		/*
		 * Cache HPT8 paused modal frames (Surrender Confirm Dialog / [L] Move Detail)
		 * in ext->modalCanvas so the full-screen 1440x960 translucent dim scrim and
		 * FreeType modal text are rendered ONCE per state change rather than 60x/sec
		 * (prevents CPU audio underruns / BGM crackling when opening Surrender!).
		 */
		bool modalOpen = (ext->battleUiPacket.surrenderDialogOpen != 0u)
			|| (ext->battleUiPacket.moveDetailOpen != 0u);
		if (modalOpen) {
			uint32_t mKey = ((uint32_t) ext->battleUiPacket.sequence << 16)
				^ ((uint32_t) ext->battleUiPacket.surrenderDialogOpen << 12)
				^ ((uint32_t) ext->battleUiPacket.surrenderCursor << 9)
				^ ((uint32_t) ext->battleUiPacket.moveDetailOpen << 8)
				^ ((uint32_t) ext->battleUiPacket.moveCursor << 5)
				^ ((uint32_t) ext->battleUiPacket.phase << 2)
				^ (uint32_t) ext->vkeys;
			if (!ext->modalCanvas) {
				ext->modalCanvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
			}
			if (ext->modalCanvas && ext->modalCanvas->data) {
				if (!ext->modalCacheValid || ext->modalCacheKey != mKey) {
					mColor* dstBuf = (mColor*) ext->modalCanvas->data;
					UpscaleGbaNative6x(native240x160, dstBuf, POKE_EXT_OUT_WIDTH, 112u);
					memset(dstBuf + (size_t) (112u * 3u * POKE_EXT_UI_SCALE) * POKE_EXT_OUT_WIDTH, 0,
						(size_t) (POKE_EXT_OUT_HEIGHT - 112u * 3u * POKE_EXT_UI_SCALE) * POKE_EXT_OUT_WIDTH * sizeof(mColor));
					DrawBattleUiOverlay(ext, dstBuf, POKE_EXT_OUT_WIDTH);
					ext->modalCacheKey = mKey;
					ext->modalCacheValid = true;
				}
				const mColor* src = (const mColor*) ext->modalCanvas->data;
				for (unsigned y = 0; y < POKE_EXT_OUT_HEIGHT; ++y) {
					memcpy(out720x480 + y * outStride, src + y * POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_WIDTH * sizeof(mColor));
				}
				return;
			}
		} else {
			ext->modalCacheValid = false;
		}

		/*
		 * LIVE & Command phases (ACTION / MOVE / TARGET):
		 * Pixel-locked 6x integer upscale of GBA arena rows [0..111] -> outY [0..671]
		 * (zero vertical jump vs PHASE_LIVE!), with the 288px HD Command Dock / narration tray below.
		 */
		UpscaleGbaNative6x(native240x160, out720x480, outStride, 112u);
		DrawBattleUiOverlay(ext, out720x480, outStride);
		return;
	}

	ext->modalCacheValid = false;
	ext->hudLastVisibleMask = 0;
	ext->hudAnimAlpha = 1.0f;

	/* Exact 6x integer nearest-neighbor upscale of GBA framebuffer -> 1440x960
	 * (clip bottom 48 rows while in-battle HPTG tray owns y=336..479 to save copy work). */
	unsigned scaleRows = (ext->battleMsgActive || ext->battleMsgInBattle) ? 112u : GBA_VIDEO_VERTICAL_PIXELS;
	UpscaleGbaNative6x(native240x160, out720x480, outStride, scaleRows);

	/* Overlay Champions-style live Doubles opponent HP% badges when active. */
	DrawBattleLiveBadges(ext, out720x480, outStride, 0);
}

static size_t Utf8PrefixBytes(const char* s, uint16_t maxChars) {
	if (!s) {
		return 0;
	}
	if (maxChars == 0xFFFFu) {
		return strlen(s);
	}
	size_t i = 0;
	uint16_t count = 0;
	while (s[i] && count < maxChars) {
		unsigned char c = (unsigned char) s[i];
		size_t step = 1;
		if ((c & 0xE0u) == 0xC0u) step = 2;
		else if ((c & 0xF0u) == 0xE0u) step = 3;
		else if ((c & 0xF8u) == 0xF0u) step = 4;
		if (s[i + step - 1] == '\0') {
			break;
		}
		i += step;
		count++;
	}
	return i;
}

/*
 * Truncates UTF-8 text on a codepoint boundary to fit maxW pixels at font size pt,
 * appending "…" cleanly when clipped.
 */
static void FitUtf8SingleLineEllipsis(
	struct GBAPoketopiaExt* ext, struct mPainter* p, int pt, int maxW,
	const char* src, char* out, size_t outCap) {
	if (!out || outCap == 0u) {
		return;
	}
	out[0] = '\0';
	if (!src || !src[0]) {
		return;
	}
	if (TextWidthPxBold(ext, p, pt, src) <= maxW) {
		snprintf(out, outCap, "%s", src);
		return;
	}
	int ellW = TextWidthPxBold(ext, p, pt, "…");
	int limit = (maxW > ellW + 8) ? (maxW - ellW) : maxW;
	size_t len = 0;
	const char* cur = src;
	while (*cur && len + 8u < outCap) {
		if (*cur == '\n' || *cur == '\f') {
			break;
		}
		unsigned char c = (unsigned char) *cur;
		size_t step = 1;
		if ((c & 0xE0u) == 0xC0u) step = 2;
		else if ((c & 0xF0u) == 0xE0u) step = 3;
		else if ((c & 0xF8u) == 0xF0u) step = 4;
		if (cur[step - 1] == '\0') {
			break;
		}
		char trial[192];
		if (len + step >= sizeof(trial)) {
			break;
		}
		memcpy(trial, out, len);
		memcpy(trial + len, cur, step);
		trial[len + step] = '\0';
		if (len > 0 && TextWidthPxBold(ext, p, pt, trial) > limit) {
			break;
		}
		memcpy(out + len, cur, step);
		len += step;
		out[len] = '\0';
		cur += step;
	}
	if (len + 4u < outCap) {
		memcpy(out + len, "…", 4u);
	}
}

/*
 * Wraps UTF-8 narration text into up to 3 lines for the given font size pt and
 * returns true if the entire string fit without overflow.
 */
static bool WrapBattleMsgLines(
	struct GBAPoketopiaExt* ext, struct mPainter* p, int pt, int maxW, int firstLineReserve,
	const char* src, char lines[3][160], int* outLineCount) {
	int lineCount = 0;
	const char* cur = src;
	while (*cur && lineCount < 3) {
		char* dst = lines[lineCount];
		size_t outLen = 0;
		dst[0] = '\0';
		while (*cur && outLen + 5u < sizeof(lines[0])) {
			if (*cur == '\n' || *cur == '\f') {
				cur++;
				break;
			}
			unsigned char c = (unsigned char) *cur;
			size_t step = 1;
			if ((c & 0xE0u) == 0xC0u) step = 2;
			else if ((c & 0xF0u) == 0xE0u) step = 3;
			else if ((c & 0xF8u) == 0xF0u) step = 4;
			if (cur[step - 1] == '\0') {
				break;
			}
			char trial[160];
			memcpy(trial, dst, outLen);
			memcpy(trial + outLen, cur, step);
			trial[outLen + step] = '\0';
			int limit = (lineCount == 0 && firstLineReserve > 0) ? (maxW - firstLineReserve) : maxW;
			if (outLen > 0 && TextWidthPxBold(ext, p, pt, trial) > limit) {
				break;
			}
			memcpy(dst + outLen, cur, step);
			outLen += step;
			dst[outLen] = '\0';
			cur += step;
		}
		if (outLen == 0) {
			break;
		}
		lineCount++;
	}
	*outLineCount = lineCount;
	return (*cur == '\0');
}

/*
 * Draws the non-modal 720x480 2-column Stadium Dark Japanese battle narration
 * & right mini-log tray over the bottom 144 px (y=336..479) throughout live
 * battles so vanilla GBA teal textboxes never flash between messages.
 */
static void DrawBattleMsgOverlay(struct GBAPoketopiaExt* ext, mColor* out720x480, size_t outStride) {
	if (!ext || ext->overlayActive) {
		return;
	}
	if (ext->battleUiActive && ext->battleUiPacket.active
	 && ext->battleUiPacket.phase != POKE_BATTLE_UI_PHASE_NONE
	 && ext->battleUiPacket.phase != POKE_BATTLE_UI_PHASE_LIVE) {
		return;
	}
	bool showTray = ext->battleMsgActive
		|| ext->battleMsgInBattle
		|| (ext->battleUiActive && ext->battleUiPacket.phase == POKE_BATTLE_UI_PHASE_LIVE);
	if (!showTray) {
		return;
	}

	EnsureFontLoaded(ext);
	if (!ext->font) {
		return;
	}

	const struct PoketopiaBattleMsgPacket* pkt = &ext->battleMsgPacket;
	bool hasActiveMsg = ext->battleMsgActive && pkt->visible != 0u && ext->battleMsgRenderedUtf8[0] != '\0';
	ext->battleMsgFrameTick++;

	if (hasActiveMsg) {
		if ((pkt->flags & (POKE_BMSG_FLAG_INSTANT_SPEED | POKE_BMSG_FLAG_WAITING_KEY)) != 0u || pkt->textSpeed >= 2u) {
			ext->battleMsgRevealChars = 0xFFFFu;
		} else if (ext->battleMsgRevealChars < 0xFFFFu) {
			uint16_t step = (pkt->textSpeed == 1u) ? 4u : 2u;
			if (ext->battleMsgRevealChars + step < 256u) {
				ext->battleMsgRevealChars = (uint16_t) (ext->battleMsgRevealChars + step);
			} else {
				ext->battleMsgRevealChars = 0xFFFFu;
			}
		}
	}

	struct mImage frameImg = {
		.data = out720x480,
		.palette = NULL,
		.width = POKE_EXT_OUT_WIDTH,
		.height = POKE_EXT_OUT_HEIGHT,
		.stride = (unsigned) outStride,
		.depth = BYTES_PER_PIXEL,
		.palSize = 0,
		.format = mCOLOR_NATIVE,
	};
	struct mPainter painter;
	mPainterInit(&painter, &frameImg);
	painter.blend = true;
	painter.font = ext->font;

	/* Solid Stadium bottom tray completely replaces GBA rows 112..159 (y=336..479). */
	DrawBox(&painter, 0, 336, POKE_EXT_WIDTH, 144, 0xFF0E131Du, 0, 0);
	DrawBox(&painter, 0, 336, POKE_EXT_WIDTH / 2, 2, 0xFF1E9E76u, 0, 0);
	DrawBox(&painter, POKE_EXT_WIDTH / 2, 336, POKE_EXT_WIDTH / 2, 2, 0xFFE62845u, 0, 0);

	/* ---------------------------------------------------------------------
	 * Left Column (x=12..466, w=454, h=126): Enlarged Main Battle Narration
	 * --------------------------------------------------------------------- */
	const int bx = 12;
	const int by = 344;
	const int bw = 454;
	const int bh = 126;

	uint32_t accentBar = hasActiveMsg ? 0xFF1E9E76u : 0xFF334155u;
	uint32_t cardBorder = 0xFF334155u;
	uint32_t textColor = 0xFFF8FAFCu;
	const char* badgeText = NULL;
	uint32_t badgeBg = 0;
	uint32_t badgeFg = 0;

	if (hasActiveMsg) {
		if (pkt->effTier == POKE_BMSG_EFF_SUPER_4X) {
			accentBar = 0xFFE62845u;
			cardBorder = 0xFFF6C038u;
			textColor = 0xFFFFF3C4u;
			badgeText = "★ 4× 超ばつぐん！";
			badgeBg = 0xFFF6C038u;
			badgeFg = 0xFF141A26u;
		} else if (pkt->effTier == POKE_BMSG_EFF_SUPER_2X) {
			accentBar = 0xFFF6C038u;
			cardBorder = 0xFFD97706u;
			textColor = 0xFFFFFBEBu;
			badgeText = "効果ばつぐん";
			badgeBg = 0xFF78350Fu;
			badgeFg = 0xFFFFE57Au;
		} else if (pkt->effTier == POKE_BMSG_EFF_NVE_QUARTER) {
			accentBar = 0xFF64748Bu;
			cardBorder = 0xFF475569u;
			textColor = 0xFFE2E8F0u;
			badgeText = "1/4× かなりいまひとつ";
			badgeBg = 0xFF334155u;
			badgeFg = 0xFFE2E8F0u;
		} else if (pkt->effTier == POKE_BMSG_EFF_NVE_HALF) {
			accentBar = 0xFF64748Bu;
			cardBorder = 0xFF475569u;
			textColor = 0xFFE2E8F0u;
		}
	}

	DrawRoundedRectFill(&painter, bx, by, bw, bh, 8, 0xFF161E2Eu);
	DrawRoundedRectBorder(&painter, bx, by, bw, bh, 8, cardBorder, (hasActiveMsg && pkt->effTier == POKE_BMSG_EFF_SUPER_4X) ? 2 : 1);
	DrawBox(&painter, bx + 2, by + 8, 6, bh - 16, accentBar, 0, 0);

	if (hasActiveMsg) {
		int topOffset = 0;
		if (badgeText) {
			int tw = TextWidthPxBold(ext, &painter, 7, badgeText) + 16;
			int px = bx + bw - tw - 10;
			int py = by + 7;
			DrawRoundedRectFill(&painter, px, py, tw, 20, 4, badgeBg);
			DrawLabelBold(ext, &painter, 7, badgeFg, badgeText, px + tw / 2, py + 10, mALIGN_HCENTER | mALIGN_VCENTER);
			topOffset = 18;
		}

		char visibleText[256];
		size_t nBytes = Utf8PrefixBytes(ext->battleMsgRenderedUtf8, ext->battleMsgRevealChars);
		if (nBytes >= sizeof(visibleText)) {
			nBytes = sizeof(visibleText) - 1u;
		}
		memcpy(visibleText, ext->battleMsgRenderedUtf8, nBytes);
		visibleText[nBytes] = '\0';

		const int textX = bx + 20;
		const int maxTextW = bw - 42;
		char lines[3][160];
		int lineCount = 0;
		/* Choose largest readable bold pt (13 -> 12 -> 11 -> 10) that fits the full message in <= 3 lines. */
		int pt = 13;
		while (pt > 10) {
			char measureLines[3][160];
			int measureCount = 0;
			if (WrapBattleMsgLines(ext, &painter, pt, maxTextW, 0, ext->battleMsgRenderedUtf8, measureLines, &measureCount)
			 && (topOffset == 0 || measureCount <= 2)) {
				break;
			}
			pt--;
		}
		WrapBattleMsgLines(ext, &painter, pt, maxTextW, 0, visibleText, lines, &lineCount);

		int lineH = (pt >= 13) ? 34 : ((pt == 12) ? 31 : 28);
		int contentTop = by + topOffset;
		int contentH = bh - topOffset;
		int totalH = (lineCount > 0) ? (lineCount * lineH) : lineH;
		int startY = contentTop + (contentH - totalH) / 2 + lineH / 2;
		for (int li = 0; li < lineCount; ++li) {
			DrawLabelBold(ext, &painter, pt, textColor, lines[li], textX, startY + li * lineH, mALIGN_LEFT | mALIGN_VCENTER);
		}

		if ((pkt->flags & POKE_BMSG_FLAG_WAITING_KEY) != 0u) {
			int bob = ((ext->battleMsgFrameTick / 14u) & 1u) ? 2 : 0;
			DrawLabelBold(ext, &painter, 8, 0xFFF6C038u, "▼", bx + bw - 18, by + bh - 15 + bob, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	} else {
		/* Quiet standby plate between messages/animations (prevents vanilla GBA teal box flash). */
		DrawLabelBold(ext, &painter, 8, 0xFF4E5D75u, "POKETOPIA STADIUM", bx + bw / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* ---------------------------------------------------------------------
	 * Right Column (x=474..708, w=234, h=126): Live Mini Battle Log (3 rows)
	 * --------------------------------------------------------------------- */
	const int lx = 474;
	const int ly = 344;
	const int lw = 234;
	const int lh = 126;
	DrawRoundedRectFill(&painter, lx, ly, lw, lh, 8, 0xFF121826u);
	DrawRoundedRectBorder(&painter, lx, ly, lw, lh, 8, 0xFF2B384Eu, 1);
	DrawBox(&painter, lx + 2, ly + 2, lw - 4, 22, 0xFF1A2336u, 0, 0);
	DrawBox(&painter, lx + 2, ly + 24, lw - 4, 1, 0xFF2B384Eu, 0, 0);
	DrawLabelBold(ext, &painter, 7, 0xFFCBD5E1u, "直近ログ", lx + 10, ly + 13, mALIGN_LEFT | mALIGN_VCENTER);

	/* Exclude the currently displayed main line when active so left and right stay complementary. */
	unsigned avail = ext->battleLogCount;
	unsigned skipNewest = (hasActiveMsg && avail > 0u) ? 1u : 0u;
	unsigned histCount = (avail > skipNewest) ? (avail - skipNewest) : 0u;
	unsigned showCount = (histCount > 3u) ? 3u : histCount;

	char cntBuf[24];
	snprintf(cntBuf, sizeof(cntBuf), "%u件", (unsigned) ext->battleLogCount);
	DrawLabel(&painter, 6, 0xFF7B8CA4u, cntBuf, lx + lw - 10, ly + 13, mALIGN_RIGHT | mALIGN_VCENTER);

	if (showCount == 0u) {
		DrawLabel(&painter, 7, 0xFF56657Du, "履歴はまだありません", lx + lw / 2, ly + 74, mALIGN_HCENTER | mALIGN_VCENTER);
	} else {
		/* Render chronologically top (oldest) -> bottom (most recent prior line). */
		static const uint32_t sLogColors[3] = { 0xFF7E8FA8u, 0xFFA5B5CCu, 0xFFE6EEF8u };
		for (unsigned r = 0; r < showCount; ++r) {
			unsigned backIdx = skipNewest + (showCount - 1u - r);
			unsigned ringIdx = (ext->battleLogHead + POKE_BATTLE_LOG_CAP - 1u - backIdx) % POKE_BATTLE_LOG_CAP;
			int ry = ly + 31 + (int) r * 30;
			bool isNewestRow = (r + 1u == showCount);
			if (isNewestRow) {
				DrawRoundedRectFill(&painter, lx + 6, ry, lw - 12, 26, 4, 0xFF1A2438u);
				DrawBox(&painter, lx + 7, ry + 4, 3, 18, 0xFF1E9E76u, 0, 0);
			}
			char fitLine[192];
			FitUtf8SingleLineEllipsis(ext, &painter, 7, lw - 24, ext->battleLog[ringIdx], fitLine, sizeof(fitLine));
			uint32_t col = sLogColors[(showCount == 1u) ? 2u : ((showCount == 2u) ? (r + 1u) : r)];
			DrawLabelBold(ext, &painter, 7, col, fitLine, lx + 14, ry + 13, mALIGN_LEFT | mALIGN_VCENTER);
		}
	}
}

/* =========================================================================
 * HPTK v1 (0x0015) — 720x480 Unified HD Poketopia Pokedex Renderer
 * ========================================================================= */

static unsigned PokedexWeightMovePower(uint16_t weightHg) {
	if (weightHg == 0u) return 0u;
	if (weightHg < 100u) return 20u;
	if (weightHg < 250u) return 40u;
	if (weightHg < 500u) return 60u;
	if (weightHg < 1000u) return 80u;
	if (weightHg < 2000u) return 100u;
	return 120u;
}

static const char* PokedexZEffectJa(uint8_t zEffect) {
	static const char* const kTable[29] = {
		"追加効果なし",
		"自分の下がった能力ランクを元に戻す",
		"自分の全能力が1段階上がる",
		"急所率が2段階上がる",
		"敵の攻撃を自分に向けさせる",
		"ゴースト: HP全回復 / 他: 攻撃+1",
		"自分のHPを全回復する",
		"交代先のHPを全回復する",
		"攻撃が1段階上がる",
		"攻撃が2段階上がる",
		"攻撃が3段階上がる",
		"防御が1段階上がる",
		"防御が2段階上がる",
		"防御が3段階上がる",
		"素早さが1段階上がる",
		"素早さが2段階上がる",
		"素早さが3段階上がる",
		"特攻が1段階上がる",
		"特攻が2段階上がる",
		"特攻が3段階上がる",
		"特防が1段階上がる",
		"特防が2段階上がる",
		"特防が3段階上がる",
		"命中率が1段階上がる",
		"命中率が2段階上がる",
		"命中率が3段階上がる",
		"回避率が1段階上がる",
		"回避率が2段階上がる",
		"回避率が3段階上がる",
	};
	return (zEffect < 29u) ? kTable[zEffect] : "追加効果なし";
}

static const char* PokedexFormKindLabel(uint8_t kind) {
	static const char* const kLabels[6] = {
		"通常", "メガ", "キョダイ", "姿違い", "戦闘姿", "別姿"
	};
	return (kind < 6u) ? kLabels[kind] : "通常";
}

static uint32_t PokedexFormKindBg(uint8_t kind) {
	switch (kind) {
	case 1: return 0xFF7C3AEDu; /* Mega */
	case 2: return 0xFFBE185Du; /* G-Max */
	case 3: return 0xFF0369A1u; /* Regional */
	case 4: return 0xFFB45309u; /* Battle */
	case 5: return 0xFF475569u; /* Other */
	default: return 0xFF1F6B58u; /* Base */
	}
}

static const char* PokedexRuleAxisLabel(uint8_t axis) {
	static const char* const kLabels[POKE_DEX_RULE_AXES] = {
		"総合", "シングル", "ダブル", "さかさS", "さかさD"
	};
	return (axis < POKE_DEX_RULE_AXES) ? kLabels[axis] : "総合";
}

static const char* PokedexGimmickAxisLabel(uint8_t gAxis) {
	static const char* const kLabels[POKE_DEX_GIMMICK_AXES] = {
		"全あり", "メガ", "Zワザ", "ダイマ", "テラス", "なし"
	};
	return (gAxis < POKE_DEX_GIMMICK_AXES) ? kLabels[gAxis] : "全あり";
}

/*
 * Formats an HPTK gimmick label from either a preset axis (0..5) or an
 * active-battle custom bitmask encoded as (0x80 | allowedGimmickMask).
 */
static void FormatPokedexGimmickLabel(uint8_t gAxis, char* out, size_t outSize) {
	if (!out || outSize == 0u) {
		return;
	}
	if ((gAxis & 0x80u) == 0u) {
		snprintf(out, outSize, "%s", PokedexGimmickAxisLabel(gAxis));
		return;
	}
	uint8_t mask = (uint8_t) (gAxis & 0x7Fu);
	if (mask == 0u) {
		snprintf(out, outSize, "なし");
		return;
	}
	size_t pos = 0u;
	out[0] = '\0';
	const struct { uint8_t bits; const char* label; } kParts[4] = {
		{ (uint8_t) (1u << 1), "メガ" },
		{ (uint8_t) ((1u << 2) | (1u << 3)), "Z" },
		{ (uint8_t) (1u << 4), "ダイマ" },
		{ (uint8_t) (1u << 5), "テラス" },
	};
	for (unsigned i = 0; i < 4u; ++i) {
		if ((mask & kParts[i].bits) != 0u) {
			int w = snprintf(out + pos, outSize - pos, "%s%s", (pos > 0u) ? "+" : "", kParts[i].label);
			if (w > 0 && (size_t) w < outSize - pos) {
				pos += (size_t) w;
			}
		}
	}
	if (pos == 0u) {
		snprintf(out, outSize, "なし");
	}
}

static const char* PokedexCategoryLabel(uint8_t cat) {
	if (cat == 0u) return "物理";
	if (cat == 1u) return "特殊";
	return "変化";
}

static uint32_t PokedexCategoryBg(uint8_t cat) {
	if (cat == 0u) return 0xFFC2410Cu;
	if (cat == 1u) return 0xFF1D4ED8u;
	return 0xFF475569u;
}

static const char* LookupAbilityDescWithMode(
	const struct PoketopiaAssetStore* store,
	uint16_t abId,
	uint8_t balanceModeMask) {
	if (abId == 137u /* ABILITY_TOXIC_BOOST */ && (balanceModeMask & POKE_BALANCE_MASK_CHAMPIONS) != 0u) {
		return "どく・もうどく状態のとき、物理技の威力が2倍になる。（Champions）";
	}
	if (!store || abId == 0u || abId >= store->abilityDescs.capacity) {
		return NULL;
	}
	return store->abilityDescs.entries[abId];
}

static const char* PokedexLookupAbilityDesc(
	const struct PoketopiaAssetStore* store,
	uint16_t abId,
	uint8_t balanceModeMask) {
	return LookupAbilityDescWithMode(store, abId, balanceModeMask);
}

/*
 * Draws the centered Stadium Move Detail modal inside HPTK Tab 1 (608x412),
 * displaying effective vs vanilla metrics, Japanese battle effect, Z-Move /
 * Signature Z-Move, Max / G-Max Move, and conditional battle move transforms.
 */
static void DrawPokedexMoveDetailModal(
	struct GBAPoketopiaExt* ext, struct mPainter* p, struct mImage* frameImg,
	const struct PoketopiaPokedexPacket* pkt,
	const struct PoketopiaAssetStore* store) {
	const struct PoketopiaNameTable* mvTable = store ? &store->moveNames : NULL;
	const struct PoketopiaNameTable* itTable = store ? &store->itemNames : NULL;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;

	if (pkt->tab.moves.moveVisibleCount == 0u || pkt->tab.moves.moveCursor < pkt->tab.moves.moveScroll) {
		return;
	}
	unsigned rel = (unsigned) (pkt->tab.moves.moveCursor - pkt->tab.moves.moveScroll);
	if (rel >= pkt->tab.moves.moveVisibleCount || rel >= POKE_DEX_MOVES_VISIBLE) {
		return;
	}
	const struct PoketopiaPokedexMoveRow* mv = &pkt->tab.moves.visibleMoves[rel];
	if (mv->move == 0u) {
		return;
	}

	uint8_t tIdx = (mv->type >= 1u && mv->type <= 20u) ? mv->type : 10u;
	const struct PoketopiaMoveDetailEntry* detail = ResolveEffectiveMoveDetail(store, mv->move, pkt->balanceModeMask);

	/* Dim scrim */
	DrawBox(p, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xAC0B101Au, 0, 0);

	/* Centered Stadium Data Lab Modal Frame (608x412 at x=56, y=34) */
	const int dx = 56, dy = 34, dw = 608, dh = 412;
	DrawRoundedRectFill(p, dx + 4, dy + 5, dw, dh, 10, 0x9905070Cu);
	DrawRoundedRectFill(p, dx, dy, dw, dh, 10, 0xFFF3F6F9u);
	DrawRoundedRectBorder(p, dx, dy, dw, dh, 10, 0xFF161A22u, 3);

	/* Top Obsidian Header (h=48) */
	DrawBox(p, dx + 3, dy + 3, dw - 6, 48, 0xFF161A22u, 0, 0);
	DrawSlantedSlab(p, dx + 3, dy + 3, 20, 48, 0, -10, sTypes[tIdx].bg, 0, 0);
	DrawBox(p, dx + 3, dy + 49, (dw - 6) / 2, 2, sTypes[tIdx].bg, 0, 0);
	DrawBox(p, dx + 3 + (dw - 6) / 2, dy + 49, (dw - 6) - (dw - 6) / 2, 2, 0xFF1E9E76u, 0, 0);

	char mvBuf[40];
	const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
		mv->move, mvBuf, sizeof(mvBuf), "MV");
	DrawLabelBoldFit(ext, p, 13, 9, 224, 0xFFFFFFFFu, mvName, dx + 30, dy + 27, mALIGN_LEFT | mALIGN_VCENTER);

	DrawEditorTypeCapsule(ext, p, frameImg, dx + 266, dy + 17, 82, tIdx);
	DrawRoundedRectFill(p, dx + 356, dy + 17, 52, 22, 4, PokedexCategoryBg(mv->category));
	DrawLabelBold(ext, p, 8, 0xFFFFFFFFu, PokedexCategoryLabel(mv->category), dx + 382, dy + 28, mALIGN_HCENTER | mALIGN_VCENTER);

	char prioBuf[24];
	snprintf(prioBuf, sizeof(prioBuf), "優先 %+d", (int) mv->priority);
	uint32_t prioBg = (mv->priority > 0) ? 0xFF0E7A55u : ((mv->priority < 0) ? 0xFF9E162Bu : 0xFF2B3548u);
	DrawRoundedRectFill(p, dx + 416, dy + 17, 74, 22, 4, prioBg);
	DrawLabelBold(ext, p, 8, 0xFFFFFFFFu, prioBuf, dx + 453, dy + 28, mALIGN_HCENTER | mALIGN_VCENTER);

	if ((mv->sourceMask & 0x80u) != 0u) {
		DrawRoundedRectFill(p, dx + 498, dy + 17, 94, 22, 4, 0xFF1E9E76u);
		DrawRoundedRectBorder(p, dx + 498, dy + 17, 94, 22, 4, 0xFFF6C038u, 1);
		DrawLabelBold(ext, p, 7, 0xFFFFFFFFu, "★新規習得", dx + 545, dy + 28, mALIGN_HCENTER | mALIGN_VCENTER);
	} else if (mv->level > 0u) {
		char lvBuf[20];
		snprintf(lvBuf, sizeof(lvBuf), "Lv.%u 習得", (unsigned) mv->level);
		DrawRoundedRectFill(p, dx + 498, dy + 17, 94, 22, 4, 0xFF2B3548u);
		DrawLabelBold(ext, p, 7, 0xFFE2E8F0u, lvBuf, dx + 545, dy + 28, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* 1. Metrics Row (Power / Accuracy / PP with vanilla->effective diffs) */
	int my = dy + 58;
	const char* mHdrs[3] = { "威力", "命中", "PP" };
	char mVals[3][32];
	bool mChanged[3] = { false, false, false };

	if (mv->power == 0u) {
		snprintf(mVals[0], sizeof(mVals[0]), "—");
	} else if (pkt->tab.moves.detailVanillaPower != mv->power) {
		snprintf(mVals[0], sizeof(mVals[0]), "%u→%u", (unsigned) pkt->tab.moves.detailVanillaPower, (unsigned) mv->power);
		mChanged[0] = true;
	} else {
		snprintf(mVals[0], sizeof(mVals[0]), "%u", (unsigned) mv->power);
	}

	if (mv->accuracy == 0u) {
		snprintf(mVals[1], sizeof(mVals[1]), "必中");
	} else if (pkt->tab.moves.detailVanillaAcc != mv->accuracy) {
		snprintf(mVals[1], sizeof(mVals[1]), "%u→%u%%", (unsigned) pkt->tab.moves.detailVanillaAcc, (unsigned) mv->accuracy);
		mChanged[1] = true;
	} else {
		snprintf(mVals[1], sizeof(mVals[1]), "%u%%", (unsigned) mv->accuracy);
	}

	if (pkt->tab.moves.detailVanillaPp != mv->basePp) {
		snprintf(mVals[2], sizeof(mVals[2]), "%u→%u", (unsigned) pkt->tab.moves.detailVanillaPp, (unsigned) mv->basePp);
		mChanged[2] = true;
	} else {
		snprintf(mVals[2], sizeof(mVals[2]), "%u", (unsigned) mv->basePp);
	}

	for (unsigned k = 0; k < 3u; ++k) {
		int bx = dx + 16 + (int) k * 194;
		DrawRoundedRectFill(p, bx, my, 186, 36, 5, mChanged[k] ? 0xFFE3F7EEu : 0xFFFFFFFFu);
		DrawRoundedRectBorder(p, bx, my, 186, 36, 5, mChanged[k] ? 0xFF1E9E76u : 0xFFCBD5E1u, mChanged[k] ? 2 : 1);
		DrawLabelBold(ext, p, 7, 0xFF475569u, mHdrs[k], bx + 12, my + 18, mALIGN_LEFT | mALIGN_VCENTER);
		DrawLabelBoldFit(ext, p, 11, 8, 122, mChanged[k] ? 0xFF0E5A42u : 0xFF161A22u, mVals[k], bx + 174, my + 18, mALIGN_RIGHT | mALIGN_VCENTER);
	}

	/* 2. Battle Effect Text Box (y = dy + 102 .. dy + 194) */
	int ey = dy + 102;
	DrawRoundedRectFill(p, dx + 16, ey, dw - 32, 92, 6, 0xFFFFFFFFu);
	DrawRoundedRectBorder(p, dx + 16, ey, dw - 32, 92, 6, 0xFFCBD5E1u, 1);
	DrawLabelBold(ext, p, 8, 0xFF0E5A42u, "わざの効果", dx + 26, ey + 14, mALIGN_LEFT | mALIGN_VCENTER);

	if (detail && detail->effect && detail->effect[0]) {
		struct DetailLayoutLine lines[6];
		int lineCount = 0;
		AppendWrappedDetailLines(p, 8, detail->effect, dw - 56, 0, 0, lines, &lineCount, 4);
		if (detail->notes && detail->notes[0] && lineCount < 4) {
			AppendWrappedDetailLines(p, 7, detail->notes, dw - 56, 1, 1, lines, &lineCount, 4);
		}
		for (int l = 0; l < lineCount && l < 4; ++l) {
			uint32_t col = (lines[l].kind == 0) ? 0xFF1E293Bu : 0xFF475569u;
			DrawLabelFit(p, (lines[l].kind == 0) ? 8 : 7, 6, dw - 56, col,
				lines[l].text, dx + 26, ey + 32 + l * 15, mALIGN_LEFT | mALIGN_VCENTER);
		}
	} else {
		DrawLabel(p, 8, 0xFF64748Bu, "通常技（詳細データなし）", dx + 26, ey + 34, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* 3. Z-Move & Dynamax / G-Max Two-Column Strip (y = dy + 202 .. dy + 312) */
	int gy = dy + 202;
	int colW = 282;

	/* Left Box: Z-Move & Signature Z-Move */
	DrawRoundedRectFill(p, dx + 16, gy, colW, 110, 6, 0xFFFFFBEB);
	DrawRoundedRectBorder(p, dx + 16, gy, colW, 110, 6, 0xFFD97706u, 2);
	DrawRoundedRectFill(p, dx + 24, gy + 8, 66, 18, 4, 0xFFD97706u);
	DrawLabelBold(ext, p, 7, 0xFFFFFFFFu, "Zワザ変化", dx + 57, gy + 17, mALIGN_HCENTER | mALIGN_VCENTER);

	if (mv->category == 2u) {
		char zHead[64];
		snprintf(zHead, sizeof(zHead), "Z%s（変化Z効果）", mvName);
		DrawLabelBoldFit(ext, p, 8, 7, colW - 102, 0xFF78350Fu, zHead, dx + 96, gy + 17, mALIGN_LEFT | mALIGN_VCENTER);
		struct DetailLayoutLine zLines[3];
		int zCnt = 0;
		AppendWrappedDetailLines(p, 8, PokedexZEffectJa(pkt->tab.moves.detailZEffect), colW - 20, 0, 0, zLines, &zCnt, 2);
		for (int l = 0; l < zCnt; ++l) {
			DrawLabelBoldFit(ext, p, 8, 6, colW - 20, 0xFF1E293Bu, zLines[l].text, dx + 26, gy + 40 + l * 16, mALIGN_LEFT | mALIGN_VCENTER);
		}
	} else {
		char zNameBuf[40];
		const char* zName = (pkt->tab.moves.detailZTypeMove != 0u)
			? LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
				pkt->tab.moves.detailZTypeMove, zNameBuf, sizeof(zNameBuf), "Z")
			: "タイプZワザ";
		char zLine[80];
		snprintf(zLine, sizeof(zLine), "%s  威力 %u", zName, (unsigned) mv->zPower);
		DrawLabelBoldFit(ext, p, 9, 7, colW - 20, 0xFF78350Fu, zLine, dx + 26, gy + 40, mALIGN_LEFT | mALIGN_VCENTER);
	}

	if (pkt->tab.moves.detailSigZMove != 0u) {
		char szBuf[40], siBuf[40], sigLine[96];
		const char* szName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
			pkt->tab.moves.detailSigZMove, szBuf, sizeof(szBuf), "専用Z");
		const char* siName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
			pkt->tab.moves.detailSigZItem, siBuf, sizeof(siBuf), "Zクリスタル");
		DrawRoundedRectFill(p, dx + 24, gy + 66, colW - 16, 36, 4, 0xFFFEF3C7u);
		DrawRoundedRectBorder(p, dx + 24, gy + 66, colW - 16, 36, 4, 0xFFF59E0Bu, 1);
		snprintf(sigLine, sizeof(sigLine), "専用Z: %s (威力 %u)", szName, (unsigned) pkt->tab.moves.detailSigZPower);
		DrawLabelBoldFit(ext, p, 8, 6, colW - 28, 0xFF92400Eu, sigLine, dx + 30, gy + 77, mALIGN_LEFT | mALIGN_VCENTER);
		snprintf(sigLine, sizeof(sigLine), "必要: %s", siName);
		DrawLabelFit(p, 7, 6, colW - 28, 0xFF78350Fu, sigLine, dx + 30, gy + 93, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		DrawLabel(p, 7, 0xFF92400Eu, "専用Zワザ: なし", dx + 26, gy + 84, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Right Box: Dynamax / Gigantamax Move */
	int rx = dx + 16 + colW + 12;
	bool isGMaxMove = ((mv->modFlags & POKE_DEX_MMOD_HAS_GMAX) != 0u);
	DrawRoundedRectFill(p, rx, gy, colW, 110, 6, isGMaxMove ? 0xFFFDF2F8u : 0xFFF5F3FFu);
	DrawRoundedRectBorder(p, rx, gy, colW, 110, 6, isGMaxMove ? 0xFFBE185Du : 0xFF7C3AEDu, 2);
	DrawRoundedRectFill(p, rx + 8, gy + 8, 86, 18, 4, isGMaxMove ? 0xFFBE185Du : 0xFF7C3AEDu);
	DrawLabelBold(ext, p, 7, 0xFFFFFFFFu, isGMaxMove ? "キョダイワザ" : "ダイマックス", rx + 51, gy + 17, mALIGN_HCENTER | mALIGN_VCENTER);

	if (mv->maxMoveId != 0u) {
		char mxBuf[40], mxLine[80];
		const char* mxName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
			mv->maxMoveId, mxBuf, sizeof(mxBuf), "MAX");
		if (mv->category == 2u) {
			snprintf(mxLine, sizeof(mxLine), "%s（変化技 → 防御）", mxName);
		} else {
			snprintf(mxLine, sizeof(mxLine), "%s  威力 %u", mxName, (unsigned) mv->maxPower);
		}
		DrawLabelBoldFit(ext, p, 9, 7, colW - 20, isGMaxMove ? 0xFF9D174Du : 0xFF5B21B6u,
			mxLine, rx + 10, gy + 44, mALIGN_LEFT | mALIGN_VCENTER);
		const struct PoketopiaMoveDetailEntry* mxDet = ResolveEffectiveMoveDetail(store, mv->maxMoveId, pkt->balanceModeMask);
		if (mxDet && mxDet->effect && mxDet->effect[0]) {
			struct DetailLayoutLine mLines[4];
			int mCnt = 0;
			AppendWrappedDetailLines(p, 7, mxDet->effect, colW - 20, 0, 0, mLines, &mCnt, 3);
			for (int l = 0; l < mCnt && l < 3; ++l) {
				DrawLabelFit(p, 7, 6, colW - 20, 0xFF334155u, mLines[l].text, rx + 10, gy + 64 + l * 14, mALIGN_LEFT | mALIGN_VCENTER);
			}
		}
	}

	/* 4. Conditional Battle Transform Banner (Zacian / Zamazenta Behemoth Blade/Bash etc.) */
	int ty = dy + 320;
	if (pkt->tab.moves.detailTransformFlags != 0u && pkt->tab.moves.detailTransformMove != 0u) {
		char trMvBuf[40], trItBuf[40], trSpBuf[40], trLine[160];
		const char* trMv = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
			pkt->tab.moves.detailTransformMove, trMvBuf, sizeof(trMvBuf), "MV");
		const char* trIt = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
			pkt->tab.moves.detailTransformItem, trItBuf, sizeof(trItBuf), "ITEM");
		const char* trSp = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			pkt->tab.moves.detailTransformSpecies, trSpBuf, sizeof(trSpBuf), "SP");
		DrawRoundedRectFill(p, dx + 16, ty, dw - 32, 46, 6, 0xFFE3F7EEu);
		DrawRoundedRectBorder(p, dx + 16, ty, dw - 32, 46, 6, 0xFF1E9E76u, 2);
		DrawRoundedRectFill(p, dx + 24, ty + 14, 72, 18, 4, 0xFF0E7A55u);
		DrawLabelBold(ext, p, 7, 0xFFFFFFFFu, "専用技変化", dx + 60, ty + 23, mALIGN_HCENTER | mALIGN_VCENTER);
		snprintf(trLine, sizeof(trLine), "「%s」所持で戦闘開始時に「%s」へ変化（%s）", trIt, trMv, trSp);
		DrawLabelBoldFit(ext, p, 8, 6, dw - 122, 0xFF0E5A42u, trLine, dx + 104, ty + 23, mALIGN_LEFT | mALIGN_VCENTER);
	} else {
		DrawRoundedRectFill(p, dx + 16, ty, dw - 32, 46, 6, 0xFFEEF2F6u);
		DrawRoundedRectBorder(p, dx + 16, ty, dw - 32, 46, 6, 0xFFCBD5E1u, 1);
		DrawLabel(p, 8, 0xFF64748Bu, "条件付き技変化（専用フォーム変化による自動変換など）: なし", dx + 28, ty + 23, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* Bottom Dismiss Strip */
	DrawRoundedRectFill(p, dx + 16, dy + dh - 36, dw - 32, 26, 5, 0xFF161A22u);
	DrawUiChipGuide(p, "[A / B / X] 技詳細を閉じる", dx + 24, dy + dh - 23, dx + dw - 24, 0xFFE2E8F0u, 8, mALIGN_HCENTER, NULL, NULL);
}

/*
 * Draws the centered Home-return discard confirmation modal in TRAINING_JUMP mode.
 */
static void DrawPokedexConfirmHomeModal(
	struct GBAPoketopiaExt* ext, struct mPainter* p,
	const struct PoketopiaPokedexPacket* pkt) {
	bool yesSel = ((pkt->flags & POKE_DEX_FLAG_CONFIRM_HOME_YES) != 0u);
	const int dx = 136, dy = 150, dw = 448, dh = 180;

	DrawBox(p, 0, 0, POKE_EXT_WIDTH, POKE_EXT_HEIGHT, 0xB8080C14u, 0, 0);
	DrawRoundedRectFill(p, dx + 4, dy + 5, dw, dh, 10, 0x9904060Au);
	DrawRoundedRectFill(p, dx, dy, dw, dh, 10, 0xFFF8FAFCu);
	DrawRoundedRectBorder(p, dx, dy, dw, dh, 10, 0xFFE62845u, 3);

	DrawBox(p, dx + 3, dy + 3, dw - 6, 36, 0xFF161A22u, 0, 0);
	DrawLabelBold(ext, p, 10, 0xFFFFE57Au, "ホームへ戻る確認", dx + 18, dy + 21, mALIGN_LEFT | mALIGN_VCENTER);

	DrawLabelBold(ext, p, 9, 0xFF161A22u, "編集中のトレーニング内容は破棄されます。",
		dx + dw / 2, dy + 68, mALIGN_HCENTER | mALIGN_VCENTER);
	DrawLabel(p, 8, 0xFF475569u, "このままホーム画面へ戻りますか？",
		dx + dw / 2, dy + 90, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Left: Safe default NO (keep editing) */
	int bx0 = dx + 26, bx1 = dx + 234, by = dy + 118, bw = 188, bh = 38;
	DrawRoundedRectFill(p, bx0, by, bw, bh, 6, !yesSel ? 0xFF1E9E76u : 0xFFFFFFFFu);
	DrawRoundedRectBorder(p, bx0, by, bw, bh, 6, !yesSel ? 0xFF0E5A42u : 0xFF94A3B8u, !yesSel ? 2 : 1);
	DrawLabelBold(ext, p, 9, !yesSel ? 0xFFFFFFFFu : 0xFF334155u, "いいえ（図鑑へ戻る）",
		bx0 + bw / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Right: YES (discard & return Home) */
	DrawRoundedRectFill(p, bx1, by, bw, bh, 6, yesSel ? 0xFFE62845u : 0xFFFFFFFFu);
	DrawRoundedRectBorder(p, bx1, by, bw, bh, 6, yesSel ? 0xFF9E162Bu : 0xFF94A3B8u, yesSel ? 2 : 1);
	DrawLabelBold(ext, p, 9, yesSel ? 0xFFFFFFFFu : 0xFF9E162Bu, "はい（破棄してホーム）",
		bx1 + bw / 2, by + bh / 2, mALIGN_HCENTER | mALIGN_VCENTER);
}

/*
 * Renders the 720x480 Unified HD Poketopia Pokedex (HPTK v1) with identical
 * layout geometry, typography, and color scheme across FULL, TRAINING_JUMP,
 * and BATTLE_RESTRICTED modes.
 */
static void RenderPokedexOverlay(struct GBAPoketopiaExt* ext) {
	if (!ext->canvas) {
		ext->canvas = mImageCreate(POKE_EXT_OUT_WIDTH, POKE_EXT_OUT_HEIGHT, mCOLOR_NATIVE);
		if (!ext->canvas) {
			return;
		}
	}

#ifdef USE_FREETYPE
	EnsureFontLoaded(ext);
#endif
	EnsureAssetsLoaded(ext);

	const struct PoketopiaPokedexPacket* pkt = &ext->pokedexPacket;
	const struct PoketopiaAssetStore* store = ext->assets;
	const struct PoketopiaNameTable* spTable = store ? &store->speciesNames : NULL;
	const struct PoketopiaNameTable* mvTable = store ? &store->moveNames : NULL;
	const struct PoketopiaNameTable* abTable = store ? &store->abilityNames : NULL;
	const struct PoketopiaNameTable* itTable = store ? &store->itemNames : NULL;

	struct mPainter painter;
	mPainterInit(&painter, ext->canvas);
	painter.blend = true;
	painter.font = ext->font;
	painter.strokeWidth = 1;
	painter.fill = true;

	/* 1. Shared Stadium Obsidian Backdrop + 720x42 Header Bar */
	DrawStadiumScreenBackdrop(ext, &painter, ext->canvas);
	DrawLabelBold(ext, &painter, 11, 0xFFFFFFFFu, "ポケモン図鑑", 16, 21, mALIGN_LEFT | mALIGN_VCENTER);

	/* Unified Mode Badge */
	const char* modeLbl = "全種閲覧";
	uint32_t modeBg = 0xFF1E9E76u;
	uint32_t modeFg = 0xFFFFFFFFu;
	if (pkt->mode == POKE_DEX_MODE_TRAINING_JUMP) {
		modeLbl = (pkt->flags & POKE_DEX_FLAG_DRAFT_DIRTY) ? "編集中・保持中" : "育成から閲覧";
		modeBg = 0xFFF6C038u;
		modeFg = 0xFF161A22u;
	} else if (pkt->mode == POKE_DEX_MODE_BATTLE_RESTRICTED) {
		modeLbl = "対戦中・公開のみ";
		modeBg = 0xFFE62845u;
		modeFg = 0xFFFFFFFFu;
	}
	DrawRoundedRectFill(&painter, 120, 10, 96, 22, 4, modeBg);
	DrawLabelBoldFit(ext, &painter, 8, 6, 88, modeFg, modeLbl, 168, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Format Pill + Gimmick Pill (locked to live match regulation in BATTLE_RESTRICTED) */
	bool isBattleRestricted = (pkt->mode == POKE_DEX_MODE_BATTLE_RESTRICTED);
	char rulePill[40], gimLbl[32], gimPill[48];
	FormatPokedexGimmickLabel(pkt->rankGimmickAxis, gimLbl, sizeof(gimLbl));
	if (isBattleRestricted) {
		snprintf(rulePill, sizeof(rulePill), "試合:%s", PokedexRuleAxisLabel(pkt->rankRuleAxis));
		snprintf(gimPill, sizeof(gimPill), "ギミック:%s", gimLbl);
	} else {
		snprintf(rulePill, sizeof(rulePill), "ルール:%s [Y]", PokedexRuleAxisLabel(pkt->rankRuleAxis));
		snprintf(gimPill, sizeof(gimPill), "ギミック:%s [ZL]", gimLbl);
	}
	DrawRoundedRectFill(&painter, 222, 10, 126, 22, 4, 0xFF232C3Du);
	DrawRoundedRectBorder(&painter, 222, 10, 126, 22, 4, isBattleRestricted ? 0xFFF6C038u : 0xFF60A5FAu, 1);
	DrawLabelBoldFit(ext, &painter, 8, 6, 118, isBattleRestricted ? 0xFFFFF3C4u : 0xFFE0F2FEu, rulePill, 285, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	bool isGimmickNone = (pkt->rankGimmickAxis == POKE_DEX_GIMMICK_NONE || pkt->rankGimmickAxis == 0x80u);
	uint32_t gimBd = isGimmickNone ? 0xFF94A3B8u : (isBattleRestricted ? 0xFFF6C038u : 0xFFC084FCu);
	DrawRoundedRectFill(&painter, 354, 10, 138, 22, 4, 0xFF28223Du);
	DrawRoundedRectBorder(&painter, 354, 10, 138, 22, 4, gimBd, 1);
	DrawLabelBoldFit(ext, &painter, 8, 6, 130, 0xFFF3E8FFu, gimPill, 423, 21, mALIGN_HCENTER | mALIGN_VCENTER);

	/* Existing Balance Mode Pills (BAL / BONUS / PAS) */
	DrawBalanceModePills(ext, &painter, pkt->balanceModeMask, 708, 12, 18, 200, true, 1.0f);

	/* =====================================================================
	 * 2. Left Pane: Unified Scrollable Species List (x=12..256, y=50..446)
	 * ===================================================================== */
	bool listFocused = (pkt->focusPane == POKE_DEX_FOCUS_LIST);
	DrawRoundedRectFill(&painter, 12, 50, 244, 396, 6, 0xFFF8FAFCu);
	DrawRoundedRectBorder(&painter, 12, 50, 244, 396, 6, listFocused ? 0xFF1E9E76u : 0xFF475569u, listFocused ? 2 : 1);

	/* Left Pane Top Sort / Count Bar (y=50..76) */
	DrawBox(&painter, 14, 52, 240, 24, 0xFF161A22u, 0, 0);
	char listHdr[48];
	if (pkt->mode == POKE_DEX_MODE_BATTLE_RESTRICTED) {
		snprintf(listHdr, sizeof(listHdr), "公開手持ち (%u体)", (unsigned) pkt->totalListCount);
	} else {
		static const char* const kSortNames[3] = { "図鑑No順", "ランク順", "種族値順" };
		const char* sName = (pkt->sortMode < 3u) ? kSortNames[pkt->sortMode] : "図鑑No順";
		snprintf(listHdr, sizeof(listHdr), "%s [SEL]", sName);
	}
	DrawLabelBoldFit(ext, &painter, 8, 6, 148, 0xFFE2E8F0u, listHdr, 22, 64, mALIGN_LEFT | mALIGN_VCENTER);

	char cntBuf[24];
	snprintf(cntBuf, sizeof(cntBuf), "%u/%u",
		(unsigned) (pkt->totalListCount > 0 ? (pkt->listCursor + 1u) : 0u),
		(unsigned) pkt->totalListCount);
	DrawLabelBold(ext, &painter, 7, 0xFFF6C038u, cntBuf, 246, 64, mALIGN_RIGHT | mALIGN_VCENTER);

	/* 10 Uniform Rows (y=80..440, h=34, stride=36) */
	for (unsigned r = 0; r < pkt->listVisibleCount && r < POKE_DEX_LIST_VISIBLE; ++r) {
		const struct PoketopiaPokedexListRow* row = &pkt->listRows[r];
		unsigned absIdx = (unsigned) pkt->listScroll + r;
		bool sel = (absIdx == pkt->listCursor);
		int ry = 80 + (int) r * 36;
		uint32_t rBg = sel ? (listFocused ? 0xFF1E9E76u : 0xFF334155u) : ((r & 1u) ? 0xFFFFFFFFu : 0xFFF1F5F9u);
		uint32_t rBd = sel ? 0xFF0E5A42u : 0xFFE2E8F0u;
		uint32_t nameFg = sel ? 0xFFFFFFFFu : 0xFF161A22u;

		DrawRoundedRectFill(&painter, 16, ry, 236, 34, 4, rBg);
		DrawRoundedRectBorder(&painter, 16, ry, 236, 34, 4, rBd, sel ? 2 : 1);

		/* Mini Icon */
		struct mImage* ico = LoadCachedSprite(ext, POKE_SPRITE_ICON, row->species);
		if (ico) {
			CompositeImageFitBox(ext->canvas, ico, 19, ry + 3, 28, 28);
		}

		/* NatDex No OR Side Tag in BATTLE_RESTRICTED */
		if (pkt->mode == POKE_DEX_MODE_BATTLE_RESTRICTED) {
			bool isOpp = ((row->rowFlags & POKE_DEX_ROW_OPPONENT_SIDE) != 0u);
			DrawRoundedRectFill(&painter, 50, ry + 9, 28, 16, 3, isOpp ? 0xFFE62845u : 0xFF0369A1u);
			DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, isOpp ? "相手" : "自軍", 64, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
		} else {
			char noBuf[12];
			snprintf(noBuf, sizeof(noBuf), "%04u", (unsigned) row->natDexNum);
			DrawLabel(&painter, 6, sel ? 0xFFD1FAE5u : 0xFF64748Bu, noBuf, 50, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Species Name (expand into badge slot when no origin/balance pill is drawn) */
		bool hasRowBadge = ((row->rowFlags & (POKE_DEX_ROW_ORIGIN_MON | POKE_DEX_ROW_BALANCE_MOD)) != 0u);
		int nameMaxW = hasRowBadge ? 96 : 126;
		char spBuf[32];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			row->species, spBuf, sizeof(spBuf), "MON");
		DrawLabelBoldFit(ext, &painter, 8, 6, nameMaxW, nameFg, spName, 81, ry + 17, mALIGN_LEFT | mALIGN_VCENTER);

		/* Origin-mon pin (TRAINING_JUMP) or Balance-mod indicator */
		if ((row->rowFlags & POKE_DEX_ROW_ORIGIN_MON) != 0u) {
			DrawRoundedRectFill(&painter, 180, ry + 9, 28, 16, 3, 0xFFF6C038u);
			DrawLabelBold(ext, &painter, 6, 0xFF161A22u, "編集", 194, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
		} else if ((row->rowFlags & POKE_DEX_ROW_BALANCE_MOD) != 0u) {
			DrawRoundedRectFill(&painter, 188, ry + 9, 20, 16, 3, sel ? 0xFFFFFFFFu : 0xFF1E9E76u);
			DrawLabelBold(ext, &painter, 6, sel ? 0xFF0E5A42u : 0xFFFFFFFFu, "変", 198, ry + 17, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Rule-Axis Rank Tier Badge */
		if (row->costQuarter > 0u) {
			struct PoketopiaSpeciesRank rowRk = { row->costQuarter, row->tier, 0u, true };
			DrawRankCostBadge(ext, &painter, 212, ry + 9, 36, 16, &rowRk, false);
		}
	}

	/* =====================================================================
	 * 3. Right Pane Upper ID Card (x=266..708, y=50..158)
	 * ===================================================================== */
	DrawRoundedRectFill(&painter, 266, 50, 442, 108, 6, 0xFFFFFFFFu);
	DrawRoundedRectBorder(&painter, 266, 50, 442, 108, 6, 0xFF161A22u, 2);

	if (pkt->currentSpecies != 0u) {
		/* Pedestal + Front Sprite (96x96) */
		struct mImage* ped = LoadUiSprite(ext, POKE_UI_MON_PEDESTAL);
		if (ped) {
			CompositeImageFitBox(ext->canvas, ped, 272, 56, 94, 94);
		} else {
			DrawRoundedRectFill(&painter, 276, 60, 86, 86, 8, 0xFF1B2230u);
		}
		struct mImage* front = LoadCachedSprite(ext, POKE_SPRITE_FRONT, pkt->currentSpecies);
		if (front) {
			CompositeImageFitBox(ext->canvas, front, 281, 61, 76, 76);
		}

		/* Name + NatDex No + Form Pill */
		char spBuf[32], headLine[64];
		const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
			pkt->currentSpecies, spBuf, sizeof(spBuf), "MON");
		snprintf(headLine, sizeof(headLine), "#%04u  %s", (unsigned) pkt->natDexNum, spName);
		DrawLabelBoldFit(ext, &painter, 12, 8, 210, 0xFF161A22u, headLine, 374, 68, mALIGN_LEFT | mALIGN_VCENTER);

		/* Form Switch Pill ([X]) */
		char formPill[40];
		if (pkt->formCount > 1u) {
			snprintf(formPill, sizeof(formPill), "%s %u/%u [X]",
				PokedexFormKindLabel(pkt->formKind), (unsigned) (pkt->formIndex + 1u), (unsigned) pkt->formCount);
		} else {
			snprintf(formPill, sizeof(formPill), "%s", PokedexFormKindLabel(pkt->formKind));
		}
		DrawRoundedRectFill(&painter, 590, 57, 110, 22, 4, PokedexFormKindBg(pkt->formKind));
		DrawLabelBoldFit(ext, &painter, 7, 6, 102, 0xFFFFFFFFu, formPill, 645, 68, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Types + Balance Type-Modified Badge */
		bool typeChanged = (pkt->effTypes[0] != pkt->vanillaTypes[0] || pkt->effTypes[1] != pkt->vanillaTypes[1]);
		int tx = 374;
		if (pkt->effTypes[0] >= 1u && pkt->effTypes[0] <= 20u) {
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, tx, 84, 72, pkt->effTypes[0]);
			tx += 76;
		}
		if (pkt->effTypes[1] >= 1u && pkt->effTypes[1] <= 20u && pkt->effTypes[1] != pkt->effTypes[0]) {
			DrawEditorTypeCapsule(ext, &painter, ext->canvas, tx, 84, 72, pkt->effTypes[1]);
			tx += 76;
		}
		if (typeChanged) {
			DrawRoundedRectFill(&painter, tx + 2, 85, 58, 19, 4, 0xFF1E9E76u);
			DrawRoundedRectBorder(&painter, tx + 2, 85, 58, 19, 4, 0xFF0E5A42u, 1);
			DrawLabelBold(ext, &painter, 7, 0xFFFFFFFFu, "▲変更", tx + 31, 94, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		/* Form trigger item OR G-Max signature move tag on right of type row */
		if (pkt->formTriggerItem != 0u) {
			char itBuf[32], itTag[48];
			const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
				pkt->formTriggerItem, itBuf, sizeof(itBuf), "ITEM");
			snprintf(itTag, sizeof(itTag), "要:%s", itName);
			DrawLabelBoldFit(ext, &painter, 7, 6, 114, 0xFF5B21B6u, itTag, 700, 94, mALIGN_RIGHT | mALIGN_VCENTER);
		} else if (pkt->gmaxMoveId != 0u) {
			char gmBuf[32], gmTag[48];
			const char* gmName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
				pkt->gmaxMoveId, gmBuf, sizeof(gmBuf), "GMAX");
			snprintf(gmTag, sizeof(gmTag), "専用:%s", gmName);
			DrawLabelBoldFit(ext, &painter, 7, 6, 118, 0xFF9D174Du, gmTag, 700, 94, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* Bottom ID Row: Rank & Cost + Scout Eligibility + Height / Weight */
		if (pkt->costQuarter > 0u) {
			struct PoketopiaSpeciesRank curRk = { pkt->costQuarter, pkt->tier, pkt->rankFlags, true };
			DrawRankCostBadge(ext, &painter, 374, 112, 88, 20, &curRk, true);
		} else {
			DrawRoundedRectFill(&painter, 374, 112, 88, 20, 4, 0xFFE2E8F0u);
			DrawLabelBold(ext, &painter, 7, 0xFF475569u, "ランク外", 418, 122, mALIGN_HCENTER | mALIGN_VCENTER);
		}

		const char* scoutLbl = "進化前(未対象)";
		uint32_t scoutBg = 0xFFE2E8F0u;
		uint32_t scoutFg = 0xFF475569u;
		if ((pkt->rankFlags & 4u) != 0u) { /* PRE_EVO_EXCEPTION */
			scoutLbl = "スカウト例外可";
			scoutBg = 0xFFFEF3C7u;
			scoutFg = 0xFF92400Eu;
		} else if ((pkt->rankFlags & 1u) != 0u) { /* SCOUT_ELIGIBLE */
			scoutLbl = "スカウト可";
			scoutBg = 0xFFE3F7EEu;
			scoutFg = 0xFF0E5A42u;
		} else if (pkt->formKind != 0u) { /* Mega / G-Max / Battle / Alternate form */
			scoutLbl = "戦闘フォルム";
			scoutBg = 0xFFEDE9FEu;
			scoutFg = 0xFF5B21B6u;
		}
		DrawRoundedRectFill(&painter, 468, 112, 86, 20, 4, scoutBg);
		DrawLabelBoldFit(ext, &painter, 7, 6, 80, scoutFg, scoutLbl, 511, 122, mALIGN_HCENTER | mALIGN_VCENTER);

		/* Height / Weight readout */
		char hwBuf[48];
		if (pkt->weight == 0u) {
			snprintf(hwBuf, sizeof(hwBuf), "%.1fm / ???.?kg", (double) pkt->height / 10.0);
		} else {
			snprintf(hwBuf, sizeof(hwBuf), "%.1fm / %.1fkg", (double) pkt->height / 10.0, (double) pkt->weight / 10.0);
		}
		DrawLabelBoldFit(ext, &painter, 8, 6, 138, 0xFF334155u, hwBuf, 700, 122, mALIGN_RIGHT | mALIGN_VCENTER);

		/* Weight-based move power hint line (y = 144) */
		char wtHint[80];
		if (pkt->weight == 0u) {
			snprintf(wtHint, sizeof(wtHint), "けたぐり・くさむすび: 無効（キョダイマックス）");
		} else {
			snprintf(wtHint, sizeof(wtHint), "けたぐり・くさむすび威力: %u", PokedexWeightMovePower(pkt->weight));
		}
		DrawLabelFit(&painter, 7, 6, 326, 0xFF475569u, wtHint, 374, 145, mALIGN_LEFT | mALIGN_VCENTER);
	}

	/* =====================================================================
	 * 4. Right Pane 3-Tab Strip (x=266..708, y=164..190) — Fixed Geometry
	 * ===================================================================== */
	static const char* const kTabLabels[POKE_DEX_TAB_COUNT] = {
		"1. 能力・特性", "2. 覚える技", "3. 進化・フォルム"
	};
	for (unsigned t = 0; t < POKE_DEX_TAB_COUNT; ++t) {
		int tx = 266 + (int) t * 148;
		int tw = (t == 2u) ? 146 : 144;
		bool active = (pkt->activeTab == t);
		uint32_t bg = active ? ((pkt->focusPane == POKE_DEX_FOCUS_DETAIL) ? 0xFFF6C038u : 0xFF1E9E76u) : 0xFF232C3Du;
		uint32_t fg = active ? ((pkt->focusPane == POKE_DEX_FOCUS_DETAIL) ? 0xFF161A22u : 0xFFFFFFFFu) : 0xFFCBD5E1u;
		DrawRoundedRectFill(&painter, tx, 164, tw, 26, 5, bg);
		DrawRoundedRectBorder(&painter, tx, 164, tw, 26, 5, active ? 0xFFFFFFFFu : 0xFF475569u, active ? 2 : 1);
		DrawLabelBoldFit(ext, &painter, 8, 7, tw - 10, fg, kTabLabels[t], tx + tw / 2, 177, mALIGN_HCENTER | mALIGN_VCENTER);
	}

	/* =====================================================================
	 * 5. Right Pane Tab Body (x=266..708, y=194..406)
	 * ===================================================================== */
	bool detailFocused = (pkt->focusPane == POKE_DEX_FOCUS_DETAIL);
	DrawRoundedRectFill(&painter, 266, 194, 442, 212, 6, 0xFFF8FAFCu);
	DrawRoundedRectBorder(&painter, 266, 194, 442, 212, 6, detailFocused ? 0xFFF6C038u : 0xFFCBD5E1u, detailFocused ? 2 : 1);

	if (pkt->activeTab == POKE_DEX_TAB_STATS_ABILITIES) {
		/* Left Half (x=272..478): 6 Base Stats + BST with CVD-safe (+ green / - red) deltas */
		static const char* const kStatNames[6] = { "HP", "攻撃", "防御", "特攻", "特防", "素早" };
		int bstEff = 0, bstDelta = 0;
		for (unsigned s = 0; s < 6u; ++s) {
			int sy = 200 + (int) s * 20;
			int val = (int) pkt->effStats[s];
			int delta = (int) pkt->statDeltas[s];
			bstEff += val;
			bstDelta += delta;

			DrawLabelBold(ext, &painter, 8, 0xFF334155u, kStatNames[s], 276, sy + 9, mALIGN_LEFT | mALIGN_VCENTER);

			/* Horizontal Bar (max 200 scale) */
			int bx = 310, bw = 82;
			int fw = (val * bw) / 200;
			if (fw > bw) fw = bw;
			if (fw < 3) fw = 3;
			uint32_t barCol = (delta > 0) ? 0xFF1E9E76u : ((delta < 0) ? 0xFFE62845u : 0xFF3B82F6u);
			DrawRoundedRectFill(&painter, bx, sy + 4, bw, 10, 3, 0xFFE2E8F0u);
			DrawRoundedRectFill(&painter, bx, sy + 4, fw, 10, 3, barCol);

			char vBuf[28];
			uint32_t vCol = 0xFF161A22u;
			if (delta > 0) {
				snprintf(vBuf, sizeof(vBuf), "%d(▲+%d)", val, delta);
				vCol = 0xFF0E7A55u;
			} else if (delta < 0) {
				snprintf(vBuf, sizeof(vBuf), "%d(▼%d)", val, delta);
				vCol = 0xFFC81E3Au;
			} else {
				snprintf(vBuf, sizeof(vBuf), "%d", val);
			}
			DrawLabelBoldFit(ext, &painter, 8, 6, 82, vCol, vBuf, 476, sy + 9, mALIGN_RIGHT | mALIGN_VCENTER);
		}

		/* BST Total Row */
		int by = 323;
		DrawBox(&painter, 274, by - 2, 202, 1, 0xFFCBD5E1u, 0, 0);
		DrawLabelBold(ext, &painter, 8, 0xFF161A22u, "合計", 276, by + 10, mALIGN_LEFT | mALIGN_VCENTER);
		char bstBuf[32];
		uint32_t bstCol = 0xFF161A22u;
		if (bstDelta > 0) {
			snprintf(bstBuf, sizeof(bstBuf), "%d (▲+%d)", bstEff, bstDelta);
			bstCol = 0xFF0E7A55u;
		} else if (bstDelta < 0) {
			snprintf(bstBuf, sizeof(bstBuf), "%d (▼%d)", bstEff, bstDelta);
			bstCol = 0xFFC81E3Au;
		} else {
			snprintf(bstBuf, sizeof(bstBuf), "%d", bstEff);
		}
		DrawLabelBoldFit(ext, &painter, 9, 7, 150, bstCol, bstBuf, 476, by + 10, mALIGN_RIGHT | mALIGN_VCENTER);

		/* Defensive Matchup Summary Strip (Normal or Inverse matching active rule axis) */
		bool isInverseAxis = (pkt->rankRuleAxis == POKE_DEX_RULE_S_INVERSE || pkt->rankRuleAxis == POKE_DEX_RULE_D_INVERSE);
		const uint8_t* chart = isInverseAxis ? pkt->tab.stats.defEffInverse : pkt->tab.stats.defEffNormal;
		DrawRoundedRectFill(&painter, 274, 344, 204, 56, 5, 0xFFFFFFFFu);
		DrawRoundedRectBorder(&painter, 274, 344, 204, 56, 5, 0xFFCBD5E1u, 1);
		DrawLabelBold(ext, &painter, 7, isInverseAxis ? 0xFF9E162Bu : 0xFF334155u,
			isInverseAxis ? "弱点(さかさ)" : "弱点(4倍/2倍)", 280, 354, mALIGN_LEFT | mALIGN_VCENTER);
		int wx = 280, wy = 366;
		int shownW = 0;
		for (unsigned t = 1u; t < POKE_DEX_TYPE_CHART_LEN && shownW < 10; ++t) {
			if (t == 10u) continue;
			if (chart[t] == 16u || chart[t] == 8u) {
				if (wx + 38 > 474) { wx = 280; wy += 16; }
				DrawRoundedRectFill(&painter, wx, wy, 36, 14, 3, sTypes[t].bg);
				if (chart[t] == 16u) {
					DrawRoundedRectBorder(&painter, wx, wy, 36, 14, 3, 0xFFF6C038u, 2);
				}
				char wLbl[16];
				snprintf(wLbl, sizeof(wLbl), "%s%s", sTypes[t].name, (chart[t] == 16u) ? "4" : "");
				DrawLabelBoldFit(ext, &painter, 6, 5, 32, 0xFFFFFFFFu, wLbl, wx + 18, wy + 7, mALIGN_HCENTER | mALIGN_VCENTER);
				wx += 39;
				shownW++;
			}
		}
		if (shownW == 0) {
			DrawLabel(&painter, 7, 0xFF64748Bu, "弱点なし", 282, 375, mALIGN_LEFT | mALIGN_VCENTER);
		}

		/* Right Half (x=484..702): Normal/Hidden Abilities (+ Passive Ability ONLY when Passive Option is ON) */
		bool pasOn = ((pkt->flags & POKE_DEX_FLAG_PASSIVE_TOGGLE_ON) != 0u);
		bool pasUnlocked = ((pkt->flags & POKE_DEX_FLAG_PASSIVE_UNLOCKED) != 0u);
		static const char* const kAbSlotLbl[3] = { "特性1", "特性2", "夢特性" };
		int abCardH = pasOn ? 32 : 62;
		int abStride = pasOn ? 35 : 66;
		for (unsigned a = 0; a < 3u; ++a) {
			int ay = 200 + (int) a * abStride;
			uint16_t effAb = pkt->effAbilities[a];
			uint16_t vanAb = pkt->vanillaAbilities[a];
			bool changed = (effAb != vanAb);
			DrawRoundedRectFill(&painter, 484, ay, 218, abCardH, 4, changed ? 0xFFE3F7EEu : 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, 484, ay, 218, abCardH, 4, changed ? 0xFF1E9E76u : 0xFFCBD5E1u, changed ? 2 : 1);
			DrawLabelBold(ext, &painter, 6, changed ? 0xFF0E5A42u : 0xFF64748Bu, kAbSlotLbl[a], 490, ay + 11, mALIGN_LEFT | mALIGN_VCENTER);

			char abLine[80], ab1Buf[32], ab2Buf[32];
			if (changed) {
				const char* oldN = (vanAb != 0u) ? LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), vanAb, ab1Buf, sizeof(ab1Buf), "AB") : "なし";
				const char* newN = (effAb != 0u) ? LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), effAb, ab2Buf, sizeof(ab2Buf), "AB") : "なし";
				snprintf(abLine, sizeof(abLine), "%s→%s", oldN, newN);
			} else if (effAb != 0u) {
				const char* curN = LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]), effAb, ab1Buf, sizeof(ab1Buf), "AB");
				snprintf(abLine, sizeof(abLine), "%s", curN);
			} else {
				snprintf(abLine, sizeof(abLine), "—");
			}
			DrawLabelBoldFit(ext, &painter, pasOn ? 8 : 9, 6, 166, changed ? 0xFF0E7A55u : 0xFF161A22u, abLine, 530, ay + 11, mALIGN_LEFT | mALIGN_VCENTER);

			const char* abDesc = PokedexLookupAbilityDesc(store, effAb, pkt->balanceModeMask);
			if (abDesc && abDesc[0]) {
				if (pasOn) {
					char fitDesc[160];
					FitUtf8SingleLineEllipsis(ext, &painter, 6, 204, abDesc, fitDesc, sizeof(fitDesc));
					DrawLabel(&painter, 6, 0xFF475569u, fitDesc, 490, ay + 23, mALIGN_LEFT | mALIGN_VCENTER);
				} else {
					/* Passive option is OFF: use the full vertical space for readable 2-line ability descriptions. */
					struct DetailLayoutLine aLines[3];
					int aCnt = 0;
					AppendWrappedDetailLines(&painter, 7, abDesc, 204, 0, 0, aLines, &aCnt, 2);
					for (int l = 0; l < aCnt && l < 2; ++l) {
						DrawLabelFit(&painter, 7, 6, 204, 0xFF475569u, aLines[l].text, 490, ay + 30 + l * 15, mALIGN_LEFT | mALIGN_VCENTER);
					}
				}
			}
		}

		/* Passive Ability Card: rendered strictly when Passive Ability option is ON. */
		if (pasOn) {
			DrawRoundedRectFill(&painter, 484, 308, 218, 92, 5, 0xFF161A22u);
			DrawRoundedRectBorder(&painter, 484, 308, 218, 92, 5, pasUnlocked ? 0xFF1E9E76u : 0xFFF6C038u, 2);
			DrawLabelBold(ext, &painter, 7, 0xFF6EE7B7u, "パッシブ特性", 492, 320, mALIGN_LEFT | mALIGN_VCENTER);

			char pasStateBuf[28];
			const char* pasStateLbl;
			uint32_t pasStateBg;
			if (pasUnlocked) {
				bool viaAllUnlock = (pkt->passiveUnlockReq > 0u && pkt->passiveUnlockCur < pkt->passiveUnlockReq);
				pasStateLbl = viaAllUnlock ? "全解放" : "解放済";
				pasStateBg = viaAllUnlock ? 0xFF2563EBu : 0xFF1E9E76u;
			} else if (pkt->passiveUnlockReq > 0u) {
				snprintf(pasStateBuf, sizeof(pasStateBuf), "未解放 %u/%u",
					(unsigned) pkt->passiveUnlockCur, (unsigned) pkt->passiveUnlockReq);
				pasStateLbl = pasStateBuf;
				pasStateBg = 0xFFD97706u;
			} else {
				pasStateLbl = "未解放 LOCK";
				pasStateBg = 0xFFD97706u;
			}
			DrawRoundedRectFill(&painter, 610, 312, 86, 16, 3, pasStateBg);
			DrawLabelBoldFit(ext, &painter, 6, 5, 80, 0xFFFFFFFFu, pasStateLbl, 653, 320, mALIGN_HCENTER | mALIGN_VCENTER);

			char pasBuf[32];
			const char* pasName = (pkt->passiveAbility != 0u)
				? LookupName(abTable, sAbilityNamesFallback, sizeof(sAbilityNamesFallback) / sizeof(sAbilityNamesFallback[0]),
					pkt->passiveAbility, pasBuf, sizeof(pasBuf), "AB")
				: "なし";
			DrawLabelBoldFit(ext, &painter, 10, 7, 202, 0xFFFFFFFFu, pasName, 492, 340, mALIGN_LEFT | mALIGN_VCENTER);

			const char* pasDesc = PokedexLookupAbilityDesc(store, pkt->passiveAbility, pkt->balanceModeMask);
			if (pasDesc && pasDesc[0]) {
				struct DetailLayoutLine pLines[3];
				int pCnt = 0;
				AppendWrappedDetailLines(&painter, 7, pasDesc, 202, 0, 0, pLines, &pCnt, 3);
				for (int l = 0; l < pCnt && l < 3; ++l) {
					DrawLabelFit(&painter, 7, 6, 202, 0xFFCBD5E1u, pLines[l].text, 492, 358 + l * 14, mALIGN_LEFT | mALIGN_VCENTER);
				}
			}
		}
	} else if (pkt->activeTab == POKE_DEX_TAB_MOVES) {
		/* Move Filter Strip (y=198..220) — [ZR] dedicated filter; hide ★新規 when Bonus Moves is OFF */
		static const char* const kFiltLbl[5] = { "すべて", "レベル", "TM・教", "タマゴ", "★新規" };
		bool bonusOn = ((pkt->balanceModeMask & POKE_BALANCE_MASK_BONUS_MOVES) != 0u);
		unsigned filtCount = bonusOn ? 5u : 4u;
		int filtW = bonusOn ? 66 : 82;
		int filtStride = bonusOn ? 70 : 86;
		for (unsigned f = 0; f < filtCount; ++f) {
			int fx = 272 + (int) f * filtStride;
			bool fSel = (pkt->tab.moves.moveFilter == f);
			DrawRoundedRectFill(&painter, fx, 198, filtW, 20, 4, fSel ? 0xFF1E9E76u : 0xFFE2E8F0u);
			DrawLabelBoldFit(ext, &painter, 7, 6, filtW - 6, fSel ? 0xFFFFFFFFu : 0xFF334155u, kFiltLbl[f], fx + filtW / 2, 208, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		char mCntBuf[28];
		snprintf(mCntBuf, sizeof(mCntBuf), "%u件 [ZR]", (unsigned) pkt->tab.moves.totalMoves);
		DrawLabelBold(ext, &painter, 7, 0xFF475569u, mCntBuf, 702, 208, mALIGN_RIGHT | mALIGN_VCENTER);

		/* 8 Visible Move Rows (y=222..398, h=21, stride=22) */
		for (unsigned m = 0; m < pkt->tab.moves.moveVisibleCount && m < POKE_DEX_MOVES_VISIBLE; ++m) {
			const struct PoketopiaPokedexMoveRow* mv = &pkt->tab.moves.visibleMoves[m];
			unsigned absIdx = (unsigned) pkt->tab.moves.moveScroll + m;
			bool sel = (detailFocused && absIdx == pkt->tab.moves.moveCursor);
			bool isBonus = ((mv->sourceMask & 0x80u) != 0u);
			int ry = 223 + (int) m * 22;

			uint32_t bg = sel ? 0xFF1E9E76u : (isBonus ? 0xFFE3F7EEu : ((m & 1u) ? 0xFFFFFFFFu : 0xFFF1F5F9u));
			uint32_t fg = sel ? 0xFFFFFFFFu : (isBonus ? 0xFF0E5A42u : 0xFF161A22u);
			DrawRoundedRectFill(&painter, 272, ry, 430, 21, 3, bg);
			if (sel || isBonus) {
				DrawRoundedRectBorder(&painter, 272, ry, 430, 21, 3, sel ? 0xFFF6C038u : 0xFF1E9E76u, 1);
			}

			/* Type Mini Chip */
			uint8_t tIdx = (mv->type >= 1u && mv->type <= 20u) ? mv->type : 10u;
			DrawRoundedRectFill(&painter, 276, ry + 3, 38, 15, 3, sTypes[tIdx].bg);
			DrawLabelBoldFit(ext, &painter, 6, 5, 34, 0xFFFFFFFFu, sTypes[tIdx].name, 295, ry + 10, mALIGN_HCENTER | mALIGN_VCENTER);

			/* Category Mini Chip */
			DrawRoundedRectFill(&painter, 317, ry + 3, 22, 15, 3, PokedexCategoryBg(mv->category));
			DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, (mv->category == 0u) ? "物" : ((mv->category == 1u) ? "特" : "変"),
				328, ry + 10, mALIGN_HCENTER | mALIGN_VCENTER);

			/* Move Name */
			char mvBuf[32];
			const char* mvName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
				mv->move, mvBuf, sizeof(mvBuf), "MV");
			DrawLabelBoldFit(ext, &painter, 8, 6, 134, fg, mvName, 344, ry + 10, mALIGN_LEFT | mALIGN_VCENTER);

			/* Power / Acc / PP */
			char powBuf[8], accBuf[12], statBuf[40];
			if (mv->power > 0u) {
				snprintf(powBuf, sizeof(powBuf), "%3u", (unsigned) mv->power);
			} else {
				snprintf(powBuf, sizeof(powBuf), " — ");
			}
			if (mv->accuracy > 0u) {
				snprintf(accBuf, sizeof(accBuf), "%3u", (unsigned) mv->accuracy);
			} else if (mv->category == 2u) {
				snprintf(accBuf, sizeof(accBuf), " — ");
			} else {
				snprintf(accBuf, sizeof(accBuf), "必中");
			}
			snprintf(statBuf, sizeof(statBuf), "威%s 命%s PP%2u", powBuf, accBuf, (unsigned) mv->basePp);
			DrawLabelFit(&painter, 7, 6, 118, sel ? 0xFFD1FAE5u : 0xFF475569u, statBuf, 482, ry + 10, mALIGN_LEFT | mALIGN_VCENTER);

			/* Special badges (Z / GMax / Transform) */
			int sx = 602;
			if ((mv->modFlags & POKE_DEX_MMOD_HAS_TRANSFORM) != 0u) {
				DrawRoundedRectFill(&painter, sx, ry + 3, 18, 15, 3, 0xFF0E7A55u);
				DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "変", sx + 9, ry + 10, mALIGN_HCENTER | mALIGN_VCENTER);
				sx += 20;
			}
			if ((mv->modFlags & POKE_DEX_MMOD_HAS_SIG_ZMOVE) != 0u) {
				DrawRoundedRectFill(&painter, sx, ry + 3, 18, 15, 3, 0xFFD97706u);
				DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "Z", sx + 9, ry + 10, mALIGN_HCENTER | mALIGN_VCENTER);
				sx += 20;
			}
			if ((mv->modFlags & POKE_DEX_MMOD_HAS_GMAX) != 0u) {
				DrawRoundedRectFill(&painter, sx, ry + 3, 18, 15, 3, 0xFFBE185Du);
				DrawLabelBold(ext, &painter, 6, 0xFFFFFFFFu, "巨", sx + 9, ry + 10, mALIGN_HCENTER | mALIGN_VCENTER);
			}

			/* Source Tag (BONUS highlighted in vivid emerald) */
			char srcBuf[16];
			uint32_t srcBg = 0xFFE2E8F0u;
			uint32_t srcFg = 0xFF334155u;
			if (isBonus) {
				snprintf(srcBuf, sizeof(srcBuf), "★新規");
				srcBg = 0xFF0E7A55u;
				srcFg = 0xFFFFFFFFu;
			} else if (mv->level > 0u) {
				snprintf(srcBuf, sizeof(srcBuf), "Lv.%u", (unsigned) mv->level);
				srcBg = 0xFFDBEAFEu;
				srcFg = 0xFF1E40AFu;
			} else if ((mv->sourceMask & (1u << 2)) != 0u) {
				snprintf(srcBuf, sizeof(srcBuf), "タマゴ");
				srcBg = 0xFFFEF3C7u;
				srcFg = 0xFF92400Eu;
			} else if ((mv->sourceMask & (1u << 1)) != 0u) {
				snprintf(srcBuf, sizeof(srcBuf), "進化前");
			} else {
				snprintf(srcBuf, sizeof(srcBuf), "TM/教");
			}
			DrawRoundedRectFill(&painter, 654, ry + 3, 44, 15, 3, srcBg);
			DrawLabelBoldFit(ext, &painter, 6, 5, 40, srcFg, srcBuf, 676, ry + 10, mALIGN_HCENTER | mALIGN_VCENTER);
		}
		if (pkt->tab.moves.moveVisibleCount == 0u) {
			DrawLabel(&painter, 9, 0xFF64748Bu, "該当する技がありません", 486, 304, mALIGN_HCENTER | mALIGN_VCENTER);
		}
	} else {
		/* Tab 2: Evolution Family (Left) + Form Selector (Right) */
		DrawLabelBold(ext, &painter, 8, 0xFF0E5A42u, "進化系統（[A]で該当ポケモンへ）", 274, 206, mALIGN_LEFT | mALIGN_VCENTER);
		for (unsigned e = 0; e < pkt->tab.evoForms.evoCount && e < POKE_DEX_EVOS_MAX; ++e) {
			const struct PoketopiaPokedexEvoEntry* ev = &pkt->tab.evoForms.evos[e];
			bool sel = (detailFocused && pkt->tab.evoForms.detailCursor == e);
			int ey = 218 + (int) e * 23;
			if (ey + 21 > 404) break;
			bool jumpable = ((ev->evoFlags & POKE_DEX_EVO_FLAG_JUMPABLE) != 0u);
			DrawRoundedRectFill(&painter, 272, ey, 212, 21, 3, sel ? 0xFF1E9E76u : 0xFFFFFFFFu);
			DrawRoundedRectBorder(&painter, 272, ey, 212, 21, 3, sel ? 0xFFF6C038u : 0xFFCBD5E1u, 1);

			struct mImage* ico = LoadCachedSprite(ext, POKE_SPRITE_ICON, ev->species);
			if (ico) CompositeImageFitBox(ext->canvas, ico, 274, ey + 1, 19, 19);

			static const char* const kRelLbl[4] = { "前", "今", "進", "進2" };
			DrawRoundedRectFill(&painter, 295, ey + 3, 20, 15, 3, (ev->relation == 1u) ? 0xFF161A22u : 0xFFE2E8F0u);
			DrawLabelBold(ext, &painter, 6, (ev->relation == 1u) ? 0xFFF6C038u : 0xFF334155u,
				(ev->relation < 4u) ? kRelLbl[ev->relation] : "進", 305, ey + 10, mALIGN_HCENTER | mALIGN_VCENTER);

			char spBuf[32];
			const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
				ev->species, spBuf, sizeof(spBuf), "MON");
			DrawLabelBoldFit(ext, &painter, 8, 6, 118, sel ? 0xFFFFFFFFu : 0xFF161A22u, spName, 319, ey + 10, mALIGN_LEFT | mALIGN_VCENTER);

			if (jumpable) {
				DrawLabelBold(ext, &painter, 6, sel ? 0xFFF6C038u : 0xFF0E7A55u, "▶[A]", 478, ey + 10, mALIGN_RIGHT | mALIGN_VCENTER);
			}
		}

		unsigned formTotal = (pkt->tab.evoForms.formListTotal > 0u)
			? (unsigned) pkt->tab.evoForms.formListTotal
			: (unsigned) pkt->tab.evoForms.formListCount;
		unsigned formScroll = (unsigned) pkt->tab.evoForms.formListScroll;
		char formHdr[64];
		if (formTotal > 8u) {
			unsigned curPage = (formScroll / 8u) + 1u;
			unsigned totalPages = (formTotal + 7u) / 8u;
			snprintf(formHdr, sizeof(formHdr), "フォルム一覧 (%u/%u頁 [左右])", curPage, totalPages);
		} else {
			snprintf(formHdr, sizeof(formHdr), "フォルム一覧（[X]/[A]で切替）");
		}
		DrawLabelBoldFit(ext, &painter, 8, 6, 208, 0xFF5B21B6u, formHdr, 494, 206, mALIGN_LEFT | mALIGN_VCENTER);
		for (unsigned f = 0; f < pkt->tab.evoForms.formListCount && f < POKE_DEX_FORMS_MAX; ++f) {
			const struct PoketopiaPokedexFormEntry* fm = &pkt->tab.evoForms.forms[f];
			unsigned cursorIdx = (unsigned) pkt->tab.evoForms.evoCount + formScroll + f;
			bool sel = (detailFocused && pkt->tab.evoForms.detailCursor == cursorIdx);
			bool act = ((fm->formFlags & POKE_DEX_FORM_FLAG_ACTIVE) != 0u);
			int fy = 218 + (int) f * 23;
			if (fy + 21 > 404) break;
			DrawRoundedRectFill(&painter, 492, fy, 210, 21, 3, sel ? 0xFF5B21B6u : (act ? 0xFFEDE9FEu : 0xFFFFFFFFu));
			DrawRoundedRectBorder(&painter, 492, fy, 210, 21, 3, sel ? 0xFFF6C038u : (act ? 0xFF7C3AEDu : 0xFFCBD5E1u), 1);

			DrawRoundedRectFill(&painter, 495, fy + 3, 42, 15, 3, PokedexFormKindBg(fm->formKind));
			DrawLabelBoldFit(ext, &painter, 6, 5, 38, 0xFFFFFFFFu, PokedexFormKindLabel(fm->formKind), 516, fy + 10, mALIGN_HCENTER | mALIGN_VCENTER);

			char fInfo[48], itBuf[32], gmBuf[32];
			if (fm->triggerItem != 0u) {
				const char* itName = LookupName(itTable, sItemNamesFallback, sizeof(sItemNamesFallback) / sizeof(sItemNamesFallback[0]),
					fm->triggerItem, itBuf, sizeof(itBuf), "ITEM");
				snprintf(fInfo, sizeof(fInfo), "%s", itName);
			} else if (fm->gmaxMoveId != 0u) {
				const char* gmName = LookupName(mvTable, sMoveNamesFallback, sizeof(sMoveNamesFallback) / sizeof(sMoveNamesFallback[0]),
					fm->gmaxMoveId, gmBuf, sizeof(gmBuf), "GMAX");
				snprintf(fInfo, sizeof(fInfo), "%s", gmName);
			} else {
				const char* spName = LookupName(spTable, sSpeciesNamesFallback, sizeof(sSpeciesNamesFallback) / sizeof(sSpeciesNamesFallback[0]),
					fm->species, itBuf, sizeof(itBuf), "MON");
				snprintf(fInfo, sizeof(fInfo), "%s", spName);
			}
			DrawLabelBoldFit(ext, &painter, 7, 6, 118, sel ? 0xFFFFFFFFu : 0xFF1E293Bu, fInfo, 541, fy + 10, mALIGN_LEFT | mALIGN_VCENTER);

			if (act) {
				DrawLabelBold(ext, &painter, 6, sel ? 0xFFF6C038u : 0xFF5B21B6u, "表示中", 698, fy + 10, mALIGN_RIGHT | mALIGN_VCENTER);
			}
		}
	}

	/* =====================================================================
	 * 6. Status / Multi-Rule Hint Strip (x=266..708, y=412..438)
	 * ===================================================================== */
	DrawRoundedRectFill(&painter, 266, 412, 442, 26, 4, 0xFF1B2230u);
	DrawRoundedRectBorder(&painter, 266, 412, 442, 26, 4, 0xFF1E9E76u, 1);
	char stripText[128];
	if (pkt->mode == POKE_DEX_MODE_TRAINING_JUMP) {
		snprintf(stripText, sizeof(stripText),
			(pkt->flags & POKE_DEX_FLAG_DRAFT_DIRTY)
				? "※育成の下書きは保持中です（[B]で元の育成画面へ / [START]でホームへ）"
				: "育成から閲覧中（[B]で元の育成画面へ戻ります / [START]でホームへ）");
	} else if (pkt->mode == POKE_DEX_MODE_BATTLE_RESTRICTED) {
		snprintf(stripText, sizeof(stripText), "公開済み手持ちの静的データのみ表示（未公開の型・特性・持ち物は秘匿）");
	} else {
		char cAll[10], cMega[10], cZ[10], cMax[10], cTera[10], cNone[10];
		FormatCostQuarter(pkt->ruleCosts[0], cAll, sizeof(cAll));
		FormatCostQuarter(pkt->ruleCosts[1], cMega, sizeof(cMega));
		FormatCostQuarter(pkt->ruleCosts[2], cZ, sizeof(cZ));
		FormatCostQuarter(pkt->ruleCosts[3], cMax, sizeof(cMax));
		FormatCostQuarter(pkt->ruleCosts[4], cTera, sizeof(cTera));
		FormatCostQuarter(pkt->ruleCosts[5], cNone, sizeof(cNone));
		snprintf(stripText, sizeof(stripText),
			"ギミック別(%s)  無:%s  メガ:%s  Z:%s  ダイマ:%s  テラス:%s  全:%s",
			PokedexRuleAxisLabel(pkt->rankRuleAxis), cNone, cMega, cZ, cMax, cTera, cAll);
	}
	DrawLabelFit(&painter, 7, 6, 426, 0xFFE2E8F0u, stripText, 276, 425, mALIGN_LEFT | mALIGN_VCENTER);

	/* =====================================================================
	 * 7. Unified Fixed-Order Bottom Footer Bar (y=454..480)
	 *    Zero button collision: [SEL]=List Sort, [ZR]=Move Filter, [Y]=Rule, [ZL]=Gimmick
	 * ===================================================================== */
	const char* footer = "[上下]選択 [左右]10件 [L/R]タブ [X]姿 [Y]ルール [ZL]ギミック [SEL]並替 [B]戻る";
	if (detailFocused) {
		if (pkt->activeTab == POKE_DEX_TAB_MOVES) {
			footer = "[上下]技選択 [左右]頁 [A]技詳細(Z/ダイマ) [ZR]技絞込 [L/R]タブ [B]一覧へ";
		} else if (pkt->mode == POKE_DEX_MODE_BATTLE_RESTRICTED) {
			footer = "[上下]項目選択 [A]姿切替 [L/R]タブ [X]自軍姿 [B]一覧へ";
		} else if (pkt->tab.evoForms.formListTotal > 8u) {
			footer = "[上下]選択 [左右]姿頁 [A]移動/切替 [L/R]タブ [X]姿 [Y]ルール [ZL]ギミック [B]一覧へ";
		} else {
			footer = "[上下]項目選択 [A]移動/切替 [L/R]タブ [X]姿 [Y]ルール [ZL]ギミック [B]一覧へ";
		}
	} else if (pkt->mode == POKE_DEX_MODE_TRAINING_JUMP) {
		if (pkt->activeTab == POKE_DEX_TAB_MOVES) {
			footer = "[上下]選択 [L/R]タブ [A]技一覧 [ZR]技絞込 [Y]ルール [ZL]ギミック [START]ホーム [B]育成へ";
		} else if (pkt->activeTab == POKE_DEX_TAB_EVO_FORMS) {
			footer = "[上下]選択 [L/R]タブ [A]進化/姿 [X]姿 [Y]ルール [ZL]ギミック [START]ホーム [B]育成へ";
		} else {
			footer = "[上下]選択 [左右]10件 [L/R]タブ [X]姿 [Y]ルール [ZL]ギミック [START]ホーム [B]育成へ";
		}
	} else if (pkt->mode == POKE_DEX_MODE_BATTLE_RESTRICTED) {
		if (pkt->activeTab == POKE_DEX_TAB_MOVES) {
			footer = "[上下]公開手持ち [L/R]タブ [A]技一覧 [ZR]技絞込 [B]戻る";
		} else if (pkt->activeTab == POKE_DEX_TAB_EVO_FORMS) {
			footer = "[上下]公開手持ち [L/R]タブ [A]姿切替 [X]自軍姿 [B]戻る";
		} else {
			footer = "[上下]公開手持ち [L/R]タブ [X]自軍姿 [B]戻る";
		}
	} else {
		if (pkt->activeTab == POKE_DEX_TAB_MOVES) {
			footer = "[上下]選択 [L/R]タブ [A]技一覧 [ZR]技絞込 [X]姿 [Y]ルール [ZL]ギミック [SEL]並替 [B]戻る";
		} else if (pkt->activeTab == POKE_DEX_TAB_EVO_FORMS) {
			footer = "[上下]選択 [L/R]タブ [A]進化/姿 [X]姿 [Y]ルール [ZL]ギミック [SEL]並替 [B]戻る";
		}
	}
	DrawStadiumFooterGuide(&painter, footer);

	/* 8. Modal Overlays */
	if ((pkt->flags & POKE_DEX_FLAG_MOVE_DETAIL_OPEN) != 0u && pkt->activeTab == POKE_DEX_TAB_MOVES) {
		DrawPokedexMoveDetailModal(ext, &painter, ext->canvas, pkt, store);
	}
	if ((pkt->flags & POKE_DEX_FLAG_CONFIRM_HOME_OPEN) != 0u) {
		DrawPokedexConfirmHomeModal(ext, &painter, pkt);
	}
}

void GBAPoketopiaRenderFrame(struct GBA* gba, const mColor* native240x160, mColor* out720x480, size_t outStride) {
	GBAPoketopiaRenderBaseFrame(gba, native240x160, out720x480, outStride);
	/* Composite non-modal HPTG Stadium Japanese battle message box over battle intro/live/outro. */
	DrawBattleMsgOverlay(&gba->poketopia, out720x480, outStride);
	/* Always composite non-blocking HPTF top-right quest cascade toast over ANY screen. */
	DrawQuestToastOverlay(&gba->poketopia, out720x480, outStride);
}
