#!/usr/bin/env python3
# Copyright (c) 2026 Poketopia Lab
"""Real-ROM validation and safe runtime weight promotion orchestrator.

Builds ``build/poketopia_rom_eval`` against ``build/libmgba.so`` when missing or
stale, runs baseline vs candidate head-to-head Colosseum matches on the real
``pokeemerald.gba`` ROM with live ``HPTL`` execution and ``HPT8`` Battle Timer
verification, evaluates the 3 strict promotion gates per format, and promotes
ONLY passing candidate TSVs into ``tools/poketopia_assets/`` and
``build/poketopia_assets/``.
"""
from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from typing import Any

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import train_battle_ai_ga as ga  # type: ignore[import-not-found]

HARD_MAX_MS_LIMIT = 55000
STRICT_TURN_BUDGET_MS = 60000
EXCESS_SWITCH_RATE_SLACK = 0.05
SEED_COLLAPSE_SLACK = 0.05
NON_VANILLA_TIE_KO_MARGIN = 0.05

MODE_SPECS: dict[str, dict[str, Any]] = {
    "vanilla": {"expected_mask": 0x40, "suffix": ""},
    "passive": {"expected_mask": 0x60, "suffix": "_passive"},
    "balance": {"expected_mask": 0x5F, "suffix": "_balance"},
    "full":    {"expected_mask": 0x7F, "suffix": "_full"},
}


def weights_filename_for_mode(fmt: str, mode: str = "vanilla") -> str:
    """Return canonical battle weights TSV filename for ``(fmt, mode)``."""
    if mode not in MODE_SPECS:
        raise ValueError(f"Unknown mode {mode!r}; expected one of {tuple(MODE_SPECS)}")
    if fmt not in ("singles", "doubles"):
        raise ValueError(f"Unknown format {fmt!r}; expected 'singles' or 'doubles'")
    return f"battle_weights_{fmt}{MODE_SPECS[mode]['suffix']}.tsv"


def _resolve_default_baseline_path(
    source_assets_dir: Path,
    fmt: str,
    mode: str,
) -> Path:
    """Return mode-specific override TSV if present, else fall back to vanilla TSV."""
    mode_path = source_assets_dir / weights_filename_for_mode(fmt, mode)
    if mode_path.is_file():
        return mode_path
    return source_assets_dir / weights_filename_for_mode(fmt, "vanilla")


def _require_int(obj: dict[str, Any], key: str, label: str, reasons: list[str]) -> int | None:
    """Validate that ``obj[key]`` is present and an exact ``int`` (excluding ``bool``)."""
    if key not in obj:
        reasons.append(f"missing required key {label}.{key}")
        return None
    val = obj[key]
    if isinstance(val, bool) or not isinstance(val, int):
        reasons.append(f"invalid int for {label}.{key}: {val!r}")
        return None
    return val


def _require_float(obj: dict[str, Any], key: str, label: str, reasons: list[str]) -> float | None:
    """Validate that ``obj[key]`` is present and a finite real number (excluding ``bool``)."""
    if key not in obj:
        reasons.append(f"missing required key {label}.{key}")
        return None
    val = obj[key]
    if isinstance(val, bool) or not isinstance(val, (int, float)) or not math.isfinite(float(val)):
        reasons.append(f"invalid finite number for {label}.{key}: {val!r}")
        return None
    return float(val)


def _require_bool(obj: dict[str, Any], key: str, label: str, reasons: list[str]) -> bool | None:
    """Validate that ``obj[key]`` is present and an exact ``bool``."""
    if key not in obj:
        reasons.append(f"missing required key {label}.{key}")
        return None
    val = obj[key]
    if not isinstance(val, bool):
        reasons.append(f"invalid bool for {label}.{key}: {val!r}")
        return None
    return val


def _evaluate_runtime_and_budget_gates(
    candidate: dict[str, Any],
    verify_timer: bool,
    mode: str,
    label_prefix: str = "",
) -> tuple[bool, bool, list[str], list[str]]:
    """Evaluate Gate 1 (runtime integrity) and Gate 2 (time budget) for one summary."""
    prefix = f"{label_prefix}" if label_prefix else ""
    expected_mask = MODE_SPECS[mode]["expected_mask"]

    g1_reasons: list[str] = []
    match_count = _require_int(candidate, "matchCount", f"{prefix}candidate", g1_reasons)
    completed = _require_int(candidate, "completedMatches", f"{prefix}candidate", g1_reasons)
    crashes = _require_int(candidate, "crashesOrHangs", f"{prefix}candidate", g1_reasons)
    hptl_errors = _require_int(candidate, "totalHptlErrors", f"{prefix}candidate", g1_reasons)
    hptl_thinks = _require_int(candidate, "totalHptlThinks", f"{prefix}candidate", g1_reasons)
    if "modeMaskOk" in candidate:
        mode_ok = _require_bool(candidate, "modeMaskOk", f"{prefix}candidate", g1_reasons)
        if mode_ok is False:
            g1_reasons.append(f"modeMaskOk is not True for mode={mode}")
        if "expectedModeMask" in candidate:
            exp_val = _require_int(candidate, "expectedModeMask", f"{prefix}candidate", g1_reasons)
            if exp_val is not None and exp_val != expected_mask:
                g1_reasons.append(f"expectedModeMask=0x{exp_val:02X} != 0x{expected_mask:02X}")
        if "observedModeMask" in candidate:
            obs_val = _require_int(candidate, "observedModeMask", f"{prefix}candidate", g1_reasons)
            if obs_val is not None and obs_val != expected_mask:
                g1_reasons.append(f"observedModeMask=0x{obs_val:02X} != 0x{expected_mask:02X}")
    elif mode == "vanilla":
        vanilla_ok = _require_bool(candidate, "vanillaMaskOk", f"{prefix}candidate", g1_reasons)
        if vanilla_ok is False:
            g1_reasons.append("vanillaMaskOk is not True")
    else:
        g1_reasons.append(f"missing required key {prefix}candidate.modeMaskOk")
    timer_ok = _require_bool(candidate, "timerVerified", f"{prefix}candidate", g1_reasons) if verify_timer else True

    if match_count is not None and completed is not None and (match_count <= 0 or completed != match_count):
        g1_reasons.append(f"incomplete matches ({completed}/{match_count})")
    if crashes is not None and crashes != 0:
        g1_reasons.append(f"crashesOrHangs={crashes}")
    if hptl_errors is not None and hptl_errors != 0:
        g1_reasons.append(f"totalHptlErrors={hptl_errors}")
    if hptl_thinks is not None and hptl_thinks <= 0:
        g1_reasons.append(f"totalHptlThinks={hptl_thinks}")
    if verify_timer and timer_ok is False:
        g1_reasons.append("timerVerified is not True")

    g2_reasons: list[str] = []
    max_ms = _require_int(candidate, "maxHptlElapsedMs", f"{prefix}candidate", g2_reasons)
    timeouts = _require_int(candidate, "totalHptlTimeouts", f"{prefix}candidate", g2_reasons)
    if max_ms is not None and (max_ms < 0 or max_ms >= STRICT_TURN_BUDGET_MS or max_ms > HARD_MAX_MS_LIMIT):
        g2_reasons.append(f"maxHptlElapsedMs={max_ms} out of bounds [0..{HARD_MAX_MS_LIMIT}]")
    if timeouts is not None and timeouts != 0:
        g2_reasons.append(f"totalHptlTimeouts={timeouts}")

    return len(g1_reasons) == 0, len(g2_reasons) == 0, g1_reasons, g2_reasons


def evaluate_promotion_gates(
    baseline: dict[str, Any],
    candidate: dict[str, Any],
    verify_timer: bool = True,
    mode: str = "vanilla",
) -> tuple[bool, list[str], dict[str, bool]]:
    """Evaluate all 3 strict real-ROM promotion gates for one format and seed.

    Fails closed when any required summary key is missing or has an invalid type.

    Args:
        baseline: Summary dictionary returned by ``poketopia_rom_eval`` for baseline weights.
        candidate: Summary dictionary returned by ``poketopia_rom_eval`` for candidate weights.
        verify_timer: When True, require ``candidate["timerVerified"] is True``.
        mode: Target mode preset (``vanilla``, ``passive``, ``balance``, ``full``).

    Returns:
        Tuple ``(passed, failure_reasons, gate_results)`` where ``gate_results``
        contains ``gate1_runtime_ok``, ``gate2_time_budget_ok``, and ``gate3_perf_ok``.
    """
    if mode not in MODE_SPECS:
        return (
            False,
            [f"Gate1: unknown mode {mode!r}"],
            {"gate1_runtime_ok": False, "gate2_time_budget_ok": False, "gate3_perf_ok": False},
        )

    reasons: list[str] = []
    gate1_ok, gate2_ok, g1_reasons, g2_reasons = _evaluate_runtime_and_budget_gates(
        candidate, verify_timer=verify_timer, mode=mode
    )
    reasons.extend(f"Gate1: {r}" for r in g1_reasons)
    reasons.extend(f"Gate2: {r}" for r in g2_reasons)

    g3_reasons: list[str] = []
    base_wr = _require_float(baseline, "npcWinRate", "baseline", g3_reasons)
    cand_wr = _require_float(candidate, "npcWinRate", "candidate", g3_reasons)
    base_ko = _require_float(baseline, "avgNpcKoDiff", "baseline", g3_reasons)
    cand_ko = _require_float(candidate, "avgNpcKoDiff", "candidate", g3_reasons)
    base_sw = _require_float(baseline, "excessSwitchRate", "baseline", g3_reasons)
    cand_sw = _require_float(candidate, "excessSwitchRate", "candidate", g3_reasons)

    if base_wr is not None and cand_wr is not None and base_ko is not None and cand_ko is not None:
        if cand_wr < base_wr - 1e-12:
            g3_reasons.append(f"npcWinRate regressed ({cand_wr:.4f} < {base_wr:.4f})")
        elif abs(cand_wr - base_wr) <= 1e-12 and cand_ko < base_ko - 1e-6:
            g3_reasons.append(f"tied npcWinRate ({cand_wr:.4f}) with lower avgNpcKoDiff ({cand_ko:.4f} < {base_ko:.4f})")
    if base_sw is not None and cand_sw is not None and cand_sw > base_sw + EXCESS_SWITCH_RATE_SLACK + 1e-12:
        g3_reasons.append(
            f"excessSwitchRate regressed ({cand_sw:.4f} > {base_sw:.4f} + {EXCESS_SWITCH_RATE_SLACK:.2f})"
        )
    gate3_ok = len(g3_reasons) == 0
    reasons.extend(f"Gate3: {r}" for r in g3_reasons)

    gate_results = {
        "gate1_runtime_ok": gate1_ok,
        "gate2_time_budget_ok": gate2_ok,
        "gate3_perf_ok": gate3_ok,
    }
    return (gate1_ok and gate2_ok and gate3_ok), reasons, gate_results


def evaluate_dual_seed_promotion(
    seed_results: list[tuple[int, dict[str, Any], dict[str, Any]]],
    verify_timer: bool = True,
    mode: str = "vanilla",
) -> tuple[bool, list[str], dict[str, bool], dict[str, Any]]:
    """Evaluate per-seed stability and pooled dual-seed promotion gates for one mode/format.

    Enforces:
      - Gate 1 & Gate 2 on EVERY evaluated seed (zero crashes, complete matches,
        zero HPTL errors/timeouts, modeMaskOk, timerVerified, 0 <= maxMs <= 55000).
      - Per-seed Gate 3 floor: no severe collapse (``cand_wr >= base_wr - 0.05``)
        and ``cand_exSw <= base_exSw + 0.05`` on every seed.
      - Pooled Gate 3 across all seeds:
        * ``vanilla``: non-regressing (``cand_wr >= base_wr``, and on tie
          ``cand_ko >= base_ko - 1e-6``).
        * ``passive`` / ``balance`` / ``full``: strictly beats baseline before
          creating a new override TSV (``cand_wr > base_wr``, or tied WR with
          ``cand_ko >= base_ko + 0.05``).
    """
    if mode not in MODE_SPECS:
        return (
            False,
            [f"Gate1: unknown mode {mode!r}"],
            {"gate1_runtime_ok": False, "gate2_time_budget_ok": False, "gate3_perf_ok": False},
            {},
        )
    if not seed_results:
        return (
            False,
            ["Gate1: no seed results provided"],
            {"gate1_runtime_ok": False, "gate2_time_budget_ok": False, "gate3_perf_ok": False},
            {},
        )

    reasons: list[str] = []
    gate1_ok = True
    gate2_ok = True
    gate3_ok = True

    base_comp_total = 0
    cand_comp_total = 0
    base_mc_total = 0
    cand_mc_total = 0
    base_wr_sum = 0.0
    cand_wr_sum = 0.0
    base_ko_sum = 0.0
    cand_ko_sum = 0.0
    base_sw_sum = 0.0
    cand_sw_sum = 0.0
    max_elapsed_all = 0
    total_thinks_all = 0
    per_seed_valid_for_pool = True

    for seed, baseline, candidate in seed_results:
        label = f"seed={seed} "
        s_g1, s_g2, g1_r, g2_r = _evaluate_runtime_and_budget_gates(
            candidate, verify_timer=verify_timer, mode=mode, label_prefix=label
        )
        if not s_g1:
            gate1_ok = False
            reasons.extend(f"Gate1[{seed}]: {r}" for r in g1_r)
        if not s_g2:
            gate2_ok = False
            reasons.extend(f"Gate2[{seed}]: {r}" for r in g2_r)

        c_ms = candidate.get("maxHptlElapsedMs")
        if isinstance(c_ms, int) and not isinstance(c_ms, bool) and c_ms > max_elapsed_all:
            max_elapsed_all = c_ms
        c_th = candidate.get("totalHptlThinks")
        if isinstance(c_th, int) and not isinstance(c_th, bool):
            total_thinks_all += c_th

        s_g3_reasons: list[str] = []
        b_mc = _require_int(baseline, "matchCount", f"{label}baseline", s_g3_reasons)
        b_comp = _require_int(baseline, "completedMatches", f"{label}baseline", s_g3_reasons)
        c_mc = _require_int(candidate, "matchCount", f"{label}candidate", s_g3_reasons)
        c_comp = _require_int(candidate, "completedMatches", f"{label}candidate", s_g3_reasons)
        b_wr = _require_float(baseline, "npcWinRate", f"{label}baseline", s_g3_reasons)
        c_wr = _require_float(candidate, "npcWinRate", f"{label}candidate", s_g3_reasons)
        b_ko = _require_float(baseline, "avgNpcKoDiff", f"{label}baseline", s_g3_reasons)
        c_ko = _require_float(candidate, "avgNpcKoDiff", f"{label}candidate", s_g3_reasons)
        b_sw = _require_float(baseline, "excessSwitchRate", f"{label}baseline", s_g3_reasons)
        c_sw = _require_float(candidate, "excessSwitchRate", f"{label}candidate", s_g3_reasons)

        if (
            b_mc is None or b_comp is None or c_mc is None or c_comp is None
            or b_mc <= 0 or b_comp <= 0 or c_mc <= 0 or c_comp <= 0
            or b_wr is None or c_wr is None or b_ko is None or c_ko is None
            or b_sw is None or c_sw is None
        ):
            per_seed_valid_for_pool = False
            if not s_g3_reasons:
                s_g3_reasons.append("invalid match/completed counts for pooling")
        else:
            if c_sw > b_sw + EXCESS_SWITCH_RATE_SLACK + 1e-12:
                s_g3_reasons.append(
                    f"excessSwitchRate regressed ({c_sw:.4f} > {b_sw:.4f} + {EXCESS_SWITCH_RATE_SLACK:.2f})"
                )
            if c_wr < b_wr - SEED_COLLAPSE_SLACK - 1e-12:
                s_g3_reasons.append(
                    f"severe seed collapse in npcWinRate ({c_wr:.4f} < {b_wr:.4f} - {SEED_COLLAPSE_SLACK:.2f})"
                )
            base_comp_total += b_comp
            cand_comp_total += c_comp
            base_mc_total += b_mc
            cand_mc_total += c_mc
            base_wr_sum += b_wr * b_comp
            cand_wr_sum += c_wr * c_comp
            base_ko_sum += b_ko * b_comp
            cand_ko_sum += c_ko * c_comp
            base_sw_sum += b_sw * b_mc
            cand_sw_sum += c_sw * c_mc

        if s_g3_reasons:
            gate3_ok = False
            reasons.extend(f"Gate3[{seed}]: {r}" for r in s_g3_reasons)

    pooled: dict[str, Any] = {
        "seedCount": len(seed_results),
        "maxHptlElapsedMs": max_elapsed_all,
        "totalHptlThinks": total_thinks_all,
    }
    if per_seed_valid_for_pool and base_comp_total > 0 and cand_comp_total > 0:
        p_base_wr = base_wr_sum / base_comp_total
        p_cand_wr = cand_wr_sum / cand_comp_total
        p_base_ko = base_ko_sum / base_comp_total
        p_cand_ko = cand_ko_sum / cand_comp_total
        p_base_sw = base_sw_sum / base_mc_total
        p_cand_sw = cand_sw_sum / cand_mc_total
        pooled.update({
            "baseCompletedMatches": base_comp_total,
            "candCompletedMatches": cand_comp_total,
            "baseNpcWinRate": p_base_wr,
            "candNpcWinRate": p_cand_wr,
            "baseAvgNpcKoDiff": p_base_ko,
            "candAvgNpcKoDiff": p_cand_ko,
            "baseExcessSwitchRate": p_base_sw,
            "candExcessSwitchRate": p_cand_sw,
        })
        if p_cand_sw > p_base_sw + EXCESS_SWITCH_RATE_SLACK + 1e-12:
            gate3_ok = False
            reasons.append(
                f"Gate3[pooled]: excessSwitchRate regressed ({p_cand_sw:.4f} > {p_base_sw:.4f} + {EXCESS_SWITCH_RATE_SLACK:.2f})"
            )
        if mode == "vanilla":
            if p_cand_wr < p_base_wr - 1e-12:
                gate3_ok = False
                reasons.append(f"Gate3[pooled]: npcWinRate regressed ({p_cand_wr:.4f} < {p_base_wr:.4f})")
            elif abs(p_cand_wr - p_base_wr) <= 1e-12 and p_cand_ko < p_base_ko - 1e-6:
                gate3_ok = False
                reasons.append(
                    f"Gate3[pooled]: tied npcWinRate ({p_cand_wr:.4f}) with lower avgNpcKoDiff ({p_cand_ko:.4f} < {p_base_ko:.4f})"
                )
        else:
            strict_wr_win = p_cand_wr > p_base_wr + 1e-12
            tied_ko_win = abs(p_cand_wr - p_base_wr) <= 1e-12 and p_cand_ko >= p_base_ko + NON_VANILLA_TIE_KO_MARGIN - 1e-12
            if not (strict_wr_win or tied_ko_win):
                gate3_ok = False
                reasons.append(
                    f"Gate3[pooled]: mode={mode} candidate did not strictly beat baseline "
                    f"(wr {p_cand_wr:.4f} vs {p_base_wr:.4f}, koDiff {p_cand_ko:+.4f} vs {p_base_ko:+.4f})"
                )
    else:
        gate3_ok = False

    gate_results = {
        "gate1_runtime_ok": gate1_ok,
        "gate2_time_budget_ok": gate2_ok,
        "gate3_perf_ok": gate3_ok,
    }
    return (gate1_ok and gate2_ok and gate3_ok), reasons, gate_results, pooled


def ensure_rom_eval_bin(repo_root: Path, eval_bin: Path) -> Path:
    """Compile ``poketopia_rom_eval`` against ``build/libmgba.so`` when missing or stale."""
    src_path = repo_root / "tools" / "poketopia_assets" / "poketopia_rom_eval.c"
    hdr_path = repo_root / "include" / "mgba" / "internal" / "gba" / "poketopia_ext.h"
    lib_dir = repo_root / "build"
    lib_path = lib_dir / "libmgba.so"

    needs_build = not eval_bin.is_file()
    if not needs_build:
        bin_mtime = eval_bin.stat().st_mtime
        for dep in (src_path, hdr_path, lib_path):
            if dep.is_file() and dep.stat().st_mtime > bin_mtime:
                needs_build = True
                break

    if not needs_build:
        return eval_bin

    eval_bin.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        "cc",
        "-std=c11",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        f"-I{repo_root / 'include'}",
        f"-I{lib_dir / 'include'}",
        str(src_path),
        f"-L{lib_dir}",
        "-lmgba",
        f"-Wl,-rpath,{lib_dir}",
        "-o",
        str(eval_bin),
    ]
    proc = subprocess.run(cmd, text=True, capture_output=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"Failed to compile {eval_bin}:\n{proc.stderr}")
    return eval_bin


def _atomic_write_text(dest: Path, text: str) -> None:
    """Write ``text`` to ``dest`` atomically via a same-directory temp file + os.replace."""
    dest.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{dest.name}.", dir=str(dest.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp_name, dest)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def validate_candidate_tsv(candidate_path: Path, cli_bin: Path | None = None) -> dict[str, int]:
    """Validate exact 38-key non-negative weight TSV via GA loader and optional battle CLI."""
    weights = ga.load_weights_tsv(candidate_path)
    negatives = [k for k, v in weights.items() if v < 0]
    if negatives:
        raise ValueError(f"{candidate_path}: negative weight values disallowed: {', '.join(negatives)}")
    if cli_bin is not None and cli_bin.is_file():
        proc = subprocess.run(
            [str(cli_bin), "--weights-dump", str(candidate_path)],
            text=True,
            capture_output=True,
            check=False,
        )
        if proc.returncode != 0:
            raise ValueError(f"poketopia_battle_cli --weights-dump failed for {candidate_path}: {proc.stderr.strip()}")
    return weights


def promote_weights(
    candidate_path: Path,
    fmt: str,
    source_assets_dir: Path,
    build_assets_dir: Path,
    cli_bin: Path | None = None,
    mode: str = "vanilla",
) -> None:
    """Validate and atomically promote a passing candidate TSV to source and build asset dirs."""
    validate_candidate_tsv(candidate_path, cli_bin=cli_bin)
    text = candidate_path.read_text(encoding="utf-8")
    filename = weights_filename_for_mode(fmt, mode)
    _atomic_write_text(source_assets_dir / filename, text)
    _atomic_write_text(build_assets_dir / filename, text)


def run_rom_eval(
    eval_bin: Path,
    rom_path: Path,
    assets_dir: Path,
    fmt: str,
    matches: int,
    seed: int,
    weights_singles: Path | None,
    weights_doubles: Path | None,
    save_path: Path | None,
    verify_timer: bool,
    max_frames_per_match: int,
    mode: str = "vanilla",
) -> dict[str, Any]:
    """Invoke ``poketopia_rom_eval`` once and parse its single JSON output line."""
    if mode not in MODE_SPECS:
        raise ValueError(f"Unknown mode {mode!r}; expected one of {tuple(MODE_SPECS)}")
    cmd = [
        str(eval_bin),
        "--rom", str(rom_path),
        "--assets", str(assets_dir),
        "--mode", mode,
        "--format", fmt,
        "--matches", str(matches),
        "--seed", str(seed),
        "--max-frames-per-match", str(max_frames_per_match),
    ]
    if save_path is not None:
        cmd.extend(["--save", str(save_path)])
    if weights_singles is not None:
        cmd.extend(["--weights-singles", str(weights_singles)])
    if weights_doubles is not None:
        cmd.extend(["--weights-doubles", str(weights_doubles)])
    if verify_timer:
        cmd.append("--verify-timer")

    timeout_sec = max(180, matches * 120)
    proc = subprocess.run(cmd, text=True, capture_output=True, timeout=timeout_sec, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"poketopia_rom_eval ({fmt}) failed (rc={proc.returncode}):\n"
            f"stderr={proc.stderr.strip()}\nstdout={proc.stdout.strip()}"
        )
    lines = [ln for ln in proc.stdout.strip().splitlines() if ln.strip()]
    if len(lines) != 1:
        raise RuntimeError(
            f"poketopia_rom_eval ({fmt}) expected exactly 1 stdout JSON line, "
            f"got {len(lines)}: {proc.stdout.strip()!r}"
        )
    return json.loads(lines[0])


def _resolve_formats(args: argparse.Namespace) -> tuple[list[str], bool]:
    """Resolve requested formats and whether run is baseline-only smoke mode."""
    has_cs = args.candidate_singles is not None
    has_cd = args.candidate_doubles is not None
    if not has_cs and not has_cd:
        if args.format == "singles":
            return ["singles"], True
        if args.format == "doubles":
            return ["doubles"], True
        return ["singles", "doubles"], True

    if args.format == "singles":
        return ["singles"], False
    if args.format == "doubles":
        return ["doubles"], False
    if args.format == "both":
        return ["singles", "doubles"], False

    # auto: infer from supplied candidate flags.
    fmts: list[str] = []
    if has_cs:
        fmts.append("singles")
    if has_cd:
        fmts.append("doubles")
    return fmts, False


def main() -> int:
    """CLI entrypoint for real-ROM Battle AI validation and promotion."""
    repo_root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description="Validate and promote Poketopia Battle AI weights on real pokeemerald.gba.")
    parser.add_argument("--rom", type=Path, required=True, help="Path to pokeemerald.gba.")
    parser.add_argument("--save", type=Path, default=None, help="Optional reference .sav (copied to temp; never mutated).")
    parser.add_argument("--assets", type=Path, default=repo_root / "build" / "poketopia_assets", help="Runtime assets directory.")
    parser.add_argument(
        "--source-assets",
        type=Path,
        default=repo_root / "tools" / "poketopia_assets",
        help="Committed source weights directory.",
    )
    parser.add_argument(
        "--baseline-singles",
        type=Path,
        default=None,
        help="Baseline singles weights TSV (default: mode override TSV if present, else vanilla).",
    )
    parser.add_argument(
        "--baseline-doubles",
        type=Path,
        default=None,
        help="Baseline doubles weights TSV (default: mode override TSV if present, else vanilla).",
    )
    parser.add_argument("--candidate-singles", type=Path, default=None, help="Candidate singles weights TSV.")
    parser.add_argument("--candidate-doubles", type=Path, default=None, help="Candidate doubles weights TSV.")
    parser.add_argument(
        "--mode",
        choices=tuple(MODE_SPECS),
        default="vanilla",
        help="Balance/passive mode preset (vanilla=0x40, passive=0x60, balance=0x5F, full=0x7F).",
    )
    parser.add_argument(
        "--format",
        choices=("auto", "both", "singles", "doubles"),
        default="auto",
        help="Format(s) to evaluate (default: inferred from --candidate-* flags, or both for smoke).",
    )
    parser.add_argument("--matches", type=int, default=20, help="Matches per format per side per seed (default: 20).")
    parser.add_argument("--seed", type=int, default=None, help="Single deterministic RNG seed (backwards-compatible).")
    parser.add_argument(
        "--seeds",
        type=str,
        default=None,
        help="Comma-separated RNG seeds (default: '42,123' with --promote, else '42').",
    )
    parser.add_argument("--max-frames-per-match", type=int, default=180000, help="Frame cap per match.")
    parser.add_argument(
        "--verify-timer",
        dest="verify_timer",
        action="store_true",
        default=True,
        help="Verify HPT8 battle timer ticks down during player input (default: ON).",
    )
    parser.add_argument("--no-verify-timer", dest="verify_timer", action="store_false", help="Disable HPT8 timer check.")
    parser.add_argument("--promote", action="store_true", help="Atomically promote passing candidate TSVs.")
    parser.add_argument(
        "--eval-bin",
        type=Path,
        default=repo_root / "build" / "poketopia_rom_eval",
        help="Path to poketopia_rom_eval binary (auto-built if missing or stale).",
    )
    parser.add_argument(
        "--cli-bin",
        type=Path,
        default=repo_root / "build" / "poketopia_battle_cli",
        help="Path to poketopia_battle_cli for --weights-dump validation.",
    )
    parser.add_argument(
        "--report-out",
        type=Path,
        default=repo_root / "build" / "ga_logs" / "rom_eval_report.json",
        help="Output JSON report path.",
    )
    args = parser.parse_args()

    rom_path = args.rom.resolve()
    save_path = args.save.resolve() if args.save is not None else None
    assets_dir = args.assets.resolve()
    source_assets_dir = args.source_assets.resolve()
    cli_bin = args.cli_bin.resolve() if args.cli_bin is not None else None
    eval_bin = args.eval_bin.resolve()
    if eval_bin == (repo_root / "build" / "poketopia_rom_eval").resolve():
        eval_bin = ensure_rom_eval_bin(repo_root, eval_bin)

    formats, baseline_only = _resolve_formats(args)
    if not baseline_only:
        if "singles" in formats and args.candidate_singles is None:
            parser.error("--candidate-singles is required when evaluating singles")
        if "doubles" in formats and args.candidate_doubles is None:
            parser.error("--candidate-doubles is required when evaluating doubles")

    if args.seeds is not None:
        raw_seeds = [tok.strip() for tok in args.seeds.split(",") if tok.strip()]
        if not raw_seeds:
            parser.error("--seeds must contain at least one integer seed")
        try:
            seeds = [int(tok) for tok in raw_seeds]
        except ValueError:
            parser.error(f"invalid --seeds value: {args.seeds!r}")
    elif args.seed is not None:
        seeds = [int(args.seed)]
    elif args.promote:
        seeds = [42, 123]
    else:
        seeds = [42]

    mode = str(args.mode)
    base_s_default = _resolve_default_baseline_path(source_assets_dir, "singles", mode)
    base_d_default = _resolve_default_baseline_path(source_assets_dir, "doubles", mode)
    base_s = args.baseline_singles.resolve() if args.baseline_singles is not None else base_s_default.resolve()
    base_d = args.baseline_doubles.resolve() if args.baseline_doubles is not None else base_d_default.resolve()

    report: dict[str, Any] = {
        "rom": str(rom_path),
        "save": str(save_path) if save_path else None,
        "assets": str(assets_dir),
        "mode": mode,
        "expectedModeMask": MODE_SPECS[mode]["expected_mask"],
        "matches": int(args.matches),
        "seed": int(seeds[0]),
        "seeds": seeds,
        "verifyTimer": bool(args.verify_timer),
        "baselineOnly": baseline_only,
        "formats": {},
    }

    all_passed = True
    for fmt in formats:
        per_seed_records: list[dict[str, Any]] = []
        per_seed_pairs: list[tuple[int, dict[str, Any], dict[str, Any]]] = []

        if baseline_only:
            for s in seeds:
                baseline_res = run_rom_eval(
                    eval_bin=eval_bin,
                    rom_path=rom_path,
                    assets_dir=assets_dir,
                    fmt=fmt,
                    matches=args.matches,
                    seed=s,
                    weights_singles=base_s,
                    weights_doubles=base_d,
                    save_path=save_path,
                    verify_timer=args.verify_timer,
                    max_frames_per_match=args.max_frames_per_match,
                    mode=mode,
                )
                passed, reasons, gates = evaluate_promotion_gates(
                    baseline_res, baseline_res, verify_timer=args.verify_timer, mode=mode
                )
                per_seed_records.append({
                    "seed": s,
                    "baseline": baseline_res,
                    "candidate": None,
                    "passed": passed,
                    "gates": gates,
                    "failureReasons": reasons,
                })
                if not passed:
                    all_passed = False
                mask_ok = baseline_res.get("modeMaskOk", baseline_res.get("vanillaMaskOk"))
                obs_mask = baseline_res.get("observedModeMask")
                mask_str = f"0x{obs_mask:02X}" if isinstance(obs_mask, int) and not isinstance(obs_mask, bool) else str(obs_mask)
                wr = baseline_res.get("npcWinRate")
                ko = baseline_res.get("avgNpcKoDiff")
                wr_str = f"{wr:.3f}" if isinstance(wr, (int, float)) else str(wr)
                ko_str = f"{ko:+.2f}" if isinstance(ko, (int, float)) else str(ko)
                print(
                    f"[rom-eval:{mode}:{fmt}:seed={s}:smoke] passed={passed} "
                    f"completed={baseline_res.get('completedMatches')}/{baseline_res.get('matchCount')} "
                    f"npcWinRate={wr_str} koDiff={ko_str} "
                    f"thinks={baseline_res.get('totalHptlThinks')} maxMs={baseline_res.get('maxHptlElapsedMs')} "
                    f"mask={mask_str} maskOk={mask_ok} timer={baseline_res.get('timerVerified')}"
                )
                if reasons:
                    print(f"  failure reasons: {'; '.join(reasons)}")

            first = per_seed_records[0]
            fmt_passed = all(rec["passed"] for rec in per_seed_records)
            report["formats"][fmt] = {
                "baseline": first["baseline"],
                "candidate": None,
                "perSeed": per_seed_records,
                "passed": fmt_passed,
                "gates": first["gates"],
                "failureReasons": [r for rec in per_seed_records for r in rec["failureReasons"]],
                "promoted": False,
            }
            continue

        cand_path = (args.candidate_singles if fmt == "singles" else args.candidate_doubles).resolve()
        cand_s = cand_path if fmt == "singles" else base_s
        cand_d = cand_path if fmt == "doubles" else base_d
        for s in seeds:
            baseline_res = run_rom_eval(
                eval_bin=eval_bin,
                rom_path=rom_path,
                assets_dir=assets_dir,
                fmt=fmt,
                matches=args.matches,
                seed=s,
                weights_singles=base_s,
                weights_doubles=base_d,
                save_path=save_path,
                verify_timer=args.verify_timer,
                max_frames_per_match=args.max_frames_per_match,
                mode=mode,
            )
            cand_res = run_rom_eval(
                eval_bin=eval_bin,
                rom_path=rom_path,
                assets_dir=assets_dir,
                fmt=fmt,
                matches=args.matches,
                seed=s,
                weights_singles=cand_s,
                weights_doubles=cand_d,
                save_path=save_path,
                verify_timer=args.verify_timer,
                max_frames_per_match=args.max_frames_per_match,
                mode=mode,
            )
            s_pass, s_reasons, s_gates = evaluate_promotion_gates(
                baseline_res, cand_res, verify_timer=args.verify_timer, mode=mode
            )
            per_seed_pairs.append((s, baseline_res, cand_res))
            per_seed_records.append({
                "seed": s,
                "baseline": baseline_res,
                "candidate": cand_res,
                "passed": s_pass,
                "gates": s_gates,
                "failureReasons": s_reasons,
            })

        passed, reasons, gates, pooled = evaluate_dual_seed_promotion(
            per_seed_pairs, verify_timer=args.verify_timer, mode=mode
        )
        promoted = False
        if passed and args.promote:
            promote_weights(cand_path, fmt, source_assets_dir, assets_dir, cli_bin=cli_bin, mode=mode)
            promoted = True
        elif not passed:
            all_passed = False

        report["formats"][fmt] = {
            "baseline": per_seed_pairs[0][1],
            "candidate": per_seed_pairs[0][2],
            "candidatePath": str(cand_path),
            "perSeed": per_seed_records,
            "pooled": pooled,
            "passed": passed,
            "gates": gates,
            "failureReasons": reasons,
            "promoted": promoted,
        }
        p_bwr = pooled.get("baseNpcWinRate")
        p_cwr = pooled.get("candNpcWinRate")
        p_bko = pooled.get("baseAvgNpcKoDiff")
        p_cko = pooled.get("candAvgNpcKoDiff")
        p_bsw = pooled.get("baseExcessSwitchRate")
        p_csw = pooled.get("candExcessSwitchRate")
        bwr_s = f"{p_bwr:.3f}" if isinstance(p_bwr, (int, float)) else str(p_bwr)
        cwr_s = f"{p_cwr:.3f}" if isinstance(p_cwr, (int, float)) else str(p_cwr)
        bko_s = f"{p_bko:+.2f}" if isinstance(p_bko, (int, float)) else str(p_bko)
        cko_s = f"{p_cko:+.2f}" if isinstance(p_cko, (int, float)) else str(p_cko)
        bsw_s = f"{p_bsw:.3f}" if isinstance(p_bsw, (int, float)) else str(p_bsw)
        csw_s = f"{p_csw:.3f}" if isinstance(p_csw, (int, float)) else str(p_csw)
        print(
            f"[rom-eval:{mode}:{fmt}:seeds={seeds}] passed={passed} promoted={promoted} "
            f"base_wr={bwr_s} cand_wr={cwr_s} "
            f"base_ko={bko_s} cand_ko={cko_s} "
            f"base_exSw={bsw_s} cand_exSw={csw_s} "
            f"maxMs={pooled.get('maxHptlElapsedMs')} thinks={pooled.get('totalHptlThinks')}"
        )
        if reasons:
            print(f"  failure reasons: {'; '.join(reasons)}")

    args.report_out.parent.mkdir(parents=True, exist_ok=True)
    args.report_out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    return 0 if all_passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
