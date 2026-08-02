#!/usr/bin/env python3
"""Generate and validate the compact ordinary-mode strategy payload."""

from __future__ import annotations

import argparse
import concurrent.futures
import csv
import functools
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
            "seed": 20_260_822,
            "validationTrials": 5_000_000,
            "test": {"trials": 5_000_000, "completed": 8_518, "completionRate": 0.0017036,
                     "wilson95": [0.0016678334573064476, 0.0017401322161457317]},
            "baseline": {"algorithm": "compatible-target-count-v3",
                         "firstMinGain": 8.0, "lastMinGain": 8.0,
                         "completed": 8_438, "completionRate": 0.0016876},
            "paired": {"candidateOnly": 276, "baselineOnly": 196,
                       "exactMcNemarP": 0.00026822820098153834},
            "replication": {"seed": 20_260_821, "trials": 5_000_000,
                            "completed": 8_507, "baselineCompleted": 8_458,
                            "candidateOnly": 240, "baselineOnly": 191,
                            "exactMcNemarP": 0.02066611884408916},
        },
    },
}

MASK64 = (1 << 64) - 1
_MC_WORKER: "MonteCarloStrategy | None" = None
ROUND_FACTORS = {
    "flat": (1.0, 1.0, 1.0, 1.0, 1.0, 1.0),
    "terminal": (1.0, 1.0, 1.0, 1.0, 1.0, 1.0),
    "pick-progress": (0.5, 0.75, 1.0, 1.5, 3.0, 1.0),
    "strong-pick-progress": (0.25, 0.5, 1.0, 2.0, 6.0, 1.0),
    "save-early": (4.0, 2.0, 1.0, 0.75, 0.5, 1.0),
    "save-early-geometric": (4.0, 2.0, 1.0, 0.5, 0.25, 1.0),
    "save-early-middle": (4.0, 2.0, 1.5, 1.0, 0.5, 1.0),
    "save-early-soft": (4.0, 2.5, 1.5, 0.75, 0.5, 1.0),
}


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


@functools.lru_cache(maxsize=None)
def bucket_order_count(counts: tuple[int, ...], max_equal_adjacencies: int) -> int:
    """Count unique bucket orders with at most the requested equal adjacencies."""
    counts = tuple(sorted((count for count in counts if count), reverse=True))

    @functools.lru_cache(maxsize=None)
    def visit(remaining: tuple[int, ...], previous: int, equal_used: int) -> int:
        if not any(remaining):
            return 1
        total = 0
        for bucket, count in enumerate(remaining):
            if count == 0:
                continue
            next_equal = equal_used + int(bucket == previous)
            if next_equal > max_equal_adjacencies:
                continue
            child = list(remaining)
            child[bucket] -= 1
            total += visit(tuple(child), bucket, next_equal)
        return total

    return visit(counts, -1, 0)


def target_path_weight(buckets: list[int], mode: str) -> int:
    if mode == "uniform":
        return 1
    counts: dict[int, int] = {}
    for bucket in buckets:
        counts[bucket] = counts.get(bucket, 0) + 1
    multiplicities = tuple(counts.values())
    if mode == "all-orders":
        return math.factorial(len(buckets)) // math.prod(
            math.factorial(count) for count in multiplicities
        )
    if mode == "no-adjacent-orders":
        return bucket_order_count(multiplicities, 0)
    if mode == "two-reroll-orders":
        return bucket_order_count(multiplicities, 2)
    raise ValueError(f"未知目标路径权重：{mode}")


class MonteCarloStrategy:
    """Fast ordinary-mode policy simulator using the checked-in target index."""

    def __init__(self, root: dict, level: int,
                 weight_mode: str = "uniform", score_mode: str = "auto",
                 round_mode: str = "flat"):
        if level not in (0, 1, 2):
            raise ValueError("level 必须是 0、1 或 2")
        self.level = level
        self.heroes = root["heroes"]
        self.targets = [tuple(target[:6]) for target in root["targets"] if target[6] <= level]
        self.hero_buckets = [hero[1] * 4 + hero[2] - 1 for hero in self.heroes]
        self.hero_names = [hero[0] for hero in self.heroes]
        self.weight_mode = weight_mode
        self.score_mode = "next-value" if score_mode == "auto" and level == 2 else (
            "mass" if score_mode == "auto" else score_mode
        )
        self.round_mode = round_mode
        self.target_weights = [
            target_path_weight([self.hero_buckets[hero_id] for hero_id in target], weight_mode)
            for target in self.targets
        ]
        self.initial_compatible = tuple(range(len(self.targets)))
        self.compatible_cache: dict[tuple[int, ...], tuple[int, ...]] = {
            (-1, -1, -1, -1, -1, -1): self.initial_compatible
        }
        self.analysis_cache: dict[
            tuple[int, ...], tuple[tuple[int, int, int, int, int, int, int], ...]
        ] = {}
        self.endgame_cache: dict[tuple[tuple[int, ...], int, int], tuple[str, int, int]] = {}
        self.endgame_solution_cache: dict[
            tuple[tuple[int, ...], int, int], tuple[float, str, int, int]
        ] = {}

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
    ) -> tuple[tuple[int, int, int, int, int, int, int], ...]:
        cached = self.analysis_cache.get(lineup)
        if cached is not None:
            return cached
        action_mass: dict[tuple[int, int, int], list[int]] = {}
        open_positions = [position for position, hero_id in enumerate(lineup) if hero_id < 0]
        for target_id in compatible:
            target = self.targets[target_id]
            weight = self.target_weights[target_id]
            future_mask = 0
            for position in open_positions:
                future_mask |= 1 << self.hero_buckets[target[position]]
            for position in open_positions:
                hero_id = target[position]
                bucket = self.hero_buckets[hero_id]
                key = (bucket, position, hero_id)
                mass = action_mass.get(key)
                if mass is None:
                    action_mass[key] = [weight, 1, future_mask & ~(1 << bucket)]
                else:
                    mass[0] += weight
                    mass[1] += 1
                    mass[2] |= future_mask & ~(1 << bucket)

        future_values: dict[tuple[int, int, int], int] = {}
        next_value_modes = {
            "mass-next-value-tie", "next-value", "late-next-value",
            "middle-next-value",
        }
        if self.score_mode in next_value_modes and len(open_positions) > 1:
            if self.score_mode == "mass-next-value-tie":
                leaders: dict[int, list[tuple[int, int, int]]] = {}
                for key, (mass, _, _) in action_mass.items():
                    bucket = key[0]
                    current = leaders.get(bucket)
                    if current is None or mass > action_mass[current[0]][0]:
                        leaders[bucket] = [key]
                    elif mass == action_mass[current[0]][0]:
                        current.append(key)
                evaluated = {
                    key for candidates in leaders.values() if len(candidates) > 1
                    for key in candidates
                }
            else:
                evaluated = set(action_mass)
            future_counts: dict[tuple[int, int, int], dict[tuple[int, int, int], int]] = {
                key: {} for key in evaluated
            }
            for target_id in compatible:
                target = self.targets[target_id]
                weight = self.target_weights[target_id]
                for position in open_positions:
                    hero_id = target[position]
                    first_bucket = self.hero_buckets[hero_id]
                    first_key = (first_bucket, position, hero_id)
                    counters = future_counts.get(first_key)
                    if counters is None:
                        continue
                    for next_position in open_positions:
                        if next_position == position:
                            continue
                        next_hero = target[next_position]
                        next_bucket = self.hero_buckets[next_hero]
                        if next_bucket == first_bucket:
                            continue
                        next_key = (next_bucket, next_position, next_hero)
                        counters[next_key] = counters.get(next_key, 0) + weight
            for key, counters in future_counts.items():
                best_by_bucket: dict[int, int] = {}
                for (next_bucket, _, _), value in counters.items():
                    best_by_bucket[next_bucket] = max(best_by_bucket.get(next_bucket, 0), value)
                future_values[key] = sum(best_by_bucket.values())

        best = [[0, 0, 0, -1, -1, 0, 0] for _ in range(80)]
        terminal_pick = len(open_positions) == 1
        for (bucket, position, hero_id), (mass, count, future_mask) in action_mass.items():
            coverage = 79 if terminal_pick else future_mask.bit_count()
            selected_count = 6 - len(open_positions)
            if self.score_mode in {
                "mass", "mass-coverage-tie", "mass-next-value-tie",
                "next-value", "late-next-value", "middle-next-value",
                "exact-endgame", "exact-last3"
            }:
                score = mass
            elif self.score_mode == "mass-coverage":
                score = mass * coverage
            elif self.score_mode == "mass-coverage2":
                score = mass * coverage * coverage
            elif self.score_mode == "coverage":
                score = coverage
            elif self.score_mode == "late-coverage":
                score = coverage if selected_count == 4 else mass
            elif self.score_mode == "late-mass-coverage":
                score = mass * coverage if selected_count == 4 else mass
            elif self.score_mode == "endgame-lookahead":
                if selected_count == 4:
                    score = coverage
                elif selected_count == 3:
                    score = mass * coverage
                else:
                    score = mass
            else:
                raise ValueError(f"未知选人评分：{self.score_mode}")
            current = best[bucket]
            future_value = future_values.get((bucket, position, hero_id), 0)
            if self.score_mode == "mass-coverage-tie":
                tie_primary, tie_secondary = coverage, 0
            elif self.score_mode == "mass-next-value-tie":
                tie_primary, tie_secondary = future_value, coverage
            else:
                tie_primary = tie_secondary = 0
            if self.score_mode == "mass-coverage-tie":
                current_primary, current_secondary = current[5], 0
            elif self.score_mode == "mass-next-value-tie":
                current_primary, current_secondary = current[6], current[5]
            else:
                current_primary = current_secondary = 0
            use_next_value = (
                self.score_mode == "next-value"
                or (self.score_mode == "late-next-value" and selected_count == 4)
                or (self.score_mode == "middle-next-value" and selected_count >= 3)
            )
            candidate_pick_score = future_value if use_next_value else score
            current_pick_score = current[6] if use_next_value else current[0]
            candidate_rank = (
                candidate_pick_score, mass, tie_primary, tie_secondary, count
            )
            current_rank = (
                current_pick_score, current[1], current_primary,
                current_secondary, current[2]
            )
            better = candidate_rank > current_rank or (
                candidate_rank == current_rank
                and (
                    current[3] < 0
                    or self.hero_names[hero_id] < self.hero_names[current[3]]
                    or (
                        hero_id == current[3] and position < current[4]
                    )
                )
            )
            if better:
                best[bucket] = [
                    score, mass, count, hero_id, position, coverage, future_value
                ]
        result = tuple(tuple(entry) for entry in best)
        self.analysis_cache[lineup] = result
        return result

    def _exact_endgame_decision(
        self,
        lineup: tuple[int, ...],
        compatible: tuple[int, ...],
        bucket: int,
        tokens: int,
    ) -> tuple[str, int, int]:
        cache_key = (lineup, tokens, bucket)
        cached = self.endgame_cache.get(cache_key)
        if cached is not None:
            return cached
        open_positions = [position for position, hero_id in enumerate(lineup) if hero_id < 0]
        if len(open_positions) not in (1, 2):
            raise ValueError("精确残局求解只支持剩余一到两个位置")

        if len(open_positions) == 1:
            position = open_positions[0]
            heroes_by_bucket: dict[int, list[int]] = {}
            for target_id in compatible:
                hero_id = self.targets[target_id][position]
                target_bucket = self.hero_buckets[hero_id]
                bucket_heroes = heroes_by_bucket.setdefault(target_bucket, [])
                if hero_id not in bucket_heroes:
                    bucket_heroes.append(hero_id)
            target_buckets = frozenset(heroes_by_bucket)

            @functools.lru_cache(maxsize=None)
            def final_value(current_bucket: int, remaining_tokens: int) -> float:
                if current_bucket in target_buckets:
                    return 1.0
                if remaining_tokens == 0:
                    return 0.0
                faction, stroke = divmod(current_bucket, 4)
                faction_value = sum(
                    final_value(candidate * 4 + stroke, remaining_tokens - 1)
                    for candidate in range(20) if candidate != faction
                ) / 19
                stroke_value = sum(
                    final_value(faction * 4 + candidate, remaining_tokens - 1)
                    for candidate in range(4) if candidate != stroke
                ) / 3
                return max(faction_value, stroke_value)

            if bucket in heroes_by_bucket:
                hero_id = min(heroes_by_bucket[bucket], key=lambda value: self.hero_names[value])
                result = ("pick", hero_id, position)
            elif tokens > 0:
                faction, stroke = divmod(bucket, 4)
                faction_value = sum(
                    final_value(candidate * 4 + stroke, tokens - 1)
                    for candidate in range(20) if candidate != faction
                ) / 19
                stroke_value = sum(
                    final_value(faction * 4 + candidate, tokens - 1)
                    for candidate in range(4) if candidate != stroke
                ) / 3
                if faction_value <= 0 and stroke_value <= 0:
                    result = ("restart", -1, -1)
                elif faction_value >= stroke_value:
                    result = ("faction", -1, -1)
                else:
                    result = ("stroke", -1, -1)
            else:
                result = ("restart", -1, -1)
            self.endgame_cache[cache_key] = result
            return result

        first_position, second_position = open_positions
        action_data: dict[tuple[int, int, int], list[object]] = {}
        for target_id in compatible:
            target = self.targets[target_id]
            for position, final_position in (
                (first_position, second_position), (second_position, first_position)
            ):
                hero_id = target[position]
                action_bucket = self.hero_buckets[hero_id]
                key = (action_bucket, position, hero_id)
                data = action_data.get(key)
                if data is None:
                    data = [set(), 0]
                    action_data[key] = data
                data[0].add(self.hero_buckets[target[final_position]])
                data[1] += 1

        @functools.lru_cache(maxsize=None)
        def final_value(
            final_buckets: tuple[int, ...], current_bucket: int, remaining_tokens: int
        ) -> float:
            if current_bucket in final_buckets:
                return 1.0
            if remaining_tokens == 0:
                return 0.0
            faction, stroke = divmod(current_bucket, 4)
            faction_value = sum(
                final_value(final_buckets, candidate * 4 + stroke, remaining_tokens - 1)
                for candidate in range(20) if candidate != faction
            ) / 19
            stroke_value = sum(
                final_value(final_buckets, faction * 4 + candidate, remaining_tokens - 1)
                for candidate in range(4) if candidate != stroke
            ) / 3
            return max(faction_value, stroke_value)

        picks_by_bucket: list[list[tuple[float, int, int, int]]] = [[] for _ in range(80)]
        for (action_bucket, position, hero_id), (final_bucket_set, count) in action_data.items():
            final_buckets = tuple(sorted(final_bucket_set))
            probability = sum(
                final_value(final_buckets, next_bucket, tokens)
                for next_bucket in range(80) if next_bucket != action_bucket
            ) / 79
            picks_by_bucket[action_bucket].append((probability, count, hero_id, position))

        def best_pick(current_bucket: int) -> tuple[float, int, int]:
            options = picks_by_bucket[current_bucket]
            if not options:
                return 0.0, -1, -1
            best = options[0]
            for candidate in options[1:]:
                if (
                    candidate[0] > best[0]
                    or (candidate[0] == best[0] and candidate[1] > best[1])
                    or (
                        candidate[0] == best[0] and candidate[1] == best[1]
                        and self.hero_names[candidate[2]] < self.hero_names[best[2]]
                    )
                    or (
                        candidate[0] == best[0] and candidate[1] == best[1]
                        and candidate[2] == best[2] and candidate[3] < best[3]
                    )
                ):
                    best = candidate
            return best[0], best[2], best[3]

        @functools.lru_cache(maxsize=None)
        def state_value(current_bucket: int, remaining_tokens: int) -> float:
            pick_value, _, _ = best_pick(current_bucket)
            if remaining_tokens == 0:
                return pick_value
            faction, stroke = divmod(current_bucket, 4)
            faction_value = sum(
                state_value(candidate * 4 + stroke, remaining_tokens - 1)
                for candidate in range(20) if candidate != faction
            ) / 19
            stroke_value = sum(
                state_value(faction * 4 + candidate, remaining_tokens - 1)
                for candidate in range(4) if candidate != stroke
            ) / 3
            return max(pick_value, faction_value, stroke_value)

        pick_value, hero_id, position = best_pick(bucket)
        if tokens == 0:
            result = ("pick", hero_id, position) if hero_id >= 0 else ("restart", -1, -1)
        else:
            faction, stroke = divmod(bucket, 4)
            faction_value = sum(
                state_value(candidate * 4 + stroke, tokens - 1)
                for candidate in range(20) if candidate != faction
            ) / 19
            stroke_value = sum(
                state_value(faction * 4 + candidate, tokens - 1)
                for candidate in range(4) if candidate != stroke
            ) / 3
            if hero_id >= 0 and pick_value >= max(faction_value, stroke_value):
                result = ("pick", hero_id, position)
            elif faction_value > 0 and faction_value >= stroke_value:
                result = ("faction", -1, -1)
            elif stroke_value > 0:
                result = ("stroke", -1, -1)
            else:
                result = ("restart", -1, -1)
        self.endgame_cache[cache_key] = result
        return result

    def _solve_exact_remaining(
        self,
        lineup: tuple[int, ...],
        compatible: tuple[int, ...],
        bucket: int,
        tokens: int,
    ) -> tuple[float, str, int, int]:
        """Solve the remaining draw/reroll tree exactly for a small suffix."""
        cache_key = (lineup, tokens, bucket)
        cached = self.endgame_solution_cache.get(cache_key)
        if cached is not None:
            return cached
        open_positions = [position for position, hero_id in enumerate(lineup) if hero_id < 0]
        actions: dict[tuple[int, int], int] = {}
        for target_id in compatible:
            target = self.targets[target_id]
            for position in open_positions:
                hero_id = target[position]
                if self.hero_buckets[hero_id] == bucket:
                    key = (position, hero_id)
                    actions[key] = actions.get(key, 0) + 1

        best_value = 0.0
        best_action = "restart"
        best_hero = best_position = -1
        best_count = 0
        for (position, hero_id), count in actions.items():
            child, child_compatible = self._compatible_after_pick(
                lineup, compatible, position, hero_id
            )
            if len(open_positions) == 1:
                value = 1.0
            else:
                value = sum(
                    self._solve_exact_remaining(
                        child, child_compatible, next_bucket, tokens
                    )[0]
                    for next_bucket in range(80) if next_bucket != bucket
                ) / 79
            if (
                value > best_value
                or (
                    value == best_value and best_action == "pick"
                    and (
                        count > best_count
                        or (
                            count == best_count
                            and self.hero_names[hero_id] < self.hero_names[best_hero]
                        )
                        or (
                            count == best_count and hero_id == best_hero
                            and position < best_position
                        )
                    )
                )
                or (value == best_value and best_action != "pick")
            ):
                best_value = value
                best_action = "pick"
                best_hero = hero_id
                best_position = position
                best_count = count

        if tokens > 0:
            faction, stroke = divmod(bucket, 4)
            faction_value = sum(
                self._solve_exact_remaining(
                    lineup, compatible, candidate * 4 + stroke, tokens - 1
                )[0]
                for candidate in range(20) if candidate != faction
            ) / 19
            stroke_value = sum(
                self._solve_exact_remaining(
                    lineup, compatible, faction * 4 + candidate, tokens - 1
                )[0]
                for candidate in range(4) if candidate != stroke
            ) / 3
            # A concrete pick wins exact ties because it makes progress without
            # consuming a reroll. Reroll direction keeps the runtime tie rule.
            if faction_value > best_value and faction_value >= stroke_value:
                best_value, best_action, best_hero, best_position = (
                    faction_value, "faction", -1, -1
                )
            elif stroke_value > best_value and stroke_value > faction_value:
                best_value, best_action, best_hero, best_position = (
                    stroke_value, "stroke", -1, -1
                )

        result = (best_value, best_action, best_hero, best_position)
        self.endgame_solution_cache[cache_key] = result
        return result

    @staticmethod
    def _decision(
        best: tuple[tuple[int, int, int, int, int, int, int], ...],
        bucket: int,
        tokens: int,
        selected_count: int,
        first_min_gain: float,
        last_min_gain: float,
        round_mode: str,
    ) -> tuple[str, int, int]:
        faction, stroke = divmod(bucket, 4)
        pick = best[bucket]
        faction_mass = sum(best[candidate * 4 + stroke][0] for candidate in range(20) if candidate != faction)
        stroke_mass = sum(best[faction * 4 + candidate][0] for candidate in range(4) if candidate != stroke)
        faction_scaled = faction_mass * 3
        stroke_scaled = stroke_mass * 19
        pick_scaled = pick[0] * 57
        if selected_count == 5 and pick[3] >= 0 and round_mode != "flat":
            return "pick", pick[3], pick[4]
        factors = ROUND_FACTORS.get(round_mode)
        if factors is None:
            raise ValueError(f"未知轮次策略：{round_mode}")
        threshold = first_min_gain if tokens == 2 else last_min_gain
        threshold *= factors[selected_count]
        if tokens > 0 and faction_scaled > pick_scaled * threshold and faction_scaled >= stroke_scaled:
            return "faction", -1, -1
        if tokens > 0 and stroke_scaled > pick_scaled * threshold and stroke_scaled > faction_scaled:
            return "stroke", -1, -1
        if pick[3] >= 0:
            return "pick", pick[3], pick[4]
        return "restart", -1, -1

    def simulate_one(self, seed: int, first_min_gain: float, last_min_gain: float) -> tuple[bool, int]:
        state = seed & MASK64
        lineup = (-1, -1, -1, -1, -1, -1)
        compatible = self.initial_compatible
        tokens = 2
        rerolls_used = 0
        state, bucket = self._random(state, 80)

        for _ in range(8):  # Six picks plus at most two rerolls.
            selected_count = 6 - lineup.count(-1)
            if self.score_mode == "exact-last3" and selected_count >= 3:
                _, action, hero_id, position = self._solve_exact_remaining(
                    lineup, compatible, bucket, tokens
                )
            elif self.score_mode == "exact-endgame" and selected_count >= 4:
                action, hero_id, position = self._exact_endgame_decision(
                    lineup, compatible, bucket, tokens
                )
            else:
                best = self._analyze(lineup, compatible)
                action, hero_id, position = self._decision(
                    best, bucket, tokens, selected_count,
                    first_min_gain, last_min_gain, self.round_mode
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


def initialize_monte_carlo_worker(
    strategy_path: str, level: int, weight_mode: str, score_mode: str,
    round_mode: str,
) -> None:
    """Load one immutable simulator per worker instead of once per grid point."""
    global _MC_WORKER
    root = json.loads(Path(strategy_path).read_text(encoding="utf-8"))
    _MC_WORKER = MonteCarloStrategy(root, level, weight_mode, score_mode, round_mode)


def run_monte_carlo_worker(task: tuple[float, float, int, int]) -> dict:
    if _MC_WORKER is None:
        raise RuntimeError("蒙特卡洛工作进程未初始化")
    return _MC_WORKER.simulate(*task)


def run_method_comparison_worker(
    task: tuple[str, int, str, str, str, float, float, int, int]
) -> dict:
    strategy_path, level, weight_mode, score_mode, round_mode, first, last, trials, seed = task
    root = json.loads(Path(strategy_path).read_text(encoding="utf-8"))
    simulator = MonteCarloStrategy(root, level, weight_mode, score_mode, round_mode)
    result = simulator.simulate(first, last, trials, seed)
    result.update({
        "weightMode": weight_mode, "scoreMode": score_mode, "roundMode": round_mode
    })
    return result


def parse_policy(raw: str) -> tuple[str, str, str, float, float]:
    parts = raw.split(":")
    if len(parts) != 5:
        raise ValueError("策略格式必须是 weight:score:round:first:last")
    weight_mode, score_mode, round_mode = parts[:3]
    parse_method_grid(":".join(parts[:3]), round_mode)
    first, last = float(parts[3]), float(parts[4])
    if any(not math.isfinite(value) or not 0 <= value <= 100 for value in (first, last)):
        raise ValueError("重转收益倍率必须是 0 到 100 之间的有限数值")
    return weight_mode, score_mode, round_mode, first, last


def run_policy_pair_worker(
    task: tuple[
        str, int, tuple[str, str, str, float, float],
        tuple[str, str, str, float, float], int, int, int,
    ]
) -> dict:
    strategy_path, level, candidate, baseline, start, trials, seed = task
    root = json.loads(Path(strategy_path).read_text(encoding="utf-8"))
    candidate_simulator = MonteCarloStrategy(root, level, *candidate[:3])
    baseline_simulator = MonteCarloStrategy(root, level, *baseline[:3])
    both = candidate_only = baseline_only = neither = 0
    candidate_rerolls = baseline_rerolls = 0
    for offset in range(trials):
        trial_seed = seed + (start + offset) * 0xD1342543DE82EF95
        candidate_completed, candidate_used = candidate_simulator.simulate_one(
            trial_seed, candidate[3], candidate[4]
        )
        baseline_completed, baseline_used = baseline_simulator.simulate_one(
            trial_seed, baseline[3], baseline[4]
        )
        candidate_rerolls += candidate_used
        baseline_rerolls += baseline_used
        if candidate_completed and baseline_completed:
            both += 1
        elif candidate_completed:
            candidate_only += 1
        elif baseline_completed:
            baseline_only += 1
        else:
            neither += 1
    return {
        "both": both,
        "candidateOnly": candidate_only,
        "baselineOnly": baseline_only,
        "neither": neither,
        "candidateRerolls": candidate_rerolls,
        "baselineRerolls": baseline_rerolls,
    }


def wilson95(successes: int, trials: int) -> list[float]:
    rate = successes / trials
    z = 1.959963984540054
    denominator = 1 + z * z / trials
    center = (rate + z * z / (2 * trials)) / denominator
    margin = z * math.sqrt((rate * (1 - rate) + z * z / (4 * trials)) / trials) / denominator
    return [max(0.0, center - margin), min(1.0, center + margin)]


def compare_policies(args: argparse.Namespace) -> dict:
    candidate = parse_policy(args.candidate)
    baseline = parse_policy(args.baseline)
    workers = min(args.jobs, args.trials)
    quotient, remainder = divmod(args.trials, workers)
    tasks = []
    start = 0
    for worker in range(workers):
        count = quotient + int(worker < remainder)
        tasks.append((
            str(args.strategy.resolve()), args.level, candidate, baseline,
            start, count, args.seed,
        ))
        start += count
    if workers == 1:
        chunks = [run_policy_pair_worker(tasks[0])]
    else:
        with concurrent.futures.ProcessPoolExecutor(max_workers=workers) as executor:
            chunks = list(executor.map(run_policy_pair_worker, tasks, chunksize=1))
    totals = {
        name: sum(chunk[name] for chunk in chunks)
        for name in (
            "both", "candidateOnly", "baselineOnly", "neither",
            "candidateRerolls", "baselineRerolls",
        )
    }
    candidate_completed = totals["both"] + totals["candidateOnly"]
    baseline_completed = totals["both"] + totals["baselineOnly"]
    discordant = totals["candidateOnly"] + totals["baselineOnly"]
    if discordant:
        tail = sum(
            math.comb(discordant, value)
            for value in range(min(totals["candidateOnly"], totals["baselineOnly"]) + 1)
        ) / (1 << discordant)
        mcnemar_p = min(1.0, 2 * tail)
    else:
        mcnemar_p = 1.0
    return {
        "ok": True,
        "command": "compare-policies",
        "objective": "probability of completing a lineup in the selected level target set",
        "level": args.level,
        "trials": args.trials,
        "seed": args.seed,
        "jobs": workers,
        "candidate": {
            "policy": args.candidate,
            "completed": candidate_completed,
            "completionRate": candidate_completed / args.trials,
            "wilson95": wilson95(candidate_completed, args.trials),
            "meanRerolls": totals["candidateRerolls"] / args.trials,
        },
        "baseline": {
            "policy": args.baseline,
            "completed": baseline_completed,
            "completionRate": baseline_completed / args.trials,
            "wilson95": wilson95(baseline_completed, args.trials),
            "meanRerolls": totals["baselineRerolls"] / args.trials,
        },
        "paired": {
            "both": totals["both"],
            "candidateOnly": totals["candidateOnly"],
            "baselineOnly": totals["baselineOnly"],
            "neither": totals["neither"],
            "absoluteLift": (candidate_completed - baseline_completed) / args.trials,
            "relativeLift": (
                candidate_completed / baseline_completed - 1
                if baseline_completed else None
            ),
            "exactMcNemarP": mcnemar_p,
        },
    }


def parse_float_grid(raw: str) -> list[float]:
    values = sorted({float(value.strip()) for value in raw.split(",") if value.strip()})
    if not values or any(not math.isfinite(value) or value < 0 or value > 100 for value in values):
        raise ValueError("参数网格必须是 0 到 100 之间的有限小数，以逗号分隔")
    return values


def parse_method_grid(raw: str, default_round_mode: str) -> list[tuple[str, str, str]]:
    weight_modes = {"uniform", "all-orders", "no-adjacent-orders", "two-reroll-orders"}
    score_modes = {
        "mass", "mass-coverage-tie", "mass-next-value-tie",
        "next-value", "late-next-value", "middle-next-value",
        "mass-coverage", "mass-coverage2", "coverage",
        "late-coverage", "late-mass-coverage", "endgame-lookahead",
        "exact-endgame", "exact-last3",
    }
    round_modes = set(ROUND_FACTORS)
    methods = []
    for entry in raw.split(","):
        parts = entry.strip().split(":")
        if len(parts) == 2:
            parts.append(default_round_mode)
        if (
            len(parts) != 3
            or parts[0] not in weight_modes
            or parts[1] not in score_modes
            or parts[2] not in round_modes
        ):
            raise ValueError(f"实验方法无效：{entry}")
        method = (parts[0], parts[1], parts[2])
        if method not in methods:
            methods.append(method)
    if not methods:
        raise ValueError("至少需要一个实验方法")
    return methods


def compare_methods(args: argparse.Namespace) -> dict:
    strategy_path = str(args.strategy.resolve())
    methods = parse_method_grid(args.methods, args.round_mode)
    tasks = [
        (strategy_path, args.level, weight_mode, score_mode, round_mode,
         args.first_min_gain, args.last_min_gain, args.trials, args.seed)
        for weight_mode, score_mode, round_mode in methods
    ]
    if args.jobs == 1:
        results = [run_method_comparison_worker(task) for task in tasks]
    else:
        with concurrent.futures.ProcessPoolExecutor(max_workers=args.jobs) as executor:
            results = list(executor.map(run_method_comparison_worker, tasks, chunksize=1))
    results.sort(
        key=lambda result: (result["completionRate"], -result["meanRerolls"]),
        reverse=True,
    )
    return {
        "ok": True,
        "command": "compare-methods",
        "objective": "probability of completing a lineup in the selected level target set",
        "level": args.level,
        "firstMinGain": args.first_min_gain,
        "lastMinGain": args.last_min_gain,
        "trials": args.trials,
        "seed": args.seed,
        "jobs": args.jobs,
        "defaultRoundMode": args.round_mode,
        "results": results,
    }


def monte_carlo(args: argparse.Namespace) -> dict:
    strategy_path = args.strategy.resolve()
    root = json.loads(strategy_path.read_text(encoding="utf-8")) if args.jobs == 1 else None
    levels = [args.level] if args.level is not None else [0, 1, 2]
    first_values = parse_float_grid(args.first_values)
    last_values = parse_float_grid(args.last_values)
    output = {}
    for level in levels:
        simulator = MonteCarloStrategy(
            root, level, args.weight_mode, args.score_mode, args.round_mode
        ) if root is not None else None
        executor = None
        if args.jobs > 1:
            executor = concurrent.futures.ProcessPoolExecutor(
                max_workers=args.jobs,
                initializer=initialize_monte_carlo_worker,
                initargs=(
                    str(strategy_path), level, args.weight_mode, args.score_mode,
                    args.round_mode,
                ),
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
            "weightMode": args.weight_mode,
            "scoreMode": args.score_mode,
            "effectiveScoreMode": (
                "next-value" if args.score_mode == "auto" and level == 2
                else "mass" if args.score_mode == "auto"
                else args.score_mode
            ),
            "roundMode": args.round_mode,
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
        "weightMode": args.weight_mode,
        "scoreMode": args.score_mode,
        "roundMode": args.round_mode,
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
        "projectVersion": "0.4.0",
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
            "algorithm": "compatible-target-next-value-v4",
            "objective": "maximize the probability of completing any target lineup accepted by the selected level",
            "pickValueByLevel": {
                "0": "compatible-target-count",
                "1": "compatible-target-count",
                "2": "one-step expected compatible-target-count",
            },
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
    if strategy.get("algorithm") != "compatible-target-next-value-v4":
        raise ValueError("策略算法标识异常")
    if strategy.get("pickValueByLevel") != {
        "0": "compatible-target-count",
        "1": "compatible-target-count",
        "2": "one-step expected compatible-target-count",
    }:
        raise ValueError("三级选人价值函数元数据异常")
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
            or not isinstance(baseline.get("firstMinGain"), (int, float))
            or not 0 <= baseline["firstMinGain"] <= 100
            or not isinstance(baseline.get("lastMinGain"), (int, float))
            or not 0 <= baseline["lastMinGain"] <= 100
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
        "--weight-mode",
        choices=("uniform", "all-orders", "no-adjacent-orders", "two-reroll-orders"),
        default="uniform",
        help="static target path weighting used by the experimental value function",
    )
    monte_carlo_parser.add_argument(
        "--score-mode",
        choices=(
            "auto",
            "mass", "mass-coverage-tie", "mass-next-value-tie",
            "next-value", "late-next-value", "middle-next-value",
            "mass-coverage", "mass-coverage2", "coverage",
            "late-coverage", "late-mass-coverage", "endgame-lookahead",
            "exact-endgame", "exact-last3",
        ),
        default="auto",
        help="pick score used by the experimental value function",
    )
    monte_carlo_parser.add_argument(
        "--round-mode",
        choices=tuple(ROUND_FACTORS),
        default="flat",
        help="round-dependent reroll threshold schedule",
    )
    monte_carlo_parser.add_argument(
        "--jobs",
        type=int,
        default=min(4, os.cpu_count() or 1),
        help="worker processes used for independent parameter candidates (default: up to 4)",
    )
    monte_carlo_parser.set_defaults(handler=monte_carlo)
    compare_parser = subparsers.add_parser(
        "compare-methods", help="screen experimental target weights and look-ahead scores"
    )
    compare_parser.add_argument("--strategy", type=Path, default=Path("data/strategy_policy.json"))
    compare_parser.add_argument("--level", type=int, choices=(0, 1, 2), default=2)
    compare_parser.add_argument(
        "--methods",
        default=(
            "uniform:mass,uniform:mass-coverage,uniform:mass-coverage2,uniform:coverage,"
            "all-orders:mass,no-adjacent-orders:mass,two-reroll-orders:mass"
        ),
        help="comma-separated weight-mode:score-mode pairs",
    )
    compare_parser.add_argument("--first-min-gain", type=float, default=8.0)
    compare_parser.add_argument("--last-min-gain", type=float, default=8.0)
    compare_parser.add_argument(
        "--round-mode",
        choices=tuple(ROUND_FACTORS),
        default="flat",
    )
    compare_parser.add_argument("--trials", type=int, default=100_000)
    compare_parser.add_argument("--seed", type=int, default=20_260_804)
    compare_parser.add_argument(
        "--jobs", type=int, default=min(4, os.cpu_count() or 1),
        help="worker processes used for independent methods (default: up to 4)",
    )
    compare_parser.set_defaults(handler=compare_methods)
    pair_parser = subparsers.add_parser(
        "compare-policies", help="compare two policies on paired random game streams"
    )
    pair_parser.add_argument("--strategy", type=Path, default=Path("data/strategy_policy.json"))
    pair_parser.add_argument("--level", type=int, choices=(0, 1, 2), default=2)
    pair_parser.add_argument(
        "--candidate", default="uniform:next-value:flat:8:8",
        help="candidate as weight:score:round:first:last",
    )
    pair_parser.add_argument(
        "--baseline", default="uniform:mass:flat:8:8",
        help="baseline as weight:score:round:first:last",
    )
    pair_parser.add_argument("--trials", type=int, default=1_000_000)
    pair_parser.add_argument("--seed", type=int, default=20_260_808)
    pair_parser.add_argument(
        "--jobs", type=int, default=min(4, os.cpu_count() or 1),
        help="worker processes used for disjoint trial ranges (default: up to 4)",
    )
    pair_parser.set_defaults(handler=compare_policies)
    return result


def main() -> int:
    try:
        args = parser().parse_args()
        for name in (
            "training_trials", "validation_trials", "test_trials", "finalists",
            "report_top", "jobs", "trials",
        ):
            if hasattr(args, name) and getattr(args, name) <= 0:
                raise ValueError("蒙特卡洛样本数和候选数必须为正整数")
        for name in ("first_min_gain", "last_min_gain"):
            if hasattr(args, name):
                value = getattr(args, name)
                if not math.isfinite(value) or not 0 <= value <= 100:
                    raise ValueError("重转收益倍率必须是 0 到 100 之间的有限数值")
        print(json.dumps(args.handler(args), ensure_ascii=False, separators=(",", ":")))
        return 0
    except Exception as error:  # Keep CI and CMake failures concise and machine-readable.
        print(json.dumps({"ok": False, "error": str(error)}, ensure_ascii=False), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
