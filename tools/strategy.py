#!/usr/bin/env python3
"""Generate and validate the compact ordinary-mode strategy payload."""

from __future__ import annotations

import argparse
import concurrent.futures
import csv
import gzip
import hashlib
import io
import json
import math
import os
import re
import sys
from pathlib import Path


POSITIONS = ["君主", "丞相", "主帅", "谋臣", "先锋", "使节"]
PROBABILITY_LEVELS = {"50%": (0, 50), "10%": (1, 10), "3%": (2, 3)}
EXPECTED_EXACT_COUNTS = {"50%": 323, "10%": 14_793, "3%": 351_245}
FACTION_ALIASES = {
    "东晋": "晋",
    "元": "辽金西夏蒙古",
    "北魏": "北朝",
    "商末": "三代·春秋",
    "战国": "先秦·秦楚齐",
    "春秋": "三代·春秋",
    "春秋·齐": "先秦·秦楚齐",
    "清": "清·南明·四夷",
}

# Reproducible Monte Carlo defaults. The objective is target-lineup completion,
# not the later 50/10/3 percent result roll. Test samples are independent from
# the validation samples used to select each pair.
REROLL_DEFAULTS = {
    "0": {
        "firstMinGain": 100.0,
        "lastMinGain": 100.0,
        "monteCarlo": {
            "seed": 20_260_802,
            "validationTrials": 2_000_000,
            "test": {"trials": 5_000_000, "completed": 57, "completionRate": 0.0000114,
                     "wilson95": [0.000008799847861523128, 0.00001476842579530515]},
            "baseline": {"firstMinGain": 1.0, "lastMinGain": 1.0,
                         "completed": 29, "completionRate": 0.0000058},
        },
    },
    "1": {
        "firstMinGain": 20.0,
        "lastMinGain": 100.0,
        "monteCarlo": {
            "seed": 20_260_802,
            "validationTrials": 500_000,
            "test": {"trials": 1_000_000, "completed": 160, "completionRate": 0.00016,
                     "wilson95": [0.00013705608677484028, 0.00018678412802700426]},
            "baseline": {"firstMinGain": 1.0, "lastMinGain": 1.0,
                         "completed": 101, "completionRate": 0.000101},
        },
    },
    "2": {
        "firstMinGain": 8.0,
        "lastMinGain": 8.0,
        "monteCarlo": {
            "seed": 20_260_803,
            "validationTrials": 2_000_000,
            "test": {"trials": 3_000_000, "completed": 5_103, "completionRate": 0.001701,
                     "wilson95": [0.0016550032431802417, 0.0017482728852449556]},
            "baseline": {"firstMinGain": 1.0, "lastMinGain": 1.0,
                         "completed": 2_415, "completionRate": 0.000805},
        },
    },
}

MASK64 = (1 << 64) - 1
_MC_WORKER: "MonteCarloStrategy | None" = None


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def read_payload(path: Path) -> bytes:
    data = path.read_bytes()
    return gzip.decompress(data) if path.suffix.lower() == ".gz" else data


def parse_runtime_data(source: str) -> tuple[list[dict], list[str]]:
    hero_start = source.find('define("utils/data/heroes.js"')
    hero_end = source.find("currentFile: 'utils/data/heroes.js'", hero_start)
    if hero_start < 0 or hero_end < 0:
        raise ValueError("appservice.app.js 中未找到 heroes.js 模块")
    hero_block = source[hero_start:hero_end]
    hero_pattern = re.compile(
        r'\{\s*n:\s*"([^"]+)"[\s\S]*?\bf:\s*"([^"]+)"'
        r"[\s\S]*?\bb:\s*([1-4])\b[\s\S]*?\bpos:\s*\[([^\]]+)\]"
        r"[\s\S]*?\br:\s*([1-4])\b"
    )
    heroes = []
    for match in hero_pattern.finditer(hero_block):
        heroes.append(
            {
                "name": match.group(1),
                "faction": match.group(2),
                "stroke": int(match.group(3)),
                "positions": [int(value.strip()) for value in match.group(4).split(",")],
                "rarity": int(match.group(5)),
            }
        )

    faction_start = source.find('define("utils/data/factions.js"')
    faction_end = source.find("currentFile: 'utils/data/factions.js'", faction_start)
    if faction_start < 0 or faction_end < 0:
        raise ValueError("appservice.app.js 中未找到 factions.js 模块")
    faction_block = source[faction_start:faction_end]
    factions = re.findall(r'\{\s*id:\s*\d+,\s*name:\s*"([^"]+)"\s*\}', faction_block)
    if len(heroes) < 1_000 or len(factions) != 20:
        raise ValueError(f"运行时数据解析异常：heroes={len(heroes)}, factions={len(factions)}")
    if len({hero["name"] for hero in heroes}) != len(heroes):
        raise ValueError("appservice.app.js 存在重名人物，无法生成稳定索引")
    return heroes, factions


def parse_targets(data: bytes) -> list[dict]:
    reader = csv.DictReader(io.StringIO(data.decode("utf-8"), newline=""))
    required = set(POSITIONS + ["千秋万代概率"])
    if not reader.fieldnames or not required.issubset(reader.fieldnames):
        missing = sorted(required.difference(reader.fieldnames or []))
        raise ValueError("目标 CSV 缺少字段：" + ", ".join(missing))
    targets = []
    for row_number, row in enumerate(reader, 2):
        probability = (row.get("千秋万代概率") or "").strip()
        if probability not in PROBABILITY_LEVELS:
            raise ValueError(f"目标 CSV 第 {row_number} 行概率档无效：{probability}")
        slots = [(row.get(position) or "").strip() for position in POSITIONS]
        if len(set(slots)) != len(POSITIONS) or any(not name for name in slots):
            raise ValueError(f"目标 CSV 第 {row_number} 行包含空位或重复人物")
        minimum_level, probability_percent = PROBABILITY_LEVELS[probability]
        targets.append(
            {
                "slots": slots,
                "minimumLevel": minimum_level,
                "probabilityPercent": probability_percent,
            }
        )
    return targets


def validate_counts(targets: list[dict]) -> dict[str, int]:
    exact = {probability: 0 for probability in PROBABILITY_LEVELS}
    seen = set()
    for target in targets:
        probability = f'{target["probabilityPercent"]}%'
        exact[probability] += 1
        key = tuple(target["slots"])
        if key in seen:
            raise ValueError("目标 CSV 存在重复阵容：" + " / ".join(key))
        seen.add(key)
    if exact != EXPECTED_EXACT_COUNTS:
        raise ValueError(f"概率档数量异常：expected={EXPECTED_EXACT_COUNTS}, actual={exact}")
    return exact


class MonteCarloStrategy:
    """Fast ordinary-mode policy simulator using the checked-in target index."""

    def __init__(self, root: dict, level: int):
        if level not in (0, 1, 2):
            raise ValueError("level 必须是 0、1 或 2")
        self.level = level
        self.heroes = root["heroes"]
        self.targets = [tuple(target[:6]) for target in root["targets"] if target[6] <= level]
        self.hero_buckets = [hero[1] * 4 + hero[2] - 1 for hero in self.heroes]
        self.hero_names = [hero[0] for hero in self.heroes]
        self.initial_compatible = tuple(range(len(self.targets)))
        self.compatible_cache: dict[tuple[int, ...], tuple[int, ...]] = {
            (-1, -1, -1, -1, -1, -1): self.initial_compatible
        }
        self.analysis_cache: dict[tuple[int, ...], tuple[tuple[int, int, int, int], ...]] = {}

    @staticmethod
    def _random(state: int, limit: int) -> tuple[int, int]:
        state = (state + 0x9E3779B97F4A7C15) & MASK64
        value = state
        value = ((value ^ (value >> 30)) * 0xBF58476D1CE4E5B9) & MASK64
        value = ((value ^ (value >> 27)) * 0x94D049BB133111EB) & MASK64
        value ^= value >> 31
        return state, value % limit

    def _compatible_after_pick(
        self,
        lineup: tuple[int, ...],
        compatible: tuple[int, ...],
        position: int,
        hero_id: int,
    ) -> tuple[tuple[int, ...], tuple[int, ...]]:
        child = list(lineup)
        child[position] = hero_id
        child_key = tuple(child)
        child_compatible = self.compatible_cache.get(child_key)
        if child_compatible is None:
            child_compatible = tuple(
                target_id
                for target_id in compatible
                if self.targets[target_id][position] == hero_id
            )
            self.compatible_cache[child_key] = child_compatible
        return child_key, child_compatible

    def _analyze(
        self, lineup: tuple[int, ...], compatible: tuple[int, ...]
    ) -> tuple[tuple[int, int, int, int], ...]:
        cached = self.analysis_cache.get(lineup)
        if cached is not None:
            return cached
        action_mass: dict[tuple[int, int, int], list[int]] = {}
        open_positions = [position for position, hero_id in enumerate(lineup) if hero_id < 0]
        for target_id in compatible:
            target = self.targets[target_id]
            for position in open_positions:
                hero_id = target[position]
                key = (self.hero_buckets[hero_id], position, hero_id)
                mass = action_mass.get(key)
                if mass is None:
                    action_mass[key] = [1, 1]
                else:
                    mass[0] += 1
                    mass[1] += 1

        best = [[0, 0, -1, -1] for _ in range(80)]
        for (bucket, position, hero_id), (mass, count) in action_mass.items():
            current = best[bucket]
            better = (
                mass > current[0]
                or (mass == current[0] and count > current[1])
                or (
                    mass == current[0]
                    and count == current[1]
                    and (current[2] < 0 or self.hero_names[hero_id] < self.hero_names[current[2]])
                )
                or (
                    mass == current[0]
                    and count == current[1]
                    and hero_id == current[2]
                    and position < current[3]
                )
            )
            if better:
                best[bucket] = [mass, count, hero_id, position]
        result = tuple(tuple(entry) for entry in best)
        self.analysis_cache[lineup] = result
        return result

    @staticmethod
    def _decision(
        best: tuple[tuple[int, int, int, int], ...],
        bucket: int,
        tokens: int,
        first_min_gain: float,
        last_min_gain: float,
    ) -> tuple[str, int, int]:
        faction, stroke = divmod(bucket, 4)
        pick = best[bucket]
        faction_mass = sum(best[candidate * 4 + stroke][0] for candidate in range(20) if candidate != faction)
        stroke_mass = sum(best[faction * 4 + candidate][0] for candidate in range(4) if candidate != stroke)
        faction_scaled = faction_mass * 3
        stroke_scaled = stroke_mass * 19
        pick_scaled = pick[0] * 57
        threshold = first_min_gain if tokens == 2 else last_min_gain
        if tokens > 0 and faction_scaled > pick_scaled * threshold and faction_scaled >= stroke_scaled:
            return "faction", -1, -1
        if tokens > 0 and stroke_scaled > pick_scaled * threshold and stroke_scaled > faction_scaled:
            return "stroke", -1, -1
        if pick[2] >= 0:
            return "pick", pick[2], pick[3]
        return "restart", -1, -1

    def simulate_one(self, seed: int, first_min_gain: float, last_min_gain: float) -> tuple[bool, int]:
        state = seed & MASK64
        lineup = (-1, -1, -1, -1, -1, -1)
        compatible = self.initial_compatible
        tokens = 2
        rerolls_used = 0
        state, bucket = self._random(state, 80)

        for _ in range(8):  # Six picks plus at most two rerolls.
            best = self._analyze(lineup, compatible)
            action, hero_id, position = self._decision(
                best, bucket, tokens, first_min_gain, last_min_gain
            )
            if action == "faction":
                faction, stroke = divmod(bucket, 4)
                state, candidate = self._random(state, 19)
                if candidate >= faction:
                    candidate += 1
                bucket = candidate * 4 + stroke
                tokens -= 1
                rerolls_used += 1
                continue
            if action == "stroke":
                faction, stroke = divmod(bucket, 4)
                state, candidate = self._random(state, 3)
                if candidate >= stroke:
                    candidate += 1
                bucket = faction * 4 + candidate
                tokens -= 1
                rerolls_used += 1
                continue
            if action != "pick":
                return False, rerolls_used
            lineup, compatible = self._compatible_after_pick(
                lineup, compatible, position, hero_id
            )
            if all(hero >= 0 for hero in lineup):
                return bool(compatible), rerolls_used
            previous_bucket = bucket
            state, candidate = self._random(state, 79)
            if candidate >= previous_bucket:
                candidate += 1
            bucket = candidate
        return False, rerolls_used

    def simulate(
        self,
        first_min_gain: float,
        last_min_gain: float,
        trials: int,
        seed: int,
    ) -> dict:
        successes = 0
        rerolls = 0
        for trial in range(trials):
            completed, used = self.simulate_one(
                seed + trial * 0xD1342543DE82EF95,
                first_min_gain,
                last_min_gain,
            )
            successes += int(completed)
            rerolls += used
        rate = successes / trials
        z = 1.959963984540054
        denominator = 1 + z * z / trials
        center = (rate + z * z / (2 * trials)) / denominator
        margin = z * math.sqrt((rate * (1 - rate) + z * z / (4 * trials)) / trials) / denominator
        return {
            "firstMinGain": first_min_gain,
            "lastMinGain": last_min_gain,
            "trials": trials,
            "completed": successes,
            "completionRate": rate,
            "wilson95": [max(0.0, center - margin), min(1.0, center + margin)],
            "meanRerolls": rerolls / trials,
        }


def initialize_monte_carlo_worker(strategy_path: str, level: int) -> None:
    """Load one immutable simulator per worker instead of once per grid point."""
    global _MC_WORKER
    root = json.loads(Path(strategy_path).read_text(encoding="utf-8"))
    _MC_WORKER = MonteCarloStrategy(root, level)


def run_monte_carlo_worker(task: tuple[float, float, int, int]) -> dict:
    if _MC_WORKER is None:
        raise RuntimeError("蒙特卡洛工作进程未初始化")
    return _MC_WORKER.simulate(*task)


def parse_float_grid(raw: str) -> list[float]:
    values = sorted({float(value.strip()) for value in raw.split(",") if value.strip()})
    if not values or any(not math.isfinite(value) or value < 0 or value > 100 for value in values):
        raise ValueError("参数网格必须是 0 到 100 之间的有限小数，以逗号分隔")
    return values


def monte_carlo(args: argparse.Namespace) -> dict:
    strategy_path = args.strategy.resolve()
    root = json.loads(strategy_path.read_text(encoding="utf-8")) if args.jobs == 1 else None
    levels = [args.level] if args.level is not None else [0, 1, 2]
    first_values = parse_float_grid(args.first_values)
    last_values = parse_float_grid(args.last_values)
    output = {}
    for level in levels:
        simulator = MonteCarloStrategy(root, level) if root is not None else None
        executor = None
        if args.jobs > 1:
            executor = concurrent.futures.ProcessPoolExecutor(
                max_workers=args.jobs,
                initializer=initialize_monte_carlo_worker,
                initargs=(str(strategy_path), level),
            )

        def evaluate(tasks: list[tuple[float, float, int, int]]) -> list[dict]:
            if executor is not None:
                return list(executor.map(run_monte_carlo_worker, tasks, chunksize=1))
            assert simulator is not None
            return [simulator.simulate(*task) for task in tasks]

        training_tasks = [
            (first_min_gain, last_min_gain, args.training_trials, args.seed)
            for first_min_gain in first_values
            for last_min_gain in last_values
        ]
        training = evaluate(training_tasks)
        training.sort(
            key=lambda result: (
                result["completionRate"],
                -result["meanRerolls"],
                result["lastMinGain"],
                result["firstMinGain"],
            ),
            reverse=True,
        )
        finalists = training[: min(args.finalists, len(training))]
        validation = evaluate([
            (
                result["firstMinGain"],
                result["lastMinGain"],
                args.validation_trials,
                args.seed + 0x4000000000000000,
            )
            for result in finalists
        ])
        validation.sort(
            key=lambda result: (
                result["completionRate"],
                -result["meanRerolls"],
                result["lastMinGain"],
                result["firstMinGain"],
            ),
            reverse=True,
        )
        selected = validation[0]
        test, baseline = evaluate([
            (
                selected["firstMinGain"],
                selected["lastMinGain"],
                args.test_trials,
                args.seed + 0x8000000000000000,
            ),
            (1.0, 1.0, args.test_trials, args.seed + 0x8000000000000000),
        ])
        if executor is not None:
            executor.shutdown(wait=True)
        output[str(level)] = {
            "selected": selected,
            "test": test,
            "baseline": baseline,
            "absoluteLift": test["completionRate"] - baseline["completionRate"],
            "trainingTop": training[: min(args.report_top, len(training))],
            "validationFinalists": validation,
            "workers": args.jobs,
            "cacheStates": len(simulator.analysis_cache) if simulator is not None else None,
        }
    return {
        "ok": True,
        "command": "monte-carlo",
        "objective": "probability of completing a lineup in the selected level target set",
        "seed": args.seed,
        "trainingTrials": args.training_trials,
        "validationTrials": args.validation_trials,
        "testTrials": args.test_trials,
        "jobs": args.jobs,
        "levels": output,
        "assumptions": {
            "initialBuckets": 80,
            "subsequentBuckets": "uniform among 79 buckets excluding the previous bucket",
            "factionReroll": "uniform among 19 alternative factions",
            "strokeReroll": "uniform among 3 alternative stroke groups",
            "rerolls": 2,
            "excluded": ["OCR/input failures", "share failures", "final 50/10/3 percent result roll"],
        },
    }


def generate(args: argparse.Namespace) -> dict:
    source_path = args.source.resolve()
    targets_path = args.targets.resolve()
    output_path = args.out.resolve()
    source_bytes = source_path.read_bytes()
    targets_bytes = read_payload(targets_path)
    heroes, factions = parse_runtime_data(source_bytes.decode("utf-8"))
    targets = parse_targets(targets_bytes)
    exact_counts = validate_counts(targets)

    hero_by_name = {hero["name"]: (index, hero) for index, hero in enumerate(heroes)}
    faction_index = {name: index for index, name in enumerate(factions)}
    encoded_targets = []
    for target_index, target in enumerate(targets, 1):
        encoded = []
        for position, name in enumerate(target["slots"]):
            entry = hero_by_name.get(name)
            if entry is None:
                raise ValueError(f"appservice.app.js 中缺少目标人物：{name}")
            hero_id, hero = entry
            if position not in hero["positions"]:
                raise ValueError(f"第 {target_index} 套阵容位置无效：{name} 不能担任 {POSITIONS[position]}")
            encoded.append(hero_id)
        encoded.extend([target["minimumLevel"], target["probabilityPercent"]])
        encoded_targets.append(encoded)

    compact_heroes = []
    for hero in heroes:
        normalized_faction = FACTION_ALIASES.get(hero["faction"], hero["faction"])
        if normalized_faction not in faction_index:
            raise ValueError(f'人物“{hero["name"]}”的阵营无法映射到转盘：{hero["faction"]}')
        compact_heroes.append([hero["name"], faction_index[normalized_faction], hero["stroke"]])
    cumulative = {
        "0": exact_counts["50%"],
        "1": exact_counts["50%"] + exact_counts["10%"],
        "2": sum(exact_counts.values()),
    }
    output = {
        "schemaVersion": 2,
        "projectVersion": "0.3.0",
        "sources": {
            "appservice": source_path.name,
            "appserviceSha256": sha256(source_bytes),
            "targets": targets_path.name,
            "targetsSha256": sha256(targets_bytes),
        },
        "assumptions": {
            "mode": "normal",
            "rerolls": 2,
            "rerollActions": ["faction", "stroke"],
            "policy": "无为而治",
            "levels": {
                "0": {"probabilities": [50], "targetLineups": cumulative["0"]},
                "1": {"probabilities": [50, 10], "targetLineups": cumulative["1"]},
                "2": {"probabilities": [50, 10, 3], "targetLineups": cumulative["2"]},
            },
        },
        "positions": POSITIONS,
        "factions": factions,
        "strokeText": {"1": "1-8", "2": "9-11", "3": "12-14", "4": "15以上"},
        "encoding": {
            "hero": "[name,factionIndex,stroke]",
            "target": "[hero0,hero1,hero2,hero3,hero4,hero5,minimumLevel,probabilityPercent]",
        },
        "heroes": compact_heroes,
        "targets": encoded_targets,
        "strategy": {
            "algorithm": "compatible-target-count-v3",
            "objective": "maximize the probability of completing any target lineup accepted by the selected level",
            "rerollFallback": "compare viable target counts for faction-only and stroke-only rerolls",
            "rerollParameters": {
                "firstMinGain": "minimum reroll/pick viable-target ratio with two rerolls remaining",
                "lastMinGain": "minimum reroll/pick viable-target ratio with one reroll remaining",
                "defaultsByLevel": REROLL_DEFAULTS,
                "optimizationObjective": "probability of completing any target lineup accepted by the selected level",
                "optimizationMethod": "reproducible Monte Carlo grid search with separate validation and test samples",
            },
        },
    }
    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_text(
        json.dumps(output, ensure_ascii=False, separators=(",", ":")) + "\n",
        encoding="utf-8",
        newline="\n",
    )
    return {
        "ok": True,
        "command": "generate",
        "output": str(output_path),
        "heroes": len(heroes),
        "targetsByLevel": cumulative,
        "bytes": output_path.stat().st_size,
    }


def validate(args: argparse.Namespace) -> dict:
    strategy_path = args.strategy.resolve()
    targets_path = args.targets.resolve()
    root = json.loads(strategy_path.read_text(encoding="utf-8"))
    targets_bytes = read_payload(targets_path)
    source_targets = parse_targets(targets_bytes)
    exact_counts = validate_counts(source_targets)

    if root.get("schemaVersion") != 2:
        raise ValueError("策略 schemaVersion 不是 2")
    assumptions = root.get("assumptions", {})
    if assumptions.get("mode") != "normal" or assumptions.get("rerolls") != 2:
        raise ValueError("策略不符合普通模式/两次重转假设")
    if any(action not in {"faction", "stroke"} for action in assumptions.get("rerollActions", [])):
        raise ValueError("策略包含界面不存在的重转动作")
    if root.get("sources", {}).get("targetsSha256") != sha256(targets_bytes):
        raise ValueError("策略目标数据哈希与压缩 CSV 不一致")
    if root.get("positions") != POSITIONS or len(root.get("factions", [])) != 20:
        raise ValueError("策略位置或阵营定义异常")

    heroes = root.get("heroes", [])
    if len(heroes) < 1_000:
        raise ValueError(f"OCR 人物字典不完整：{len(heroes)}")
    for index, hero in enumerate(heroes):
        if not isinstance(hero, list) or len(hero) != 3:
            raise ValueError(f"人物索引 {index} 编码无效")
        if not isinstance(hero[0], str) or not hero[0] or not 0 <= hero[1] < 20 or not 1 <= hero[2] <= 4:
            raise ValueError(f"人物索引 {index} 内容无效")

    encoded_targets = root.get("targets", [])
    if len(encoded_targets) != len(source_targets):
        raise ValueError(f"策略目标数量异常：{len(encoded_targets)}")
    hero_names = [hero[0] for hero in heroes]
    cumulative = [0, 0, 0]
    for index, (encoded, source) in enumerate(zip(encoded_targets, source_targets), 1):
        if not isinstance(encoded, list) or len(encoded) != 8:
            raise ValueError(f"策略第 {index} 套目标编码无效")
        try:
            slots = [hero_names[hero_id] for hero_id in encoded[:6]]
        except (IndexError, TypeError) as exc:
            raise ValueError(f"策略第 {index} 套目标人物索引越界") from exc
        if slots != source["slots"] or encoded[6] != source["minimumLevel"] or encoded[7] != source["probabilityPercent"]:
            raise ValueError(f"策略与 CSV 第 {index} 套目标不一致")
        for level in range(encoded[6], 3):
            cumulative[level] += 1

    expected_cumulative = [
        exact_counts["50%"],
        exact_counts["50%"] + exact_counts["10%"],
        sum(exact_counts.values()),
    ]
    if cumulative != expected_cumulative:
        raise ValueError(f"三级目标累计数量异常：{cumulative}")
    levels = assumptions.get("levels", {})
    for level, count in enumerate(cumulative):
        if levels.get(str(level), {}).get("targetLineups") != count:
            raise ValueError(f"level {level} 元数据目标数量异常")
    strategy = root.get("strategy", {})
    if strategy.get("algorithm") != "compatible-target-count-v3":
        raise ValueError("策略算法标识异常")
    defaults = strategy.get("rerollParameters", {}).get("defaultsByLevel", {})
    for level in range(3):
        tuning = defaults.get(str(level), {})
        for name in ("firstMinGain", "lastMinGain"):
            value = tuning.get(name)
            if not isinstance(value, (int, float)) or not math.isfinite(value) or not 0 <= value <= 100:
                raise ValueError(f"level {level} 默认参数 {name} 无效")
        monte_carlo = tuning.get("monteCarlo", {})
        test = monte_carlo.get("test", {})
        baseline = monte_carlo.get("baseline", {})
        trials = test.get("trials")
        completed = test.get("completed")
        rate = test.get("completionRate")
        interval = test.get("wilson95")
        if (
            not isinstance(monte_carlo.get("seed"), int)
            or not isinstance(monte_carlo.get("validationTrials"), int)
            or monte_carlo["validationTrials"] <= 0
            or not isinstance(trials, int)
            or trials <= 0
            or not isinstance(completed, int)
            or not 0 <= completed <= trials
            or not isinstance(rate, (int, float))
            or not math.isclose(rate, completed / trials, rel_tol=0, abs_tol=1e-15)
            or not isinstance(interval, list)
            or len(interval) != 2
            or not 0 <= interval[0] <= rate <= interval[1] <= 1
            or baseline.get("firstMinGain") != 1.0
            or baseline.get("lastMinGain") != 1.0
            or not isinstance(baseline.get("completed"), int)
            or not isinstance(baseline.get("completionRate"), (int, float))
        ):
            raise ValueError(f"level {level} 蒙特卡洛元数据无效")
    return {
        "ok": True,
        "command": "validate",
        "strategy": str(strategy_path),
        "targets": str(targets_path),
        "heroes": len(heroes),
        "exactProbabilityCounts": exact_counts,
        "targetsByLevel": {str(level): count for level, count in enumerate(cumulative)},
        "strategyBytes": strategy_path.stat().st_size,
    }


def parser() -> argparse.ArgumentParser:
    result = argparse.ArgumentParser(description=__doc__)
    subparsers = result.add_subparsers(dest="command", required=True)
    generate_parser = subparsers.add_parser("generate", help="generate schema v2 strategy JSON")
    generate_parser.add_argument("--source", type=Path, required=True, help="unpacked appservice.app.js")
    generate_parser.add_argument("--targets", type=Path, required=True, help="complete CSV or deterministic .csv.gz")
    generate_parser.add_argument("--out", type=Path, required=True)
    generate_parser.set_defaults(handler=generate)
    validate_parser = subparsers.add_parser("validate", help="validate checked-in strategy and targets")
    validate_parser.add_argument("--strategy", type=Path, default=Path("data/strategy_policy.json"))
    validate_parser.add_argument("--targets", type=Path, default=Path("data/ordinary_mode_targets.csv.gz"))
    validate_parser.set_defaults(handler=validate)
    monte_carlo_parser = subparsers.add_parser(
        "monte-carlo", help="optimize reroll thresholds with reproducible train/validation/test simulation"
    )
    monte_carlo_parser.add_argument("--strategy", type=Path, default=Path("data/strategy_policy.json"))
    monte_carlo_parser.add_argument("--level", type=int, choices=(0, 1, 2))
    monte_carlo_parser.add_argument(
        "--first-values", default="1,4,8,12,20,50,100",
        help="comma-separated firstMinGain search grid",
    )
    monte_carlo_parser.add_argument(
        "--last-values", default="1,4,8,12,20,50,100",
        help="comma-separated lastMinGain search grid",
    )
    monte_carlo_parser.add_argument("--training-trials", type=int, default=5_000)
    monte_carlo_parser.add_argument("--validation-trials", type=int, default=20_000)
    monte_carlo_parser.add_argument("--test-trials", type=int, default=50_000)
    monte_carlo_parser.add_argument("--finalists", type=int, default=5)
    monte_carlo_parser.add_argument("--report-top", type=int, default=10)
    monte_carlo_parser.add_argument("--seed", type=int, default=20_260_802)
    monte_carlo_parser.add_argument(
        "--jobs",
        type=int,
        default=min(4, os.cpu_count() or 1),
        help="worker processes used for independent parameter candidates (default: up to 4)",
    )
    monte_carlo_parser.set_defaults(handler=monte_carlo)
    return result


def main() -> int:
    try:
        args = parser().parse_args()
        for name in ("training_trials", "validation_trials", "test_trials", "finalists", "report_top", "jobs"):
            if hasattr(args, name) and getattr(args, name) <= 0:
                raise ValueError("蒙特卡洛样本数和候选数必须为正整数")
        print(json.dumps(args.handler(args), ensure_ascii=False, separators=(",", ":")))
        return 0
    except Exception as error:  # Keep CI and CMake failures concise and machine-readable.
        print(json.dumps({"ok": False, "error": str(error)}, ensure_ascii=False), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
