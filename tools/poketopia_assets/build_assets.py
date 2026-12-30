#!/usr/bin/env python3
"""Generate Poketopia 720x480 HD UI sprite assets and Japanese name tables.

Extracts every Species, Item, Ability, and Move directly from an
emerald-poketopia checkout via the C preprocessor (matching compiled enum IDs
and macro-expanded graphics paths with zero manual ID drift), converts GBA
indexed PNG + JASC-PAL assets into transparent 1x RGBA PNGs, and builds UTF-8
TSV name tables using official PokeAPI Japanese CSVs with exact ROM English
names as fallback.

Outputs under --out-dir (default: <mgba-root>/build/poketopia_assets):
  icons/<species_id>.png      32x32 RGBA 1x party icon (top frame, pal0..pal5 applied)
  fronts/<species_id>.png     64x64 RGBA 1x front sprite (top frame, normal.pal applied)
  items/<item_id>.png         72x72 RGBA xBRZ 3x item icon (upscaled from 24x24 GBA sprite + iconPalette)
  balls/<ball_id>.png         16x16 RGBA 1x Poke Ball sprite (top closed frame, enum PokeBall 0..27)
  hold_icon.png               8x8 RGBA 1x held-item indicator
  names_species.tsv           <id>\t<utf8 name>
  names_items.tsv             <id>\t<utf8 name>
  names_abilities.tsv         <id>\t<utf8 name>
  abilities_desc_ja.tsv       <id>\t<utf8 description> (vanilla + compiled custom abilities)
  names_moves.tsv             <id>\t<utf8 name>
  moves_meta.tsv              <id>\t<type>\t<category>\t<power>  (compiled enum values)
  moves_detail.tsv            <id>\t<target_ja>\t<contact>\t<tags>\t<effect_ja>
  species_rank.tsv            <species_id>\t<symbol>\t<cost_quarter>\t<tier>\t<flags> (+ multi-rule columns)
  abilities_symbols.tsv       <ability_id>\t<ABILITY_SYMBOL>
  balance_species.tsv         Normalized species balance overrides from gen_balance.py
  balance_items.tsv           Normalized item balance overrides from gen_balance.py
  balance_moves.tsv           Normalized move balance overrides from gen_balance.py
  bonus_moves.tsv             Normalized curated bonus moves from gen_balance.py
  passive_abilities.tsv       Species passive ability table from gen_passive.py
"""

from __future__ import annotations

import argparse
import csv
import os
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path
from PIL import Image

from move_detail_gen import build_champions_move_detail_rows, build_move_detail_row
from item_detail_gen import build_item_detail_rows
from xbrz_upscale import upscale_xbrz_3x_rgba
from ai_meta_gen import generate_ai_metadata
from ai_battle_meta_gen import generate_ai_battle_metadata


POKEAPI_BASE = "https://raw.githubusercontent.com/PokeAPI/pokeapi/master/data/v2/csv"
POKEAPI_FILES = (
    "pokemon_species_names.csv",
    "move_names.csv",
    "ability_names.csv",
    "item_names.csv",
)

# Concise Japanese form suffixes appended to base species names when distinct.
# Intentionally omits Arceus plates and Silvally memories so TypeDisplayPolicy
# never leaks hidden types through the species name string.
FORM_SUFFIX_RULES: list[tuple[str, str]] = [
    ("_MEGA_X", "(メガX)"),
    ("_MEGA_Y", "(メガY)"),
    ("_MEGA_Z", "(メガZ)"),
    ("_MEGA", "(メガ)"),
    ("_PRIMAL", "(ゲンシ)"),
    ("_ETERNAMAX", "(ムゲンダイ)"),
    ("_RAPID_STRIKE_GMAX", "(連撃キョダイ)"),
    ("_SINGLE_STRIKE_GMAX", "(一撃キョダイ)"),
    ("_LOW_KEY_GMAX", "(ローキョダイ)"),
    ("_GMAX", "(キョダイ)"),
    ("_TEAL_TERA", "(みどりテラス)"),
    ("_WELLSPRING_TERA", "(いどテラス)"),
    ("_HEARTHFLAME_TERA", "(かまどテラス)"),
    ("_CORNERSTONE_TERA", "(いしずえテラス)"),
    ("_ALOLA", "(アローラ)"),
    ("_GALAR_STANDARD", "(ガラル)"),
    ("_GALAR_ZEN", "(ガラルダルマ)"),
    ("_GALAR", "(ガラル)"),
    ("_HISUI", "(ヒスイ)"),
    ("_PALDEA_COMBAT", "(闘)"),
    ("_PALDEA_BLAZE", "(炎)"),
    ("_PALDEA_AQUA", "(水)"),
    ("_PALDEA", "(パルデア)"),
    ("_RAPID_STRIKE", "(連撃)"),
    ("_SINGLE_STRIKE", "(一撃)"),
    ("_THERIAN", "(れいじゅう)"),
    ("_ORIGIN", "(オリジン)"),
    ("_ICE", "(はくば)"),
    ("_SHADOW", "(こくば)"),
    ("_HEARTHFLAME", "(かまど)"),
    ("_WELLSPRING", "(いど)"),
    ("_CORNERSTONE", "(いしずえ)"),
    ("_BLOODMOON", "(アカツキ)"),
    ("_WASH", "(W)"),
    ("_HEAT", "(H)"),
    ("_MOW", "(C)"),
    ("_FROST", "(F)"),
    ("_FAN", "(S)"),
    ("_BLACK", "(ブラック)"),
    ("_WHITE", "(ホワイト)"),
    ("_DUSK_MANE", "(日食)"),
    ("_DAWN_WINGS", "(月食)"),
    ("_ULTRA", "(ウルトラ)"),
    ("_CROWNED", "(おう)"),
    ("_STELLAR", "(ステラ)"),
    ("_TERASTAL", "(テラスタル)"),
    ("_ATTACK", "(アタック)"),
    ("_DEFENSE", "(ディフェンス)"),
    ("_SPEED", "(スピード)"),
    ("_SKY", "(スカイ)"),
    ("_ZEN", "(ダルマ)"),
    ("_UNBOUND", "(いましめ解放)"),
    ("_ASH", "(サトシ)"),
    ("_BATTLE_BOND", "(キズナ)"),
    ("_COMPLETE", "(パーフェクト)"),
    ("_10_POWER_CONSTRUCT", "(10%スワーム)"),
    ("_10_AURA_BREAK", "(10%)"),
    ("_50_POWER_CONSTRUCT", "(50%スワーム)"),
    ("_10", "(10%)"),
    ("_SCHOOL", "(むれた)"),
    ("_DUSK", "(たそがれ)"),
    ("_MIDNIGHT", "(まよなか)"),
    ("_LOW_KEY", "(ロー)"),
    ("_NOICE", "(ナイス)"),
    ("_HANGED", ""),
    ("_HERO", "(マイティ)"),
    ("_ROAMING", "(とほ)"),
    ("_PIROUETTE", "(ステップ)"),
    ("_BLADE", "(ブレード)"),
    ("_ETERNAL", "(えいえん)"),
    ("_SUNNY", "(たいよう)"),
    ("_RAINY", "(あまみず)"),
    ("_SNOWY", "(ゆきぐも)"),
    ("_SANDY", "(すなち)"),
    ("_TRASH", "(ゴミ)"),
    ("_BLUE_STRIPED", "(あおすじ)"),
    ("_WHITE_STRIPED", "(しろすじ)"),
    ("_SMALL", "(小)"),
    ("_LARGE", "(大)"),
    ("_SUPER", "(特大)"),
    ("_POM_POM", "(ぱちぱち)"),
    ("_PAU", "(ふらふら)"),
    ("_SENSU", "(まいまい)"),
    ("_OWN_TEMPO", "(マイペース)"),
    ("_CORE_RED", "(コア)"),
    ("_YELLOW", "(イエロー)"),
    ("_STARTER", "(相棒)"),
    ("_SPIKY_EARED", "(ギザみみ)"),
    ("_F", "(♀)"),
]

CUSTOM_ITEM_JA_OVERRIDES: dict[str, str] = {
    "ITEM_NONE": "なし",
    "ITEM_BERSERK_GENE": "はかいのいでんし",
    "ITEM_STELLAR_TERA_SHARD": "ステラテラピース",
    "ITEM_JUBILIFE_MUFFIN": "コトブキマフィン",
    "ITEM_REMEDY": "カンポーやく",
    "ITEM_FINE_REMEDY": "いいカンポーやく",
    "ITEM_SUPERB_REMEDY": "すごいカンポーやく",
    "ITEM_AUX_EVASION": "ヨクアタラーヌ",
    "ITEM_AUX_GUARD": "まもりのがんやく",
    "ITEM_AUX_POWER": "せめのがんやく",
    "ITEM_AUX_POWERGUARD": "マルチアップ",
    "ITEM_CHOICE_DUMPLING": "こだわりちまき",
    "ITEM_SWAP_SNACK": "あべこべやき",
    "ITEM_TWICE_SPICED_RADISH": "にばいづけ",
    "ITEM_POKESHI_DOLL": "ポケモンこけし",
    "ITEM_FIELD_KIT": "フィールドキット",
    "ITEM_OMNI_RING": "オムニリング",
    "ITEM_LEGEND_PLATE": "レジェンドプレート",
}

CUSTOM_MOVE_JA_OVERRIDES: dict[str, str] = {
    "MOVE_NONE": "---",
}

CUSTOM_ABILITY_JA_OVERRIDES: dict[str, str] = {
    "ABILITY_NONE": "---",
    "ABILITY_CUSTOM_FROST_AURA": "こおりのオーラ",
    "ABILITY_CUSTOM_TEMPEST_VEIL": "あらしのベール",
    "ABILITY_CUSTOM_LUNAR_GUARD": "ルナガード",
    "ABILITY_CUSTOM_CHRONO_STEP": "クロノステップ",
    "ABILITY_CUSTOM_IRON_WILL": "はがねのいし",
    "ABILITY_CUSTOM_SOLAR_BLOOM": "ソーラーブルーム",
    "ABILITY_CUSTOM_ARCANE_LENS": "アルカナレンズ",
    "ABILITY_CUSTOM_VENOM_CLOAK": "ベノムクローク",
    "ABILITY_CUSTOM_MYSTIC_CHORUS": "ふしぎなきょうめい",
    "ABILITY_CUSTOM_FAST_EATER": "はやぐい",
    "ABILITY_CUSTOM_LAST_SPARK": "ぜんりょくでんげき",
}

CUSTOM_ABILITY_DESC_JA_OVERRIDES: dict[str, str] = {
    "ABILITY_CUSTOM_FROST_AURA": "こおり技の威力が1.3倍になり、こおり・しもやけ状態にならない。",
    "ABILITY_CUSTOM_TEMPEST_VEIL": "じめん技を受けず、受けるひこう技のダメージを半減する。",
    "ABILITY_CUSTOM_LUNAR_GUARD": "受けるあく・ゴースト技のダメージを0.65倍にし、急所に当たらない。",
    "ABILITY_CUSTOM_CHRONO_STEP": "HPが半分以下のとき、素早さが1.5倍になる。",
    "ABILITY_CUSTOM_IRON_WILL": "ひるまずいかくを受けない。はがね技の威力が1.3倍になる。",
    "ABILITY_CUSTOM_SOLAR_BLOOM": "晴れのときくさ・ほのお技の威力が1.25倍になり、毎ターンHPを1/16回復。",
    "ABILITY_CUSTOM_ARCANE_LENS": "技の命中率が1.2倍、特攻が1.15倍になる。",
    "ABILITY_CUSTOM_VENOM_CLOAK": "どく技を無効化して最大HPの1/4回復し、どく・もうどく状態にならない。",
    "ABILITY_CUSTOM_MYSTIC_CHORUS": "味方の生存数に応じて特攻・防御・特防が上昇する。",
    "ABILITY_CUSTOM_FAST_EATER": "場に出たときとリサイクルで、持っているきのみをすぐ食べてしまう。",
    "ABILITY_CUSTOM_LAST_SPARK": "HP満タンで一撃を耐え、HP1/3以下ででんき技の威力が1.5倍になる。",
}


def find_cpp() -> str:
    """Locate a C preprocessor capable of expanding pokeemerald headers."""
    candidates = [
        "/opt/devkitpro/devkitARM/bin/arm-none-eabi-gcc",
        "arm-none-eabi-gcc",
        "gcc",
    ]
    for cand in candidates:
        if os.path.isabs(cand) and os.path.isfile(cand):
            return cand
        from shutil import which
        found = which(cand)
        if found:
            return found
    raise RuntimeError("No C preprocessor (arm-none-eabi-gcc or gcc) found on PATH")


def run_cpp(cpp: str, emerald_root: Path, source_snippet: str, extra_defs: list[str] | None = None) -> str:
    """Preprocess source_snippet against emerald_root include directories."""
    cmd = [
        cpp,
        "-E",
        "-P",
        "-DMODERN=1",
        "-DENGLISH=1",
        "-DLANGUAGE=1",
        "-DTRUE=1",
        "-DFALSE=0",
        f"-I{emerald_root / 'include'}",
        f"-I{emerald_root / 'src'}",
        f"-I{emerald_root / 'tools' / 'agbcc' / 'include'}",
    ]
    if extra_defs:
        cmd.extend(extra_defs)
    cmd.extend(["-x", "c", "-"])
    proc = subprocess.run(cmd, input=source_snippet, text=True, capture_output=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"Preprocessor failed:\n{proc.stderr[:2000]}")
    return proc.stdout


def eval_c_int(expr: str, env: dict[str, int]) -> int:
    """Safely evaluate a constant C integer expression using known enum symbols."""
    expr = expr.strip()
    # Strip trailing C integer suffixes (u, U, l, L) on numeric literals.
    expr = re.sub(r"\b(0x[0-9a-fA-F]+|\d+)[uUlL]+\b", r"\1", expr)
    # Replace known identifiers with their integer values.
    def repl(m: re.Match[str]) -> str:
        tok = m.group(0)
        if tok in env:
            return str(env[tok])
        return tok

    expr = re.sub(r"\b[A-Za-z_][A-Za-z0-9_]*\b", repl, expr)
    return int(eval(expr, {"__builtins__": {}}, {}))


def eval_c_expr(expr: str, env: dict[str, int]) -> int:
    """Evaluate a constant C expression that may contain a top-level ternary and && / || / !."""
    expr = expr.strip()
    while expr.startswith("(") and expr.endswith(")"):
        depth = 0
        balanced = True
        for i, ch in enumerate(expr):
            depth += (ch == "(") - (ch == ")")
            if depth == 0 and i != len(expr) - 1:
                balanced = False
                break
        if not balanced:
            break
        expr = expr[1:-1].strip()
    depth = 0
    for i, ch in enumerate(expr):
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        elif ch == "?" and depth == 0:
            inner = 0
            for j in range(i + 1, len(expr)):
                cj = expr[j]
                if cj == "(":
                    inner += 1
                elif cj == ")":
                    inner -= 1
                elif cj == "?" and inner == 0:
                    inner += 100
                elif cj == ":" and inner >= 100:
                    inner -= 100
                elif cj == ":" and inner == 0:
                    cond = eval_c_expr(expr[:i], env)
                    return eval_c_expr(expr[i + 1:j] if cond else expr[j + 1:], env)
    py = expr.replace("&&", " and ").replace("||", " or ")
    py = re.sub(r"!(?!=)", " not ", py)
    return eval_c_int(py, env)


def parse_enum_values(preprocessed: str, prefix: str) -> dict[str, int]:
    """Parse all enum blocks containing identifiers starting with prefix."""
    values: dict[str, int] = {}
    for m in re.finditer(r"enum\b[^{};]*\{([^}]*)\}", preprocessed, re.DOTALL):
        body = m.group(1)
        if prefix not in body:
            continue
        cur = -1
        for raw_item in body.split(","):
            item = raw_item.strip()
            if not item:
                continue
            if "=" in item:
                name, expr = item.split("=", 1)
                name = name.strip()
                try:
                    cur = eval_c_int(expr, values)
                except Exception:
                    continue
            else:
                name = item
                cur += 1
            if re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", name):
                values[name] = cur
    return {k: v for k, v in values.items() if k.startswith(prefix)}


def parse_jasc_pal(pal_path: Path) -> list[tuple[int, int, int]] | None:
    """Parse a 16-color JASC-PAL file into (R, G, B) tuples."""
    if not pal_path.is_file():
        return None
    lines = [ln.strip() for ln in pal_path.read_text(encoding="utf-8", errors="ignore").splitlines() if ln.strip()]
    if len(lines) < 4 or lines[0] != "JASC-PAL":
        return None
    try:
        count = int(lines[2])
    except ValueError:
        return None
    colors: list[tuple[int, int, int]] = []
    for ln in lines[3:3 + count]:
        parts = ln.split()
        if len(parts) >= 3:
            colors.append((int(parts[0]), int(parts[1]), int(parts[2])))
    return colors if colors else None


def export_gba_sprite(
    src_png: Path,
    dst_png: Path,
    crop_box: tuple[int, int, int, int] | None,
    pal_colors: list[tuple[int, int, int]] | None = None,
    upscale_xbrz_3x: bool = False,
) -> bool:
    """Convert a GBA indexed PNG (+ optional external JASC-PAL) into RGBA with index 0 transparent."""
    if not src_png.is_file():
        return False
    im = Image.open(src_png)
    if crop_box is not None:
        w, h = im.size
        x0, y0, x1, y1 = crop_box
        if w >= x1 and h >= y1:
            im = im.crop(crop_box)

    if im.mode == "P":
        idx_data = list(im.get_flattened_data() if hasattr(im, "get_flattened_data") else im.getdata())
        if pal_colors is not None:
            out_data = []
            plen = len(pal_colors)
            for idx in idx_data:
                if idx == 0:
                    out_data.append((0, 0, 0, 0))
                else:
                    r, g, b = pal_colors[idx % plen]
                    out_data.append((r, g, b, 255))
            rgba = Image.new("RGBA", im.size)
            rgba.putdata(out_data)
            im = rgba
        else:
            rgba = im.convert("RGBA")
            rgba_data = list(rgba.get_flattened_data() if hasattr(rgba, "get_flattened_data") else rgba.getdata())
            out_data = [
                (0, 0, 0, 0) if idx == 0 else (r, g, b, 255)
                for idx, (r, g, b, _) in zip(idx_data, rgba_data)
            ]
            rgba.putdata(out_data)
            im = rgba
    else:
        im = im.convert("RGBA")

    if upscale_xbrz_3x:
        im = upscale_xbrz_3x_rgba(im)

    dst_png.parent.mkdir(parents=True, exist_ok=True)
    im.save(dst_png, format="PNG", optimize=True)
    return True


# Curated PID whose Gen 3 Spinda spot coordinates closely match official Ken Sugimori artwork
# (upper-left & upper-right ear tips, left-center forehead, and right-eye swirl).
SPINDA_OFFICIAL_ART_PID = 0x63144935

# Exact Gen 3 spot offsets & filenames from emerald-poketopia src/pokemon_spots.c (sSpindaSpots).
_SPINDA_SPOTS_GEN3: tuple[tuple[int, int, str, int], ...] = (
    (34, 26, "spot_3.png", 24),
    (22, 27, "spot_2.png", 16),
    (40,  8, "spot_1.png",  8),
    (16,  7, "spot_0.png",  0),
)


def export_spinda_official_front(
    emerald: Path,
    src_png: Path,
    dst_png: Path,
    pal_colors: list[tuple[int, int, int]] | None,
    pid: int = SPINDA_OFFICIAL_ART_PID,
) -> bool:
    """Export Spinda's 64x64 front sprite with Gen 3 spots composited from a curated official-like PID.

    Args:
      emerald: Path to the emerald-poketopia checkout containing graphics/pokemon/spinda/spots/.
      src_png: Source indexed 64x128 anim_front.png for SPECIES_SPINDA.
      dst_png: Destination 64x64 RGBA PNG path.
      pal_colors: 16-color normal palette parsed from normal.pal.
      pid: 32-bit personality value driving the 4 Gen 3 spot offsets.
    Returns:
      True on successful PNG export, False if source file is missing.
    """
    if not src_png.is_file():
        return False

    spots_dir = emerald / "graphics" / "pokemon" / "spinda" / "spots"
    spot_paths = [spots_dir / fname for _, _, fname, _ in _SPINDA_SPOTS_GEN3]
    if pal_colors is None or not all(p.is_file() for p in spot_paths):
        return export_gba_sprite(src_png, dst_png, (0, 0, 64, 64), pal_colors=pal_colors)

    base = Image.open(src_png).crop((0, 0, 64, 64))
    if base.mode != "P":
        return export_gba_sprite(src_png, dst_png, (0, 0, 64, 64), pal_colors=pal_colors)

    w, h = base.size
    px = list(base.get_flattened_data() if hasattr(base, "get_flattened_data") else base.getdata())

    # Apply exact Gen 3 sSpindaSpotTemplate pixel recoloring (firstColor=1, lastColor=3, colorAdjust=+4).
    for bx, by, fname, shift in _SPINDA_SPOTS_GEN3:
        b = (pid >> shift) & 0xFF
        x0 = bx + (b & 0xF) - 8
        y0 = by + (b >> 4) - 8
        spot = Image.open(spots_dir / fname)
        sw, sh = spot.size
        sdata = list(spot.get_flattened_data() if hasattr(spot, "get_flattened_data") else spot.getdata())
        for sy in range(sh):
            py = y0 + sy
            if py < 0 or py >= h:
                continue
            for sx in range(sw):
                if sdata[sy * sw + sx] == 0:
                    continue
                px_x = x0 + sx
                if px_x < 0 or px_x >= w:
                    continue
                idx = px[py * w + px_x]
                if 1 <= idx <= 3:
                    px[py * w + px_x] = idx + 4

    plen = len(pal_colors)
    rgba = Image.new("RGBA", (w, h))
    rgba.putdata([
        (0, 0, 0, 0) if idx == 0 else (*pal_colors[idx % plen], 255)
        for idx in px
    ])
    dst_png.parent.mkdir(parents=True, exist_ok=True)
    rgba.save(dst_png, format="PNG", optimize=True)
    return True


def normalize_en_key(name: str) -> str:
    """Normalize English names for reliable PokeAPI CSV lookup."""
    s = name.strip().lower()
    s = s.replace("é", "e").replace("’", "'").replace("`", "'")
    s = s.replace("♀", "f").replace("♂", "m")
    s = re.sub(r"[^a-z0-9]+", "", s)
    return s


def ensure_pokeapi_csvs(cache_dir: Path) -> None:
    """Ensure PokeAPI CSV files exist in cache_dir, downloading only if absent."""
    cache_dir.mkdir(parents=True, exist_ok=True)
    for fname in POKEAPI_FILES:
        dst = cache_dir / fname
        if dst.is_file() and dst.stat().st_size > 1024:
            continue
        url = f"{POKEAPI_BASE}/{fname}"
        print(f"Downloading {url} -> {dst}", flush=True)
        urllib.request.urlretrieve(url, dst)


def load_pokeapi_species_ja(csv_path: Path) -> dict[int, str]:
    """Load National Dex ID -> Japanese species name (preferring language_id=11, fallback 1)."""
    ja: dict[int, str] = {}
    ja_hrkt: dict[int, str] = {}
    with csv_path.open("r", encoding="utf-8", newline="") as f:
        for row in csv.DictReader(f):
            sid = int(row["pokemon_species_id"])
            lang = int(row["local_language_id"])
            if lang == 11:
                ja[sid] = row["name"]
            elif lang == 1:
                ja_hrkt[sid] = row["name"]
    out = dict(ja_hrkt)
    out.update(ja)
    return out


def load_pokeapi_en_to_ja(csv_path: Path, id_col: str) -> dict[str, str]:
    """Build normalized English name -> Japanese name mapping from a PokeAPI *_names.csv."""
    by_id: dict[int, dict[int, str]] = {}
    with csv_path.open("r", encoding="utf-8", newline="") as f:
        for row in csv.DictReader(f):
            oid = int(row[id_col])
            lang = int(row["local_language_id"])
            if lang in (1, 9, 11):
                by_id.setdefault(oid, {})[lang] = row["name"]
    en_to_ja: dict[str, str] = {}
    for langs in by_id.values():
        en = langs.get(9)
        ja = langs.get(11) or langs.get(1)
        if en and ja:
            en_to_ja[normalize_en_key(en)] = ja
    return en_to_ja


def extract_c_string(expr: str) -> str:
    """Concatenate adjacent C string literals inside a __STR__(...) macro body."""
    parts = re.findall(r'"((?:[^"\\]|\\.)*)"', expr)
    if not parts:
        return ""
    text = "".join(parts)
    text = text.replace("\\n", " ").replace("\\l", " ").replace("\\p", " ")
    text = text.replace("\\\"", "\"").replace("\\\\", "\\")
    text = re.sub(r"\{[^}]*\}", "", text)
    return re.sub(r"\s+", " ", text).strip()


def extract_designated_entries(text: str, key_prefix: str) -> list[tuple[str, str]]:
    """Extract top-level [KEY_PREFIX...] = { ... } initializer blocks."""
    results: list[tuple[str, str]] = []
    pat = re.compile(rf"\[\s*({re.escape(key_prefix)}[A-Z0-9_]+)\s*\]\s*=\s*\{{")
    pos = 0
    n = len(text)
    while True:
        m = pat.search(text, pos)
        if not m:
            break
        key = m.group(1)
        brace_start = m.end() - 1
        depth = 0
        i = brace_start
        in_str = False
        esc = False
        while i < n:
            ch = text[i]
            if in_str:
                if esc:
                    esc = False
                elif ch == "\\":
                    esc = True
                elif ch == '"':
                    in_str = False
            else:
                if ch == '"':
                    in_str = True
                elif ch == "{":
                    depth += 1
                elif ch == "}":
                    depth -= 1
                    if depth == 0:
                        results.append((key, text[brace_start + 1:i]))
                        pos = i + 1
                        break
            i += 1
        else:
            break
    return results


def parse_gfx_symbol_map(preprocessed: str) -> dict[str, str]:
    """Parse `const ... gSym[] = __GFX__("graphics/...")` mappings."""
    sym_map: dict[str, str] = {}
    pat = re.compile(r"\b(g[A-Za-z0-9_]+)\s*\[\s*\]\s*=\s*__GFX__\(\s*\"([^\"]+)\"")
    for m in pat.finditer(preprocessed):
        sym_map[m.group(1)] = m.group(2)
    return sym_map


def parse_field_ident(block: str, field: str) -> str | None:
    m = re.search(rf"\.{field}\s*=\s*(?:\([^)]*\)\s*)?([A-Za-z_][A-Za-z0-9_]*)", block)
    return m.group(1) if m else None


def parse_field_int(block: str, field: str, env: dict[str, int] | None = None) -> int | None:
    """Extract and evaluate a constant C integer expression (including ternaries) for .field.

    Preconditions:
      block is a preprocessed C struct initializer body; env maps any known enum identifiers.
    Returns:
      Evaluated integer value, or None if .field is absent or non-constant.
    """
    m = re.search(rf"\.{field}\s*=\s*([^,\n}}]+)", block)
    if not m:
        return None
    try:
        return eval_c_expr(m.group(1), env or {})
    except Exception:
        return None


def parse_field_str(block: str, field: str) -> str:
    """Extract a C string literal from a preprocessed struct field initializer.

    Supports direct `__STR__(...)`, `COMPOUND_STRING_SIZE_LIMIT()` sizeof ternary
    wrappers (used by `ITEM_NAME()`), and plain quoted C string literals.
    """
    m = re.search(rf"\.{field}\s*=\s*__STR__\(((?:[^()]|\([^()]*\))*)\)", block)
    if m:
        return extract_c_string(m.group(1))
    # ITEM_NAME() expands via COMPOUND_STRING_SIZE_LIMIT() into a sizeof ternary wrapping __STR__().
    m_sz = re.search(
        rf"\.{field}\s*=\s*\(\s*\(\s*sizeof\s*\(\s*__STR__\(((?:[^()]|\([^()]*\))*)\)",
        block,
    )
    if m_sz:
        return extract_c_string(m_sz.group(1))
    m2 = re.search(rf"\.{field}\s*=\s*\"((?:[^\"\\]|\\.)*)\"", block)
    if m2:
        return extract_c_string(f'"{m2.group(1)}"')
    return ""


def format_species_ja(enum_name: str, nat_dex: int | None, en_name: str, dex_ja: dict[int, str]) -> str:
    """Resolve Japanese species name from natDexNum plus form suffix (protecting Arceus/Silvally)."""
    if enum_name == "SPECIES_NONE":
        return "---"
    if enum_name == "SPECIES_EGG":
        return "タマゴ"
    base = dex_ja.get(nat_dex, "") if nat_dex else ""
    if not base:
        return en_name or enum_name

    # Never append Plate/Memory suffixes for Arceus or Silvally.
    if enum_name.startswith("SPECIES_ARCEUS_") or enum_name.startswith("SPECIES_SILVALLY_"):
        return base

    # Unown forms carry explicit letter/symbol labels for multi-page Pokedex form browsing.
    if enum_name == "SPECIES_UNOWN":
        return f"{base}(A)"
    if enum_name.startswith("SPECIES_UNOWN_"):
        tok = enum_name.removeprefix("SPECIES_UNOWN_")
        if tok == "EXCLAMATION":
            return f"{base}(!)"
        if tok == "QUESTION":
            return f"{base}(?)"
        if len(tok) == 1 and "B" <= tok <= "Z":
            return f"{base}({tok})"

    # Vivillon's 20 wing patterns carry concise official Japanese pattern names.
    if enum_name.startswith("SPECIES_VIVILLON_"):
        vivillon_ja = {
            "ICY_SNOW": "ひょうせつ",
            "POLAR": "ゆきぐに",
            "TUNDRA": "せつげん",
            "CONTINENTAL": "たいりく",
            "GARDEN": "ていえん",
            "ELEGANT": "みやび",
            "MEADOW": "はなぞの",
            "MODERN": "モダン",
            "MARINE": "マリン",
            "ARCHIPELAGO": "ぐんとう",
            "HIGH_PLAINS": "こうや",
            "SANDSTORM": "さじん",
            "RIVER": "たいが",
            "MONSOON": "スコール",
            "SAVANNA": "サバンナ",
            "SUN": "たいよう",
            "OCEAN": "オーシャン",
            "JUNGLE": "ジャングル",
            "FANCY": "ファンシー",
            "POKEBALL": "ボール",
        }
        tok = enum_name.removeprefix("SPECIES_VIVILLON_")
        pat = vivillon_ja.get(tok)
        if pat:
            return f"{base}({pat})"

    # Check form suffix rules on enum_name.
    for suf, ja_suf in FORM_SUFFIX_RULES:
        if enum_name.endswith(suf) and ja_suf:
            # Avoid false triggers on unrelated species sharing suffix tokens.
            if suf == "_ICE" and not enum_name.startswith("SPECIES_CALYREX_"):
                continue
            if suf == "_SHADOW" and not enum_name.startswith("SPECIES_CALYREX_"):
                continue
            if suf == "_10" and not enum_name.startswith("SPECIES_ZYGARDE_"):
                continue
            if suf == "_HERO" and enum_name != "SPECIES_PALAFIN_HERO":
                continue
            if suf == "_F" and enum_name not in (
                "SPECIES_INDEEDEE_F",
                "SPECIES_MEOWSTIC_F",
                "SPECIES_BASCULEGION_F",
                "SPECIES_OINKOLOGNE_F",
            ):
                continue
            if suf == "_YELLOW" and enum_name != "SPECIES_SQUAWKABILLY_YELLOW":
                continue
            return f"{base}{ja_suf}"
    return base


def translate_item_ja(enum_name: str, en_name: str, item_en_ja: dict[str, str]) -> str:
    if enum_name in CUSTOM_ITEM_JA_OVERRIDES:
        return CUSTOM_ITEM_JA_OVERRIDES[enum_name]
    m_tm = re.match(r"^TM(\d+)$", en_name)
    if m_tm:
        return f"わざマシン{m_tm.group(1)}"
    m_hm = re.match(r"^HM(\d+)$", en_name)
    if m_hm:
        return f"ひでんマシン{m_hm.group(1)}"
    hit = item_en_ja.get(normalize_en_key(en_name))
    if hit:
        return hit
    # Fallback: try enum suffix (e.g. ITEM_CLEAR_AMULET -> clearamulet)
    hit2 = item_en_ja.get(normalize_en_key(enum_name.removeprefix("ITEM_")))
    if hit2:
        return hit2
    return en_name or enum_name


def write_tsv(path: Path, mapping: dict[int, str]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="\n") as f:
        for oid in sorted(mapping.keys()):
            val = mapping[oid].replace("\t", " ").replace("\n", " ").strip()
            if val:
                f.write(f"{oid}\t{val}\n")


def write_multi_tsv(path: Path, mapping: dict[int, tuple[str, ...]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="\n") as f:
        for oid in sorted(mapping.keys()):
            cols = [c.replace("\t", " ").replace("\n", " ").strip() for c in mapping[oid]]
            f.write(f"{oid}\t" + "\t".join(cols) + "\n")


def write_ability_symbols_tsv(path: Path, ability_ids: dict[str, int]) -> int:
    """Write compiled ABILITY_* numeric ID to enum symbol mappings for host TSV parsers.

    Args:
      path: Destination TSV file path (parent directories created if missing).
      ability_ids: Mapping of C enum symbol names -> numeric ability IDs.
    Returns:
      Number of symbol rows written.
    Preconditions:
      ability_ids values are non-negative integers parsed from constants/abilities.h.
    Postconditions:
      Writes UTF-8 LF-terminated `<id>\\t<ABILITY_SYMBOL>` lines sorted by (id, symbol).
    Edge cases:
      Excludes non-`ABILITY_` entries (such as `ABILITIES_COUNT*`) and the
      `ABILITY_CUSTOM_FIRST` boundary sentinel alias so real ability IDs emit cleanly.
    """
    rows = sorted(
        (aid, sym)
        for sym, aid in ability_ids.items()
        if sym.startswith("ABILITY_") and sym != "ABILITY_CUSTOM_FIRST" and aid >= 0
    )
    # Create parent directory before streaming sorted rows.
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="\n") as f:
        for aid, sym in rows:
            f.write(f"{aid}\t{sym}\n")
    # Return exact emitted line count for summary logging.
    return len(rows)


def write_ability_descs_ja_tsv(src_path: Path, dst_path: Path, ability_ids: dict[str, int]) -> int:
    """Merge base vanilla Japanese ability descriptions with compiled custom ability overrides.

    Args:
      src_path: Source TSV path containing vanilla `<id>\\t<utf8 desc>` rows.
      dst_path: Destination TSV path inside the generated assets directory.
      ability_ids: Mapping of compiled C enum symbol names -> numeric ability IDs.
    Returns:
      Total number of ability description rows written to `dst_path`.
    Preconditions:
      `src_path` exists and is UTF-8 encoded; `ability_ids` was parsed from `constants/abilities.h`.
    Postconditions:
      Writes UTF-8 LF-terminated `<id>\\t<utf8 desc>` lines sorted by integer ID via `write_tsv`
      without mutating `src_path`.
    Edge cases:
      Blank lines in `src_path` are skipped. Custom symbols absent from `ability_ids`
      (e.g. when `CUSTOM_ABILITIES == 0`) or with negative IDs are omitted automatically.
    """
    descs: dict[int, str] = {}
    # Load vanilla ID-keyed Japanese descriptions from the checked-in source TSV.
    for raw_line in src_path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        # Skip blank lines.
        if not line:
            continue
        id_str, sep, desc = line.partition("\t")
        # Ignore malformed rows missing a tab delimiter.
        if not sep:
            continue
        try:
            aid = int(id_str)
        except ValueError:
            # Skip non-numeric lines if any appear.
            continue
        if aid >= 0 and desc.strip():
            descs[aid] = desc.strip()

    # Merge symbol-keyed custom descriptions using compiled IDs so upstream enum shifts stay safe.
    for sym, desc in CUSTOM_ABILITY_DESC_JA_OVERRIDES.items():
        aid = ability_ids.get(sym)
        # Omit custom entries compiled out of the target ROM headers.
        if aid is None or aid < 0:
            continue
        descs[aid] = desc

    # Emit sorted UTF-8 LF-terminated TSV and return exact row count.
    write_tsv(dst_path, descs)
    return len(descs)


def sync_balance_tsvs(emerald: Path, out_dir: Path) -> dict[str, int]:
    """Export normalized balance override TSVs from emerald's gen_balance.py into out_dir.

    Args:
      emerald: Path to the emerald-poketopia checkout root (never mutated).
      out_dir: Destination asset directory receiving the 4 normalized balance TSVs.
    Returns:
      Dictionary with data row counts for keys `species`, `items`, `moves`, and `bonus`.
    Preconditions:
      If `tools/custom_balance/gen_balance.py` exists under `emerald`, it must support
      `--repo-root`, `--output`, and `--out-tsv-dir`.
    Postconditions:
      Redirects `--output` to a temporary directory so no generated C header is written
      into either repository; writes balance_species/items/moves.tsv and bonus_moves.tsv.
    Edge cases:
      Returns all-zero counts when `gen_balance.py` is absent; propagates subprocess errors
      via `check=True` if validation or export fails.
    """
    counts = {"species": 0, "items": 0, "moves": 0, "champions_moves": 0, "bonus": 0}
    balance_gen = emerald / "tools" / "custom_balance" / "gen_balance.py"
    # Gracefully skip when targeting a ROM checkout without balance tooling.
    if not balance_gen.is_file():
        return counts

    # Redirect --output to a temp path so gen_balance.py never writes a ROM header into either repo.
    out_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp_dir:
        subprocess.run(
            [
                sys.executable,
                str(balance_gen),
                "--repo-root",
                str(emerald),
                "--output",
                str(Path(tmp_dir) / "generated_balance.h"),
                "--out-tsv-dir",
                str(out_dir),
            ],
            check=True,
        )

    # Count non-empty data rows (excluding the single header row) for build summary logging.
    for key, fname in (
        ("species", "balance_species.tsv"),
        ("items", "balance_items.tsv"),
        ("moves", "balance_moves.tsv"),
        ("champions_moves", "champions_moves.tsv"),
        ("bonus", "bonus_moves.tsv"),
    ):
        tsv_path = out_dir / fname
        if tsv_path.is_file():
            with tsv_path.open("r", encoding="utf-8") as f:
                counts[key] = max(0, sum(1 for line in f if line.strip()) - 1)
    # Return per-table exported row counts.
    return counts


def sync_passive_tsv(emerald: Path, out_dir: Path) -> int:
    """Export normalized passive_abilities.tsv from emerald's gen_passive.py into out_dir.

    Args:
      emerald: Path to the emerald-poketopia checkout root (never mutated).
      out_dir: Destination asset directory receiving passive_abilities.tsv.
    Returns:
      Number of non-empty species data rows written (excluding the header), or 0 if
      gen_passive.py is not present in emerald.
    Preconditions:
      If `tools/custom_passive/gen_passive.py` exists under `emerald`, it must accept
      `--repo-root`, `--output`, and `--out-tsv`.
    Postconditions:
      Redirects `--output` into a TemporaryDirectory so generated_passive.h is never
      created or modified inside either repository; writes `out_dir/passive_abilities.tsv`.
    Edge cases:
      Returns 0 cleanly when gen_passive.py is absent; propagates CalledProcessError
      via `check=True` if passive table generation or validation fails.
    """
    passive_gen = emerald / "tools" / "custom_passive" / "gen_passive.py"
    # Gracefully skip when targeting a ROM checkout without passive ability tooling.
    if not passive_gen.is_file():
        return 0

    # Redirect --output to a temp file so gen_passive.py never writes a ROM header into either repo.
    out_dir.mkdir(parents=True, exist_ok=True)
    tsv_path = out_dir / "passive_abilities.tsv"
    with tempfile.TemporaryDirectory() as tmp_dir:
        subprocess.run(
            [
                sys.executable,
                str(passive_gen),
                "--repo-root",
                str(emerald),
                "--output",
                str(Path(tmp_dir) / "generated_passive.h"),
                "--out-tsv",
                str(tsv_path),
            ],
            check=True,
        )

    # Count non-empty data rows (excluding the single header line) for summary logging.
    row_count = 0
    if tsv_path.is_file():
        with tsv_path.open("r", encoding="utf-8") as f:
            row_count = max(0, sum(1 for line in f if line.strip()) - 1)
    # Return exact exported species row count.
    return row_count


OPTIONAL_BATTLE_WEIGHT_PROFILES = (
    "battle_weights_singles_passive.tsv",
    "battle_weights_doubles_passive.tsv",
    "battle_weights_singles_balance.tsv",
    "battle_weights_doubles_balance.tsv",
    "battle_weights_singles_full.tsv",
    "battle_weights_doubles_full.tsv",
)


def copy_optional_battle_weight_profiles(src_assets_dir: Path, out_dir: Path) -> int:
    """Copy any optional mode-specific battle weight profile TSVs when present.

    Missing optional override files are normal and skipped silently so builds
    without tuned passive/balance/full profiles rely on runtime fallback.
    """
    copied = 0
    for fname in OPTIONAL_BATTLE_WEIGHT_PROFILES:
        src_path = src_assets_dir / fname
        if src_path.is_file():
            shutil.copy2(src_path, out_dir / fname)
            copied += 1
    return copied


def main() -> int:
    repo_root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description="Generate Poketopia 720x480 HD UI asset pack & Japanese name tables.")
    parser.add_argument("--emerald-root", type=Path, default=repo_root.parent / "emerald-poketopia")
    parser.add_argument("--out-dir", type=Path, default=repo_root / "build" / "poketopia_assets")
    parser.add_argument("--pokeapi-cache", type=Path, default=Path(__file__).resolve().parent / "pokeapi_cache")
    args = parser.parse_args()

    emerald = args.emerald_root.resolve()
    out_dir = args.out_dir.resolve()
    cpp = find_cpp()

    print(f"[1/6] Checking PokeAPI Japanese CSV cache in {args.pokeapi_cache}...", flush=True)
    ensure_pokeapi_csvs(args.pokeapi_cache)
    species_dex_ja = load_pokeapi_species_ja(args.pokeapi_cache / "pokemon_species_names.csv")
    move_en_ja = load_pokeapi_en_to_ja(args.pokeapi_cache / "move_names.csv", "move_id")
    ability_en_ja = load_pokeapi_en_to_ja(args.pokeapi_cache / "ability_names.csv", "ability_id")
    item_en_ja = load_pokeapi_en_to_ja(args.pokeapi_cache / "item_names.csv", "item_id")

    print("[2/6] Resolving exact compiled enum IDs via C preprocessor...", flush=True)
    enum_src = """
    #include "constants/species.h"
    #include "constants/pokedex.h"
    #include "constants/items.h"
    #include "constants/abilities.h"
    #include "constants/moves.h"
    #include "constants/pokemon.h"
    """
    enum_pp = run_cpp(cpp, emerald, enum_src)
    species_ids = parse_enum_values(enum_pp, "SPECIES_")
    natdex_ids = parse_enum_values(enum_pp, "NATIONAL_DEX_")
    item_ids = parse_enum_values(enum_pp, "ITEM_")
    ability_ids = parse_enum_values(enum_pp, "ABILITY_")
    move_ids = parse_enum_values(enum_pp, "MOVE_")
    type_ids = parse_enum_values(enum_pp, "TYPE_")
    category_ids = parse_enum_values(enum_pp, "DAMAGE_CATEGORY_")
    print(f"      enums: species={len(species_ids)} natdex={len(natdex_ids)} items={len(item_ids)} abilities={len(ability_ids)} moves={len(move_ids)}", flush=True)

    print("[3/6] Mapping graphics symbols (pokemon + items)...", flush=True)
    gfx_defs = [
        "-DINCGFX_U8(p,...)=__GFX__(p)",
        "-DINCGFX_U16(p,...)=__GFX__(p)",
        "-DINCGFX_U32(p,...)=__GFX__(p)",
        "-DINCGFX_COMP(p,...)=__GFX__(p)",
        "-DINCBIN_U8(p,...)=__GFX__(p)",
        "-DINCBIN_U16(p,...)=__GFX__(p)",
        "-DINCBIN_U32(p,...)=__GFX__(p)",
    ]
    gfx_pp = run_cpp(cpp, emerald, """
    #include "config/general.h"
    #include "config/overworld.h"
    #include "config/pokemon.h"
    #include "config/item.h"
    #include "constants/pokemon.h"
    #include "constants/species.h"
    #include "data/graphics/pokemon.h"
    #include "data/graphics/items.h"
    """, extra_defs=gfx_defs)
    gfx_map = parse_gfx_symbol_map(gfx_pp)
    print(f"      graphics symbols mapped: {len(gfx_map)}", flush=True)

    # Load shared GBA party icon palettes pal0..pal5.
    icon_pals: dict[int, list[tuple[int, int, int]]] = {}
    for idx in range(6):
        pal = parse_jasc_pal(emerald / "graphics" / "pokemon" / "icon_palettes" / f"pal{idx}.pal")
        if pal:
            icon_pals[idx] = pal

    print("[4/6] Expanding gSpeciesInfo & exporting 32x32 icons + 64x64 front sprites...", flush=True)
    str_defs = [
        "-D_(x)=__STR__(x)",
        "-DCOMPOUND_STRING(x)=__STR__(x)",
        "-DITEM_NAME(x)=__STR__(x)",
    ]
    species_pp = run_cpp(cpp, emerald, """
    #include "config/general.h"
    #include "config/pokemon.h"
    #include "config/battle.h"
    #include "config/overworld.h"
    #include "constants/global.h"
    #include "constants/pokemon.h"
    #include "constants/species.h"
    #include "constants/pokedex.h"
    #include "constants/items.h"
    #include "constants/moves.h"
    #include "constants/abilities.h"
    #include "constants/cries.h"
    #include "data/pokemon/species_info.h"
    """, extra_defs=str_defs)
    species_entries = extract_designated_entries(species_pp, "SPECIES_")

    species_names_out: dict[int, str] = {0: "---"}
    icons_ok = 0
    fronts_ok = 0
    for enum_name, block in species_entries:
        sid = species_ids.get(enum_name)
        if sid is None or sid == 0:
            continue
        nat_ident = parse_field_ident(block, "natDexNum")
        nat_num = natdex_ids.get(nat_ident) if nat_ident else None
        en_name = parse_field_str(block, "speciesName")
        species_names_out[sid] = format_species_ja(enum_name, nat_num, en_name, species_dex_ja)

        icon_sym = parse_field_ident(block, "iconSprite")
        icon_pal_idx = parse_field_int(block, "iconPalIndex")
        if icon_sym and icon_sym in gfx_map:
            src = emerald / gfx_map[icon_sym]
            pal = icon_pals.get(icon_pal_idx) if icon_pal_idx is not None else None
            if export_gba_sprite(src, out_dir / "icons" / f"{sid}.png", (0, 0, 32, 32), pal_colors=pal):
                icons_ok += 1

        front_sym = parse_field_ident(block, "frontPic")
        pal_sym = parse_field_ident(block, "palette")
        if front_sym and front_sym in gfx_map:
            src = emerald / gfx_map[front_sym]
            pal = parse_jasc_pal(emerald / gfx_map[pal_sym]) if (pal_sym and pal_sym in gfx_map) else None
            if enum_name == "SPECIES_SPINDA":
                ok = export_spinda_official_front(emerald, src, out_dir / "fronts" / f"{sid}.png", pal_colors=pal)
            else:
                ok = export_gba_sprite(src, out_dir / "fronts" / f"{sid}.png", (0, 0, 64, 64), pal_colors=pal)
            if ok:
                fronts_ok += 1

    print(f"      species names={len(species_names_out)}, icons={icons_ok}, fronts={fronts_ok}", flush=True)

    print("[5/6] Expanding gItemsInfo, gAbilitiesInfo, gMovesInfo & exporting 72x72 xBRZ item icons...", flush=True)
    items_pp = run_cpp(cpp, emerald, """
    #include "config/general.h"
    #include "config/item.h"
    #include "config/battle.h"
    #include "config/pokemon.h"
    #include "constants/items.h"
    #include "constants/item.h"
    #include "constants/hold_effects.h"
    #include "constants/battle.h"
    #include "constants/pokemon.h"
    #include "data/items.h"
    """, extra_defs=str_defs)
    item_entries = extract_designated_entries(items_pp, "ITEM_")

    item_names_out: dict[int, str] = {0: "なし"}
    items_ok = 0
    for enum_name, block in item_entries:
        iid = item_ids.get(enum_name)
        if iid is None:
            continue
        en_name = parse_field_str(block, "name")
        item_names_out[iid] = translate_item_ja(enum_name, en_name, item_en_ja)
        if iid == 0:
            continue
        pic_sym = parse_field_ident(block, "iconPic")
        pal_sym = parse_field_ident(block, "iconPalette")
        if pic_sym and pic_sym in gfx_map:
            src = emerald / gfx_map[pic_sym]
            pal = parse_jasc_pal(emerald / gfx_map[pal_sym]) if (pal_sym and pal_sym in gfx_map) else None
            if export_gba_sprite(src, out_dir / "items" / f"{iid}.png", (0, 0, 24, 24), pal_colors=pal, upscale_xbrz_3x=True):
                items_ok += 1

    abilities_pp = run_cpp(cpp, emerald, """
    #include "config/general.h"
    #include "config/battle.h"
    #include "constants/abilities.h"
    #include "data/abilities.h"
    """, extra_defs=str_defs)
    ability_entries = extract_designated_entries(abilities_pp, "ABILITY_")
    ability_names_out: dict[int, str] = {0: "---"}
    for enum_name, block in ability_entries:
        aid = ability_ids.get(enum_name)
        if aid is None:
            continue
        en_name = parse_field_str(block, "name")
        if enum_name in CUSTOM_ABILITY_JA_OVERRIDES:
            ability_names_out[aid] = CUSTOM_ABILITY_JA_OVERRIDES[enum_name]
        else:
            ability_names_out[aid] = (
                ability_en_ja.get(normalize_en_key(en_name))
                or ability_en_ja.get(normalize_en_key(enum_name.removeprefix("ABILITY_")))
                or en_name
                or enum_name
            )

    moves_pp = run_cpp(cpp, emerald, """
    #include "config/general.h"
    #include "config/battle.h"
    #include "config/pokemon.h"
    #include "constants/moves.h"
    #include "constants/battle.h"
    #include "constants/pokemon.h"
    #include "data/moves_info.h"
    """, extra_defs=str_defs)
    move_entries = extract_designated_entries(moves_pp, "MOVE_")
    move_names_out: dict[int, str] = {0: "---"}
    move_meta_out: dict[int, str] = {}
    move_detail_out: dict[int, tuple[str, ...]] = {}
    meta_env = {**type_ids, **category_ids}
    eval_detail = lambda expr: eval_c_expr(expr, meta_env)
    for enum_name, block in move_entries:
        mid = move_ids.get(enum_name)
        if mid is None:
            continue
        meta_vals = []
        for field in ("type", "category", "power"):
            fm = re.search(rf"\.{field}\s*=\s*([^,\n]+)", block)
            try:
                meta_vals.append(eval_c_expr(fm.group(1), meta_env) if fm else 0)
            except Exception:
                meta_vals.append(0)
        move_meta_out[mid] = "\t".join(str(v) for v in meta_vals)
        t_ja, c_code, tags_s, eff_ja, notes_s = build_move_detail_row(enum_name, block, eval_detail)
        move_detail_out[mid] = (t_ja, str(c_code), tags_s, eff_ja, notes_s)
        en_name = parse_field_str(block, "name")
        if enum_name in CUSTOM_MOVE_JA_OVERRIDES:
            move_names_out[mid] = CUSTOM_MOVE_JA_OVERRIDES[enum_name]
        else:
            move_names_out[mid] = (
                move_en_ja.get(normalize_en_key(en_name))
                or move_en_ja.get(normalize_en_key(enum_name.removeprefix("MOVE_")))
                or en_name
                or enum_name
            )

    # Export 8x8 held item indicator icon.
    hold_src = emerald / "graphics" / "party_menu" / "hold_icons.png"
    export_gba_sprite(hold_src, out_dir / "hold_icon.png", (0, 0, 8, 8))

    # Export 16x16 closed Poke Ball sprites indexed by enum PokeBall (0..27).
    ball_names = [
        "strange", "poke", "great", "ultra", "master", "premier", "heal",
        "net", "nest", "dive", "dusk", "timer", "quick", "repeat",
        "luxury", "level", "lure", "moon", "friend", "love", "fast",
        "heavy", "dream", "safari", "sport", "park", "beast", "cherish",
    ]
    balls_ok = 0
    for bid, bname in enumerate(ball_names):
        bsrc = emerald / "graphics" / "balls" / f"{bname}.png"
        if export_gba_sprite(bsrc, out_dir / "balls" / f"{bid}.png", (0, 0, 16, 16)):
            balls_ok += 1

    # Sync authored Stadium UI sprites from tools/poketopia_assets/ui/ into out_dir/ui/.
    ui_src_dir = Path(__file__).resolve().parent / "ui"
    ui_copied = 0
    if ui_src_dir.is_dir():
        ui_dst_dir = out_dir / "ui"
        ui_dst_dir.mkdir(parents=True, exist_ok=True)
        for png in sorted(ui_src_dir.glob("*.png")):
            shutil.copy2(png, ui_dst_dir / png.name)
            ui_copied += 1

    print("[6/6] Writing UTF-8 TSV Japanese name tables & AI selection metadata...", flush=True)
    write_tsv(out_dir / "names_species.tsv", species_names_out)
    write_tsv(out_dir / "names_items.tsv", item_names_out)
    item_detail_out = build_item_detail_rows(emerald, item_ids, species_ids, species_names_out)
    write_multi_tsv(out_dir / "items_detail.tsv", item_detail_out)
    write_tsv(out_dir / "names_abilities.tsv", ability_names_out)
    ability_sym_rows = write_ability_symbols_tsv(out_dir / "abilities_symbols.tsv", ability_ids)
    write_tsv(out_dir / "names_moves.tsv", move_names_out)
    write_tsv(out_dir / "moves_meta.tsv", move_meta_out)
    write_multi_tsv(out_dir / "moves_detail.tsv", move_detail_out)
    champions_move_detail_out = build_champions_move_detail_rows(move_detail_out, move_ids)
    write_multi_tsv(out_dir / "champions_moves_detail.tsv", champions_move_detail_out)
    quest_gen = emerald / "tools" / "custom_quest" / "gen_quests_tsv.py"
    if quest_gen.is_file():
        subprocess.run(
            [sys.executable, str(quest_gen), "--check", "--out", str(out_dir / "quests_ja.tsv")],
            check=True,
        )
    species_rank_rows = 0
    rank_gen = emerald / "tools" / "custom_species_rank" / "gen_species_rank.py"
    if rank_gen.is_file():
        rank_tsv = out_dir / "species_rank.tsv"
        # Redirect --output to a temp path so gen_species_rank.py never writes a ROM header into either repo.
        with tempfile.TemporaryDirectory() as tmp_dir:
            subprocess.run(
                [
                    sys.executable,
                    str(rank_gen),
                    "--repo-root",
                    str(emerald),
                    "--output",
                    str(Path(tmp_dir) / "generated_species_rank.h"),
                    "--out-tsv",
                    str(rank_tsv),
                ],
                check=True,
            )
        if rank_tsv.is_file():
            with rank_tsv.open("r", encoding="utf-8") as f:
                species_rank_rows = max(0, sum(1 for line in f if line.strip()) - 1)
    balance_counts = sync_balance_tsvs(emerald, out_dir)
    passive_rows = sync_passive_tsv(emerald, out_dir)
    bstr_src = Path(__file__).resolve().parent / "battle_strings_ja.tsv"
    bstr_ver = Path(__file__).resolve().parent / "verify_battle_strings_ja.py"
    if bstr_src.is_file():
        if bstr_ver.is_file():
            subprocess.run([sys.executable, str(bstr_ver), str(bstr_src)], check=True)
        shutil.copy2(bstr_src, out_dir / "battle_strings_ja.tsv")
    abdesc_rows = 0
    abdesc_src = Path(__file__).resolve().parent / "abilities_desc_ja.tsv"
    if abdesc_src.is_file():
        abdesc_rows = write_ability_descs_ja_tsv(abdesc_src, out_dir / "abilities_desc_ja.tsv", ability_ids)
    ai_counts = generate_ai_metadata(emerald, out_dir, Path(__file__).resolve().parent)
    battle_ai_counts = generate_ai_battle_metadata(emerald, out_dir, Path(__file__).resolve().parent)
    opt_weights_copied = copy_optional_battle_weight_profiles(Path(__file__).resolve().parent, out_dir)
    del opt_weights_copied

    print(
        f"DONE -> {out_dir}\n"
        f"  species:   {len(species_names_out)} names, {icons_ok} icons (32x32), {fronts_ok} fronts (64x64)\n"
        f"  items:     {len(item_names_out)} names, {len(item_detail_out)} details, {items_ok} icons (72x72 xBRZ 3x)\n"
        f"  balls:     {balls_ok} sprites (16x16)\n"
        f"  abilities: {len(ability_names_out)} names, {abdesc_rows} descs, {ability_sym_rows} symbols\n"
        f"  moves:     {len(move_names_out)} names, {len(champions_move_detail_out)} champions detail overrides\n"
        f"  species_rank: {species_rank_rows} rows\n"
        f"  balance:   species={balance_counts['species']} items={balance_counts['items']} "
        f"moves={balance_counts['moves']} bonus={balance_counts['bonus']}\n"
        f"  passive:   {passive_rows} rows\n"
        f"  ui_pngs:   {ui_copied} files\n"
        f"  ai_meta:   species={ai_counts['species_ai']} moves={ai_counts['moves_ai']} "
        f"abilities={ai_counts['abilities_ai']} items={ai_counts['items_ai']} overrides={ai_counts['meta_overrides']}\n"
        f"  ai_battle: npc_sets={battle_ai_counts['npc_sets']} "
        f"pools={battle_ai_counts['npc_pools_active']}/{battle_ai_counts['npc_pools_active'] + battle_ai_counts['npc_pools_skipped']} "
        f"overlays={battle_ai_counts['npc_overlays_applied']} "
        f"(stacked={battle_ai_counts['npc_overlays_stacked']}) "
        f"archetypes={battle_ai_counts['archetypes']} (species={battle_ai_counts['archetype_species']}, "
        f"mode_gated={battle_ai_counts['archetypes_mode_gated']}) "
        f"combos={battle_ai_counts['partner_combos']} "
        f"builds={battle_ai_counts['species_build_rows']} (species={battle_ai_counts['species_covered']}) "
        f"bonus_moves={battle_ai_counts['bonus_moves_rows']} "
        f"weights={battle_ai_counts['battle_weights']}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
