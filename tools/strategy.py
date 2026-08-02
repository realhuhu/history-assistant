#!/usr/bin/env python3
"""Generate and validate the compact ordinary-mode strategy payload."""

from __future__ import annotations

import argparse
import csv
import gzip
import hashlib
import io
import json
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
        "projectVersion": "0.2.0",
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
            "algorithm": "weighted-compatible-targets-v1",
            "objective": "prefer picks preserving the greatest total eventual success probability",
            "rerollFallback": "compare weighted viable target mass for faction-only and stroke-only rerolls",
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
    if root.get("strategy", {}).get("algorithm") != "weighted-compatible-targets-v1":
        raise ValueError("策略算法标识异常")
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
    return result


def main() -> int:
    try:
        args = parser().parse_args()
        print(json.dumps(args.handler(args), ensure_ascii=False, separators=(",", ":")))
        return 0
    except Exception as error:  # Keep CI and CMake failures concise and machine-readable.
        print(json.dumps({"ok": False, "error": str(error)}, ensure_ascii=False), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
