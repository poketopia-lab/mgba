#!/usr/bin/env python3
"""Generate Pokemon Champions-style concrete Japanese move details from moves_info.h.

Reads the C-preprocessed gMovesInfo blocks directly from emerald-poketopia so
every probability, stat stage, target scope, contact判定, recoil fraction,
multi-hit count, and battle flag matches the compiled ROM 1:1 with zero vague
SV-style wording ("〜することがある").

Output TSV schema (moves_detail.tsv, UTF-8):
    <move_id>\t<target_ja>\t<contact_code>\t<tags_pipe>\t<effect_ja>
where contact_code is:
    1 = 接触
    0 = 非接触
    2 = - (self / field / ally utility move without foe contact semantics)
"""

from __future__ import annotations

import re
from typing import Callable


TARGET_JA: dict[str, str] = {
    "TARGET_SELECTED": "相手1体",
    "TARGET_USER": "自分",
    "TARGET_BOTH": "相手全体",
    "TARGET_FOES_AND_ALLY": "自分以外の全体",
    "TARGET_ALL_BATTLERS": "全体の場・全員",
    "TARGET_USER_AND_ALLY": "味方の場",
    "TARGET_OPPONENTS_FIELD": "相手の場",
    "TARGET_FIELD": "全体の場",
    "TARGET_ALLY": "味方1体",
    "TARGET_USER_OR_ALLY": "自分か味方",
    "TARGET_RANDOM": "相手ランダム1体",
    "TARGET_DEPENDS": "状況による",
    "TARGET_OPPONENT": "相手1体",
    "TARGET_SMART": "相手1体",
}

NON_CONTACT_TARGETS = {
    "TARGET_USER",
    "TARGET_USER_AND_ALLY",
    "TARGET_OPPONENTS_FIELD",
    "TARGET_FIELD",
    "TARGET_ALL_BATTLERS",
    "TARGET_ALLY",
    "TARGET_USER_OR_ALLY",
}

STAT_FIELD_JA: list[tuple[str, str]] = [
    ("attack", "攻撃"),
    ("defense", "防御"),
    ("spAtk", "特攻"),
    ("spDef", "特防"),
    ("speed", "素早さ"),
    ("accuracy", "命中率"),
    ("evasion", "回避率"),
]

TYPE_ENUM_JA: dict[str, str] = {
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
    "TYPE_STELLAR": "ステラ",
}

WEATHER_JA: dict[str, str] = {
    "B_WEATHER_RAIN": "雨",
    "B_WEATHER_SUN": "晴れ",
    "B_WEATHER_SANDSTORM": "砂嵐",
    "B_WEATHER_HAIL": "あられ",
    "B_WEATHER_SNOW": "雪",
}

TERRAIN_JA: dict[str, str] = {
    "STATUS_FIELD_ELECTRIC_TERRAIN": "エレキフィールド",
    "STATUS_FIELD_GRASSY_TERRAIN": "グラスフィールド",
    "STATUS_FIELD_MISTY_TERRAIN": "ミストフィールド",
    "STATUS_FIELD_PSYCHIC_TERRAIN": "サイコフィールド",
}

PROTECT_JA: dict[str, str] = {
    "PROTECT_NORMAL": "そのターン相手の技を防ぐ。連続で使うと成功率が1/3ずつ下がる。",
    "PROTECT_SPIKY_SHIELD": "そのターン相手の技を防ぐ。接触技を受けたとき相手に最大HPの1/8ダメージを与える。連続使用で成功率1/3ずつ低下。",
    "PROTECT_KINGS_SHIELD": "そのターン相手の攻撃技を防ぐ（変化技は防げない）。接触技を受けたとき相手の攻撃を1段階下げる。連続使用で成功率低下。",
    "PROTECT_BANEFUL_BUNKER": "そのターン相手の技を防ぐ。接触技を受けたとき相手をどく状態にする。連続使用で成功率1/3ずつ低下。",
    "PROTECT_OBSTRUCT": "そのターン相手の攻撃技を防ぐ（変化技は防げない）。接触技を受けたとき相手の防御を2段階下げる。連続使用で成功率低下。",
    "PROTECT_SILK_TRAP": "そのターン相手の攻撃技を防ぐ（変化技は防げない）。接触技を受けたとき相手の素早さを1段階下げる。連続使用で成功率低下。",
    "PROTECT_BURNING_BULWARK": "そのターン相手の攻撃技を防ぐ（変化技は防げない）。接触技を受けたとき相手をやけど状態にする。連続使用で成功率低下。",
    "PROTECT_MAX_GUARD": "そのターン相手の技（ダイマックス技含む）を完全に防ぐ。連続使用で成功率低下。",
    "PROTECT_QUICK_GUARD": "そのターン味方全体への先制技（優先度+1以上）を防ぐ。",
    "PROTECT_WIDE_GUARD": "そのターン味方全体への全体攻撃技を防ぐ。",
    "PROTECT_CRAFTY_SHIELD": "そのターン味方全体への変化技を防ぐ。",
    "PROTECT_MAT_BLOCK": "場に出た最初のターンのみ成功。そのターン味方全体への攻撃技を防ぐ。",
}

# Exact concrete Japanese descriptions keyed by move enum name for signature /
# multi-clause / special-rule moves where exact multipliers or mechanics matter.
MOVE_OVERRIDES_JA: dict[str, str] = {
    "MOVE_COLLISION_COURSE": "効果ばつぐんのとき威力が4/3倍（約1.33倍）になる。",
    "MOVE_ELECTRO_DRIFT": "効果ばつぐんのとき威力が4/3倍（約1.33倍）になる。",
    "MOVE_CURSE": "ゴーストタイプは最大HPの1/2を消費し毎ターン相手へ1/4ダメージ。その他は自分の素早さを1段階下げ、攻撃・防御を1段階ずつ上げる。",
    "MOVE_FAKE_OUT": "場に出た最初のターンのみ成功。優先度+3。100%の確率で相手をひるませる。",
    "MOVE_FIRST_IMPRESSION": "場に出た最初のターンのみ成功。優先度+2。",
    "MOVE_CLOSE_COMBAT": "攻撃後、100%の確率で自分の防御・特防が1段階下がる。",
    "MOVE_DRAGON_ASCENT": "攻撃後、100%の確率で自分の防御・特防が1段階下がる。",
    "MOVE_HEADLONG_RUSH": "攻撃後、100%の確率で自分の防御・特防が1段階下がる。",
    "MOVE_ARMOR_CANNON": "攻撃後、100%の確率で自分の防御・特防が1段階下がる。",
    "MOVE_SUPERPOWER": "攻撃後、100%の確率で自分の攻撃・防御が1段階下がる。",
    "MOVE_V_CREATE": "攻撃後、100%の確率で自分の防御・特防・素早さが1段階下がる。",
    "MOVE_DRACO_METEOR": "攻撃後、100%の確率で自分の特攻が2段階下がる。",
    "MOVE_OVERHEAT": "攻撃後、100%の確率で自分の特攻が2段階下がる。",
    "MOVE_LEAF_STORM": "攻撃後、100%の確率で自分の特攻が2段階下がる。",
    "MOVE_FLEUR_CANNON": "攻撃後、100%の確率で自分の特攻が2段階下がる。",
    "MOVE_PSYCHO_BOOST": "攻撃後、100%の確率で自分の特攻が2段階下がる。",
    "MOVE_MAKE_IT_RAIN": "相手全体攻撃。攻撃後、100%の確率で自分の特攻が1段階下がる。",
    "MOVE_SURGING_STRIKES": "3回連続攻撃。毎回必ず急所に当たる。",
    "MOVE_WICKED_BLOW": "必ず急所に当たる。",
    "MOVE_FLOWER_TRICK": "必ず命中し、必ず急所に当たる。",
    "MOVE_FROST_BREATH": "必ず急所に当たる。",
    "MOVE_STORM_THROW": "必ず急所に当たる。",
    "MOVE_ZIPPY_ZAP": "優先度+2。必ず急所に当たる。",
    "MOVE_TRIPLE_AXEL": "最大3回連続攻撃（毎回命中判定）。威力は1発目20→2発目40→3発目60と上昇（合計120）。",
    "MOVE_TRIPLE_KICK": "最大3回連続攻撃（毎回命中判定）。威力は1発目10→2発目20→3発目30と上昇（合計60）。",
    "MOVE_POPULATION_BOMB": "最大10回連続攻撃（1発ごとに命中判定、外れた時点で終了）。",
    "MOVE_SCALE_SHOT": "2〜5回連続攻撃。攻撃後、自分の防御が1段階下がり素早さが1段階上がる。",
    "MOVE_WATER_SHURIKEN": "優先度+1。2〜5回連続攻撃（サトシゲッコウガは3回固定・威力20）。",
    "MOVE_TACHYON_CUTTER": "必ず命中する2回連続攻撃。",
    "MOVE_TWIN_BEAM": "2回連続攻撃。",
    "MOVE_DOUBLE_IRON_BASH": "2回連続攻撃。各ヒット30%の確率で相手をひるませる。",
    "MOVE_DRAGON_DARTS": "2回連続攻撃。ダブルバトルでは相手2体に1発ずつ振り分ける。",
    "MOVE_BONEMERANG": "2回連続攻撃。",
    "MOVE_DUAL_WINGBEAT": "2回連続攻撃。",
    "MOVE_DUAL_CHOP": "2回連続攻撃。",
    "MOVE_DOUBLE_HIT": "2回連続攻撃。",
    "MOVE_DOUBLE_KICK": "2回連続攻撃。",
    "MOVE_GEAR_GRIND": "2回連続攻撃。",
    "MOVE_KNOCK_OFF": "相手が落とせる持ち物を持つとき威力1.5倍になり、その持ち物を戦闘中無効化する。",
    "MOVE_PARTING_SHOT": "相手の攻撃・特攻を1段階ずつ下げ、自分は控えと交代する。",
    "MOVE_U_TURN": "攻撃後、自分は控えのポケモンと交代する。",
    "MOVE_VOLT_SWITCH": "攻撃後、自分は控えのポケモンと交代する。",
    "MOVE_FLIP_TURN": "攻撃後、自分は控えのポケモンと交代する。",
    "MOVE_SUCKER_PUNCH": "優先度+1。相手が攻撃技を選んでいるときのみ成功（変化技や行動済みには失敗）。",
    "MOVE_THUNDERCLAP": "優先度+1。相手が攻撃技を選んでいるときのみ成功（変化技や行動済みには失敗）。",
    "MOVE_UPPER_HAND": "優先度+3。相手が先制攻撃技を選んでいるときのみ成功し、100%の確率でひるませる。",
    "MOVE_FOCUS_PUNCH": "優先度-3。ターン開始時に気合を入れ、攻撃までにダメージを受けると失敗する。",
    "MOVE_SHELL_TRAP": "優先度-3。そのターンに相手から物理技を受けたときのみ発動し、相手全体を攻撃する。",
    "MOVE_BEAK_BLAST": "優先度-3。ターン開始時にくちばしを加熱し、攻撃前に接触技を受けた相手をやけど状態にする。",
    "MOVE_COUNTER": "優先度-5。そのターンに受けた物理技のダメージの2倍を返す。",
    "MOVE_MIRROR_COAT": "優先度-5。そのターンに受けた特殊技のダメージの2倍を返す。",
    "MOVE_METAL_BURST": "そのターンに最後に受けた技のダメージの1.5倍を返す。",
    "MOVE_COMEUPPANCE": "そのターンに最後に受けた技のダメージの1.5倍を返す。",
    "MOVE_FREEZE_DRY": "みずタイプに対しても効果ばつぐん（2倍）になる。10%の確率で相手をこおり状態にする。",
    "MOVE_FLYING_PRESS": "かくとう・ひこうの2タイプ複合で相性計算する。ちいさくなる状態の相手に必中・威力2倍。",
    "MOVE_PSYSHOCK": "自分の特攻と相手の防御でダメージ計算する。",
    "MOVE_PSYSTRIKE": "自分の特攻と相手の防御でダメージ計算する。",
    "MOVE_SECRET_SWORD": "自分の特攻と相手の防御でダメージ計算する。",
    "MOVE_BODY_PRESS": "自分の攻撃ではなく防御の数値（ランク補正含む）でダメージ計算する。",
    "MOVE_FOUL_PLAY": "自分の攻撃ではなく相手の攻撃の数値（ランク補正含む）でダメージ計算する。",
    "MOVE_GRASSY_GLIDE": "グラスフィールド展開中は優先度+1になる。",
    "MOVE_EXPANDING_FORCE": "自分がサイコフィールド上のとき威力1.5倍になり、相手全体攻撃に変化する。",
    "MOVE_RISING_VOLTAGE": "相手がエレキフィールド上のとき威力が2倍（140）になる。",
    "MOVE_MISTY_EXPLOSION": "使用後ひんしになる。自分がミストフィールド上のとき威力1.5倍（150）。",
    "MOVE_PSYBLADE": "エレキフィールド展開中は威力1.5倍（120）になる。",
    "MOVE_HYDRO_STEAM": "晴れ状態のとき半減せず、逆に威力1.5倍（120）になる。",
    "MOVE_SOLAR_BEAM": "1ターン溜めて2ターン目に攻撃。晴れ時は溜めなし即発動。雨・砂嵐・雪では威力半減。",
    "MOVE_SOLAR_BLADE": "1ターン溜めて2ターン目に攻撃。晴れ時は溜めなし即発動。雨・砂嵐・雪では威力半減。",
    "MOVE_METEOR_BEAM": "1ターン目に自分の特攻を1段階上げ、2ターン目に攻撃する。",
    "MOVE_ELECTRO_SHOT": "1ターン目に自分の特攻を1段階上げ、2ターン目に攻撃。雨時は溜めなし即発動。",
    "MOVE_GEOMANCY": "1ターン溜めて2ターン目に自分の特攻・特防・素早さを2段階ずつ上げる。",
    "MOVE_PHANTOM_FORCE": "1ターン目に姿を消し、2ターン目にまもる系を貫通して攻撃する（まもる・みきり解除）。",
    "MOVE_SHADOW_FORCE": "1ターン目に姿を消し、2ターン目にまもる系を貫通して攻撃する（まもる・みきり解除）。",
    "MOVE_FEINT": "優先度+2。まもる・みきり・ワイドガード等を貫通して解除する。",
    "MOVE_HYPERSPACE_FURY": "まもる系を貫通して解除する。攻撃後、自分の防御が1段階下がる（フーパいましめ解放専用）。",
    "MOVE_HYPERSPACE_HOLE": "必ず命中し、まもる系を貫通して解除する。",
    "MOVE_MIGHTY_CLEAVE": "まもる系を貫通して攻撃する。",
    "MOVE_BLOOD_MOON": "2ターン連続では使用できない。",
    "MOVE_GIGATON_HAMMER": "2ターン連続では使用できない。",
    "MOVE_IVY_CUDGEL": "急所に当たりやすい（急所ランク+1）。オーガポンのお面に応じてタイプが変化（かまど:炎/いど:水/いしずえ:岩）。",
    "MOVE_TERA_BLAST": "テラスタル中はテラスタイプに変化し、自分の攻撃＞特攻なら物理技になる。ステラ時は威力100・攻撃後AC-1・テラス相手に効果ばつぐん。",
    "MOVE_TERA_STARSTORM": "テラパゴス(ステラ)使用時は相手全体攻撃になり、テラスタル中の相手に効果ばつぐん。",
    "MOVE_WEATHER_BALL": "天候に応じてタイプと威力が変化（晴:炎/雨:水/砂:岩/雪:氷で威力2倍の100）。",
    "MOVE_TERRAIN_PULSE": "自分がフィールド上にいるとタイプが変化し威力2倍（100）になる。",
    "MOVE_JUDGMENT": "持っているプレートに応じてタイプが変化する。",
    "MOVE_MULTI_ATTACK": "持っているメモリに応じてタイプが変化する。",
    "MOVE_TECHNO_BLAST": "持っているカセットに応じてタイプが変化する。",
    "MOVE_REVELATION_DANCE": "自分の第1タイプと同じタイプになる。",
    "MOVE_AURA_WHEEL": "100%の確率で自分の素早さが1段階上がる。モルペコのフォルムで電気／悪に変化。",
    "MOVE_RAGING_BULL": "相手の壁（リフレクター・ひかりのかべ・オーロラベール）を破壊。ケンタロスの姿でタイプ変化。",
    "MOVE_BRICK_BREAK": "相手側の壁（リフレクター・ひかりのかべ・オーロラベール）を破壊してから攻撃する。",
    "MOVE_PSYCHIC_FANGS": "相手側の壁（リフレクター・ひかりのかべ・オーロラベール）を破壊してから攻撃する。",
    "MOVE_SALT_CURE": "100%の確率で相手をしおづけ状態にする（毎ターン最大HPの1/8、水・鋼タイプは1/4ダメージ）。",
    "MOVE_DIRE_CLAW": "50%の確率で相手をどく・まひ・ねむりのいずれかの状態にする。",
    "MOVE_TRI_ATTACK": "20%の確率で相手をやけど・まひ・こおりのいずれかの状態にする。",
    "MOVE_SCALD": "30%の確率で相手をやけど状態にする。自分のこおり状態を治す。",
    "MOVE_STEAM_ERUPTION": "30%の確率で相手をやけど状態にする。自分のこおり状態を治す。",
    "MOVE_MATCHA_GOTCHA": "相手全体攻撃。与えたダメージの50%を回復。20%の確率で相手をやけど状態にする。",
    "MOVE_SACRED_FIRE": "50%の確率で相手をやけど状態にする。自分のこおり状態を治す。",
    "MOVE_BITTER_BLADE": "与えたダメージの50%分、自分のHPを回復する。",
    "MOVE_DRAIN_PUNCH": "与えたダメージの50%分、自分のHPを回復する。",
    "MOVE_GIGA_DRAIN": "与えたダメージの50%分、自分のHPを回復する。",
    "MOVE_HORN_LEECH": "与えたダメージの50%分、自分のHPを回復する。",
    "MOVE_DRAINING_KISS": "与えたダメージの75%分、自分のHPを回復する。",
    "MOVE_OBLIVION_WING": "与えたダメージの75%分、自分のHPを回復する。",
    "MOVE_PARABOLIC_CHARGE": "自分以外の全体攻撃。与えたダメージの50%分、自分のHPを回復する。",
    "MOVE_STRENGTH_SAP": "相手の攻撃を1段階下げ、下げる前の相手の攻撃実数値分だけ自分のHPを回復する。",
    "MOVE_RAPID_SPIN": "攻撃後、自分の素早さが1段階上がり、自分側の設置技（ステロ・まきびし等）とバインドを解除する。",
    "MOVE_MORTAL_SPIN": "相手全体攻撃。100%の確率で相手をどく状態にし、自分側の設置技・バインドを解除する。",
    "MOVE_TIDY_UP": "場全体の設置技とみがわりを全て解除し、自分の攻撃・素早さを1段階ずつ上げる。",
    "MOVE_DEFOG": "相手の回避率を1段階下げ、相手側の壁・両側の設置技・フィールドを全て解除する。",
    "MOVE_COURT_CHANGE": "自分と相手の場の効果（おいかぜ・壁・設置技など）をすべて入れ替える。",
    "MOVE_ICE_SPINNER": "攻撃後、展開中のフィールドを消し去る。",
    "MOVE_STEEL_ROLLER": "フィールド展開中のみ成功。攻撃後、フィールドを消し去る。",
    "MOVE_CLEAR_SMOG": "必ず命中し、相手の能力ランク変化をすべて0に戻す。",
    "MOVE_HAZE": "場にいる全ポケモンの能力ランク変化をすべて0に戻す。",
    "MOVE_TAUNT": "3ターン（後攻時は4ターン）の間、相手は変化技を出せなくなる。",
    "MOVE_ENCORE": "3ターンの間、相手は直前に使った技しか出せなくなる。",
    "MOVE_DISABLE": "4ターンの間、相手が直前に使った技を出せなくする。",
    "MOVE_TORMENT": "相手は同じ技を2ターン連続で出せなくなる。",
    "MOVE_IMPRISON": "自分が場にいる間、相手は自分が覚えている技を出せなくなる。",
    "MOVE_PERISH_SONG": "場にいる全ポケモンが3ターン後の終了時にひんしになる（交代で解除）。",
    "MOVE_YAWN": "次のターン終了時に相手をねむり状態にする（交代で解除）。",
    "MOVE_SPORE": "100%の確率で相手をねむり状態にする（くさタイプ・ぼうじん無効）。",
    "MOVE_DARK_VOID": "相手全体をねむり状態にする（ダークライ専用）。",
    "MOVE_WILL_O_WISP": "相手をやけど状態にする（物理ダメージ半減・毎ターン最大HPの1/16ダメージ）。",
    "MOVE_THUNDER_WAVE": "相手をまひ状態にする（素早さ半減・25%で行動不能）。",
    "MOVE_TOXIC": "相手をもうどく状態にする（毎ターン最大HPの1/16から徐々に増加）。どくタイプが使うと必中。",
    "MOVE_TRICK_ROOM": "優先度-7。5ターンの間、素早さが低い順に行動する（展開中に使うと解除）。",
    "MOVE_TAILWIND": "4ターンの間、味方全体の素早さを2倍にする。",
    "MOVE_REFLECT": "5ターンの間、味方への物理ダメージを軽減（シングル1/2・ダブル2/3）。",
    "MOVE_LIGHT_SCREEN": "5ターンの間、味方への特殊ダメージを軽減（シングル1/2・ダブル2/3）。",
    "MOVE_AURORA_VEIL": "雪・あられ時のみ成功。5ターンの間、味方への物理・特殊ダメージを軽減（シングル1/2・ダブル2/3）。",
    "MOVE_STEALTH_ROCK": "相手の場にステルスロックを設置。交代で出た相手に岩相性に応じた最大HPの1/32〜1/2ダメージ。",
    "MOVE_SPIKES": "相手の場にまきびしを設置（最大3層）。接地した交代相手に1層1/8・2層1/6・3層1/4ダメージ。",
    "MOVE_TOXIC_SPIKES": "相手の場にどくびしを設置（最大2層）。接地した交代相手を1層どく・2層もうどく（毒タイプで回収）。",
    "MOVE_STICKY_WEB": "相手の場にねばねばネットを設置。接地した交代相手の素早さを1段階下げる。",
    "MOVE_CEASELESS_EDGE": "急所に当たりやすい（急所ランク+1）。攻撃後、相手の場にまきびしを1層設置する。",
    "MOVE_STONE_AXE": "急所に当たりやすい（急所ランク+1）。攻撃後、相手の場にステルスロックを設置する。",
    "MOVE_SHED_TAIL": "最大HPの1/2を消費してみがわりを作り、控えのポケモンへみがわりを引き継いで交代する。",
    "MOVE_SUBSTITUTE": "最大HPの1/4を消費して、そのHP分の身代わりを作る。",
    "MOVE_BATON_PASS": "能力ランク変化や一部状態を引き継いで控えのポケモンと交代する。",
    "MOVE_CHILLY_RECEPTION": "優先度-6。5ターン天気を雪にして、自分は控えのポケモンと交代する。",
    "MOVE_TELEPORT": "優先度-6。自分は控えのポケモンと交代する。",
    "MOVE_FOLLOW_ME": "優先度+2。そのターン相手の単体技の攻撃対象をすべて自分に引き寄せる。",
    "MOVE_RAGE_POWDER": "優先度+2。そのターン相手の単体技をすべて自分に引き寄せる（くさタイプ・ぼうじん無効）。",
    "MOVE_SPOTLIGHT": "優先度+3。そのターン対象にしたポケモンへ相手の単体技をすべて引き寄せる。",
    "MOVE_HELPING_HAND": "優先度+5。そのターン味方1体の攻撃技の威力を1.5倍にする。",
    "MOVE_ALLY_SWITCH": "優先度+2。ダブルバトルで自分と隣の味方の位置を入れ替える。",
    "MOVE_AFTER_YOU": "対象の味方を自分の直後に行動させる。",
    "MOVE_QUASH": "対象の相手の行動順をそのターンの最後にする。",
    "MOVE_INSTRUCT": "対象が直前に使った技をもう一度出させる。",
    "MOVE_COACHING": "味方1体の攻撃・防御を1段階ずつ上げる。",
    "MOVE_DECORATE": "対象の攻撃・特攻を2段階ずつ上げる（まもる貫通）。",
    "MOVE_POLLEN_PUFF": "相手に使えば威力90の攻撃、味方に使えば最大HPの1/2を回復する。",
    "MOVE_REVIVAL_BLESSING": "控えのひんしポケモン1体を最大HPの1/2で復活させる。",
    "MOVE_PAIN_SPLIT": "自分と相手の現在HPを合計して半分ずつ分け合う。",
    "MOVE_ENDEAVOR": "相手のHPを自分の現在HPと同じ値まで減らす（自分のHPが多いと失敗）。",
    "MOVE_SUPER_FANG": "相手の現在HPを半分にする固定ダメージ（最低1）。",
    "MOVE_NATURES_MADNESS": "相手の現在HPを半分にする固定ダメージ（最低1）。",
    "MOVE_RUINATION": "相手の現在HPを半分にする固定ダメージ（最低1）。",
    "MOVE_FINAL_GAMBIT": "使用後ひんしになり、消費した自分の残りHPと同じ値の固定ダメージを与える。",
    "MOVE_SEISMIC_TOSS": "自分のレベルと同じ値の固定ダメージを与える（Lv50なら50）。",
    "MOVE_NIGHT_SHADE": "自分のレベルと同じ値の固定ダメージを与える（Lv50なら50）。",
    "MOVE_BELLY_DRUM": "最大HPの1/2を消費して、自分の攻撃を最大（+6段階）まで上げる。",
    "MOVE_FILLET_AWAY": "最大HPの1/2を消費して、自分の攻撃・特攻・素早さを2段階ずつ上げる。",
    "MOVE_CLANGOROUS_SOUL": "最大HPの1/3を消費して、自分の全能力（ABCDS）を1段階ずつ上げる。",
    "MOVE_SHELL_SMASH": "自分の防御・特防が1段階下がる代わりに、攻撃・特攻・素早さを2段階ずつ上げる。",
    "MOVE_NO_RETREAT": "自分の全能力（ABCDS）を1段階ずつ上げるが、交代・逃走できなくなる。",
    "MOVE_REST": "HPと状態異常を全回復し、2ターンの間ねむり状態になる。",
    "MOVE_SLEEP_TALK": "自分がねむり状態のときのみ成功。覚えている他の技からランダムに1つ出す。",
    "MOVE_ROOST": "最大HPの1/2を回復。そのターン終了まで自分のひこうタイプが消える。",
    "MOVE_SHORE_UP": "最大HPの1/2（砂嵐時は2/3）を回復する。",
    "MOVE_ACROBATICS": "自分が持ち物を持っていないとき威力2倍（110）になる。",
    "MOVE_FACADE": "自分がどく・まひ・やけど状態のとき威力2倍（140）になり、やけどの物理半減を受けない。",
    "MOVE_HEX": "相手が状態異常のとき威力2倍（130）になる。",
    "MOVE_INFERNAL_PARADE": "相手が状態異常のとき威力2倍（120）。30%の確率で相手をやけど状態にする。",
    "MOVE_BARB_BARRAGE": "相手がどく・もうどく状態のとき威力2倍（120）。50%の確率で相手をどく状態にする。",
    "MOVE_VENOSHOCK": "相手がどく・もうどく状態のとき威力2倍（130）になる。",
    "MOVE_BRINE": "相手のHPが半分以下のとき威力2倍（130）になる。",
    "MOVE_GYRO_BALL": "相手より素早さが低いほど威力上昇（25×相手素早さ÷自分素早さ+1、最大150）。",
    "MOVE_ELECTRO_BALL": "相手より素早さが高いほど威力上昇（40〜150）。",
    "MOVE_HEAVY_SLAM": "相手より重いほど威力上昇（体重比2倍で60、3倍で80、4倍で100、5倍以上で120）。",
    "MOVE_HEAT_CRASH": "相手より重いほど威力上昇（体重比2倍で60、3倍で80、4倍で100、5倍以上で120）。",
    "MOVE_LOW_KICK": "相手の体重が重いほど威力上昇（20〜120、200kg以上で120）。",
    "MOVE_GRASS_KNOT": "相手の体重が重いほど威力上昇（20〜120、200kg以上で120）。",
    "MOVE_ERUPTION": "相手全体攻撃。自分の残りHP割合が高いほど高威力（150×現在HP÷最大HP）。",
    "MOVE_WATER_SPOUT": "相手全体攻撃。自分の残りHP割合が高いほど高威力（150×現在HP÷最大HP）。",
    "MOVE_DRAGON_ENERGY": "相手全体攻撃。自分の残りHP割合が高いほど高威力（150×現在HP÷最大HP）。",
    "MOVE_FLAIL": "自分の残りHP割合が少ないほど高威力（20〜200）。",
    "MOVE_REVERSAL": "自分の残りHP割合が少ないほど高威力（20〜200）。",
    "MOVE_STORED_POWER": "自分の上がっている能力ランク合計1段階につき威力+20（基礎20、最大860）。",
    "MOVE_POWER_TRIP": "自分の上がっている能力ランク合計1段階につき威力+20（基礎20、最大860）。",
    "MOVE_LAST_RESPECTS": "ひんしになった味方の数×50だけ威力上昇（基礎50）。",
    "MOVE_RAGE_FIST": "戦闘中に攻撃を受けた回数×50だけ威力上昇（基礎50、最大350）。",
    "MOVE_TEMPER_FLARE": "直前のターンに自分の技が失敗・外れ・無効だったとき威力2倍（150）になる。",
    "MOVE_STOMPING_TANTRUM": "直前のターンに自分の技が失敗・外れ・無効だったとき威力2倍（150）になる。",
    "MOVE_LASH_OUT": "そのターンに自分の能力が下げられていたとき威力2倍（150）になる。",
    "MOVE_RETALIATE": "前のターンに味方が倒されていたとき威力2倍（140）になる。",
    "MOVE_PAYBACK": "相手より後に行動したとき威力2倍（100）になる。",
    "MOVE_ASSURANCE": "そのターンに相手がすでにダメージを受けていたとき威力2倍（120）になる。",
    "MOVE_AVALANCHE": "優先度-4。そのターンに相手からダメージを受けていたとき威力2倍（120）。",
    "MOVE_REVENGE": "優先度-4。そのターンに相手からダメージを受けていたとき威力2倍（120）。",
    "MOVE_BOLT_BEAK": "相手より先に行動（または交代先に命中）したとき威力2倍（170）になる。",
    "MOVE_FISHIOUS_REND": "相手より先に行動（または交代先に命中）したとき威力2倍（170）になる。",
    "MOVE_SUPERCELL_SLAM": "技が外れたとき、自分の最大HPの1/2の反動ダメージを受ける。",
    "MOVE_HIGH_JUMP_KICK": "技が外れたとき、自分の最大HPの1/2の反動ダメージを受ける。",
    "MOVE_JUMP_KICK": "技が外れたとき、自分の最大HPの1/2の反動ダメージを受ける。",
    "MOVE_AXE_KICK": "30%の確率で相手をこんらん状態にする。外れると自分の最大HPの1/2ダメージ。",
    "MOVE_HARD_PRESS": "相手の残りHP割合が高いほど高威力（最大100）。",
    "MOVE_PSYCHIC_NOISE": "100%の確率で相手を2ターン回復封じ状態にする。",
    "MOVE_ALLURING_VOICE": "そのターンに相手の能力が上がっていた場合、100%の確率で相手をこんらん状態にする。",
    "MOVE_FICKLE_BEAM": "30%の確率で威力が2倍（160）になる。",
    "MOVE_DRAGON_CHEER": "味方1体の急所ランクを+1（ドラゴンタイプには+2）上げる。",
    "MOVE_BLEAKWIND_STORM": "相手全体攻撃。30%の確率で相手の素早さを1段階下げる。雨時は必中。",
    "MOVE_WILDBOLT_STORM": "相手全体攻撃。20%の確率で相手をまひ状態にする。雨時は必中。",
    "MOVE_SANDSEAR_STORM": "相手全体攻撃。20%の確率で相手をやけど状態にする。雨時は必中。",
    "MOVE_SPRINGTIDE_STORM": "相手全体攻撃。30%の確率で相手の攻撃を1段階下げる。",
    "MOVE_THUNDER": "30%の確率で相手をまひ状態にする。雨時は必中、晴れ時は命中50%。",
    "MOVE_HURRICANE": "30%の確率で相手をこんらん状態にする。雨時は必中、晴れ時は命中50%。",
    "MOVE_BLIZZARD": "相手全体攻撃。10%の確率で相手をこおり状態にする。雪・あられ時は必中。",
    "MOVE_GIGA_IMPACT": "攻撃後、次のターンは反動で行動できない。",
    "MOVE_HYPER_BEAM": "攻撃後、次のターンは反動で行動できない。",
    "MOVE_FRENZY_PLANT": "攻撃後、次のターンは反動で行動できない。",
    "MOVE_BLAST_BURN": "攻撃後、次のターンは反動で行動できない。",
    "MOVE_HYDRO_CANNON": "攻撃後、次のターンは反動で行動できない。",
    "MOVE_ROCK_WRECKER": "攻撃後、次のターンは反動で行動できない。",
    "MOVE_ROAR_OF_TIME": "攻撃後、次のターンは反動で行動できない。",
    "MOVE_OUTRAGE": "2〜3ターン連続で攻撃し続け、終了後に自分がこんらん状態になる。",
    "MOVE_THRASH": "2〜3ターン連続で攻撃し続け、終了後に自分がこんらん状態になる。",
    "MOVE_PETAL_DANCE": "2〜3ターン連続で攻撃し続け、終了後に自分がこんらん状態になる。",
    "MOVE_RAGING_FURY": "2〜3ターン連続で攻撃し続け、終了後に自分がこんらん状態になる。",
    "MOVE_GLAIVE_RUSH": "攻撃後、次の自分の行動まで相手から受ける技が必中かつダメージ2倍になる。",
    "MOVE_TRICK": "自分と相手の持ち物を入れ替える。",
    "MOVE_SWITCHEROO": "自分と相手の持ち物を入れ替える。",
    "MOVE_POLTERGEIST": "相手が持ち物を持っていないと失敗する。",
    "MOVE_EXPLOSION": "使用後ひんしになる。自分以外の全体攻撃。",
    "MOVE_SELF_DESTRUCT": "使用後ひんしになる。自分以外の全体攻撃。",
    "MOVE_MIND_BLOWN": "自分以外の全体攻撃。使用後、自分の最大HPの1/2の反動を受ける。",
    "MOVE_STEEL_BEAM": "攻撃後、自分の最大HPの1/2の反動を受ける。",
    "MOVE_CHLOROBLAST": "攻撃後、自分の最大HPの1/2の反動を受ける。",
    "MOVE_HEAD_SMASH": "与えたダメージの1/2の反動を受ける。",
    "MOVE_LIGHT_OF_RUIN": "与えたダメージの1/2の反動を受ける。",
    "MOVE_WAVE_CRASH": "与えたダメージの1/3の反動を受ける。",
    "MOVE_BRAVE_BIRD": "与えたダメージの1/3の反動を受ける。",
    "MOVE_WOOD_HAMMER": "与えたダメージの1/3の反動を受ける。",
    "MOVE_DOUBLE_EDGE": "与えたダメージの1/3の反動を受ける。",
    "MOVE_FLARE_BLITZ": "与えたダメージの1/3の反動を受ける。10%の確率で相手をやけど状態にする。自分のこおり状態を治す。",
    "MOVE_VOLT_TACKLE": "与えたダメージの1/3の反動を受ける。10%の確率で相手をまひ状態にする。",
    "MOVE_WILD_CHARGE": "与えたダメージの1/4の反動を受ける。",
    "MOVE_TAKE_DOWN": "与えたダメージの1/4の反動を受ける。",
    "MOVE_SUBMISSION": "与えたダメージの1/4の反動を受ける。",
    "MOVE_HEAD_CHARGE": "与えたダメージの1/4の反動を受ける。",
    "MOVE_ROAR": "優先度-6。相手を強制的に控えと交代させる（みがわり貫通）。",
    "MOVE_WHIRLWIND": "優先度-6。相手を強制的に控えと交代させる（みがわり貫通）。",
    "MOVE_DRAGON_TAIL": "優先度-6。攻撃後、相手を強制的に控えと交代させる。",
    "MOVE_CIRCLE_THROW": "優先度-6。攻撃後、相手を強制的に控えと交代させる。",
    "MOVE_EARTHQUAKE": "自分以外の全体攻撃。あなをほるで地中にいる相手にも命中しダメージ2倍。",
    "MOVE_HIGH_HORSEPOWER": "単体地面攻撃（グラスフィールドの半減を受けない）。",
    "MOVE_SURF": "自分以外の全体攻撃。ダイビングで水中にいる相手にも命中しダメージ2倍。",
    "MOVE_WHIRLPOOL": "4〜5ターン相手を交代不可にし毎ターン最大HPの1/8ダメージ。ダイビング中の相手に威力2倍。",
    "MOVE_SNIPE_SHOT": "このゆびとまれ・いかりのこな等の引き寄せ効果を無視して狙った相手を攻撃。急所ランク+1。",
    "MOVE_DYNAMAX_CANNON": "ダイマックス中の相手にダメージ2倍。",
    "MOVE_BEHEMOTH_BLADE": "ダイマックス中の相手にダメージ2倍。",
    "MOVE_BEHEMOTH_BASH": "ダイマックス中の相手にダメージ2倍。",
    "MOVE_PHOTON_GEYSER": "自分の攻撃＞特攻なら物理技になる。相手の特性を無視して攻撃する。",
    "MOVE_SHELL_SIDE_ARM": "物理・特殊のうち相手に多くダメージを与えられる方で攻撃（物理時は接触）。20%でどく。",
    "MOVE_WATER_PLEDGE": "味方の炎／草の誓いと連携すると威力150＋追加場効果（虹または湿原を4ターン展開）。",
    "MOVE_FIRE_PLEDGE": "味方の水／草の誓いと連携すると威力150＋追加場効果（虹または火の海を4ターン展開）。",
    "MOVE_GRASS_PLEDGE": "味方の炎／水の誓いと連携すると威力150＋追加場効果（火の海または湿原を4ターン展開）。",
    "MOVE_MUDDY_WATER": "相手全体攻撃。30%の確率で相手の命中率を1段階下げる。",
    "MOVE_ICY_WIND": "相手全体攻撃。100%の確率で相手の素早さを1段階下げる。",
    "MOVE_ELECTROWEB": "相手全体攻撃。100%の確率で相手の素早さを1段階下げる。",
    "MOVE_SNARL": "相手全体攻撃。100%の確率で相手の特攻を1段階下げる。",
    "MOVE_BREAKING_SWIPE": "相手全体攻撃。100%の確率で相手の攻撃を1段階下げる。",
    "MOVE_STRUGGLE_BUG": "相手全体攻撃。100%の確率で相手の特攻を1段階下げる。",
    "MOVE_SPIRIT_BREAK": "100%の確率で相手の特攻を1段階下げる。",
    "MOVE_MYSTICAL_FIRE": "100%の確率で相手の特攻を1段階下げる。",
    "MOVE_CHILLING_WATER": "100%の確率で相手の攻撃を1段階下げる。",
    "MOVE_POUNCE": "100%の確率で相手の素早さを1段階下げる。",
    "MOVE_TRAILBLAZE": "100%の確率で自分の素早さが1段階上がる。",
    "MOVE_FLAME_CHARGE": "100%の確率で自分の素早さが1段階上がる。",
    "MOVE_AQUA_STEP": "100%の確率で自分の素早さが1段階上がる。",
    "MOVE_TORCH_SONG": "100%の確率で自分の特攻が1段階上がる。",
    "MOVE_POWER_UP_PUNCH": "100%の確率で自分の攻撃が1段階上がる。",
    "MOVE_ACID_SPRAY": "100%の確率で相手の特防を2段階下げる。",
    "MOVE_LUMINA_CRASH": "100%の確率で相手の特防を2段階下げる。",
    "MOVE_APPLE_ACID": "100%の確率で相手の特防を1段階下げる。",
    "MOVE_GRAV_APPLE": "100%の確率で相手の防御を1段階下げる。じゅうりょく展開中は威力1.5倍（120）。",
    "MOVE_SEED_FLARE": "40%の確率で相手の特防を2段階下げる。",
    "MOVE_LUSTER_PURGE": "50%の確率で相手の特防を1段階下げる。",
    "MOVE_MIST_BALL": "50%の確率で相手の特攻を1段階下げる。",
    "MOVE_SACRED_SWORD": "相手の防御・回避率のランク変化を無視して攻撃する。",
    "MOVE_DARKEST_LARIAT": "相手の防御・回避率のランク変化を無視して攻撃する。",
    "MOVE_CHIP_AWAY": "相手の防御・回避率のランク変化を無視して攻撃する。",
    "MOVE_SUNSTEEL_STRIKE": "相手の特性を無視して攻撃する。",
    "MOVE_MOONGEIST_BEAM": "相手の特性を無視して攻撃する。",
    "MOVE_EXTREME_SPEED": "優先度+2の先制攻撃。",
    "MOVE_QUICK_ATTACK": "優先度+1の先制攻撃。",
    "MOVE_AQUA_JET": "優先度+1の先制攻撃。",
    "MOVE_BULLET_PUNCH": "優先度+1の先制攻撃。",
    "MOVE_MACH_PUNCH": "優先度+1の先制攻撃。",
    "MOVE_ICE_SHARD": "優先度+1の先制攻撃。",
    "MOVE_SHADOW_SNEAK": "優先度+1の先制攻撃。",
    "MOVE_VACUUM_WAVE": "優先度+1の先制攻撃。",
    "MOVE_ACCELEROCK": "優先度+1の先制攻撃。",
    "MOVE_JET_PUNCH": "優先度+1の先制攻撃。",
    "MOVE_PROTECT": "優先度+4。そのターン相手の技を防ぐ。連続で使うと成功率が1/3ずつ下がる。",
    "MOVE_DETECT": "優先度+4。そのターン相手の技を防ぐ。連続で使うと成功率が1/3ずつ下がる。",
    "MOVE_ENDURE": "優先度+4。そのターンひんしになるダメージを受けても必ずHP1で耐える。連続使用で成功率低下。",
}

# Primary .effect concrete Japanese explanations (covers every remaining EFFECT_*).
EFFECT_BASE_JA: dict[str, str] = {
    "EFFECT_HIT": "",
    "EFFECT_STAT_CHANGE": "",
    "EFFECT_NON_VOLATILE_STATUS": "",
    "EFFECT_CONFUSE": "相手をこんらん状態にする。",
    "EFFECT_ACROBATICS": "自分が持ち物を持たないとき威力2倍になる。",
    "EFFECT_ACUPRESSURE": "対象の能力（ABCDS・命中・回避）からランダムに1つを2段階上げる。",
    "EFFECT_AFTER_YOU": "対象の味方を自分の直後に行動させる。",
    "EFFECT_ALLY_SWITCH": "優先度+2。ダブルバトルで自分と隣の味方の位置を入れ替える。",
    "EFFECT_AQUA_RING": "毎ターン終了時に自分の最大HPの1/16を回復する状態になる。",
    "EFFECT_ASSIST": "控えの味方が覚えている技からランダムに1つ繰り出す。",
    "EFFECT_ASSURANCE": "そのターンに相手がすでにダメージを受けていたとき威力2倍になる。",
    "EFFECT_ATTRACT": "異性の相手をメロメロ状態にし、50%の確率で行動不能にする。",
    "EFFECT_AURA_WHEEL": "100%の確率で自分の素早さが1段階上がる。フォルムでタイプが電気／悪に変化。",
    "EFFECT_AURORA_VEIL": "雪・あられ時のみ成功。5ターンの間、味方への物理・特殊ダメージを軽減する。",
    "EFFECT_AUTOTOMIZE": "自分の素早さを2段階上げ、体重を100kg軽くする。",
    "EFFECT_BATON_PASS": "能力ランク変化や一部状態を引き継いで控えと交代する。",
    "EFFECT_BEAK_BLAST": "優先度-3。ターン開始時に加熱し、攻撃前に接触技を受けた相手をやけど状態にする。",
    "EFFECT_BEAT_UP": "手持ちの戦える味方の数だけ連続攻撃する（各味方の攻撃種族値で威力決定）。",
    "EFFECT_BELCH": "戦闘中にきのみを食べた後のみ使用できる。",
    "EFFECT_BELLY_DRUM": "最大HPの1/2を消費して、自分の攻撃を最大（+6段階）まで上げる。",
    "EFFECT_BESTOW": "相手が持ち物を持たないとき、自分の持ち物を渡す。",
    "EFFECT_BIDE": "2ターン我慢して受けたダメージの合計を2倍にして返す。",
    "EFFECT_BODY_PRESS": "自分の攻撃ではなく防御の数値でダメージ計算する。",
    "EFFECT_BOLT_BEAK": "相手より先に行動（または交代先）したとき威力2倍になる。",
    "EFFECT_BRINE": "相手のHPが半分以下のとき威力2倍になる。",
    "EFFECT_CAMOUFLAGE": "バトルの地形に応じて自分のタイプを変化させる。",
    "EFFECT_CAPTIVATE": "異性の相手の特攻を2段階下げる。",
    "EFFECT_CEASELESS_EDGE": "攻撃後、相手の場にまきびしを1層設置する。",
    "EFFECT_CELEBRATE": "特別な効果はない。",
    "EFFECT_CHANGE_TYPE_ON_ITEM": "持っている専用アイテムに応じて技のタイプが変化する。",
    "EFFECT_CHARGE": "自分の特防を1段階上げ、次に使うでんき技の威力を2倍にする。",
    "EFFECT_CHLOROBLAST": "攻撃後、自分の最大HPの1/2の反動を受ける。",
    "EFFECT_CLANGOROUS_SOUL": "最大HPの1/3を消費して、自分の全能力（ABCDS）を1段階ずつ上げる。",
    "EFFECT_COLLISION_COURSE": "効果ばつぐんのとき威力が4/3倍（約1.33倍）になる。",
    "EFFECT_CONVERSION": "自分のタイプを1番目の技と同じタイプに変える。",
    "EFFECT_CONVERSION_2": "相手が最後に使った技のタイプに耐性を持つタイプへ変化する。",
    "EFFECT_COPYCAT": "直前に場で使われた技をそのまま繰り出す。",
    "EFFECT_CORROSIVE_GAS": "周囲のポケモンが持つ落とせる持ち物を溶かして無効化する。",
    "EFFECT_COURT_CHANGE": "自分と相手の場の効果（おいかぜ・壁・設置技など）を入れ替える。",
    "EFFECT_CURSE": "ゴーストタイプは最大HPの1/2を消費し毎ターン相手へ1/4ダメージ。その他は素早さ-1・攻撃防御+1。",
    "EFFECT_DARK_VOID": "相手全体をねむり状態にする（ダークライ専用）。",
    "EFFECT_DEFENSE_CURL": "自分の防御を1段階上げ、ころがる・アイスボールの威力を2倍にする。",
    "EFFECT_DEFOG": "相手の回避率を1段階下げ、相手側の壁・両側の設置技・フィールドを解除する。",
    "EFFECT_DESTINY_BOND": "次の自分の行動までに相手の攻撃で倒れたとき、相手も道連れでひんしにする。",
    "EFFECT_DISABLE": "4ターンの間、相手が直前に使った技を出せなくする。",
    "EFFECT_DOODLE": "自分と味方の特性を対象の相手と同じ特性に変える。",
    "EFFECT_DOUBLE_POWER_ON_ARG_STATUS": "相手が特定状態異常のとき威力2倍になる。",
    "EFFECT_DO_NOTHING": "何も起きない。",
    "EFFECT_DRAGON_CHEER": "味方1体の急所ランクを+1（ドラゴンタイプには+2）上げる。",
    "EFFECT_DREAM_EATER": "ねむり状態の相手にのみ有効。",
    "EFFECT_DYNAMAX_DOUBLE_DMG": "ダイマックス中の相手にダメージ2倍。",
    "EFFECT_EARTHQUAKE": "あなをほるで地中にいる相手にも命中しダメージ2倍。",
    "EFFECT_ECHOED_VOICE": "毎ターン誰かが使い続けるたび威力が+40ずつ上昇（最大200）。",
    "EFFECT_ELECTRIFY": "そのターン対象がこれから使う技のタイプをでんきに変える。",
    "EFFECT_ELECTRO_BALL": "相手より素早さが高いほど威力上昇（40〜150）。",
    "EFFECT_EMBARGO": "5ターンの間、相手は持ち物の効果と道具使用が無効になる。",
    "EFFECT_ENCORE": "3ターンの間、相手は直前に使った技しか出せなくなる。",
    "EFFECT_ENDEAVOR": "相手のHPを自分の現在HPと同じ値まで減らす。",
    "EFFECT_ENDURE": "優先度+4。そのターンひんしになる攻撃を受けてもHP1で耐える。連続使用で成功率低下。",
    "EFFECT_ENTRAINMENT": "相手の特性を自分と同じ特性に変える。",
    "EFFECT_EXTREME_EVOBOOST": "自分の全能力（ABCDS）を2段階ずつ上げる。",
    "EFFECT_FACADE": "自分がどく・まひ・やけど状態のとき威力2倍になり、やけどの物理半減を受けない。",
    "EFFECT_FAIL_IF_NOT_ARG_TYPE": "特定タイプを持つときのみ成功し、使用後そのタイプを失う。",
    "EFFECT_FAIRY_LOCK": "次のターン終了まで場にいる全ポケモンが交代・逃走できなくなる。",
    "EFFECT_FALSE_SWIPE": "相手のHPを必ず1残す。",
    "EFFECT_FELL_STINGER": "この技で相手を倒すと自分の攻撃が3段階上がる。",
    "EFFECT_FICKLE_BEAM": "30%の確率で威力が2倍になる。",
    "EFFECT_FINAL_GAMBIT": "使用後ひんしになり、自分の残りHPと同じ値の固定ダメージを与える。",
    "EFFECT_FIRST_TURN_ONLY": "場に出た最初のターンのみ成功する。",
    "EFFECT_FIXED_HP_DAMAGE": "相性に関係なく固定ダメージを与える。",
    "EFFECT_FIXED_PERCENT_DAMAGE": "相手の現在HPの50%の固定ダメージを与える（最低1）。",
    "EFFECT_FLAIL": "自分の残りHP割合が少ないほど高威力（20〜200）。",
    "EFFECT_FLING": "自分の持ち物を投げつけて攻撃（威力と追加効果は持ち物依存・消費する）。",
    "EFFECT_FLOWER_SHIELD": "場にいる全てのくさタイプポケモンの防御を1段階上げる。",
    "EFFECT_FOCUS_ENERGY": "自分の急所ランクを+2上げる。",
    "EFFECT_FOCUS_PUNCH": "優先度-3。ターン開始時に気合を入れ、攻撃前にダメージを受けると失敗する。",
    "EFFECT_FOLLOW_ME": "そのターン相手の単体技の攻撃対象をすべて引き寄せる。",
    "EFFECT_FORESIGHT": "相手の回避ランク上昇とゴーストへのノーマル・格闘無効を解除する。",
    "EFFECT_FOUL_PLAY": "相手の攻撃の数値（ランク補正含む）でダメージ計算する。",
    "EFFECT_FRUSTRATION": "なつき度が低いほど高威力（最大102）。",
    "EFFECT_FURY_CUTTER": "連続で命中するたびに威力が2倍ずつ上昇（最大160）。",
    "EFFECT_FUSION_COMBO": "直前にクロスフレイム／クロスサンダーが使われていると威力2倍（200）。",
    "EFFECT_FUTURE_SIGHT": "2ターン後の終了時に遅延攻撃する（使用時の特攻で計算）。",
    "EFFECT_GASTRO_ACID": "相手の特性の効果を無効化する。",
    "EFFECT_GEOMANCY": "1ターン溜めて2ターン目に自分の特攻・特防・素早さを2段階ずつ上げる。",
    "EFFECT_GRASSY_GLIDE": "グラスフィールド展開中は優先度+1になる。",
    "EFFECT_GRAVITY": "5ターンの間、全ポケモンの命中率を5/3倍にし、ひこう・ふゆう等を接地させる。",
    "EFFECT_GRAV_APPLE": "じゅうりょく展開中は威力1.5倍になる。",
    "EFFECT_GROWTH": "自分の攻撃・特攻を1段階ずつ（晴れ時は2段階ずつ）上げる。",
    "EFFECT_GRUDGE": "次の行動までに相手の技で倒されたとき、その技のPPを0にする。",
    "EFFECT_GUARD_SPLIT": "自分と相手の防御・特防の実数値をそれぞれ平均化して共有する。",
    "EFFECT_GUARD_SWAP": "自分と相手の防御・特防のランク変化を入れ替える。",
    "EFFECT_GYRO_BALL": "相手より素早さが低いほど威力上昇（最大150）。",
    "EFFECT_HAPPY_HOUR": "戦闘終了時にもらえる賞金が2倍になる。",
    "EFFECT_HAZE": "場にいる全ポケモンの能力ランク変化をすべて0に戻す。",
    "EFFECT_HEALING_WISH": "使用後ひんしになり、次に繰り出す味方のHPと状態異常を全回復する。",
    "EFFECT_HEAL_BELL": "手持ち味方全員の状態異常を回復する。",
    "EFFECT_HEAL_BLOCK": "5ターンの間、相手はHP回復効果を受けられなくなる。",
    "EFFECT_HEAL_PULSE": "対象の最大HPの1/2を回復する。",
    "EFFECT_HEART_SWAP": "自分と相手の全ての能力ランク変化を入れ替える。",
    "EFFECT_HEAT_CRASH": "相手より重いほど威力上昇（40〜120）。",
    "EFFECT_HELPING_HAND": "優先度+5。そのターン味方1体の攻撃技の威力を1.5倍にする。",
    "EFFECT_HIDDEN_POWER": "個体値に応じてタイプが変化する。",
    "EFFECT_HIT_ENEMY_HEAL_ALLY": "相手には攻撃、味方には最大HPの1/2回復を行う。",
    "EFFECT_HIT_ESCAPE": "攻撃後、自分は控えのポケモンと交代する。",
    "EFFECT_HIT_SWITCH_TARGET": "攻撃後、相手を強制的に控えと交代させる。",
    "EFFECT_HOLD_HANDS": "味方と手をつなぐ（戦闘上の追加効果はない）。",
    "EFFECT_HYDRO_STEAM": "晴れ状態のとき半減せず、威力1.5倍になる。",
    "EFFECT_HYPERSPACE_FURY": "まもる系を貫通して解除する。攻撃後、自分の防御が1段階下がる。",
    "EFFECT_ICE_SPINNER": "攻撃後、展開中のフィールドを消し去る。",
    "EFFECT_IMPRISON": "自分が場にいる間、相手は自分が覚えている技を出せなくなる。",
    "EFFECT_INGRAIN": "毎ターン終了時に最大HPの1/16を回復し、強制交代を無効化する（自分も交代不可）。",
    "EFFECT_INSTRUCT": "対象が直前に使った技をもう一度出させる。",
    "EFFECT_ION_DELUGE": "そのターン、ノーマルタイプの技をでんきタイプに変化させる。",
    "EFFECT_IVY_CUDGEL": "オーガポンのお面に応じてタイプが変化する。",
    "EFFECT_JUNGLE_HEALING": "自分と味方のHPを最大HPの1/4回復し、状態異常を治す。",
    "EFFECT_KNOCK_OFF": "相手が落とせる持ち物を持つとき威力1.5倍になり、その持ち物を無効化する。",
    "EFFECT_LASER_FOCUS": "次のターンに使う自分の攻撃技が必ず急所に当たる。",
    "EFFECT_LASH_OUT": "そのターンに自分の能力が下げられていたとき威力2倍になる。",
    "EFFECT_LAST_RESORT": "他の覚えている技をすべて1回以上使った後のみ成功する。",
    "EFFECT_LAST_RESPECTS": "ひんしになった味方の数×50だけ威力上昇（基礎50）。",
    "EFFECT_LEECH_SEED": "毎ターン終了時に相手の最大HPの1/8を吸い取り自分のHPを回復（くさタイプ無効）。",
    "EFFECT_LEVEL_DAMAGE": "自分のレベルと同じ値の固定ダメージを与える。",
    "EFFECT_LIFE_DEW": "自分と味方のHPを最大HPの1/4回復する。",
    "EFFECT_LIGHT_SCREEN": "5ターンの間、味方への特殊ダメージを軽減（シングル1/2・ダブル2/3）。",
    "EFFECT_LOCK_ON": "次のターン、対象への自分の技が必ず命中する。",
    "EFFECT_LOW_KICK": "相手の体重が重いほど威力上昇（20〜120）。",
    "EFFECT_LUCKY_CHANT": "5ターンの間、味方全体が急所に当たらなくなる。",
    "EFFECT_LUNAR_DANCE": "使用後ひんしになり、次に繰り出す味方のHP・PP・状態異常を全回復する。",
    "EFFECT_MAGIC_COAT": "優先度+4。そのターン自分への変化技を相手へ跳ね返す。",
    "EFFECT_MAGIC_ROOM": "5ターンの間、場にいる全ポケモンの持ち物効果を無効化する。",
    "EFFECT_MAGNET_RISE": "5ターンの間、じめんタイプの技を無効化する。",
    "EFFECT_MAGNITUDE": "ランダムなマグニチュード4〜10（威力10〜150）で自分以外の全体攻撃。地中相手に2倍。",
    "EFFECT_MAT_BLOCK": "場に出た最初のターンのみ成功。そのターン味方全体への攻撃技を防ぐ。",
    "EFFECT_MAX_HP_50_RECOIL": "攻撃後、自分の最大HPの1/2の反動を受ける。",
    "EFFECT_MAX_MOVE": "ダイマックス専用の強力な攻撃技。",
    "EFFECT_MEAN_LOOK": "対象を交代・逃走できなくする。",
    "EFFECT_MEMENTO": "使用後ひんしになり、相手の攻撃・特攻を2段階ずつ下げる。",
    "EFFECT_METRONOME": "ほぼ全ての技からランダムに1つ繰り出す。",
    "EFFECT_ME_FIRST": "相手より先に行動し、相手が選んだ攻撃技を威力1.5倍で先に繰り出す。",
    "EFFECT_MIMIC": "相手が最後に使った技を戦闘中コピーする。",
    "EFFECT_MINIMIZE": "自分の回避率を2段階上げる（一部技のダメージが2倍・必中になる）。",
    "EFFECT_MIRACLE_EYE": "相手の回避ランク上昇とあくタイプへのエスパー無効を解除する。",
    "EFFECT_MIRROR_MOVE": "相手が直前に自分へ使った技をそのまま返す。",
    "EFFECT_MIST": "5ターンの間、味方全体が相手から能力を下げられなくなる。",
    "EFFECT_MOONLIGHT": "自分のHPを回復（通常1/2、晴れ2/3、雨・砂・雪1/4）。",
    "EFFECT_MORNING_SUN": "自分のHPを回復（通常1/2、晴れ2/3、雨・砂・雪1/4）。",
    "EFFECT_MUD_SPORT": "5ターンの間、場のでんき技の威力を1/3にする。",
    "EFFECT_NATURAL_GIFT": "持っているきのみを消費し、きのみに応じたタイプ・威力で攻撃する。",
    "EFFECT_NATURE_POWER": "展開中のフィールドや地形に応じた技に変化して攻撃する。",
    "EFFECT_NIGHTMARE": "ねむり状態の相手に毎ターン最大HPの1/4ダメージを与える。",
    "EFFECT_NO_RETREAT": "自分の全能力（ABCDS）を1段階ずつ上げるが交代不可になる。",
    "EFFECT_OCTOLOCK": "相手を交代不可にし、毎ターン終了時に防御・特防を1段階ずつ下げる。",
    "EFFECT_OHKO": "当たれば一撃でひんしにする（自分より高レベル・がんじょう無効、基本命中30%）。",
    "EFFECT_OVERWRITE_ABILITY": "相手の特性を上書きする。",
    "EFFECT_OVERWRITE_TYPE": "対象のタイプを上書きする。",
    "EFFECT_PAIN_SPLIT": "自分と相手の現在HPを合計して半分ずつ分け合う。",
    "EFFECT_PARTING_SHOT": "相手の攻撃・特攻を1段階ずつ下げ、自分は控えと交代する。",
    "EFFECT_PAYBACK": "相手より後に行動したとき威力2倍になる。",
    "EFFECT_PERISH_SONG": "場にいる全ポケモンが3ターン後の終了時にひんしになる（交代で解除）。",
    "EFFECT_PHOTON_GEYSER": "自分の攻撃＞特攻なら物理技になる。相手の特性を無視して攻撃する。",
    "EFFECT_PLEDGE": "味方の誓い技と連携すると威力150になり、4ターンの追加場効果を発動する。",
    "EFFECT_POLTERGEIST": "相手が持ち物を持っていないと失敗する。",
    "EFFECT_POPULATION_BOMB": "最大10回連続攻撃（1発ごとに命中判定）。",
    "EFFECT_POWDER": "そのターン相手がほのお技を使うと不発になり最大HPの1/4ダメージを与える。",
    "EFFECT_POWER_BASED_ON_TARGET_HP": "相手の残りHP割合が高いほど高威力になる。",
    "EFFECT_POWER_BASED_ON_USER_HP": "自分の残りHP割合が高いほど高威力になる（最大150）。",
    "EFFECT_POWER_SPLIT": "自分と相手の攻撃・特攻の実数値をそれぞれ平均化して共有する。",
    "EFFECT_POWER_SWAP": "自分と相手の攻撃・特攻のランク変化を入れ替える。",
    "EFFECT_POWER_TRICK": "自分の攻撃と防御の実数値を入れ替える。",
    "EFFECT_PRESENT": "40%で威力40、30%で威力80、10%で威力120の攻撃、20%で相手のHPを1/4回復。",
    "EFFECT_PROTECT": "そのターン相手の技を防ぐ。連続で使うと成功率が1/3ずつ下がる。",
    "EFFECT_PSYCHO_SHIFT": "自分の状態異常を相手へ移し、自分は回復する。",
    "EFFECT_PSYCH_UP": "対象の能力ランク変化を自分へコピーする。",
    "EFFECT_PSYSHOCK": "自分の特攻と相手の防御でダメージ計算する。",
    "EFFECT_PSYWAVE": "自分のレベルの0.5〜1.5倍のランダム固定ダメージを与える。",
    "EFFECT_PUNISHMENT": "相手の上がっている能力ランク合計1段階につき威力+20（基礎60、最大200）。",
    "EFFECT_PURIFY": "相手の状態異常を治し、成功すれば自分の最大HPの1/2を回復する。",
    "EFFECT_PURSUIT": "相手が交代しようとしたとき先に威力2倍で攻撃する。",
    "EFFECT_QUASH": "対象の相手の行動順をそのターンの最後にする。",
    "EFFECT_RAGE_FIST": "戦闘中に攻撃を受けた回数×50だけ威力上昇（基礎50、最大350）。",
    "EFFECT_RAGING_BULL": "相手の壁を破壊。ケンタロスの姿に応じてタイプが変化する。",
    "EFFECT_RAPID_SPIN": "攻撃後、自分側の設置技とバインドを解除する。",
    "EFFECT_RECOIL": "",
    "EFFECT_RECOIL_IF_MISS": "外れると自分の最大HPの1/2の反動ダメージを受ける。",
    "EFFECT_RECYCLE": "戦闘中に消費した自分の持ち物を回収する。",
    "EFFECT_REFLECT": "5ターンの間、味方への物理ダメージを軽減（シングル1/2・ダブル2/3）。",
    "EFFECT_REFLECT_DAMAGE": "そのターンに受けた攻撃ダメージを倍返しする。",
    "EFFECT_REFLECT_TYPE": "自分のタイプを対象と同じタイプに変える。",
    "EFFECT_REFRESH": "自分のどく・まひ・やけど状態を治す。",
    "EFFECT_REST": "HPと状態異常を全回復し、2ターンの間ねむり状態になる。",
    "EFFECT_RESTORE_HP": "自分の最大HPの1/2を回復する。",
    "EFFECT_RETALIATE": "前のターンに味方が倒されていたとき威力2倍になる。",
    "EFFECT_RETURN": "なつき度が高いほど高威力（最大102）。",
    "EFFECT_REVELATION_DANCE": "自分の第1タイプと同じタイプになる。",
    "EFFECT_REVENGE": "優先度-4。そのターンに相手からダメージを受けていたとき威力2倍になる。",
    "EFFECT_REVIVAL_BLESSING": "控えのひんしポケモン1体を最大HPの1/2で復活させる。",
    "EFFECT_ROAR": "優先度-6。相手を強制的に控えと交代させる。",
    "EFFECT_ROLE_PLAY": "自分の特性を対象と同じ特性に変える。",
    "EFFECT_ROLLOUT": "最大5ターン連続で攻撃し、命中するたびに威力が2倍ずつ上昇（まるくなる後2倍）。",
    "EFFECT_ROOST": "最大HPの1/2を回復。そのターン終了まで自分のひこうタイプが消える。",
    "EFFECT_ROTOTILLER": "場にいる接地したくさタイプ全員の攻撃・特攻を1段階ずつ上げる。",
    "EFFECT_ROUND": "味方に続いて使うと素早さ順を無視して即座に行動し威力2倍（120）になる。",
    "EFFECT_SAFEGUARD": "5ターンの間、味方全体が状態異常・こんらんにならなくなる。",
    "EFFECT_SCALE_SHOT": "2〜5回連続攻撃。攻撃後、自分の防御が1段階下がり素早さが1段階上がる。",
    "EFFECT_SECRET_POWER": "30%の確率で地形・フィールドに応じた追加効果を与える。",
    "EFFECT_SEMI_INVULNERABLE": "1ターン目に姿を隠し、2ターン目に攻撃する。",
    "EFFECT_SHED_TAIL": "最大HPの1/2を消費してみがわりを作り、控えへ引き継いで交代する。",
    "EFFECT_SHELL_SIDE_ARM": "物理・特殊のうちダメージが大きい方で攻撃（物理時は接触）。",
    "EFFECT_SHELL_TRAP": "優先度-3。そのターンに物理技を受けたときのみ発動し相手全体を攻撃する。",
    "EFFECT_SHORE_UP": "最大HPの1/2（砂嵐時は2/3）を回復する。",
    "EFFECT_SKETCH": "相手が最後に使った技を永続的に習得する。",
    "EFFECT_SKILL_SWAP": "自分と相手の特性を入れ替える。",
    "EFFECT_SKY_DROP": "1ターン目に相手を空へ連れ去り、2ターン目に落として攻撃する。",
    "EFFECT_SLEEP_TALK": "自分がねむり状態のときのみ成功。他の覚えている技をランダムに1つ出す。",
    "EFFECT_SMACK_DOWN": "ひこうタイプやふゆう状態の相手を地面に打ち落とす。",
    "EFFECT_SNATCH": "優先度+4。そのターン相手が使う補助・回復技を奪って自分が使う。",
    "EFFECT_SNIPE_SHOT": "引き寄せ効果を無視して狙った相手を攻撃する。",
    "EFFECT_SNORE": "自分がねむり状態のときのみ使用できる。",
    "EFFECT_SOLAR_BEAM": "1ターン溜めて2ターン目に攻撃（晴れ時は即発動、雨・砂・雪で威力半減）。",
    "EFFECT_SPECIES_POWER_OVERRIDE": "特定フォルム時に威力・ヒット数が強化される。",
    "EFFECT_SPEED_SWAP": "自分と相手の素早さ実数値を入れ替える。",
    "EFFECT_SPIKES": "相手の場にまきびしを設置（最大3層、交代相手に1/8〜1/4ダメージ）。",
    "EFFECT_SPITE": "相手が直前に使った技のPPを4減らす。",
    "EFFECT_SPIT_UP": "たくわえる回数に応じた威力（1回100・2回200・3回300）で攻撃し、たくわえるを解除する。",
    "EFFECT_STAT_CHANGE_HALF_HP": "最大HPの1/2を消費して能力を大きく上げる。",
    "EFFECT_STAT_CHANGE_MAGNETIC": "特性プラス・マイナスの味方の防御・特防を1段階ずつ上げる。",
    "EFFECT_STAT_CHANGE_ON_STATUS": "どく状態の相手の攻撃・特攻・素早さを1段階ずつ下げる。",
    "EFFECT_STEALTH_ROCK": "相手の場にステルスロックを設置（交代相手に岩相性1/32〜1/2ダメージ）。",
    "EFFECT_STEAL_ITEM": "自分が持ち物を持たないとき、相手の持ち物を奪う。",
    "EFFECT_STEEL_ROLLER": "フィールド展開中のみ成功し、攻撃後にフィールドを消し去る。",
    "EFFECT_STICKY_WEB": "相手の場にねばねばネットを設置（接地した交代相手の素早さ-1）。",
    "EFFECT_STOCKPILE": "最大3回まで蓄え、自分の防御・特防を1段階ずつ上げる。",
    "EFFECT_STOMPING_TANTRUM": "直前のターンに自分の技が失敗・外れ・無効だったとき威力2倍になる。",
    "EFFECT_STONE_AXE": "攻撃後、相手の場にステルスロックを設置する。",
    "EFFECT_STORED_POWER": "自分の上がっている能力ランク合計1段階につき威力+20。",
    "EFFECT_STRENGTH_SAP": "相手の攻撃を1段階下げ、その攻撃実数値分だけ自分のHPを回復する。",
    "EFFECT_STUFF_CHEEKS": "持っているきのみを食べ、自分の防御を2段階上げる。",
    "EFFECT_SUBSTITUTE": "最大HPの1/4を消費して身代わりを作る。",
    "EFFECT_SUCKER_PUNCH": "優先度+1。相手が攻撃技を選んでいるときのみ成功する。",
    "EFFECT_SUPER_EFFECTIVE_ON_ARG": "特定タイプに対しても効果ばつぐん（2倍）になる。",
    "EFFECT_SWAGGER": "相手の能力を2段階上げる代わりにこんらん状態にする。",
    "EFFECT_SWALLOW": "たくわえる回数に応じてHPを回復（1回1/4・2回1/2・3回全回復）し、たくわえるを解除する。",
    "EFFECT_SYNCHRONOISE": "自分と同じタイプを持つ相手のみにダメージを与える。",
    "EFFECT_SYNTHESIS": "自分のHPを回復（通常1/2、晴れ2/3、雨・砂・雪1/4）。",
    "EFFECT_TAILWIND": "4ターンの間、味方全体の素早さを2倍にする。",
    "EFFECT_TAKE_HEART": "自分の状態異常を治し、特攻・特防を1段階ずつ上げる。",
    "EFFECT_TAR_SHOT": "相手の素早さを1段階下げ、以降ほのお技の弱点を2倍増やす。",
    "EFFECT_TAUNT": "3ターン（後攻時4ターン）の間、相手は変化技を出せなくなる。",
    "EFFECT_TEATIME": "場にいるきのみ持ち全員に即座にきのみを食べさせる。",
    "EFFECT_TELEKINESIS": "3ターンの間、相手を浮かせて自分側の技を必中（一撃必殺除く）にする。",
    "EFFECT_TELEPORT": "優先度-6。自分は控えのポケモンと交代する。",
    "EFFECT_TERA_BLAST": "テラスタル中はテラスタイプに変化（攻撃＞特攻なら物理技）。",
    "EFFECT_TERA_STARSTORM": "テラパゴス(ステラ)使用時は全体攻撃・テラスタル相手に効果ばつぐん。",
    "EFFECT_TERRAIN": "5ターンの間、フィールドを展開する。",
    "EFFECT_TERRAIN_BOOST": "対応フィールド上で威力が上昇（一部は全体化）する。",
    "EFFECT_TERRAIN_PULSE": "自分がフィールド上にいるとタイプが変化し威力2倍（100）になる。",
    "EFFECT_THIRD_TYPE": "対象に第3タイプを追加する。",
    "EFFECT_TIDY_UP": "場全体の設置技とみがわりを解除し、自分の攻撃・素早さを1段階ずつ上げる。",
    "EFFECT_TOPSY_TURVY": "対象の全ての能力ランク変化の＋と−を反転させる。",
    "EFFECT_TORMENT": "相手は同じ技を2ターン連続で出せなくなる。",
    "EFFECT_TOXIC_SPIKES": "相手の場にどくびしを設置（1層どく・2層もうどく）。",
    "EFFECT_TOXIC_THREAD": "相手の素早さを1段階下げ、100%の確率でどく状態にする。",
    "EFFECT_TRANSFORM": "対象の見た目・タイプ・特性・技（PP5）・能力値（HP除く）に変身する。",
    "EFFECT_TRICK": "自分と相手の持ち物を入れ替える。",
    "EFFECT_TRICK_ROOM": "優先度-7。5ターンの間、素早さが低い順に行動する。",
    "EFFECT_TRIPLE_KICK": "最大3回連続攻撃（毎回命中判定・ヒットごとに威力上昇）。",
    "EFFECT_TRUMP_CARD": "この技の残りPPが少ないほど高威力（PP4以上40→PP0で200）。",
    "EFFECT_TWO_TURNS_ATTACK": "1ターン溜めて2ターン目に攻撃する。",
    "EFFECT_TWO_TYPED_MOVE": "2タイプの複合相性でダメージ計算する。",
    "EFFECT_UPPER_HAND": "優先度+3。相手が先制攻撃技を選んでいるときのみ成功し、100%でひるませる。",
    "EFFECT_WATER_SPORT": "5ターンの間、場のほのお技の威力を1/3にする。",
    "EFFECT_WEATHER": "5ターンの間、天気を変化させる。",
    "EFFECT_WEATHER_AND_SWITCH": "5ターンの間天気を雪にし、自分は控えと交代する。",
    "EFFECT_WEATHER_BALL": "天候に応じてタイプが変化し威力2倍（100）になる。",
    "EFFECT_WISH": "次のターン終了時に場の味方のHPを自分の最大HPの1/2回復する。",
    "EFFECT_WONDER_ROOM": "5ターンの間、全ポケモンの防御と特防を入れ替える。",
    "EFFECT_YAWN": "次のターン終了時に相手をねむり状態にする。",
}

# Concrete Japanese phrasing for MOVE_EFFECT_* inside .additionalEffects[].
MOVE_EFFECT_JA: dict[str, str] = {
    "MOVE_EFFECT_BURN": "やけど状態にする",
    "MOVE_EFFECT_PARALYSIS": "まひ状態にする",
    "MOVE_EFFECT_POISON": "どく状態にする",
    "MOVE_EFFECT_TOXIC": "もうどく状態にする",
    "MOVE_EFFECT_SLEEP": "ねむり状態にする",
    "MOVE_EFFECT_FREEZE": "こおり状態にする",
    "MOVE_EFFECT_FREEZE_OR_FROSTBITE": "こおり（またはしもやけ）状態にする",
    "MOVE_EFFECT_FLINCH": "ひるませる",
    "MOVE_EFFECT_CONFUSION": "こんらん状態にする",
    "MOVE_EFFECT_WRAP": "4〜5ターン交代不可＋毎ターン最大HPの1/8ダメージを与える",
    "MOVE_EFFECT_RECHARGE": "次のターン反動で行動できなくなる",
    "MOVE_EFFECT_THRASH": "2〜3ターン連続攻撃後、自分がこんらん状態になる",
    "MOVE_EFFECT_BREAK_SCREEN": "相手側の壁（リフレクター・ひかりのかべ・オーロラベール）を破壊する",
    "MOVE_EFFECT_FEINT": "まもる・みきり等を貫通して解除する",
    "MOVE_EFFECT_PREVENT_ESCAPE": "交代・逃走できなくする",
    "MOVE_EFFECT_MEAN_LOOK": "交代・逃走できなくする",
    "MOVE_EFFECT_JAW_LOCK": "自分と相手を互いに交代不可にする",
    "MOVE_EFFECT_THROAT_CHOP": "2ターンの間、音技を出せなくする",
    "MOVE_EFFECT_PSYCHIC_NOISE": "2ターンの間、HP回復を封じる",
    "MOVE_EFFECT_SALT_CURE": "しおづけ状態にする（毎ターン1/8、水・鋼は1/4ダメージ）",
    "MOVE_EFFECT_SYRUP_BOMB": "3ターンの間、毎ターン終了時に相手の素早さを1段階下げる",
    "MOVE_EFFECT_GLAIVE_RUSH": "次の行動まで相手からの技が必中・ダメージ2倍になる",
    "MOVE_EFFECT_BUG_BITE": "相手のきのみを奪って即座に食べる",
    "MOVE_EFFECT_INCINERATE": "相手のきのみ・ジュエルを燃やして使えなくする",
    "MOVE_EFFECT_PAYDAY": "戦闘後に追加のお金が手に入る",
    "MOVE_EFFECT_CLEAR_SMOG": "相手の能力ランク変化をすべて0に戻す",
    "MOVE_EFFECT_CORE_ENFORCER": "すでにそのターン行動した相手の特性を無効化する",
    "MOVE_EFFECT_EERIE_SPELL": "相手が最後に使った技のPPを3減らす",
    "MOVE_EFFECT_STEAL_STATS": "攻撃前に相手の上がっている能力ランクを奪って自分のものにする",
    "MOVE_EFFECT_REMOVE_STATUS": "相手の対象状態異常を治す",
    "MOVE_EFFECT_REMOVE_ARG_TYPE": "自分の特定タイプを失う",
    "MOVE_EFFECT_RECOIL_HP_25": "自分の最大HPの1/4の反動を受ける",
    "MOVE_EFFECT_UPROAR": "3ターン連続攻撃し、場にいる全員が眠らなくなる",
    "MOVE_EFFECT_FLAME_BURST": "ダブルバトルでは隣の相手にも最大HPの1/16ダメージ",
    "MOVE_EFFECT_CRIT_PLUS": "味方全体の急所ランクを+1上げる",
    "MOVE_EFFECT_CURE_NON_VOLATILE": "状態異常を回復する",
    "MOVE_EFFECT_AROMATHERAPY": "味方全員の状態異常を回復する",
    "MOVE_EFFECT_HEAL_BELL": "味方全員の状態異常を回復する",
    "MOVE_EFFECT_ORDER_UP": "合体したシャリタツの姿に応じて自分の攻撃・防御・素早さのいずれかが1段階上がる",
    "MOVE_EFFECT_RANDOM_FROM_LIST": "ランダムな状態異常を付与する",
    "MOVE_EFFECT_SUN": "5ターンの間、天気を晴れにする",
    "MOVE_EFFECT_RAIN": "5ターンの間、天気を雨にする",
    "MOVE_EFFECT_SANDSTORM": "5ターンの間、天気を砂嵐にする",
    "MOVE_EFFECT_HAIL": "5ターンの間、天気をあられ／雪にする",
    "MOVE_EFFECT_ELECTRIC_TERRAIN": "5ターンの間、エレキフィールドを展開する",
    "MOVE_EFFECT_GRASSY_TERRAIN": "5ターンの間、グラスフィールドを展開する",
    "MOVE_EFFECT_MISTY_TERRAIN": "5ターンの間、ミストフィールドを展開する",
    "MOVE_EFFECT_PSYCHIC_TERRAIN": "5ターンの間、サイコフィールドを展開する",
    "MOVE_EFFECT_STEALTH_ROCK": "相手の場にステルスロックを設置する",
    "MOVE_EFFECT_SPIKES": "相手の場にまきびしを1層設置する",
    "MOVE_EFFECT_TOXIC_SPIKES": "相手の場にどくびしを1層設置する",
    "MOVE_EFFECT_STICKY_WEB": "相手の場にねばねばネットを設置する",
    "MOVE_EFFECT_STEELSURGE": "相手の場に鋼タイプの設置技（キョダイコウジン）を設置する",
    "MOVE_EFFECT_VINE_LASH": "4ターンの間、くさ以外の相手側へ毎ターン最大HPの1/6ダメージ",
    "MOVE_EFFECT_WILDFIRE": "4ターンの間、ほのお以外の相手側へ毎ターン最大HPの1/6ダメージ",
    "MOVE_EFFECT_CANNONADE": "4ターンの間、みず以外の相手側へ毎ターン最大HPの1/6ダメージ",
    "MOVE_EFFECT_VOLCALITH": "4ターンの間、いわ以外の相手側へ毎ターン最大HPの1/6ダメージ",
    "MOVE_EFFECT_FIRE_SPIN_SIDE": "相手側を4〜5ターン交代不可＋毎ターン1/8ダメージ",
    "MOVE_EFFECT_SAND_TOMB_SIDE": "相手側を4〜5ターン交代不可＋毎ターン1/8ダメージ",
    "MOVE_EFFECT_RAGE": "次に他の行動を選ぶまで攻撃を受けるたび自分の攻撃が1段階上がる",
    "MOVE_EFFECT_FIXED_POWER": "威力160のキョダイマックス技（相手の特性を無視）",
    "MOVE_EFFECT_RESTORE_HP_DYNAMAX": "味方全体のHPを最大HPの1/6回復する",
}


def _extract_brace_blocks(text: str, start_idx: int) -> list[str]:
    """Extract top-level `{ ... }` items inside an outer `{ ... }` initializer."""
    items: list[str] = []
    i = start_idx
    n = len(text)
    while i < n and text[i] != "{":
        i += 1
    if i >= n:
        return items
    i += 1
    depth = 1
    cur_start = -1
    while i < n and depth > 0:
        ch = text[i]
        if ch == "{":
            if depth == 1:
                cur_start = i + 1
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 1 and cur_start >= 0:
                items.append(text[cur_start:i])
                cur_start = -1
        i += 1
    return items


def _parse_int_field(block: str, field: str, eval_fn: Callable[[str], int], default: int = 0) -> int:
    m = re.search(rf"\.{field}\s*=\s*([^,}}\n]+)", block)
    if not m:
        return default
    try:
        return int(eval_fn(m.group(1).strip()))
    except Exception:
        return default


def _parse_ident_field(block: str, field: str) -> str:
    m = re.search(rf"\.{field}\s*=\s*([^,}}\n]+)", block)
    if not m:
        return ""
    raw = m.group(1).strip()
    # Handle resolved ternaries like `8 >= 5 ? TARGET_BOTH : TARGET_SELECTED`
    if "?" in raw and ":" in raw:
        m_cond = re.match(r"(.+?)\?(.+?):(.+)", raw)
        if m_cond:
            try:
                cond_val = eval(m_cond.group(1).replace("&&", " and ").replace("||", " or "), {"__builtins__": {}}, {})
                raw = (m_cond.group(2) if cond_val else m_cond.group(3)).strip()
            except Exception:
                raw = m_cond.group(2).strip()
    m_id = re.search(r"\b([A-Z][A-Z0-9_]+)\b", raw)
    return m_id.group(1) if m_id else raw


def _format_stat_changes(eff_blk: str, is_plus: bool, eval_fn: Callable[[str], int]) -> str:
    by_stage: dict[int, list[str]] = {}
    for field, ja in STAT_FIELD_JA:
        v = _parse_int_field(eff_blk, field, eval_fn, 0)
        if v != 0:
            by_stage.setdefault(abs(v), []).append(ja)
    if not by_stage:
        return ""
    parts: list[str] = []
    verb = "上げる" if is_plus else "下げる"
    for stage, names in by_stage.items():
        if len(names) == 5 and set(names) == {"攻撃", "防御", "特攻", "特防", "素早さ"}:
            label = "全能力(ABCDS)"
        else:
            label = "・".join(names)
        parts.append(f"{label}を{stage}段階{verb}")
    return "、".join(parts)


def _format_fraction(pct: int) -> str:
    if pct == 33:
        return "1/3"
    if pct == 25:
        return "1/4"
    if pct == 50:
        return "1/2"
    if pct == 75:
        return "3/4"
    return f"{pct}%"


def _build_additional_sentences(
    block: str,
    is_status_move: bool,
    target_ident: str,
    eval_fn: Callable[[str], int],
) -> tuple[list[str], int]:
    """Parse .additionalEffects[] and return (Japanese clauses, max absorbPercentage)."""
    sentences: list[str] = []
    absorb_pct = 0
    m_ae = re.search(r"\.additionalEffects\s*=\s*\([^)]*\)\s*", block)
    if not m_ae:
        return sentences, absorb_pct

    eff_blocks = _extract_brace_blocks(block, m_ae.end())
    for eb in eff_blocks:
        me = _parse_ident_field(eb, "moveEffect")
        if not me:
            continue
        chance = _parse_int_field(eb, "chance", eval_fn, 0)
        is_self = _parse_int_field(eb, "self", eval_fn, 0) != 0
        # Omitted .chance in pokeemerald AdditionalEffect means guaranteed (100%).
        effective_chance = 100 if chance <= 0 else min(100, chance)

        if me == "MOVE_EFFECT_ABSORB":
            pct = _parse_int_field(eb, "absorbPercentage", eval_fn, 50)
            if pct <= 0:
                pct = 50
            absorb_pct = max(absorb_pct, pct)
            sentences.append(f"与えたダメージの{pct}%分、自分のHPを回復する。")
            continue

        if me in ("MOVE_EFFECT_STAT_PLUS", "MOVE_EFFECT_STAT_MINUS",
                  "STAT_CHANGE_EFFECT_PLUS", "STAT_CHANGE_EFFECT_MINUS"):
            is_plus = me in ("MOVE_EFFECT_STAT_PLUS", "STAT_CHANGE_EFFECT_PLUS")
            st_txt = _format_stat_changes(eb, is_plus, eval_fn)
            if not st_txt:
                continue
            targets_self = is_self or (is_status_move and target_ident == "TARGET_USER")
            if targets_self:
                subj = "自分の"
            elif target_ident in ("TARGET_ALLY", "TARGET_USER_AND_ALLY"):
                subj = "味方の"
            elif target_ident == "TARGET_USER_OR_ALLY":
                subj = "対象の"
            else:
                subj = "相手の"
            if is_status_move and effective_chance == 100:
                sentences.append(f"{subj}{st_txt}。")
            elif effective_chance == 100:
                sentences.append(f"100%の確率で{subj}{st_txt}。")
            else:
                sentences.append(f"{effective_chance}%の確率で{subj}{st_txt}。")
            continue

        if me == "MOVE_EFFECT_RESTORE_HP":
            frac = _parse_int_field(eb, "maxHpFraction", eval_fn, 2)
            if frac <= 1:
                sentences.append("自分のHPを全回復する。")
            else:
                sentences.append(f"自分の最大HPの1/{frac}を回復する。")
            continue

        if me == "MOVE_EFFECT_OVERWRITE_TYPE":
            t_ident = _parse_ident_field(eb, "type")
            t_ja = TYPE_ENUM_JA.get(t_ident, "別")
            sentences.append(f"対象のタイプを{t_ja}タイプに変える。")
            continue

        if me == "MOVE_EFFECT_THIRD_TYPE":
            t_ident = _parse_ident_field(eb, "type")
            t_ja = TYPE_ENUM_JA.get(t_ident, "別")
            sentences.append(f"対象に{t_ja}タイプを追加する。")
            continue

        if me in ("MOVE_EFFECT_PROTECT", "MOVE_EFFECT_DO_NOTHING", "MOVE_EFFECT_ITEM_MESSAGE",
                  "MOVE_EFFECT_BEAT_UP_MESSAGE", "MOVE_EFFECT_RESTORE_HP_ON_WEATHER",
                  "MOVE_EFFECT_SET_ROOM", "MOVE_EFFECT_STAT_SWAP", "MOVE_EFFECT_AVERAGE_STATS",
                  "MOVE_EFFECT_OVERWRITE_ABILITY", "MOVE_EFFECT_REST", "MOVE_EFFECT_ROOST",
                  "MOVE_EFFECT_SUBSTITUTE", "MOVE_EFFECT_SHED_TAIL", "MOVE_EFFECT_REFLECT",
                  "MOVE_EFFECT_LIGHT_SCREEN", "MOVE_EFFECT_AURORA_VEIL", "MOVE_EFFECT_TAILWIND",
                  "MOVE_EFFECT_TAUNT", "MOVE_EFFECT_ENCORE", "MOVE_EFFECT_DISABLE",
                  "MOVE_EFFECT_TORMENT", "MOVE_EFFECT_IMPRISON", "MOVE_EFFECT_PERISH_SONG",
                  "MOVE_EFFECT_YAWN", "MOVE_EFFECT_LEECH_SEED", "MOVE_EFFECT_TRICK",
                  "MOVE_EFFECT_HAZE", "MOVE_EFFECT_ROAR", "MOVE_EFFECT_LIFE_DEW",
                  "MOVE_EFFECT_HEAL_PULSE", "MOVE_EFFECT_PAIN_SPLIT", "MOVE_EFFECT_POLLEN_PUFF",
                  "MOVE_EFFECT_REVIVAL_BLESSING", "MOVE_EFFECT_HELPING_HAND", "MOVE_EFFECT_AFTER_YOU",
                  "MOVE_EFFECT_QUASH", "MOVE_EFFECT_INSTRUCT", "MOVE_EFFECT_DESTINY_BOND",
                  "MOVE_EFFECT_FOCUS_ENERGY", "MOVE_EFFECT_LASER_FOCUS", "MOVE_EFFECT_LOCK_ON",
                  "MOVE_EFFECT_MIRACLE_EYE", "MOVE_EFFECT_FORESIGHT", "MOVE_EFFECT_GRAVITY",
                  "MOVE_EFFECT_MIST", "MOVE_EFFECT_SAFEGUARD", "MOVE_EFFECT_LUCKY_CHANT",
                  "MOVE_EFFECT_MAGIC_COAT", "MOVE_EFFECT_SNATCH", "MOVE_EFFECT_MAGNET_RISE",
                  "MOVE_EFFECT_TELEKINESIS", "MOVE_EFFECT_AQUA_RING", "MOVE_EFFECT_INGRAIN",
                  "MOVE_EFFECT_OCTOLOCK", "MOVE_EFFECT_COURT_CHANGE", "MOVE_EFFECT_CORROSIVE_GAS",
                  "MOVE_EFFECT_TEATIME", "MOVE_EFFECT_ATTRACT", "MOVE_EFFECT_CURSE",
                  "MOVE_EFFECT_NIGHTMARE", "MOVE_EFFECT_EMBARGO", "MOVE_EFFECT_HEAL_BLOCK",
                  "MOVE_EFFECT_GASTRO_ACID", "MOVE_EFFECT_SKILL_SWAP", "MOVE_EFFECT_TRANSFORM",
                  "MOVE_EFFECT_SKETCH", "MOVE_EFFECT_MIMIC", "MOVE_EFFECT_CONVERSION",
                  "MOVE_EFFECT_CONVERSION2", "MOVE_EFFECT_REFLECT_TYPE", "MOVE_EFFECT_CAMOUFLAGE",
                  "MOVE_EFFECT_ELECTRIFY", "MOVE_EFFECT_ION_DELUGE", "MOVE_EFFECT_POWDER",
                  "MOVE_EFFECT_POWER_TRICK", "MOVE_EFFECT_SPEED_SWAP", "MOVE_EFFECT_PSYCH_UP",
                  "MOVE_EFFECT_PSYCHO_SHIFT", "MOVE_EFFECT_PURIFY", "MOVE_EFFECT_REFRESH",
                  "MOVE_EFFECT_RECYCLE", "MOVE_EFFECT_SPITE", "MOVE_EFFECT_GRUDGE",
                  "MOVE_EFFECT_SWALLOW", "MOVE_EFFECT_TOPSY_TURVY", "MOVE_EFFECT_WISH",
                  "MOVE_EFFECT_FAIRY_LOCK", "MOVE_EFFECT_HAPPY_HOUR", "MOVE_EFFECT_CELEBRATE",
                  "MOVE_EFFECT_PRESENT", "MOVE_EFFECT_ROUND", "MOVE_EFFECT_TERA_BLAST",
                  "MOVE_EFFECT_TYPE_HALVER", "MOVE_EFFECT_SEA_OF_FIRE", "MOVE_EFFECT_SWAMP",
                  "MOVE_EFFECT_RAINBOW", "MOVE_EFFECT_BESTOW", "MOVE_EFFECT_FLING",
                  "MOVE_EFFECT_FLORAL_HEALING", "MOVE_EFFECT_DEFOG", "MOVE_EFFECT_DRAGON_CHEER",
                  "MOVE_EFFECT_AROMATHERAPY", "MOVE_EFFECT_HEAL_BELL"):
            # Primary .effect already carries the complete concrete description.
            continue

        phrase = MOVE_EFFECT_JA.get(me, "")
        if not phrase:
            continue
        if me in ("MOVE_EFFECT_BURN", "MOVE_EFFECT_PARALYSIS", "MOVE_EFFECT_POISON",
                  "MOVE_EFFECT_TOXIC", "MOVE_EFFECT_SLEEP", "MOVE_EFFECT_FREEZE",
                  "MOVE_EFFECT_FREEZE_OR_FROSTBITE", "MOVE_EFFECT_FLINCH",
                  "MOVE_EFFECT_CONFUSION", "MOVE_EFFECT_WRAP", "MOVE_EFFECT_THROAT_CHOP",
                  "MOVE_EFFECT_PSYCHIC_NOISE", "MOVE_EFFECT_SALT_CURE", "MOVE_EFFECT_SYRUP_BOMB"):
            target_prefix = "自分を" if is_self else "相手を"
            if me in ("MOVE_EFFECT_WRAP", "MOVE_EFFECT_THROAT_CHOP", "MOVE_EFFECT_PSYCHIC_NOISE", "MOVE_EFFECT_SYRUP_BOMB"):
                target_prefix = "相手に" if not is_self else "自分に"
            if is_status_move and effective_chance == 100:
                sentences.append(f"{target_prefix}{phrase}。")
            elif effective_chance == 100:
                sentences.append(f"100%の確率で{target_prefix}{phrase}。")
            else:
                sentences.append(f"{effective_chance}%の確率で{target_prefix}{phrase}。")
        else:
            if effective_chance < 100:
                sentences.append(f"{effective_chance}%の確率で{phrase}。")
            else:
                sentences.append(f"{phrase}。")

    return sentences, absorb_pct


def build_move_detail_row(
    enum_name: str,
    block: str,
    eval_fn: Callable[[str], int],
) -> tuple[str, int, str, str]:
    """Return (target_ja, contact_code, tags_pipe, effect_ja) for one preprocessed move."""
    if enum_name == "MOVE_NONE":
        return ("-", 2, "", "---")

    category_ident = _parse_ident_field(block, "category")
    is_status = (category_ident == "DAMAGE_CATEGORY_STATUS")
    target_ident = _parse_ident_field(block, "target")
    target_ja = TARGET_JA.get(target_ident, "相手1体")

    makes_contact = _parse_int_field(block, "makesContact", eval_fn, 0) != 0
    if makes_contact:
        contact_code = 1
    elif is_status and target_ident in NON_CONTACT_TARGETS:
        contact_code = 2
    else:
        contact_code = 0

    effect_ident = _parse_ident_field(block, "effect")
    priority = _parse_int_field(block, "priority", eval_fn, 0)
    accuracy = _parse_int_field(block, "accuracy", eval_fn, 0)
    recoil_pct = _parse_int_field(block, "recoilPercentage", eval_fn, 0)
    strike_count = _parse_int_field(block, "strikeCount", eval_fn, 0)
    multi_hit = _parse_int_field(block, "multiHit", eval_fn, 0) != 0
    always_crit = _parse_int_field(block, "alwaysCriticalHit", eval_fn, 0) != 0
    crit_stage = _parse_int_field(block, "criticalHitStage", eval_fn, 0)
    ignores_protect = _parse_int_field(block, "ignoresProtect", eval_fn, 0) != 0
    ignores_sub = _parse_int_field(block, "ignoresSubstitute", eval_fn, 0) != 0
    ignores_ability = _parse_int_field(block, "ignoresTargetAbility", eval_fn, 0) != 0
    thaws_user = _parse_int_field(block, "thawsUser", eval_fn, 0) != 0
    always_rain = _parse_int_field(block, "alwaysHitsInRain", eval_fn, 0) != 0
    always_snow = _parse_int_field(block, "alwaysHitsInHailSnow", eval_fn, 0) != 0
    acc50_sun = _parse_int_field(block, "accuracy50InSun", eval_fn, 0) != 0
    min_double = _parse_int_field(block, "minimizeDoubleDamage", eval_fn, 0) != 0
    cant_twice = _parse_int_field(block, "cantUseTwice", eval_fn, 0) != 0
    ignores_def_eva = _parse_int_field(block, "ignoresTargetDefenseEvasionStages", eval_fn, 0) != 0

    add_sentences, absorb_pct = _build_additional_sentences(block, is_status, target_ident, eval_fn)

    # Assemble crisp Champions battle property tags.
    tags: list[str] = []
    if always_crit:
        tags.append("確定急所")
    elif crit_stage >= 1:
        tags.append(f"急所+{crit_stage}")
    if strike_count >= 2:
        tags.append(f"{strike_count}回連続")
    elif multi_hit:
        tags.append("2〜5回連続")
    if recoil_pct > 0:
        tags.append(f"反動{_format_fraction(recoil_pct)}")
    elif effect_ident == "EFFECT_MAX_HP_50_RECOIL":
        tags.append("反動1/2")
    if absorb_pct > 0:
        tags.append(f"吸収{absorb_pct}%")
    if ignores_protect and target_ident not in NON_CONTACT_TARGETS:
        tags.append("まもる貫通")
    if ignores_sub and target_ident not in NON_CONTACT_TARGETS:
        tags.append("みがわり貫通")
    if ignores_ability:
        tags.append("特性無視")

    flag_tags = [
        ("soundMove", "音"),
        ("punchingMove", "パンチ"),
        ("bitingMove", "きば"),
        ("slicingMove", "斬撃"),
        ("ballisticMove", "弾"),
        ("windMove", "風"),
        ("powderMove", "粉"),
        ("pulseMove", "波動"),
        ("danceMove", "踊り"),
        ("healingMove", "回復"),
    ]
    for field, label in flag_tags:
        if _parse_int_field(block, field, eval_fn, 0) != 0:
            tags.append(label)
    if thaws_user:
        tags.append("こおり解除")

    # 1. Exact curated override if present.
    if enum_name in MOVE_OVERRIDES_JA:
        return (target_ja, contact_code, "|".join(tags), MOVE_OVERRIDES_JA[enum_name])

    # 2. Structured synthesis directly from compiled ROM .effect + .additionalEffects + flags.
    parts: list[str] = []

    if effect_ident == "EFFECT_PROTECT":
        pm = _parse_ident_field(block, "protectMethod")
        parts.append(PROTECT_JA.get(pm, EFFECT_BASE_JA["EFFECT_PROTECT"]))
    elif effect_ident == "EFFECT_WEATHER":
        wt = _parse_ident_field(block, "weatherType")
        w_ja = WEATHER_JA.get(wt, "特定天候")
        parts.append(f"5ターンの間、天気を{w_ja}にする。")
    elif effect_ident == "EFFECT_TERRAIN":
        tt = _parse_ident_field(block, "terrainType")
        t_ja = TERRAIN_JA.get(tt, "フィールド")
        parts.append(f"5ターンの間、{t_ja}を展開する。")
    elif effect_ident == "EFFECT_RECOIL":
        frac = _format_fraction(recoil_pct if recoil_pct > 0 else 25)
        parts.append(f"与えたダメージの{frac}の反動を受ける。")
    elif effect_ident == "EFFECT_FIXED_HP_DAMAGE":
        dmg = _parse_int_field(block, "fixedDamage", eval_fn, 0)
        if dmg > 0:
            parts.append(f"相性に関係なく固定で{dmg}ダメージを与える。")
        else:
            parts.append(EFFECT_BASE_JA["EFFECT_FIXED_HP_DAMAGE"])
    elif effect_ident == "EFFECT_DOUBLE_POWER_ON_ARG_STATUS":
        parts.append("相手が対応する状態異常のとき威力2倍になる。")
    elif effect_ident == "EFFECT_MAX_MOVE":
        if add_sentences:
            parts.append("ダイマックス専用技。")
        else:
            parts.append("ダイマックス専用の強力な攻撃技。")
    else:
        base = EFFECT_BASE_JA.get(effect_ident, "")
        if base:
            parts.append(base)

    # Multi-hit / crit / priority context for EFFECT_HIT moves without overrides.
    if effect_ident == "EFFECT_HIT":
        if strike_count >= 2:
            parts.append(f"{strike_count}回連続攻撃。")
        elif multi_hit:
            parts.append("2〜5回連続攻撃。")
        if always_crit:
            parts.append("必ず急所に当たる。")
        elif crit_stage >= 1:
            parts.append(f"急所に当たりやすい（急所ランク+{crit_stage}）。")
        if priority > 0:
            parts.append(f"優先度+{priority}の先制攻撃。")
        elif priority < 0:
            parts.append(f"優先度{priority}の後攻攻撃。")

    # Append all concrete secondary effects (with exact % probabilities).
    for s in add_sentences:
        existing = "".join(parts)
        if s in parts:
            continue
        if "状態異常を治す" in existing and "状態異常を回復する" in s:
            continue
        parts.append(s)

    # Append extra battle mechanics flags when not already stated.
    joined = "".join(parts)
    if ignores_def_eva and "ランク変化を無視" not in joined:
        parts.append("相手の防御・回避率のランク変化を無視して攻撃する。")
    if ignores_ability and "特性を無視" not in joined:
        parts.append("相手の特性を無視して攻撃する。")
    if always_rain and "雨時は必中" not in joined:
        if acc50_sun:
            parts.append("雨時は必中、晴れ時は命中50%。")
        else:
            parts.append("雨時は必中。")
    if always_snow and "雪" not in joined:
        parts.append("雪・あられ時は必中。")
    if min_double and "ちいさくなる" not in joined:
        parts.append("ちいさくなる状態の相手に必中・ダメージ2倍。")
    if cant_twice and "連続では使用できない" not in joined:
        parts.append("2ターン連続では使用できない。")
    if thaws_user and "こおり状態を治す" not in joined:
        parts.append("使用時に自分のこおり状態を治す。")
    if not is_status and accuracy == 0 and "必中" not in "".join(parts) and "必ず命中" not in "".join(parts):
        parts.append("回避率に関係なく必ず命中する。")

    if not parts:
        if is_status:
            parts.append("特殊な補助効果を発揮する。")
        elif target_ident == "TARGET_BOTH":
            parts.append("追加効果なしの相手全体攻撃。")
        elif target_ident == "TARGET_FOES_AND_ALLY":
            parts.append("追加効果なしの自分以外の全体攻撃。")
        else:
            parts.append("追加効果なしの通常攻撃。")

    effect_ja = "".join(parts).replace("\t", " ").replace("\n", " ").strip()
    return (target_ja, contact_code, "|".join(tags), effect_ja)
