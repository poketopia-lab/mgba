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


def evaluate_promotion_gates(
    baseline: dict[str, Any],
    candidate: dict[str, Any],
    verify_timer: bool = True,
) -> tuple[bool, list[str], dict[str, bool]]:
    """Evaluate all 3 strict real-ROM promotion gates for one format.

    Args:
        baseline: Summary dictionary returned by ``poketopia_rom_eval`` for baseline weights.
        candidate: Summary dictionary returned by ``poketopia_rom_eval`` for candidate weights.
        verify_timer: When True, require ``candidate["timerVerified"] is True``.

    Returns:
        Tuple ``(passed, failure_reasons, gate_results)`` where ``gate_results``
        contains ``gate1_runtime_ok``, ``gate2_time_budget_ok``, and ``gate3_perf_ok``.
    """
    reasons: list[str] = []

    match_count = int(candidate.get("matchCount", 0))
    completed = int(candidate.get("completedMatches", 0))
    crashes = int(candidate.get("crashesOrHangs", 0))
    hptl_errors = int(candidate.get("totalHptlErrors", 0))
    hptl_thinks = int(candidate.get("totalHptlThinks", 0))
    vanilla_ok = candidate.get("vanillaMaskOk") is True
    timer_ok = candidate.get("timerVerified") is True

    g1_reasons: list[str] = []
    if match_count <= 0 or completed != match_count:
        g1_reasons.append(f"incomplete matches ({completed}/{match_count})")
    if crashes != 0:
        g1_reasons.append(f"crashesOrHangs={crashes}")
    if hptl_errors != 0:
        g1_reasons.append(f"totalHptlErrors={hptl_errors}")
    if hptl_thinks <= 0:
        g1_reasons.append(f"totalHptlThinks={hptl_thinks}")
    if not vanilla_ok:
        g1_reasons.append("vanillaMaskOk is not True")
    if verify_timer and not timer_ok:
        g1_reasons.append("timerVerified is not True")
    gate1_ok = len(g1_reasons) == 0
    reasons.extend(f"Gate1: {r}" for r in g1_reasons)

    max_ms = int(candidate.get("maxHptlElapsedMs", 0))
    timeouts = int(candidate.get("totalHptlTimeouts", 0))
    g2_reasons: list[str] = []
    if max_ms >= STRICT_TURN_BUDGET_MS or max_ms > HARD_MAX_MS_LIMIT:
        g2_reasons.append(f"maxHptlElapsedMs={max_ms} exceeds cutoff ({HARD_MAX_MS_LIMIT} ms)")
    if timeouts != 0:
        g2_reasons.append(f"totalHptlTimeouts={timeouts}")
    gate2_ok = len(g2_reasons) == 0
    reasons.extend(f"Gate2: {r}" for r in g2_reasons)

    base_wr = float(baseline.get("npcWinRate", 0.0))
    cand_wr = float(candidate.get("npcWinRate", 0.0))
    base_ko = float(baseline.get("avgNpcKoDiff", 0.0))
    cand_ko = float(candidate.get("avgNpcKoDiff", 0.0))
    base_sw = float(baseline.get("excessSwitchRate", 0.0))
    cand_sw = float(candidate.get("excessSwitchRate", 0.0))

    g3_reasons: list[str] = []
    if cand_wr < base_wr - 1e-12:
        g3_reasons.append(f"npcWinRate regressed ({cand_wr:.4f} < {base_wr:.4f})")
    elif abs(cand_wr - base_wr) <= 1e-12 and cand_ko < base_ko - 1e-6:
        g3_reasons.append(f"tied npcWinRate ({cand_wr:.4f}) with lower avgNpcKoDiff ({cand_ko:.4f} < {base_ko:.4f})")
    if cand_sw > base_sw + EXCESS_SWITCH_RATE_SLACK + 1e-12:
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
) -> None:
    """Validate and atomically promote a passing candidate TSV to source and build asset dirs."""
    validate_candidate_tsv(candidate_path, cli_bin=cli_bin)
    text = candidate_path.read_text(encoding="utf-8")
    filename = f"battle_weights_{fmt}.tsv"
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
) -> dict[str, Any]:
    """Invoke ``poketopia_rom_eval`` once and parse its single JSON output line."""
    cmd = [
        str(eval_bin),
        "--rom", str(rom_path),
        "--assets", str(assets_dir),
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
    if not lines:
        raise RuntimeError(f"poketopia_rom_eval ({fmt}) emitted empty stdout")
    return json.loads(lines[-1])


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
        default=repo_root / "tools" / "poketopia_assets" / "battle_weights_singles.tsv",
        help="Baseline singles weights TSV.",
    )
    parser.add_argument(
        "--baseline-doubles",
        type=Path,
        default=repo_root / "tools" / "poketopia_assets" / "battle_weights_doubles.tsv",
        help="Baseline doubles weights TSV.",
    )
    parser.add_argument("--candidate-singles", type=Path, default=None, help="Candidate singles weights TSV.")
    parser.add_argument("--candidate-doubles", type=Path, default=None, help="Candidate doubles weights TSV.")
    parser.add_argument(
        "--format",
        choices=("auto", "both", "singles", "doubles"),
        default="auto",
        help="Format(s) to evaluate (default: inferred from --candidate-* flags, or both for smoke).",
    )
    parser.add_argument("--matches", type=int, default=20, help="Matches per format per side (default: 20).")
    parser.add_argument("--seed", type=int, default=42, help="Deterministic RNG seed (default: 42).")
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

    report: dict[str, Any] = {
        "rom": str(rom_path),
        "save": str(save_path) if save_path else None,
        "assets": str(assets_dir),
        "matches": int(args.matches),
        "seed": int(args.seed),
        "verifyTimer": bool(args.verify_timer),
        "baselineOnly": baseline_only,
        "formats": {},
    }

    all_passed = True
    for fmt in formats:
        base_s = args.baseline_singles.resolve()
        base_d = args.baseline_doubles.resolve()
        baseline_res = run_rom_eval(
            eval_bin=eval_bin,
            rom_path=rom_path,
            assets_dir=assets_dir,
            fmt=fmt,
            matches=args.matches,
            seed=args.seed,
            weights_singles=base_s,
            weights_doubles=base_d,
            save_path=save_path,
            verify_timer=args.verify_timer,
            max_frames_per_match=args.max_frames_per_match,
        )

        if baseline_only:
            # Smoke mode checks Gate 1 & Gate 2 on baseline itself.
            passed, reasons, gates = evaluate_promotion_gates(
                baseline_res, baseline_res, verify_timer=args.verify_timer
            )
            report["formats"][fmt] = {
                "baseline": baseline_res,
                "candidate": None,
                "passed": passed,
                "gates": gates,
                "failureReasons": reasons,
                "promoted": False,
            }
            if not passed:
                all_passed = False
            print(
                f"[rom-eval:{fmt}:smoke] passed={passed} completed={baseline_res['completedMatches']}/{baseline_res['matchCount']} "
                f"npcWinRate={baseline_res['npcWinRate']:.3f} koDiff={baseline_res['avgNpcKoDiff']:+.2f} "
                f"thinks={baseline_res['totalHptlThinks']} maxMs={baseline_res['maxHptlElapsedMs']} "
                f"vanilla={baseline_res['vanillaMaskOk']} timer={baseline_res['timerVerified']}"
            )
            continue

        cand_path = (args.candidate_singles if fmt == "singles" else args.candidate_doubles).resolve()
        cand_s = cand_path if fmt == "singles" else base_s
        cand_d = cand_path if fmt == "doubles" else base_d
        cand_res = run_rom_eval(
            eval_bin=eval_bin,
            rom_path=rom_path,
            assets_dir=assets_dir,
            fmt=fmt,
            matches=args.matches,
            seed=args.seed,
            weights_singles=cand_s,
            weights_doubles=cand_d,
            save_path=save_path,
            verify_timer=args.verify_timer,
            max_frames_per_match=args.max_frames_per_match,
        )
        passed, reasons, gates = evaluate_promotion_gates(
            baseline_res, cand_res, verify_timer=args.verify_timer
        )

        promoted = False
        if passed and args.promote:
            promote_weights(cand_path, fmt, source_assets_dir, assets_dir, cli_bin=cli_bin)
            promoted = True
        elif not passed:
            all_passed = False

        report["formats"][fmt] = {
            "baseline": baseline_res,
            "candidate": cand_res,
            "candidatePath": str(cand_path),
            "passed": passed,
            "gates": gates,
            "failureReasons": reasons,
            "promoted": promoted,
        }
        print(
            f"[rom-eval:{fmt}] passed={passed} promoted={promoted} "
            f"base_wr={baseline_res['npcWinRate']:.3f} cand_wr={cand_res['npcWinRate']:.3f} "
            f"base_ko={baseline_res['avgNpcKoDiff']:+.2f} cand_ko={cand_res['avgNpcKoDiff']:+.2f} "
            f"base_exSw={baseline_res['excessSwitchRate']:.3f} cand_exSw={cand_res['excessSwitchRate']:.3f} "
            f"maxMs={cand_res['maxHptlElapsedMs']} thinks={cand_res['totalHptlThinks']}"
        )
        if reasons:
            print(f"  failure reasons: {'; '.join(reasons)}")

    args.report_out.parent.mkdir(parents=True, exist_ok=True)
    args.report_out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    if baseline_only or args.promote:
        return 0 if all_passed else 1
    return 0 if all_passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
