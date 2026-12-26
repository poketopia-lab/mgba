#!/usr/bin/env python3
"""Validate mgba-poketopia battle_strings_ja.tsv for 100% StringID coverage,
valid placeholders, and zero unintended untranslated English leaks."""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ALLOWED_TOKENS = {
    "atk", "def", "eff", "scr", "defPlain",
    "atkPartner", "scrPartner",
    "pMon1", "pMon2", "oMon1", "oMon2",
    "buff1", "buff2", "buff3",
    "move", "lastMove", "item",
    "lastAbility", "atkAbility", "defAbility", "effAbility", "scrAbility",
    "moveType", "trainer1", "trainer2", "partner", "player",
    "atkTeam", "defTeam", "effTeam",
    "fallback",
}

ALLOWED_EMPTY_KEYS = {"S279", "S301", "S720"}
ALLOWED_ASCII_WORDS = {"Lv", "HP", "PP", "BP", "Exp"}


def validate(tsv_path: Path, expected_s_max: int = 722) -> list[str]:
    errors: list[str] = []
    if not tsv_path.is_file():
        return [f"Missing TSV file: {tsv_path}"]

    seen: dict[str, str] = {}
    lines = tsv_path.read_text(encoding="utf-8").splitlines()
    if not lines or lines[0] != "key\ttext":
        errors.append("Header must be exact 'key\\ttext'")

    for lineno, line in enumerate(lines[1:], start=2):
        if not line.strip():
            continue
        parts = line.split("\t")
        if len(parts) != 2:
            errors.append(f"Line {lineno}: expected 2 tab-separated columns, got {len(parts)}")
            continue
        key, text = parts
        if key in seen:
            errors.append(f"Line {lineno}: duplicate key {key}")
            continue
        seen[key] = text

        if not text and key not in ALLOWED_EMPTY_KEYS:
            errors.append(f"Line {lineno}: empty text for {key}")

        # Validate every {token} placeholder.
        for tok in re.findall(r"\{([^}]*)\}", text):
            if tok not in ALLOWED_TOKENS:
                errors.append(f"Line {lineno} ({key}): unknown placeholder {{{tok}}}")

        # Strip placeholders and inspect for leftover untranslated English words (>=4 ASCII letters).
        stripped = re.sub(r"\{[^}]*\}", "", text)
        for word in re.findall(r"[A-Za-z]{4,}", stripped):
            if word not in ALLOWED_ASCII_WORDS:
                errors.append(f"Line {lineno} ({key}): unexpected English word '{word}' in '{text}'")

    # Required S8..S722 coverage (all 715 gBattleStringsTable IDs).
    for sid in range(8, expected_s_max + 1):
        k = f"S{sid}"
        if k not in seen:
            errors.append(f"Missing table entry: {k}")

    # Required V1..V39 special switch variants + V101..V106 Champions 4x/0.25x overrides.
    for vid in list(range(1, 40)) + list(range(101, 107)):
        k = f"V{vid}"
        if k not in seen:
            errors.append(f"Missing special variant: {k}")

    # Required C0..C115 Hoenn + FRLG trainer classes.
    for cid in range(0, 116):
        k = f"C{cid}"
        if k not in seen:
            errors.append(f"Missing trainer class: {k}")

    return errors


def main() -> int:
    ap = argparse.ArgumentParser(description="Validate battle_strings_ja.tsv")
    ap.add_argument(
        "tsv",
        nargs="?",
        default=str(Path(__file__).resolve().parent / "battle_strings_ja.tsv"),
    )
    args = ap.parse_args()
    errs = validate(Path(args.tsv))
    if errs:
        for e in errs[:30]:
            print(f"ERROR: {e}", file=sys.stderr)
        print(f"BATTLE_STRINGS_CHECK: FAIL ({len(errs)} errors)", file=sys.stderr)
        return 1
    print("BATTLE_STRINGS_CHECK: PASS (715 StringIDs + 45 variants + 116 trainer classes validated)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
