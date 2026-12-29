#!/usr/bin/env python3
# Copyright (c) 2026 Poketopia Lab
"""Interpretable Genetic Algorithm (GA) weight trainer for Poketopia battle AI.

Evolves the 38 fixed-scale integer scoring weights independently for Singles
(``battle_weights_singles.tsv``) and Doubles (``battle_weights_doubles.tsv``)
using fair-play, non-peeking self-play executed by ``poketopia_battle_cli
--self-play``.

Important safety contract:
  - Baseline weights are read from ``tools/poketopia_assets/battle_weights_*.tsv``.
  - Candidate weights and logs are written ONLY under ``--out-dir`` (default
    ``build/ga_logs/``). Committed source TSVs are never overwritten here; only
    real-ROM validation promotes passing candidates.
  - All 38 weights in ``src/gba/poketopia_ai_battle.c`` use non-negative
    integer magnitudes (penalty keys are subtracted inside the C evaluator).
    ``WEIGHT_BOUNDS`` strictly preserves those non-inverted sign bounds.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import json
import os
from pathlib import Path
import random
import subprocess
import tempfile
import time
from typing import Any

# Canonical 38-key ordering grouped identically to battle_weights_{singles,doubles}.tsv.
WEIGHT_GROUPS: tuple[tuple[str, tuple[str, ...]], ...] = (
    (
        "Material & KO",
        (
            "ko_value",
            "hp_pct_diff",
            "expected_damage_weight",
            "kill_threat_bonus",
            "faint_risk_penalty",
            "speed_advantage_bonus",
            "type_matchup_weight",
        ),
    ),
    (
        "Switching & Anti-loop",
        (
            "switch_base_cost",
            "switch_streak_penalty",
            "switch_safe_resist_bonus",
            "hazard_switch_penalty",
            "turn_decay_penalty",
            "draw_avoid_penalty",
        ),
    ),
    (
        "Status & Boosts",
        (
            "boost_offense_weight",
            "boost_defense_weight",
            "boost_speed_weight",
            "burn_physical_bonus",
            "para_speed_bonus",
            "sleep_freeze_bonus",
            "toxic_stall_bonus",
        ),
    ),
    (
        "Field & Screens",
        (
            "weather_synergy_bonus",
            "terrain_synergy_bonus",
            "trick_room_synergy_bonus",
            "tailwind_synergy_bonus",
            "screen_active_bonus",
            "hazard_set_bonus",
        ),
    ),
    (
        "Gimmicks",
        (
            "gimmick_save_bonus",
            "mega_tempo_bonus",
            "zmove_ko_bonus",
            "dynamax_hp_tempo_bonus",
            "tera_defensive_flip_bonus",
            "tera_stab_burst_bonus",
        ),
    ),
    (
        "Doubles & Tactics",
        (
            "protect_read_bonus",
            "protect_waste_penalty",
            "fakeout_respect_weight",
            "spread_pressure_weight",
            "redirect_support_bonus",
            "partner_combo_bonus",
        ),
    ),
)

WEIGHT_KEYS: tuple[str, ...] = tuple(k for _, keys in WEIGHT_GROUPS for k in keys)

# Interpretable (min, max) integer magnitude bounds per key.
# All keys are >= 0 because poketopia_ai_battle.c negates penalty keys internally
# (e.g. score -= switch_base_cost, score -= switch_streak_penalty * factor).
WEIGHT_BOUNDS: dict[str, tuple[int, int]] = {
    # Material & KO
    "ko_value": (600, 2000),
    "hp_pct_diff": (20, 400),
    "expected_damage_weight": (20, 400),
    "kill_threat_bonus": (20, 500),
    "faint_risk_penalty": (20, 500),
    "speed_advantage_bonus": (10, 400),
    "type_matchup_weight": (10, 400),
    # Switching & Anti-loop (strict positive minimums prevent reward inversion)
    "switch_base_cost": (10, 300),
    "switch_streak_penalty": (20, 400),
    "switch_safe_resist_bonus": (0, 400),
    "hazard_switch_penalty": (0, 400),
    "turn_decay_penalty": (4, 60),
    "draw_avoid_penalty": (50, 600),
    # Status & Boosts
    "boost_offense_weight": (0, 400),
    "boost_defense_weight": (0, 400),
    "boost_speed_weight": (0, 400),
    "burn_physical_bonus": (0, 400),
    "para_speed_bonus": (0, 400),
    "sleep_freeze_bonus": (0, 500),
    "toxic_stall_bonus": (0, 400),
    # Field & Screens
    "weather_synergy_bonus": (0, 400),
    "terrain_synergy_bonus": (0, 400),
    "trick_room_synergy_bonus": (0, 400),
    "tailwind_synergy_bonus": (0, 400),
    "screen_active_bonus": (0, 400),
    "hazard_set_bonus": (0, 400),
    # Gimmicks
    "gimmick_save_bonus": (0, 300),
    "mega_tempo_bonus": (0, 400),
    "zmove_ko_bonus": (0, 400),
    "dynamax_hp_tempo_bonus": (0, 400),
    "tera_defensive_flip_bonus": (0, 400),
    "tera_stab_burst_bonus": (0, 400),
    # Doubles & Tactics
    "protect_read_bonus": (0, 400),
    "protect_waste_penalty": (10, 400),
    "fakeout_respect_weight": (0, 400),
    "spread_pressure_weight": (0, 400),
    "redirect_support_bonus": (0, 400),
    "partner_combo_bonus": (0, 400),
}

EARLY_STOP_PATIENCE = 3
EARLY_STOP_MIN_DELTA = 0.5
ELITE_COUNT = 2
TOURNAMENT_K = 3
MUTATION_PROB = 0.35
BLX_ALPHA = 0.25


def clamp_weight(key: str, value: float | int) -> int:
    """Round and clamp one weight value to its interpretable integer bounds."""
    lo, hi = WEIGHT_BOUNDS[key]
    ival = int(round(value))
    if ival < lo:
        return lo
    if ival > hi:
        return hi
    return ival


def load_weights_tsv(path: Path) -> dict[str, int]:
    """Load and validate a 38-key ``<key>\\t<int>`` battle weights TSV.

    Args:
        path: Filesystem path to the TSV file.

    Returns:
        Dictionary mapping all 38 canonical weight keys to integer values.

    Raises:
        ValueError: If any line is malformed, duplicated, unknown, or keys are missing.
    """
    weights: dict[str, int] = {}
    for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) != 2:
            raise ValueError(f"{path}:{lineno}: expected 2 tab-separated columns, got {len(cols)}")
        key = cols[0].strip()
        if key not in WEIGHT_BOUNDS:
            raise ValueError(f"{path}:{lineno}: unknown weight key {key!r}")
        if key in weights:
            raise ValueError(f"{path}:{lineno}: duplicate weight key {key!r}")
        weights[key] = int(cols[1].strip())
    missing = [k for k in WEIGHT_KEYS if k not in weights]
    if missing:
        raise ValueError(f"{path}: missing weight keys: {', '.join(missing)}")
    return weights


def write_weights_tsv(
    path: Path,
    weights: dict[str, int],
    fmt: str,
    generation: int,
    fitness: float,
    seed: int,
) -> None:
    """Write a human-readable 38-key TSV loadable by ``PoketopiaAiBattleLoadWeightsTsv``."""
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        f"# Candidate GA scoring weights for Poketopia host-side battle AI ({fmt}).",
        f"# Format: <key>\\t<integer_value> (100 = 1.0x baseline; all 38 keys >= 0 magnitudes).",
        f"# Generated by train_battle_ai_ga.py | gen={generation} | fitness={fitness:.4f} | seed={seed}",
        "# NOTE: Do not overwrite committed tools/poketopia_assets/battle_weights_*.tsv until real-ROM validation passes.",
    ]
    for group_name, keys in WEIGHT_GROUPS:
        lines.append("")
        lines.append(f"# {group_name}")
        for key in keys:
            lines.append(f"{key}\t{clamp_weight(key, weights[key])}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def compute_fitness(stats: dict[str, Any]) -> float:
    """Compute the multi-objective anti-loop fitness score from self-play metrics.

    Matches the Task 10 objective verbatim:
      ``100.0 * win_rate + 12.0 * avg_ko_diff - 1.5 * avg_turns``
      ``- 3.0 * excess_switch_rate - 25.0 * timeout_or_loop_rate``
    """
    return (
        100.0 * float(stats["winRateA"])
        + 12.0 * float(stats["avgKoDiffA"])
        - 1.5 * float(stats["avgTurns"])
        - 3.0 * float(stats["excessSwitchRateA"])
        - 25.0 * float(stats["timeoutOrLoopRateA"])
    )


def ensure_battle_cli(repo_root: Path, cli_path: Path) -> Path:
    """Return ``cli_path``, compiling it under strict C11 warnings if missing."""
    if cli_path.is_file():
        return cli_path
    cli_path.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        "cc",
        "-std=c11",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        f"-I{repo_root / 'include'}",
        str(repo_root / "src" / "gba" / "poketopia_ai_select.c"),
        str(repo_root / "src" / "gba" / "poketopia_ai_battle.c"),
        str(repo_root / "tools" / "poketopia_assets" / "poketopia_battle_cli.c"),
        "-o",
        str(cli_path),
    ]
    proc = subprocess.run(cmd, text=True, capture_output=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"Failed to compile {cli_path}:\n{proc.stderr}")
    return cli_path


def run_self_play_match(
    cli_bin: Path,
    assets_dir: Path,
    fmt_int: int,
    weights_a_path: Path,
    weights_b_path: Path,
    matches: int,
    seed: int,
    time_budget_ms: int,
    max_turns: int,
) -> dict[str, Any]:
    """Execute one ``poketopia_battle_cli --self-play`` job and parse its JSON line."""
    cmd = [
        str(cli_bin),
        "--self-play",
        "--assets",
        str(assets_dir),
        "--format",
        str(fmt_int),
        "--weights-a",
        str(weights_a_path),
        "--weights-b",
        str(weights_b_path),
        "--matches",
        str(matches),
        "--seed",
        str(seed),
        "--time-budget-ms",
        str(time_budget_ms),
        "--max-turns",
        str(max_turns),
    ]
    timeout_sec = max(30, matches * 5)
    proc = subprocess.run(cmd, text=True, capture_output=True, timeout=timeout_sec, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"self-play CLI failed (rc={proc.returncode}): {proc.stderr.strip()}")
    raw = proc.stdout.strip().splitlines()
    if not raw:
        raise RuntimeError("self-play CLI emitted empty stdout")
    data = json.loads(raw[-1])
    if not data.get("ok", False):
        raise RuntimeError(f"self-play CLI returned ok=false: {data}")
    return data


def aggregate_stats(results: list[dict[str, Any]]) -> dict[str, Any]:
    """Combine multiple self-play JSON summaries weighted by match count."""
    total_matches = sum(int(r["matches"]) for r in results)
    if total_matches <= 0:
        raise ValueError("aggregate_stats requires at least 1 match")
    wins_a = sum(int(r["winsA"]) for r in results)
    wins_b = sum(int(r["winsB"]) for r in results)
    draws = sum(int(r["draws"]) for r in results)
    avg_ko = sum(float(r["avgKoDiffA"]) * int(r["matches"]) for r in results) / total_matches
    avg_turns = sum(float(r["avgTurns"]) * int(r["matches"]) for r in results) / total_matches
    avg_sw = sum(float(r["avgSwitchesA"]) * int(r["matches"]) for r in results) / total_matches
    excess_sw = sum(float(r["excessSwitchRateA"]) * int(r["matches"]) for r in results) / total_matches
    timeout_rate = sum(float(r["timeoutOrLoopRateA"]) * int(r["matches"]) for r in results) / total_matches
    max_turn_ms = max(int(r["maxTurnMsA"]) for r in results)
    elapsed_ms = sum(int(r["elapsedTotalMs"]) for r in results)
    return {
        "matches": total_matches,
        "winsA": wins_a,
        "winsB": wins_b,
        "draws": draws,
        "winRateA": round(wins_a / total_matches, 6),
        "avgKoDiffA": round(avg_ko, 6),
        "avgTurns": round(avg_turns, 6),
        "avgSwitchesA": round(avg_sw, 6),
        "excessSwitchRateA": round(excess_sw, 6),
        "timeoutOrLoopRateA": round(timeout_rate, 6),
        "maxTurnMsA": max_turn_ms,
        "elapsedTotalMs": elapsed_ms,
    }


def weights_equal(a: dict[str, int], b: dict[str, int]) -> bool:
    """Return True if two weight dicts match identically on all 38 keys."""
    return all(a[k] == b[k] for k in WEIGHT_KEYS)


def perturb_weights(base: dict[str, int], rng: random.Random, sigma_frac: float) -> dict[str, int]:
    """Create a Gaussian-perturbed weight vector around ``base``, clamped to bounds."""
    out: dict[str, int] = {}
    for key in WEIGHT_KEYS:
        lo, hi = WEIGHT_BOUNDS[key]
        span = hi - lo
        val = base[key]
        # Scale sigma from both key range and current value so tiny keys stay gentle.
        sigma = max(1.0, min(span * sigma_frac, max(abs(val) * 0.35, span * 0.04)))
        out[key] = clamp_weight(key, rng.gauss(val, sigma))
    return out


def tournament_select(
    ranked_indices: list[int],
    fitnesses: list[float],
    rng: random.Random,
    k: int = TOURNAMENT_K,
) -> int:
    """Select one parent index via deterministic-seeded k-way tournament selection."""
    sample_k = min(k, len(ranked_indices))
    contenders = rng.sample(ranked_indices, sample_k)
    return max(contenders, key=lambda idx: fitnesses[idx])


def crossover_and_mutate(
    parent_a: dict[str, int],
    parent_b: dict[str, int],
    rng: random.Random,
    sigma_frac: float,
) -> dict[str, int]:
    """Combine two parents via BLX-alpha / uniform crossover and Gaussian mutation."""
    use_blx = rng.random() < 0.5
    child: dict[str, int] = {}
    for key in WEIGHT_KEYS:
        lo, hi = WEIGHT_BOUNDS[key]
        span = hi - lo
        va = parent_a[key]
        vb = parent_b[key]
        if use_blx:
            d = abs(va - vb)
            low_x = min(va, vb) - BLX_ALPHA * d
            high_x = max(va, vb) + BLX_ALPHA * d
            val = rng.uniform(low_x, high_x)
        else:
            val = float(va if rng.random() < 0.5 else vb)
        if rng.random() < MUTATION_PROB:
            sigma = max(1.0, span * sigma_frac)
            val = rng.gauss(val, sigma)
        child[key] = clamp_weight(key, val)
    return child


def build_roster(
    baseline: dict[str, int],
    prev_elite: dict[str, int] | None,
    matches_per_eval: int,
) -> list[tuple[str, dict[str, int], int]]:
    """Build the fixed opponent roster ``(label, weights, matches)`` for one generation.

    Always includes ``baseline`` so ``best_win_rate_vs_baseline`` is directly
    observable. When a distinct previous-generation elite exists and the match
    budget allows paired splits (``>= 4``), splits matches evenly between
    baseline and the previous elite.
    """
    if prev_elite is None or weights_equal(baseline, prev_elite) or matches_per_eval < 4:
        return [("baseline", baseline, matches_per_eval)]
    half = matches_per_eval // 2
    if half >= 2 and (half % 2 == 1) and (matches_per_eval >= 6):
        half += 1
    m_base = matches_per_eval - half
    m_elite = half
    return [("baseline", baseline, m_base), ("prev_elite", prev_elite, m_elite)]


def evaluate_population(
    cli_bin: Path,
    assets_dir: Path,
    fmt_int: int,
    fmt_name: str,
    population: list[dict[str, int]],
    baseline: dict[str, int],
    roster: list[tuple[str, dict[str, int], int]],
    generation: int,
    seed: int,
    time_budget_ms: int,
    max_turns: int,
    workers: int,
) -> tuple[list[dict[str, Any]], list[dict[str, Any]], dict[str, Any]]:
    """Evaluate every individual (plus baseline monitor if absent) in parallel.

    Uses common random numbers per ``(generation, opponent_slot)`` so candidate
    comparisons against the same roster have minimal sampling variance.

    Returns:
        ``(eval_records, vs_baseline_records, baseline_eval_record)``
    """
    baseline_idx: int | None = None
    for idx, ind in enumerate(population):
        if weights_equal(ind, baseline):
            baseline_idx = idx
            break

    all_candidates = list(population)
    monitor_idx = baseline_idx
    if monitor_idx is None:
        monitor_idx = len(all_candidates)
        all_candidates.append(baseline)

    results_by_pair: dict[tuple[int, int], dict[str, Any]] = {}
    with tempfile.TemporaryDirectory(prefix=f"poketopia_ga_{fmt_name}_g{generation:02d}_") as td:
        td_path = Path(td)
        cand_paths: list[Path] = []
        for idx, ind in enumerate(all_candidates):
            cp = td_path / f"cand_{idx:03d}.tsv"
            write_weights_tsv(cp, ind, fmt_name, generation, 0.0, seed)
            cand_paths.append(cp)

        opp_paths: list[Path] = []
        for oidx, (label, ow, _) in enumerate(roster):
            op = td_path / f"opp_{oidx}_{label}.tsv"
            write_weights_tsv(op, ow, fmt_name, generation, 0.0, seed)
            opp_paths.append(op)

        futures = {}
        with ThreadPoolExecutor(max_workers=max(1, workers)) as executor:
            for idx in range(len(all_candidates)):
                for oidx, (_, _, m_count) in enumerate(roster):
                    eval_seed = (seed + generation * 10007 + oidx * 997) & 0xFFFFFFFF
                    if eval_seed == 0:
                        eval_seed = 1
                    fut = executor.submit(
                        run_self_play_match,
                        cli_bin,
                        assets_dir,
                        fmt_int,
                        cand_paths[idx],
                        opp_paths[oidx],
                        m_count,
                        eval_seed,
                        time_budget_ms,
                        max_turns,
                    )
                    futures[fut] = (idx, oidx)
            for fut in as_completed(futures):
                key = futures[fut]
                results_by_pair[key] = fut.result()

    eval_records: list[dict[str, Any]] = []
    vs_base_records: list[dict[str, Any]] = []
    for idx in range(len(all_candidates)):
        slice_results = [results_by_pair[(idx, oidx)] for oidx in range(len(roster))]
        agg = aggregate_stats(slice_results)
        agg["fitness"] = round(compute_fitness(agg), 6)
        eval_records.append(agg)
        vs_base_records.append(results_by_pair[(idx, 0)])

    baseline_record = eval_records[monitor_idx]
    return eval_records[: len(population)], vs_base_records[: len(population)], baseline_record


def run_ga(args: argparse.Namespace) -> int:
    """Run the full GA training loop and save logs + best candidate TSV."""
    repo_root = Path(__file__).resolve().parents[2]
    fmt_name: str = args.format
    fmt_int = 0 if fmt_name == "singles" else 1
    assets_dir = args.assets.resolve()
    out_dir = args.out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    cli_bin = ensure_battle_cli(repo_root, args.cli.resolve())

    baseline_path = repo_root / "tools" / "poketopia_assets" / f"battle_weights_{fmt_name}.tsv"
    if not baseline_path.is_file():
        raise FileNotFoundError(f"Baseline weights TSV not found: {baseline_path}")
    baseline = load_weights_tsv(baseline_path)

    generations = int(args.generations)
    population_size = int(args.population)
    matches_per_eval = int(args.matches_per_eval)
    time_budget_ms = int(args.time_budget_ms)
    max_turns = int(args.max_turns)
    seed = int(args.seed)
    workers = int(args.workers)

    if args.dry_run_smoke:
        generations = min(generations, 1)
        population_size = min(population_size, 4)
        matches_per_eval = min(matches_per_eval, 4)
        time_budget_ms = min(time_budget_ms, 10)
        max_turns = min(max_turns, 30)

    if generations < 1:
        raise ValueError("--generations must be >= 1")
    if population_size < 2:
        raise ValueError("--population must be >= 2")
    if matches_per_eval < 1:
        raise ValueError("--matches-per-eval must be >= 1")

    rng = random.Random(seed)
    population: list[dict[str, int]] = [dict(baseline)]
    while len(population) < population_size:
        population.append(perturb_weights(baseline, rng, sigma_frac=0.14))

    best_ever_fitness = float("-inf")
    best_ever_margin = float("-inf")
    best_ever_weights = dict(baseline)
    best_generation = 0
    best_win_rate_vs_base = 0.0
    stagnant_count = 0
    early_stopped = False
    prev_elite: dict[str, int] | None = None
    gen_history: list[dict[str, Any]] = []
    best_tsv_path = out_dir / f"best_weights_{fmt_name}.tsv"
    final_baseline_fitness = 0.0

    for gen in range(generations):
        t0 = time.monotonic()
        roster = build_roster(baseline, prev_elite, matches_per_eval)
        eval_records, vs_base_records, baseline_record = evaluate_population(
            cli_bin=cli_bin,
            assets_dir=assets_dir,
            fmt_int=fmt_int,
            fmt_name=fmt_name,
            population=population,
            baseline=baseline,
            roster=roster,
            generation=gen,
            seed=seed,
            time_budget_ms=time_budget_ms,
            max_turns=max_turns,
            workers=workers,
        )

        fitnesses = [float(r["fitness"]) for r in eval_records]
        ranked = sorted(range(len(population)), key=lambda i: (fitnesses[i], -i), reverse=True)
        best_idx = ranked[0]
        gen_best_fit = fitnesses[best_idx]
        gen_best_stats = eval_records[best_idx]
        gen_best_vs_base = vs_base_records[best_idx]
        final_baseline_fitness = float(baseline_record["fitness"])
        # Compare baseline-relative CRN margin across generations so rotating seeds/rosters do not skew stagnation.
        gen_best_margin = gen_best_fit - final_baseline_fitness

        improved = False
        if gen == 0:
            best_ever_fitness = gen_best_fit
            best_ever_margin = gen_best_margin
            best_ever_weights = dict(population[best_idx])
            best_generation = gen
            best_win_rate_vs_base = float(gen_best_vs_base["winRateA"])
            stagnant_count = 0
            improved = True
            write_weights_tsv(best_tsv_path, best_ever_weights, fmt_name, gen, best_ever_fitness, seed)
        elif (gen_best_margin - best_ever_margin) >= EARLY_STOP_MIN_DELTA:
            best_ever_fitness = gen_best_fit
            best_ever_margin = gen_best_margin
            best_ever_weights = dict(population[best_idx])
            best_generation = gen
            best_win_rate_vs_base = float(gen_best_vs_base["winRateA"])
            stagnant_count = 0
            improved = True
            write_weights_tsv(best_tsv_path, best_ever_weights, fmt_name, gen, best_ever_fitness, seed)
        else:
            stagnant_count += 1
            # Keep the highest relative margin weight vector seen even on sub-threshold bumps.
            if gen_best_margin > best_ever_margin:
                best_ever_fitness = gen_best_fit
                best_ever_margin = gen_best_margin
                best_ever_weights = dict(population[best_idx])
                best_generation = gen
                best_win_rate_vs_base = float(gen_best_vs_base["winRateA"])
                write_weights_tsv(best_tsv_path, best_ever_weights, fmt_name, gen, best_ever_fitness, seed)

        elapsed_gen_ms = int((time.monotonic() - t0) * 1000)
        gen_log = {
            "format": fmt_name,
            "generation": gen,
            "seed": seed,
            "roster": [label for label, _, _ in roster],
            "matches_per_eval": matches_per_eval,
            "best_fitness": round(gen_best_fit, 4),
            "baseline_fitness": round(final_baseline_fitness, 4),
            "best_margin_vs_baseline": round(gen_best_margin, 4),
            "best_ever_margin": round(best_ever_margin, 4),
            "best_win_rate_vs_baseline": round(float(gen_best_vs_base["winRateA"]), 4),
            "avg_ko_diff": round(float(gen_best_stats["avgKoDiffA"]), 4),
            "avg_turns": round(float(gen_best_stats["avgTurns"]), 4),
            "avg_switches": round(float(gen_best_stats["avgSwitchesA"]), 4),
            "excess_switch_rate": round(float(gen_best_stats["excessSwitchRateA"]), 4),
            "timeout_or_loop_rate": round(float(gen_best_stats["timeoutOrLoopRateA"]), 4),
            "max_turn_ms": int(gen_best_stats["maxTurnMsA"]),
            "elapsed_ms": elapsed_gen_ms,
            "improved_over_threshold": improved,
            "stagnant_generations": stagnant_count,
            "best_weights": population[best_idx],
            "population_summary": [
                {
                    "rank": rpos,
                    "idx": idx,
                    "fitness": round(fitnesses[idx], 4),
                    "winRateA": round(float(eval_records[idx]["winRateA"]), 4),
                    "winRateVsBaseline": round(float(vs_base_records[idx]["winRateA"]), 4),
                    "avgTurns": round(float(eval_records[idx]["avgTurns"]), 4),
                    "excessSwitchRateA": round(float(eval_records[idx]["excessSwitchRateA"]), 4),
                }
                for rpos, idx in enumerate(ranked)
            ],
        }
        gen_path = out_dir / f"{fmt_name}_gen_{gen:02d}.json"
        gen_path.write_text(json.dumps(gen_log, indent=2) + "\n", encoding="utf-8")
        gen_history.append(
            {
                "generation": gen,
                "best_fitness": gen_log["best_fitness"],
                "baseline_fitness": gen_log["baseline_fitness"],
                "best_margin_vs_baseline": gen_log["best_margin_vs_baseline"],
                "best_win_rate_vs_baseline": gen_log["best_win_rate_vs_baseline"],
                "avg_turns": gen_log["avg_turns"],
                "excess_switch_rate": gen_log["excess_switch_rate"],
                "timeout_or_loop_rate": gen_log["timeout_or_loop_rate"],
                "max_turn_ms": gen_log["max_turn_ms"],
                "elapsed_ms": elapsed_gen_ms,
            }
        )
        print(
            f"[{fmt_name}] gen={gen:02d} best={gen_log['best_fitness']:.2f} "
            f"base={gen_log['baseline_fitness']:.2f} margin={gen_log['best_margin_vs_baseline']:+.2f} "
            f"wr_vs_base={gen_log['best_win_rate_vs_baseline']:.3f} "
            f"turns={gen_log['avg_turns']:.2f} ex_sw={gen_log['excess_switch_rate']:.3f} "
            f"max_ms={gen_log['max_turn_ms']} elapsed={elapsed_gen_ms}ms"
        )

        if stagnant_count >= EARLY_STOP_PATIENCE:
            early_stopped = True
            break

        # Reproduce next generation: top-2 elitism + tournament + BLX-alpha/uniform + annealed mutation.
        prev_elite = dict(population[best_idx])
        if gen + 1 < generations:
            progress = gen / max(1, generations - 1)
            sigma_frac = 0.12 * (1.0 - progress) + 0.04 * progress
            elite_n = min(ELITE_COUNT, population_size)
            next_pop = [dict(population[i]) for i in ranked[:elite_n]]
            while len(next_pop) < population_size:
                pa = population[tournament_select(ranked, fitnesses, rng)]
                pb = population[tournament_select(ranked, fitnesses, rng)]
                next_pop.append(crossover_and_mutate(pa, pb, rng, sigma_frac))
            population = next_pop

    summary = {
        "format": fmt_name,
        "seed": seed,
        "dry_run_smoke": bool(args.dry_run_smoke),
        "generations_requested": generations,
        "generations_completed": len(gen_history),
        "early_stopped": early_stopped,
        "stagnant_generations": stagnant_count,
        "best_generation": best_generation,
        "best_fitness": round(best_ever_fitness, 4),
        "baseline_fitness_final": round(final_baseline_fitness, 4),
        "best_margin_vs_baseline": round(best_ever_margin, 4),
        "best_ever_margin": round(best_ever_margin, 4),
        "best_win_rate_vs_baseline": round(best_win_rate_vs_base, 4),
        "best_weights_tsv": str(best_tsv_path),
        "gen_history": gen_history,
    }
    summary_path = out_dir / f"{fmt_name}_summary.json"
    summary_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0


def parse_args() -> argparse.Namespace:
    """Parse CLI arguments for the Poketopia Battle AI GA weight trainer."""
    repo_root = Path(__file__).resolve().parents[2]
    default_workers = max(1, min(os.cpu_count() or 1, 8))
    parser = argparse.ArgumentParser(description="Evolve Poketopia battle AI weights via fair-play self-play GA.")
    parser.add_argument("--format", choices=("singles", "doubles"), required=True, help="Battle format to train.")
    parser.add_argument("--generations", type=int, required=True, help="Maximum number of GA generations.")
    parser.add_argument("--population", type=int, required=True, help="Population size per generation (>= 2).")
    parser.add_argument("--matches-per-eval", type=int, required=True, help="Total self-play matches per evaluation.")
    parser.add_argument("--seed", type=int, default=42, help="Deterministic RNG seed.")
    parser.add_argument("--time-budget-ms", type=int, default=25, help="Per-turn AI search budget in ms.")
    parser.add_argument("--max-turns", type=int, default=60, help="Turn cap before declaring a timeout/loop draw.")
    parser.add_argument(
        "--assets",
        type=Path,
        default=repo_root / "build" / "poketopia_assets",
        help="Directory containing generated 3-layer battle AI TSV assets.",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=repo_root / "build" / "ga_logs",
        help="Directory for generation JSON logs and best_weights_*.tsv output.",
    )
    parser.add_argument("--workers", type=int, default=default_workers, help="Parallel CLI worker count.")
    parser.add_argument(
        "--cli",
        type=Path,
        default=repo_root / "build" / "poketopia_battle_cli",
        help="Path to poketopia_battle_cli binary (auto-built if missing).",
    )
    parser.add_argument(
        "--dry-run-smoke",
        action="store_true",
        help="Clamp to fast 1-generation smoke settings while exercising real CLI self-play.",
    )
    return parser.parse_args()


def main() -> int:
    """Entrypoint for ``train_battle_ai_ga.py``."""
    return run_ga(parse_args())


if __name__ == "__main__":
    raise SystemExit(main())
