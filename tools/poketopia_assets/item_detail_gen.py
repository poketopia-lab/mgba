#!/usr/bin/env python3
"""Generate Japanese held-item detail descriptions (items_detail.tsv) for Poketopia HD UI.

Output TSV schema (`items_detail.tsv`, UTF-8, LF, 4 columns):
  <item_id>\t<vanilla_desc_ja>\t<balance_desc_ja>\t<balance_diff_ja>

- Covers all 353 competitive battle items in `tools/custom_item_rank/item_rank.tsv`
  plus standard non-battle held items (Smoke Ball, Everstone, Power items, etc.)
  so `HPTI` (Summary), BP Exchange, and the shared held-item screen never display
  blank descriptions for any equippable item.
- All 33 Balance Mode item overrides from `tools/custom_balance/item_overrides.tsv`
  receive explicit Balance Mode effective descriptions and concise diff strings
  shown only when `POKE_BALANCE_MASK_ITEMS` (SaveBlock3 bit 26) is ON.
"""

from __future__ import annotations

import re
from pathlib import Path

TYPE_JA: dict[str, str] = {
    "TYPE_NORMAL": "ノーマル",
    "TYPE_FIGHTING": "かくとう",
    "TYPE_FLYING": "ひこう",
    "TYPE_POISON": "どく",
    "TYPE_GROUND": "じめん",
    "TYPE_ROCK": "いわ",
    "TYPE_BUG": "むし",
    "TYPE_GHOST": "ゴースト",
    "TYPE_STEEL": "はがね",
    "TYPE_FIRE": "ほのお",
    "TYPE_WATER": "みず",
    "TYPE_GRASS": "くさ",
    "TYPE_ELECTRIC": "でんき",
    "TYPE_PSYCHIC": "エスパー",
    "TYPE_ICE": "こおり",
    "TYPE_DRAGON": "ドラゴン",
    "TYPE_DARK": "あく",
    "TYPE_FAIRY": "フェアリー",
}

CONFUSE_FLAVOR_JA: dict[str, str] = {
    "FLAVOR_SPICY": "からい味（攻撃▼性格）",
    "FLAVOR_DRY": "しぶい味（特攻▼性格）",
    "FLAVOR_SWEET": "あまい味（素早▼性格）",
    "FLAVOR_BITTER": "にがい味（特防▼性格）",
    "FLAVOR_SOUR": "すっぱい味（防御▼性格）",
}

TERRAIN_SEED_JA: dict[str, tuple[str, str]] = {
    "ITEM_ELECTRIC_SEED": ("エレキフィールド", "防御"),
    "ITEM_GRASSY_SEED": ("グラスフィールド", "防御"),
    "ITEM_MISTY_SEED": ("ミストフィールド", "特防"),
    "ITEM_PSYCHIC_SEED": ("サイコフィールド", "特防"),
}

OGERPON_MASK_JA: dict[str, tuple[str, str, str]] = {
    "ITEM_WELLSPRING_MASK": ("いどのめん", "みず", "ちょすい"),
    "ITEM_HEARTHFLAME_MASK": ("かまどのめん", "ほのお", "かたやぶり"),
    "ITEM_CORNERSTONE_MASK": ("いしずえのめん", "いわ", "がんじょう"),
}

SIGNATURE_Z_JA: dict[str, str] = {
    "ITEM_PIKANIUM_Z": "ピカチュウの「ボルテッカー」を専用Zワザ「ひっさつのピカチュート」にする。",
    "ITEM_EEVIUM_Z": "イーブイの「とっておき」を専用Zワザ「ナインエボルブースト」にする。",
    "ITEM_SNORLIUM_Z": "カビゴンの「ギガインパクト」を専用Zワザ「ほんきをだす こうげき」にする。",
    "ITEM_MEWNIUM_Z": "ミュウの「サイコキネシス」を専用Zワザ「オリジンズスーパーノヴァ」にする。",
    "ITEM_DECIDIUM_Z": "ジュナイパーの「かげぬい」を専用Zワザ「シャドーアローズストライク」にする。",
    "ITEM_INCINIUM_Z": "ガオガエンの「DDラリアット」を専用Zワザ「ハイパーダーククラッシャー」にする。",
    "ITEM_PRIMARIUM_Z": "アシレーヌの「うたかたのアリア」を専用Zワザ「わだつみのシンフォニア」にする。",
    "ITEM_LYCANIUM_Z": "ルガルガンの「ストーンエッジ」を専用Zワザ「ラジアルエッジストーム」にする。",
    "ITEM_MIMIKIUM_Z": "ミミッキュの「じゃれつく」を専用Zワザ「ぽかぼかフレンドタイム」にする。",
    "ITEM_KOMMONIUM_Z": "ジャラランガの「スケイルノイズ」を専用Zワザ「ブレイジングソウルビート」にする。",
    "ITEM_TAPUNIUM_Z": "カプ系の「しぜんのいかり」を専用Zワザ「ガーディアン・デ・アローラ」にする。",
    "ITEM_SOLGANIUM_Z": "ソルガレオ・日食ネクロズマの「メテオドライブ」を専用Zワザ「サンシャインスマッシャー」にする。",
    "ITEM_LUNALIUM_Z": "ルナアーラ・月食ネクロズマの「シャドーレイ」を専用Zワザ「ムーンライトブラスター」にする。",
    "ITEM_MARSHADIUM_Z": "マーシャドーの「シャドースチール」を専用Zワザ「しちせいだっこんたい」にする。",
    "ITEM_ALORAICHIUM_Z": "アローラライチュウの「10まんボルト」を専用Zワザ「ライトニングサーフライド」にする。",
    "ITEM_PIKASHUNIUM_Z": "サトシのピカチュウの「10まんボルト」を専用Zワザ「1000まんボルト」にする。",
    "ITEM_ULTRANECROZIUM_Z": "日食・月食ネクロズマをウルトラバーストさせ、「フォトンゲイザー」を専用Zワザにする。",
}

# Exact vanilla battle descriptions keyed by ITEM_* enum symbol.
EXPLICIT_ITEM_VANILLA_JA: dict[str, str] = {
    "ITEM_ABILITY_SHIELD": "相手の技や特性によって自分の特性を変えられたり消されたりしなくなる。",
    "ITEM_ABSORB_BULB": "みずタイプの技を受けると特攻が1段階上がる（1回消費）。",
    "ITEM_ADAMANT_ORB": "ディアルガに持たせるとドラゴン・はがねタイプの技の威力が1.2倍になる。",
    "ITEM_ADAMANT_CRYSTAL": "ディアルガをオリジンフォルムに変え、ドラゴン・はがね技の威力を1.2倍にする。",
    "ITEM_ADRENALINE_ORB": "特性「いかく」を受けたとき素早さが1段階上がる（1回消費）。",
    "ITEM_AIR_BALLOON": "宙に浮いてじめんタイプの技を無効化する。攻撃を受けると割れてなくなる。",
    "ITEM_ASSAULT_VEST": "特防が1.5倍になるが、変化技を出せなくなる。",
    "ITEM_BERSERK_GENE": "場に出たとき攻撃が2段階上がるが、永続するこんらん状態になる（1回消費）。",
    "ITEM_BIG_ROOT": "HPを吸収する技や「やどりぎのタネ」「アクアリング」の回復量が1.3倍になる。",
    "ITEM_BINDING_BAND": "「まきつく」などのバインド状態のターン終了ダメージが最大HPの1/8から1/6に増える。",
    "ITEM_BLACK_SLUDGE": "どくタイプなら毎ターン最大HPの1/16回復。それ以外のタイプは1/8ダメージを受ける。",
    "ITEM_BLUNDER_POLICY": "命中判定で自分の技が外れたとき、素早さが2段階上がる（1回消費）。",
    "ITEM_BOOSTER_ENERGY": "こだいかっせい・クォークチャージを天候やフィールドなしで発動させる（1回消費）。",
    "ITEM_CELL_BATTERY": "でんきタイプの技を受けると攻撃が1段階上がる（1回消費）。",
    "ITEM_CHOICE_BAND": "攻撃が1.5倍になるが、場にいるあいだ最初に出した技しか選べなくなる。",
    "ITEM_CHOICE_SCARF": "素早さが1.5倍になるが、場にいるあいだ最初に出した技しか選べなくなる。",
    "ITEM_CHOICE_SPECS": "特攻が1.5倍になるが、場にいるあいだ最初に出した技しか選べなくなる。",
    "ITEM_CLEAR_AMULET": "相手の技や特性によって自分の能力ランクを下げられなくなる。",
    "ITEM_COVERT_CLOAK": "相手の攻撃技による追加効果を受けなくなる。",
    "ITEM_DAMP_ROCK": "自分の技や特性で起こした天候「あめ」の持続を5ターンから8ターンに延ばす。",
    "ITEM_DEEP_SEA_SCALE": "パールルに持たせると特防が2倍になる。",
    "ITEM_DEEP_SEA_TOOTH": "パールルに持たせると特攻が2倍になる。",
    "ITEM_DESTINY_KNOT": "自分がメロメロ状態になったとき、相手も同じメロメロ状態にする。",
    "ITEM_EJECT_BUTTON": "攻撃技のダメージを受けると消費して控えのポケモンと強制交代する。",
    "ITEM_EJECT_PACK": "自分の能力ランクが下がったとき消費して控えのポケモンと交代する。",
    "ITEM_BRIGHT_POWDER": "相手の技の命中率を0.9倍にする（回避率アップ）。",
    "ITEM_LAX_INCENSE": "相手の技の命中率を0.9倍にする（ひかりのこなと同等）。",
    "ITEM_EVIOLITE": "まだ進化できるポケモンに持たせると防御と特防が1.5倍になる。",
    "ITEM_EXPERT_BELT": "効果抜群の技を出したとき、威力が1.2倍になる。",
    "ITEM_FLAME_ORB": "ターン終了時に自分をやけど状態にする。",
    "ITEM_KINGS_ROCK": "ひるみ効果のない攻撃技で相手を10%の確率でひるませる。",
    "ITEM_RAZOR_FANG": "ひるみ効果のない攻撃技で相手を10%の確率でひるませる（おうじゃのしるしと同等）。",
    "ITEM_FLOAT_STONE": "持たせたポケモンの重さが半分になる。",
    "ITEM_FOCUS_BAND": "ひんしになるダメージを受けても10%の確率でHP1で耐える。",
    "ITEM_FOCUS_SASH": "HP満タンのとき一撃で倒されずHP1で耐える（1回消費）。",
    "ITEM_GRIP_CLAW": "「まきつく」などのバインド状態の持続ターンが必ず7ターンになる。",
    "ITEM_GRISEOUS_ORB": "ギラティナに持たせるとドラゴン・ゴーストタイプの技の威力が1.2倍になる。",
    "ITEM_GRISEOUS_CORE": "ギラティナをオリジンフォルムに変え、ドラゴン・ゴースト技の威力を1.2倍にする。",
    "ITEM_HEAT_ROCK": "自分の技や特性で起こした天候「にほんばれ」の持続を5ターンから8ターンに延ばす。",
    "ITEM_HEAVY_DUTY_BOOTS": "場に出たとき「ステルスロック」や「まきびし」などの設置技の効果を受けない。",
    "ITEM_ICY_ROCK": "自分の技や特性で起こした天候「ゆき」の持続を5ターンから8ターンに延ばす。",
    "ITEM_IRON_BALL": "素早さが半分になり、ひこうタイプや「ふゆう」でもじめん技が当たるようになる。",
    "ITEM_FULL_INCENSE": "同じ優先度の技では必ず後攻になる（こうこうのしっぽと同等）。",
    "ITEM_LAGGING_TAIL": "同じ優先度の技では必ず後攻になる。",
    "ITEM_LEEK": "カモネギ（原種・ガラル）・ネギガナイトに持たせると急所ランクが+2される。",
    "ITEM_LEFTOVERS": "毎ターン終了時に最大HPの1/16を回復する。",
    "ITEM_LIFE_ORB": "攻撃技の威力が1.3倍になるが、攻撃が当たるたびに最大HPの1/10の反動を受ける。",
    "ITEM_LIGHT_BALL": "ピカチュウに持たせると攻撃と特攻が2倍になる。",
    "ITEM_LIGHT_CLAY": "「リフレクター」「ひかりのかべ」「オーロラベール」の持続を5ターンから8ターンに延ばす。",
    "ITEM_LOADED_DICE": "2〜5回連続攻撃技が4〜5回当たるようになり、「トリプルアクセル」等の命中判定も有利になる。",
    "ITEM_LUCKY_PUNCH": "ラッキーに持たせると急所ランクが+2される。",
    "ITEM_LUMINOUS_MOSS": "みずタイプの技を受けると特防が1段階上がる（1回消費）。",
    "ITEM_LUSTROUS_ORB": "パルキアに持たせるとドラゴン・みずタイプの技の威力が1.2倍になる。",
    "ITEM_LUSTROUS_GLOBE": "パルキアをオリジンフォルムに変え、ドラゴン・みず技の威力を1.2倍にする。",
    "ITEM_MENTAL_HERB": "「アンコール」「ちょうはつ」「いちゃもん」「かなしばり」「かいふくふうじ」「メロメロ」を解除する（1回消費）。",
    "ITEM_METAL_POWDER": "変身していないメタモンの防御が2倍になる。",
    "ITEM_METRONOME": "同じ技を連続で出すたび威力が+20%ずつ上がり、最大2.0倍になる。",
    "ITEM_MIRROR_HERB": "相手が能力ランクを上げたとき、自分も同じ上昇をコピーする（1回消費）。",
    "ITEM_MUSCLE_BAND": "物理技の威力が1.1倍になる。",
    "ITEM_POWER_HERB": "「ソーラービーム」など1ターン溜める技を溜めずにすぐ出せる（1回消費）。",
    "ITEM_RED_ORB": "グラードンに持たせると場に出たときゲンシカイキしてゲンシグラードンになる。",
    "ITEM_BLUE_ORB": "カイオーガに持たせると場に出たときゲンシカイキしてゲンシカイオーガになる。",
    "ITEM_PROTECTIVE_PADS": "直接攻撃技を出しても相手の接触効果（ゴツメ・さめはだ・せいでんき等）を受けない。",
    "ITEM_PUNCHING_GLOVE": "パンチ技の威力が1.1倍になり、パンチ技が非接触扱いになる。",
    "ITEM_QUICK_CLAW": "20%の確率で同じ優先度のなかで最初に行動できる。",
    "ITEM_QUICK_POWDER": "変身していないメタモンの素早さが2倍になる。",
    "ITEM_RED_CARD": "攻撃技のダメージを受けると消費して攻撃してきた相手を強制交代させる。",
    "ITEM_BERRY_JUICE": "HPが半分以下になったときHPを20回復する（1回消費）。",
    "ITEM_RING_TARGET": "タイプ相性で無効化される攻撃技を等倍で受けるようになる。",
    "ITEM_ROCKY_HELMET": "直接攻撃を受けたとき、攻撃した相手に最大HPの1/6のダメージを与える。",
    "ITEM_ROOM_SERVICE": "「トリックルーム」状態になると素早さが1段階下がる（1回消費）。",
    "ITEM_SAFETY_GOGGLES": "すなあらしダメージと「キノコのほうし」「いかりのこな」などの粉系技を無効化する。",
    "ITEM_SCOPE_LENS": "急所ランクが+1される。",
    "ITEM_RAZOR_CLAW": "急所ランクが+1される（ピントレンズと同等）。",
    "ITEM_SHED_SHELL": "「かげふみ」や「くろいまなざし」などの交代封じを無視して交代できる。",
    "ITEM_SHELL_BELL": "技で与えたダメージの1/8だけ自分のHPを回復する。",
    "ITEM_SMOOTH_ROCK": "自分の技や特性で起こした天候「すなあらし」の持続を5ターンから8ターンに延ばす。",
    "ITEM_SNOWBALL": "こおりタイプの技を受けると攻撃が1段階上がる（1回消費）。",
    "ITEM_SOUL_DEW": "ラティアス・ラティオスに持たせるとエスパー・ドラゴンタイプの技の威力が1.2倍になる。",
    "ITEM_STICKY_BARB": "毎ターン終了時に最大HPの1/8ダメージ。道具のない相手に直接攻撃されると相手へ移る。",
    "ITEM_TERRAIN_EXTENDER": "自分の技や特性で展開したフィールドの持続を5ターンから8ターンに延ばす。",
    "ITEM_THICK_CLUB": "カラカラ・ガラガラ（原種・アローラ）に持たせると攻撃が2倍になる。",
    "ITEM_THROAT_SPRAY": "音技を使ったあと特攻が1段階上がる（1回消費）。",
    "ITEM_TOXIC_ORB": "ターン終了時に自分をもうどく状態にする。",
    "ITEM_UTILITY_UMBRELLA": "「にほんばれ」「あめ」による技威力補正・命中変化・特性発動などの影響を受けない。",
    "ITEM_WEAKNESS_POLICY": "効果抜群の技を受けると攻撃と特攻が2段階上がる（1回消費）。",
    "ITEM_WHITE_HERB": "自分の能力ランクが下がったとき、下がった能力を元に戻す（1回消費）。",
    "ITEM_WIDE_LENS": "自分の技の命中率が1.1倍になる。",
    "ITEM_WISE_GLASSES": "特殊技の威力が1.1倍になる。",
    "ITEM_ZOOM_LENS": "相手より後に行動するとき、技の命中率が1.2倍になる。",
    "ITEM_RUSTED_SWORD": "ザシアンに持たせるとバトル中に「けんのおう」へフォルムチェンジし、アイアンヘッドがきょじゅうざんになる。",
    "ITEM_RUSTED_SHIELD": "ザマゼンタに持たせるとバトル中に「たてのおう」へフォルムチェンジし、アイアンヘッドがきょじゅうだんになる。",
    "ITEM_LEGEND_PLATE": "アルセウスに持たせると「さばきのつぶて」使用時に相手へ最も有効なタイプへ自動で変化する。",
    # Berries
    "ITEM_ORAN_BERRY": "HPが半分以下になったときHPを10回復する（1回消費）。",
    "ITEM_SITRUS_BERRY": "HPが半分以下になったとき最大HPの1/4を回復する（1回消費）。",
    "ITEM_LEPPA_BERRY": "技のPPが0になったときPPを10回復する（1回消費）。",
    "ITEM_CHERI_BERRY": "まひ状態になったとき自動で回復する（1回消費）。",
    "ITEM_CHESTO_BERRY": "ねむり状態になったとき自動で回復する（1回消費）。",
    "ITEM_PECHA_BERRY": "どく・もうどく状態になったとき自動で回復する（1回消費）。",
    "ITEM_RAWST_BERRY": "やけど状態になったとき自動で回復する（1回消費）。",
    "ITEM_ASPEAR_BERRY": "こおり・しもやけ状態になったとき自動で回復する（1回消費）。",
    "ITEM_PERSIM_BERRY": "こんらん状態になったとき自動で回復する（1回消費）。",
    "ITEM_LUM_BERRY": "すべての状態異常・こんらんを自動で回復する（1回消費）。",
    "ITEM_LIECHI_BERRY": "HPが1/4以下になると攻撃が1段階上がる（1回消費）。",
    "ITEM_GANLON_BERRY": "HPが1/4以下になると防御が1段階上がる（1回消費）。",
    "ITEM_SALAC_BERRY": "HPが1/4以下になると素早さが1段階上がる（1回消費）。",
    "ITEM_PETAYA_BERRY": "HPが1/4以下になると特攻が1段階上がる（1回消費）。",
    "ITEM_APICOT_BERRY": "HPが1/4以下になると特防が1段階上がる（1回消費）。",
    "ITEM_LANSAT_BERRY": "HPが1/4以下になると急所ランクが+2される（1回消費）。",
    "ITEM_STARF_BERRY": "HPが1/4以下になると攻撃〜素早さのいずれか1つが2段階上がる（1回消費）。",
    "ITEM_MICLE_BERRY": "HPが1/4以下になると次の技の命中率が1.2倍になる（1回消費）。",
    "ITEM_CUSTAP_BERRY": "HPが1/4以下になると次のターン同じ優先度で先制行動できる（1回消費）。",
    "ITEM_ENIGMA_BERRY": "効果抜群の技を受けたとき最大HPの1/4を回復する（1回消費）。",
    "ITEM_JABOCA_BERRY": "物理技を受けたとき相手に最大HPの1/8の反動ダメージを与える（1回消費）。",
    "ITEM_ROWAP_BERRY": "特殊技を受けたとき相手に最大HPの1/8の反動ダメージを与える（1回消費）。",
    "ITEM_KEE_BERRY": "物理技を受けたとき防御が1段階上がる（1回消費）。",
    "ITEM_MARANGA_BERRY": "特殊技を受けたとき特防が1段階上がる（1回消費）。",
    # Non-battle held items (15 excluded from competitive packs, still inspectable on HPTI)
    "ITEM_SMOKE_BALL": "野生のポケモンから必ず逃げられる（対戦では効果なし）。",
    "ITEM_AMULET_COIN": "バトルに場へ出たとき、もらえる賞金が2倍になる（対戦では効果なし）。",
    "ITEM_LUCK_INCENSE": "バトルに場へ出たとき、もらえる賞金が2倍になる（おまもりこばんと同等）。",
    "ITEM_SOOTHE_BELL": "持たせたポケモンのなつき度が上がりやすくなる（対戦では効果なし）。",
    "ITEM_LUCKY_EGG": "バトルでもらえる経験値が1.5倍になる（対戦では効果なし）。",
    "ITEM_MACHO_BRACE": "素早さが半分になる代わりに、得られる努力値が2倍になる。",
    "ITEM_POWER_WEIGHT": "素早さが半分になる代わりに、バトルでHPの努力値が多く得られる。",
    "ITEM_POWER_BRACER": "素早さが半分になる代わりに、バトルで攻撃の努力値が多く得られる。",
    "ITEM_POWER_BELT": "素早さが半分になる代わりに、バトルで防御の努力値が多く得られる。",
    "ITEM_POWER_LENS": "素早さが半分になる代わりに、バトルで特攻の努力値が多く得られる。",
    "ITEM_POWER_BAND": "素早さが半分になる代わりに、バトルで特防の努力値が多く得られる。",
    "ITEM_POWER_ANKLET": "素早さが半分になる代わりに、バトルで素早さの努力値が多く得られる。",
    "ITEM_EVERSTONE": "レベルアップしても進化しなくなる（対戦では効果なし）。",
    "ITEM_CLEANSE_TAG": "先頭のポケモンに持たせると野生ポケモンが出にくくなる（対戦では効果なし）。",
    "ITEM_PURE_INCENSE": "先頭のポケモンに持たせると野生ポケモンが出にくくなる（きよめのおふだと同等）。",
}

# Balance Mode Items (bit 26 ON) effective descriptions & concise diff tags matching
# tools/custom_balance/item_overrides.tsv (33 items).
BALANCE_ITEM_OVERRIDES_JA: dict[str, tuple[str, str]] = {
    "ITEM_MUSCLE_BAND": (
        "物理技の威力が1.12倍になる。",
        "物理技倍率: 1.1倍 → 1.12倍",
    ),
    "ITEM_WISE_GLASSES": (
        "特殊技の威力が1.12倍になる。",
        "特殊技倍率: 1.1倍 → 1.12倍",
    ),
    "ITEM_WIDE_LENS": (
        "自分の技の命中率が1.12倍になる。",
        "命中倍率: 1.1倍 → 1.12倍",
    ),
    "ITEM_ZOOM_LENS": (
        "相手より後に行動するとき、技の命中率が1.25倍になる。",
        "後攻時命中倍率: 1.2倍 → 1.25倍",
    ),
    "ITEM_SHELL_BELL": (
        "技で与えたダメージの1/6だけ自分のHPを回復する。",
        "与ダメ回復量: 1/8 → 1/6",
    ),
    "ITEM_QUICK_CLAW": (
        "15%の確率で同じ優先度のなかで最初に行動できる。",
        "発動率: 20% → 15%",
    ),
    "ITEM_FOCUS_BAND": (
        "ひんしになるダメージを受けても15%の確率でHP1で耐える。",
        "発動率: 10% → 15%",
    ),
    "ITEM_BRIGHT_POWDER": (
        "相手の技の命中率を0.95倍にする（回避率アップ）。",
        "回避補正: 10% → 5%",
    ),
    "ITEM_LAX_INCENSE": (
        "相手の技の命中率を0.95倍にする（ひかりのこなと同等）。",
        "回避補正: 10% → 5%",
    ),
    "ITEM_KINGS_ROCK": (
        "ひるみ効果のない攻撃技で相手を5%の確率でひるませる。",
        "ひるみ確率: 10% → 5%",
    ),
    "ITEM_RAZOR_FANG": (
        "ひるみ効果のない攻撃技で相手を5%の確率でひるませる。",
        "ひるみ確率: 10% → 5%",
    ),
    "ITEM_SOUL_DEW": (
        "ラティアス・ラティオスに持たせるとエスパー・ドラゴン技の威力が1.3倍になる。",
        "専用技倍率: 1.2倍 → 1.3倍",
    ),
    "ITEM_ADAMANT_ORB": (
        "ディアルガに持たせるとドラゴン・はがね技の威力が1.3倍になる。",
        "専用技倍率: 1.2倍 → 1.3倍",
    ),
    "ITEM_ADAMANT_CRYSTAL": (
        "ディアルガをオリジンフォルムに変え、ドラゴン・はがね技の威力を1.3倍にする。",
        "専用技倍率: 1.2倍 → 1.3倍",
    ),
    "ITEM_LUSTROUS_ORB": (
        "パルキアに持たせるとドラゴン・みず技の威力が1.3倍になる。",
        "専用技倍率: 1.2倍 → 1.3倍",
    ),
    "ITEM_LUSTROUS_GLOBE": (
        "パルキアをオリジンフォルムに変え、ドラゴン・みず技の威力を1.3倍にする。",
        "専用技倍率: 1.2倍 → 1.3倍",
    ),
    "ITEM_GRISEOUS_ORB": (
        "ギラティナに持たせるとドラゴン・ゴースト技の威力が1.3倍になる。",
        "専用技倍率: 1.2倍 → 1.3倍",
    ),
    "ITEM_GRISEOUS_CORE": (
        "ギラティナをオリジンフォルムに変え、ドラゴン・ゴースト技の威力を1.3倍にする。",
        "専用技倍率: 1.2倍 → 1.3倍",
    ),
    "ITEM_BIG_ROOT": (
        "HPを吸収する技や「やどりぎのタネ」「アクアリング」の回復量が1.5倍になる。",
        "吸収回復倍率: 1.3倍 → 1.5倍",
    ),
    "ITEM_PUNCHING_GLOVE": (
        "パンチ技の威力が1.15倍になり、パンチ技が非接触扱いになる。",
        "パンチ技倍率: 1.1倍 → 1.15倍",
    ),
    "ITEM_PROTECTIVE_PADS": (
        "直接攻撃技の威力が1.1倍になり、相手の接触効果も受けなくなる。",
        "接触技威力 +10% を追加",
    ),
    "ITEM_FLOAT_STONE": (
        "持たせたポケモンの重さが半分になり、さらに素早さが1.1倍になる。",
        "素早さ 1.1倍 を追加",
    ),
    "ITEM_RING_TARGET": (
        "タイプ相性の無効を互いに等倍化する（自分の攻撃も相手のタイプ無効を貫通。特性の無効は除く）。",
        "攻撃側でも相手のタイプ相性無効を等倍貫通",
    ),
    "ITEM_ABSORB_BULB": (
        "みずタイプの技を受けると特攻が2段階上がる（1回消費）。",
        "特攻上昇量: +1 → +2段階",
    ),
    "ITEM_CELL_BATTERY": (
        "でんきタイプの技を受けると攻撃が2段階上がる（1回消費）。",
        "攻撃上昇量: +1 → +2段階",
    ),
    "ITEM_LUMINOUS_MOSS": (
        "みずタイプの技を受けると特防が2段階上がる（1回消費）。",
        "特防上昇量: +1 → +2段階",
    ),
    "ITEM_SNOWBALL": (
        "こおりタイプの技を受けると攻撃が2段階上がる（1回消費）。",
        "攻撃上昇量: +1 → +2段階",
    ),
    "ITEM_ADRENALINE_ORB": (
        "特性「いかく」による攻撃低下を無効化しつつ素早さが1段階上がる（1回消費）。",
        "いかくの攻撃低下を無効化を追加",
    ),
    "ITEM_BINDING_BAND": (
        "バインド技の威力が1.2倍になり、ターン終了ダメージも最大HPの1/6に増える。",
        "バインド技威力 1.2倍 を追加",
    ),
    "ITEM_GRIP_CLAW": (
        "バインド技の命中率が1.2倍になり、持続ターンも必ず7ターンになる。",
        "バインド技命中 1.2倍 を追加",
    ),
    "ITEM_BERSERK_GENE": (
        "場に出たとき攻撃が2段階上がるが、通常のこんらん（2〜5ターン）になる（1回消費）。",
        "こんらん: 永続 → 通常2〜5ターンへ緩和",
    ),
    "ITEM_DEEP_SEA_TOOTH": (
        "パールルは特攻2倍、ハンテールに持たせると物理攻撃が1.3倍になる。",
        "ハンテールの物理攻撃 1.3倍 を追加",
    ),
    "ITEM_DEEP_SEA_SCALE": (
        "パールルは特防2倍、サクラビスに持たせると特防が1.5倍になる。",
        "サクラビスの特防 1.5倍 を追加",
    ),
}


def _parse_raw_items_metadata(items_h_path: Path) -> dict[str, dict[str, str]]:
    """Parse symbolic holdEffect / secondaryId / holdEffectParam fields from src/data/items.h.

    Args:
      items_h_path: Path to `emerald-poketopia/src/data/items.h`.
    Returns:
      Mapping from `ITEM_*` symbol to dict of raw symbolic field strings.
    Preconditions:
      items_h_path exists and follows pokeemerald-expansion designated initializer syntax.
    """
    text = items_h_path.read_text(encoding="utf-8")
    out: dict[str, dict[str, str]] = {}
    for m in re.finditer(r"\[(ITEM_[A-Z0-9_]+)\]\s*=\s*\{(.*?)\n    \},", text, re.S):
        sym = m.group(1)
        body = m.group(2)
        he_m = re.search(r"\.holdEffect\s*=\s*([A-Z0-9_]+)", body)
        sec_m = re.search(r"\.secondaryId\s*=\s*([A-Z0-9_]+)", body)
        hep_m = re.search(r"\.holdEffectParam\s*=\s*([A-Z0-9_]+)", body)
        out[sym] = {
            "holdEffect": he_m.group(1) if he_m else "HOLD_EFFECT_NONE",
            "secondaryId": sec_m.group(1) if sec_m else "",
            "holdEffectParam": hep_m.group(1) if hep_m else "",
        }
    return out


def _parse_mega_stone_targets(form_change_path: Path) -> dict[str, str]:
    """Extract `ITEM_* -> SPECIES_*_MEGA*` mappings from form_change_tables.h.

    Args:
      form_change_path: Path to `src/data/pokemon/form_change_tables.h`.
    Returns:
      Mapping of Mega Stone `ITEM_*` symbol to its target Mega `SPECIES_*` symbol.
    """
    if not form_change_path.is_file():
        return {}
    text = form_change_path.read_text(encoding="utf-8")
    targets: dict[str, str] = {}
    for target_sp, item_sym in re.findall(
        r"FORM_CHANGE_BATTLE_MEGA_EVOLUTION_ITEM,\s*(SPECIES_[A-Z0-9_]+),\s*(ITEM_[A-Z0-9_]+)",
        text,
    ):
        # Preserve the first canonical target if multiple base forms share one stone.
        targets.setdefault(item_sym, target_sp)
    return targets


def _base_species_from_mega_symbol(mega_sp_sym: str) -> str:
    """Strip `_MEGA`, `_MEGA_X`, `_MEGA_Y`, `_MEGA_Z` suffixes to locate base species symbol."""
    return re.sub(r"_MEGA(?:_[XYZ])?$", "", mega_sp_sym)


def _format_mega_stone_ja(
    item_sym: str,
    mega_targets: dict[str, str],
    species_ids: dict[str, int],
    species_names_ja: dict[int, str],
) -> str:
    """Build a concrete Japanese Mega Stone description naming the target Pokemon."""
    target_sym = mega_targets.get(item_sym)
    if not target_sym:
        return "対応するポケモンに持たせるとバトル中にメガシンカできる。"

    base_sym = _base_species_from_mega_symbol(target_sym)
    target_id = species_ids.get(target_sym)
    base_id = species_ids.get(base_sym)
    target_ja = species_names_ja.get(target_id, "") if target_id is not None else ""
    base_ja = species_names_ja.get(base_id, "") if base_id is not None else ""

    # Clean up redundant "(メガ)" suffix formatting for natural Japanese prose.
    if base_ja and target_ja:
        return f"{base_ja}に持たせるとバトル中に{target_ja}へメガシンカできる。"
    if base_ja:
        return f"{base_ja}に持たせるとバトル中にメガシンカできる。"
    return "対応するポケモンに持たせるとバトル中にメガシンカできる。"


def build_item_detail_rows(
    emerald: Path,
    item_ids: dict[str, int],
    species_ids: dict[str, int],
    species_names_ja: dict[int, str],
) -> dict[int, tuple[str, str, str]]:
    """Build numeric-ID Japanese held-item detail rows for `items_detail.tsv`.

    Args:
      emerald: Path to the `emerald-poketopia` repository checkout.
      item_ids: Mapping of `ITEM_*` symbols to compiled numeric IDs.
      species_ids: Mapping of `SPECIES_*` symbols to compiled numeric IDs.
      species_names_ja: Mapping of numeric species IDs to Japanese names.
    Returns:
      Mapping `item_id -> (vanilla_desc_ja, balance_desc_ja, balance_diff_ja)`.
      `balance_desc_ja` and `balance_diff_ja` are empty strings when unchanged in
      Balance Mode Items.
    Raises:
      ValueError: If any competitive item in `tools/custom_item_rank/item_rank.tsv`
        or any override in `tools/custom_balance/item_overrides.tsv` lacks a
        generated Japanese description.
    Preconditions:
      `emerald/src/data/items.h` exists and `item_ids` matches compiled ROM IDs.
    Postconditions:
      Every ranked battle item (all 353 entries in `item_rank.tsv`) and every
      Balance Mode item override (all 33 entries in `item_overrides.tsv`) is
      covered with non-empty Japanese text.
    """
    raw_meta = _parse_raw_items_metadata(emerald / "src" / "data" / "items.h")
    mega_targets = _parse_mega_stone_targets(
        emerald / "src" / "data" / "pokemon" / "form_change_tables.h"
    )

    out: dict[int, tuple[str, str, str]] = {}

    for sym, iid in item_ids.items():
        if iid <= 0 or not sym.startswith("ITEM_"):
            continue
        meta = raw_meta.get(sym, {})
        he = meta.get("holdEffect", "HOLD_EFFECT_NONE")
        sec = meta.get("secondaryId", "")
        hep = meta.get("holdEffectParam", "")

        vanilla_ja = EXPLICIT_ITEM_VANILLA_JA.get(sym, "")

        if not vanilla_ja:
            if he == "HOLD_EFFECT_MEGA_STONE":
                vanilla_ja = _format_mega_stone_ja(sym, mega_targets, species_ids, species_names_ja)
            elif he == "HOLD_EFFECT_Z_CRYSTAL":
                if sym in SIGNATURE_Z_JA:
                    vanilla_ja = SIGNATURE_Z_JA[sym]
                elif sec in TYPE_JA:
                    tja = TYPE_JA[sec]
                    vanilla_ja = f"{tja}タイプの技をZワザにグレードアップできる（変化技は追加効果付きZ変化技になる）。"
            elif he == "HOLD_EFFECT_TYPE_POWER" and sec in TYPE_JA:
                tja = TYPE_JA[sec]
                vanilla_ja = f"{tja}タイプの技の威力が1.2倍になる。"
            elif he == "HOLD_EFFECT_PLATE" and sec in TYPE_JA:
                tja = TYPE_JA[sec]
                vanilla_ja = f"{tja}タイプの技の威力が1.2倍になる。アルセウスのタイプも{tja}に変わる。"
            elif he == "HOLD_EFFECT_MEMORY" and sec in TYPE_JA:
                tja = TYPE_JA[sec]
                vanilla_ja = f"シルヴァディのタイプと「マルチアタック」のタイプを{tja}に変える。"
            elif he == "HOLD_EFFECT_DRIVE" and sec in TYPE_JA:
                tja = TYPE_JA[sec]
                vanilla_ja = f"ゲノセクトの「テクノバスター」のタイプを{tja}に変える。"
            elif he == "HOLD_EFFECT_GEMS" and sec in TYPE_JA:
                tja = TYPE_JA[sec]
                vanilla_ja = f"{tja}タイプの攻撃技の威力を1回だけ1.3倍にする（1回消費）。"
            elif he == "HOLD_EFFECT_RESIST_BERRY" and hep in TYPE_JA:
                tja = TYPE_JA[hep]
                if hep == "TYPE_NORMAL":
                    vanilla_ja = "ノーマルタイプの攻撃技を受けたときダメージを半減する（1回消費）。"
                else:
                    vanilla_ja = f"効果抜群の{tja}タイプの攻撃技を受けたときダメージを半減する（1回消費）。"
            elif he == "HOLD_EFFECT_CONFUSE_FLAVOR" and sec in CONFUSE_FLAVOR_JA:
                flav = CONFUSE_FLAVOR_JA[sec]
                vanilla_ja = f"HPが1/4以下になると最大HPの1/3を回復する。{flav}が嫌いだと混乱する（1回消費）。"
            elif sym in TERRAIN_SEED_JA:
                terr, stat = TERRAIN_SEED_JA[sym]
                vanilla_ja = f"場が{terr}になると{stat}が1段階上がる（1回消費）。"
            elif sym in OGERPON_MASK_JA:
                _, tja, ab_ja = OGERPON_MASK_JA[sym]
                vanilla_ja = f"オーガポンに持たせるとくさ・{tja}タイプ（特性「{ab_ja}」）になり、すべての技の威力が1.2倍になる。"

        if not vanilla_ja:
            continue

        bal_ja, bal_diff = BALANCE_ITEM_OVERRIDES_JA.get(sym, ("", ""))
        out[iid] = (vanilla_ja, bal_ja, bal_diff)

    # Gate 1: every ranked competitive item in item_rank.tsv must have a description.
    rank_tsv = emerald / "tools" / "custom_item_rank" / "item_rank.tsv"
    if rank_tsv.is_file():
        missing_ranked: list[str] = []
        for raw_line in rank_tsv.read_text(encoding="utf-8").splitlines():
            line = raw_line.strip()
            if not line or line.startswith("#") or line.startswith("item\t"):
                continue
            sym = line.split("\t")[0]
            iid = item_ids.get(sym)
            if iid is None or iid not in out or not out[iid][0]:
                missing_ranked.append(sym)
        if missing_ranked:
            raise ValueError(
                f"items_detail.tsv missing descriptions for {len(missing_ranked)} ranked items: "
                + ", ".join(missing_ranked[:10])
            )

    # Gate 2: every Balance Mode item override must have both balance_desc_ja and balance_diff_ja.
    bal_tsv = emerald / "tools" / "custom_balance" / "item_overrides.tsv"
    if bal_tsv.is_file():
        missing_bal: list[str] = []
        for raw_line in bal_tsv.read_text(encoding="utf-8").splitlines():
            line = raw_line.strip()
            if not line or line.startswith("#") or line.startswith("item\t"):
                continue
            sym = line.split("\t")[0]
            iid = item_ids.get(sym)
            if iid is None or iid not in out or not out[iid][1] or not out[iid][2]:
                missing_bal.append(sym)
        if missing_bal:
            raise ValueError(
                f"items_detail.tsv missing Balance Mode descriptions for {len(missing_bal)} items: "
                + ", ".join(missing_bal[:10])
            )

    return out
