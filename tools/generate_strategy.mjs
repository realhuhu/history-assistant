import crypto from "node:crypto";
import fs from "node:fs/promises";
import path from "node:path";

const POSITIONS = ["君主", "丞相", "主帅", "谋臣", "先锋", "使节"];
const EPSILON = 1e-13;

function option(name) {
  const index = process.argv.indexOf(`--${name}`);
  if (index < 0 || index + 1 >= process.argv.length) {
    throw new Error(`缺少参数 --${name}`);
  }
  return process.argv[index + 1];
}

function parseCsv(text) {
  const rows = [];
  let row = [];
  let cell = "";
  let quoted = false;
  for (let index = 0; index < text.length; index += 1) {
    const character = text[index];
    if (quoted) {
      if (character === '"' && text[index + 1] === '"') {
        cell += '"';
        index += 1;
      } else if (character === '"') {
        quoted = false;
      } else {
        cell += character;
      }
    } else if (character === '"') {
      quoted = true;
    } else if (character === ",") {
      row.push(cell);
      cell = "";
    } else if (character === "\n") {
      row.push(cell.replace(/\r$/, ""));
      rows.push(row);
      row = [];
      cell = "";
    } else {
      cell += character;
    }
  }
  if (cell.length || row.length) {
    row.push(cell.replace(/\r$/, ""));
    rows.push(row);
  }
  return rows;
}

function parseRuntimeData(source) {
  const heroStart = source.indexOf('define("utils/data/heroes.js"');
  const heroEnd = source.indexOf("currentFile: 'utils/data/heroes.js'", heroStart);
  if (heroStart < 0 || heroEnd < 0) throw new Error("appservice.app.js 中未找到 heroes.js 模块");
  const heroBlock = source.slice(heroStart, heroEnd);
  const heroes = [];
  const heroPattern = /\{\s*n:\s*"([^"]+)"[\s\S]*?\bf:\s*"([^"]+)"[\s\S]*?\bb:\s*([1-4])\b[\s\S]*?\bpos:\s*\[([^\]]+)\][\s\S]*?\br:\s*([1-4])\b/g;
  let match;
  while ((match = heroPattern.exec(heroBlock)) !== null) {
    heroes.push({
      name: match[1],
      faction: match[2],
      stroke: Number(match[3]),
      positions: match[4].split(",").map((value) => Number(value.trim())),
      rarity: Number(match[5]),
    });
  }

  const factionStart = source.indexOf('define("utils/data/factions.js"');
  const factionEnd = source.indexOf("currentFile: 'utils/data/factions.js'", factionStart);
  if (factionStart < 0 || factionEnd < 0) throw new Error("appservice.app.js 中未找到 factions.js 模块");
  const factionBlock = source.slice(factionStart, factionEnd);
  const factions = [...factionBlock.matchAll(/\{\s*id:\s*\d+,\s*name:\s*"([^"]+)"\s*\}/g)]
    .map((item) => item[1]);
  if (heroes.length < 100 || factions.length !== 20) {
    throw new Error(`运行时数据解析异常：heroes=${heroes.length}, factions=${factions.length}`);
  }
  return { heroes, factions };
}

function stateKey(slots) {
  return slots.map((name) => name || "_").join("|");
}

function sha256(text) {
  return crypto.createHash("sha256").update(text).digest("hex");
}

const sourcePath = path.resolve(option("source"));
const targetsPath = path.resolve(option("targets"));
const outputPath = path.resolve(option("out"));
const [source, csv] = await Promise.all([
  fs.readFile(sourcePath, "utf8"),
  fs.readFile(targetsPath, "utf8"),
]);
const { heroes, factions } = parseRuntimeData(source);
const heroByName = new Map(heroes.map((hero) => [hero.name, hero]));

const csvRows = parseCsv(csv);
const header = csvRows[0];
const positionColumns = POSITIONS.map((position) => header.indexOf(position));
const scoreColumn = header.indexOf("触发后霸业值");
const probabilityColumn = header.indexOf("千秋万代概率");
if (positionColumns.some((column) => column < 0)) throw new Error("目标 CSV 缺少六个位置列");
if (probabilityColumn < 0) throw new Error("目标 CSV 缺少千秋万代概率列");
const targetRows = csvRows.slice(1)
  .filter((row) => row.length > Math.max(...positionColumns))
const targets = targetRows.map((row) => ({
    slots: positionColumns.map((column) => row[column]),
    score: scoreColumn >= 0 ? Number(row[scoreColumn]) : 99.9,
  }));
if (targets.length !== 323) throw new Error(`目标阵容数量应为323，实际为${targets.length}`);
const uniqueTargets = new Set();
for (let targetIndex = 0; targetIndex < targets.length; targetIndex += 1) {
  const target = targets[targetIndex];
  const csvRow = targetRows[targetIndex];
  if ((csvRow[probabilityColumn] || "").trim() !== "50%") {
    throw new Error(`目标 CSV 第 ${targetIndex + 2} 行不是50%档`);
  }
  if (!Number.isFinite(target.score) || target.score < 96 || target.score > 99.9) {
    throw new Error(`目标 CSV 第 ${targetIndex + 2} 行触发后霸业值无效`);
  }
  if (new Set(target.slots).size !== POSITIONS.length) {
    throw new Error(`目标 CSV 第 ${targetIndex + 2} 行包含空位或重复人物`);
  }
  const targetKey = stateKey(target.slots);
  if (uniqueTargets.has(targetKey)) {
    throw new Error(`目标 CSV 存在重复阵容：${targetKey}`);
  }
  uniqueTargets.add(targetKey);
  for (let position = 0; position < target.slots.length; position += 1) {
    const heroName = target.slots[position];
    const hero = heroByName.get(heroName);
    if (!hero) throw new Error(`appservice.app.js 中缺少目标人物：${heroName}`);
    if (!hero.positions.includes(position)) {
      throw new Error(`目标人物位置无效：${heroName} 不能担任 ${POSITIONS[position]}`);
    }
  }
}

const bucketKeys = [];
const bucketHeroes = new Map();
for (const faction of factions) {
  for (let stroke = 1; stroke <= 4; stroke += 1) {
    const bucket = `${faction}#${stroke}`;
    bucketKeys.push(bucket);
    bucketHeroes.set(bucket, []);
  }
}
for (const hero of heroes) bucketHeroes.get(`${hero.faction}#${hero.stroke}`)?.push(hero);
const bucketIndex = new Map(bucketKeys.map((bucket, index) => [bucket, index]));

const infoByKey = new Map();
function stateInfo(slots) {
  const key = stateKey(slots);
  if (infoByKey.has(key)) return infoByKey.get(key);
  const compatibleTargets = [];
  for (let targetIndex = 0; targetIndex < targets.length; targetIndex += 1) {
    const target = targets[targetIndex].slots;
    if (slots.every((name, position) => !name || target[position] === name)) compatibleTargets.push(targetIndex);
  }
  const picked = new Set(slots.filter(Boolean));
  const open = POSITIONS.map((_, position) => position).filter((position) => !slots[position]);
  const effective = [];
  const nonempty = [];
  for (let index = 0; index < bucketKeys.length; index += 1) {
    const available = bucketHeroes.get(bucketKeys[index]).filter((hero) => !picked.has(hero.name));
    if (available.length) nonempty.push(index);
    if (available.some((hero) => hero.positions.some((position) => open.includes(position)))) effective.push(index);
  }
  const actionMaps = Array.from({ length: bucketKeys.length }, () => new Map());
  for (const targetIndex of compatibleTargets) {
    const target = targets[targetIndex].slots;
    for (const position of open) {
      const heroName = target[position];
      const hero = heroByName.get(heroName);
      const bucket = bucketIndex.get(`${hero.faction}#${hero.stroke}`);
      actionMaps[bucket].set(`${position}:${heroName}`, { hero: heroName, position });
    }
  }
  const info = { key, slots: slots.slice(), compatibleTargets, picked, open, effective, nonempty, actionMaps };
  infoByKey.set(key, info);
  return info;
}

function nextSlots(slots, action) {
  const result = slots.slice();
  result[action.position] = action.hero;
  return result;
}

// Materialize every target-compatible partial state. The graph is a DAG ordered
// by filled slot count, which lets every dynamic-programming pass run bottom-up.
function visit(slots) {
  const info = stateInfo(slots);
  for (const actions of info.actionMaps) {
    for (const action of actions.values()) {
      const next = nextSlots(slots, action);
      if (!infoByKey.has(stateKey(next))) visit(next);
    }
  }
}
const emptySlots = [null, null, null, null, null, null];
visit(emptySlots);

const infos = [...infoByKey.values()];
const stateIndex = new Map(infos.map((info, index) => [info.key, index]));
const graph = infos.map((info) => {
  const actions = info.actionMaps.map((actionMap) => [...actionMap.values()].map((action) => ({
    ...action,
    child: stateIndex.get(stateKey(nextSlots(info.slots, action))),
  })));
  const factionWeights = new Uint8Array(factions.length);
  const strokeWeights = new Uint8Array(4);
  for (const bucket of info.nonempty) {
    factionWeights[Math.floor(bucket / 4)] += 1;
    strokeWeights[bucket % 4] += 1;
  }
  const effectiveMask = new Uint8Array(bucketKeys.length);
  for (const bucket of info.effective) effectiveMask[bucket] = 1;
  return {
    ...info,
    id: stateIndex.get(info.key),
    filled: 6 - info.open.length,
    terminal: info.open.length === 0,
    actions,
    factionWeights,
    strokeWeights,
    effectiveMask,
  };
});
const order = graph.map((_, index) => index).sort((left, right) => graph[right].filled - graph[left].filled);
const emptyId = stateIndex.get(stateKey(emptySlots));

function bestPick(node, bucket, stateValues) {
  let value = Number.NEGATIVE_INFINITY;
  let action = null;
  for (const candidate of node.actions[bucket]) {
    const candidateValue = stateValues[candidate.child];
    if (candidateValue > value + EPSILON) {
      value = candidateValue;
      action = candidate;
    } else if (Math.abs(candidateValue - value) <= EPSILON && action) {
      const candidateCount = graph[candidate.child].compatibleTargets.length;
      const currentCount = graph[action.child].compatibleTargets.length;
      if (candidateCount > currentCount ||
          (candidateCount === currentCount && `${candidate.hero}:${candidate.position}`.localeCompare(
            `${action.hero}:${action.position}`, "zh-CN") < 0)) {
        action = candidate;
      }
    }
  }
  return { value, action };
}

function partialValue(node, currentBucket, previousDecisions, mode, lambda) {
  const fullAverage = node.effective.length
    ? node.effective.reduce((sum, bucket) => sum + previousDecisions[bucket], 0) / node.effective.length
    : 0;
  const currentFaction = Math.floor(currentBucket / 4);
  const currentStroke = currentBucket % 4;
  let denominator = 0;
  let sum = 0;
  if (mode === "faction") {
    for (let faction = 0; faction < factions.length; faction += 1) {
      if (faction === currentFaction || !node.factionWeights[faction]) continue;
      const weight = node.factionWeights[faction];
      const bucket = faction * 4 + currentStroke;
      denominator += weight;
      sum += weight * (node.effectiveMask[bucket] ? previousDecisions[bucket] : fullAverage);
    }
  } else {
    for (let stroke = 0; stroke < 4; stroke += 1) {
      if (stroke === currentStroke || !node.strokeWeights[stroke]) continue;
      const weight = node.strokeWeights[stroke];
      const bucket = currentFaction * 4 + stroke;
      denominator += weight;
      sum += weight * (node.effectiveMask[bucket] ? previousDecisions[bucket] : fullAverage);
    }
  }
  return denominator ? -lambda + sum / denominator : Number.NEGATIVE_INFINITY;
}

function evaluate(lambda, keepPolicy = false) {
  const stateValues = Array.from({ length: 3 }, () => new Float64Array(graph.length));
  const decisions = Array.from({ length: 3 }, () => Array.from(
    { length: graph.length },
    () => new Float64Array(bucketKeys.length),
  ));
  const choices = keepPolicy ? Array.from({ length: 3 }, () => Array.from(
    { length: graph.length },
    () => Array(bucketKeys.length).fill(null),
  )) : null;

  for (let tokens = 0; tokens <= 2; tokens += 1) {
    for (const nodeId of order) {
      const node = graph[nodeId];
      if (node.terminal) {
        stateValues[tokens][nodeId] = 1;
        continue;
      }
      let decisionSum = 0;
      for (const bucket of node.effective) {
        const pick = bestPick(node, bucket, stateValues[tokens]);
        let bestValue = 0;
        let bestChoice = { type: "restart" };
        if (pick.action && pick.value > bestValue + EPSILON) {
          bestValue = pick.value;
          bestChoice = {
            type: "pick",
            hero: pick.action.hero,
            position: pick.action.position,
            child: pick.action.child,
          };
        }
        if (tokens > 0) {
          const factionValue = partialValue(node, bucket, decisions[tokens - 1][nodeId], "faction", lambda);
          const strokeValue = partialValue(node, bucket, decisions[tokens - 1][nodeId], "stroke", lambda);
          // Prefer a concrete pick on ties, then faction, then stroke, then restart.
          if (factionValue > bestValue + EPSILON) {
            bestValue = factionValue;
            bestChoice = { type: "faction" };
          }
          if (strokeValue > bestValue + EPSILON) {
            bestValue = strokeValue;
            bestChoice = { type: "stroke" };
          }
        }
        decisions[tokens][nodeId][bucket] = bestValue;
        if (choices) choices[tokens][nodeId][bucket] = bestChoice;
        decisionSum += bestValue;
      }
      stateValues[tokens][nodeId] = -lambda + (
        node.effective.length ? decisionSum / node.effective.length : 0
      );
    }
  }
  return { root: stateValues[2][emptyId], stateValues, decisions, choices };
}

let low = 0;
let high = 1;
for (let iteration = 0; iteration < 55; iteration += 1) {
  const middle = (low + high) / 2;
  if (evaluate(middle).root > 0) low = middle;
  else high = middle;
}
const optimalRate = (low + high) / 2;
const evaluation = evaluate(optimalRate, true);

// Export the complete policy reachable under the deterministic optimal choices.
// Missing bucket entries intentionally mean "restart".
const policyStates = [];
const queued = [{ nodeId: emptyId, tokens: 2 }];
const queuedKeys = new Set([`${emptyId}:2`]);
for (let cursor = 0; cursor < queued.length; cursor += 1) {
  const { nodeId, tokens } = queued[cursor];
  const node = graph[nodeId];
  if (node.terminal) continue;
  const stateDecisions = {};
  for (const bucket of node.effective) {
    const choice = evaluation.choices[tokens][nodeId][bucket] || { type: "restart" };
    if (choice.type === "restart") continue;
    const outputChoice = { type: choice.type };
    if (choice.type === "pick") {
      outputChoice.hero = choice.hero;
      outputChoice.position = choice.position;
      outputChoice.positionName = POSITIONS[choice.position];
      outputChoice.remainingTargets = graph[choice.child].compatibleTargets.length;
      const childQueueKey = `${choice.child}:${tokens}`;
      if (!queuedKeys.has(childQueueKey)) {
        queuedKeys.add(childQueueKey);
        queued.push({ nodeId: choice.child, tokens });
      }
    } else {
      const rerolledQueueKey = `${nodeId}:${tokens - 1}`;
      if (!queuedKeys.has(rerolledQueueKey)) {
        queuedKeys.add(rerolledQueueKey);
        queued.push({ nodeId, tokens: tokens - 1 });
      }
    }
    stateDecisions[bucketKeys[bucket]] = outputChoice;
  }
  policyStates.push({
    key: node.key,
    slots: node.slots,
    tokens,
    compatibleTargets: node.compatibleTargets.length,
    decisions: stateDecisions,
  });
}

const usedHeroNames = [...new Set(targets.flatMap((target) => target.slots))];
// Keep the complete runtime candidate dictionary. The controller uses it to
// disambiguate OCR substitutions in rare names within the current wheel
// bucket; the data still comes exclusively from appservice.app.js.
const runtimeHeroes = Object.fromEntries(heroes.filter((hero) => factions.includes(hero.faction))
  .sort((left, right) => left.name.localeCompare(right.name, "zh-CN"))
  .map((hero) => [hero.name, hero]));
const output = {
  schemaVersion: 1,
  generatedAt: new Date().toISOString(),
  sources: {
    appservice: path.basename(sourcePath),
    appserviceSha256: sha256(source),
    targets: path.basename(targetsPath),
    targetsSha256: sha256(csv),
  },
  assumptions: {
    mode: "normal",
    targetLineups: 323,
    targetProbability: 0.5,
    rerolls: 2,
    rerollActions: ["faction", "stroke"],
    policy: "无为而治",
    objective: "maximize eligible target lineups per wheel result with restart allowed",
  },
  positions: POSITIONS,
  factions,
  strokeText: { "1": "1-8", "2": "9-11", "3": "12-14", "4": "15以上" },
  heroes: runtimeHeroes,
  targets,
  strategy: {
    optimalEligiblePerWheel: optimalRate,
    expectedWheelsPerEligibleLineup: 1 / optimalRate,
    expectedWheelsPerActualSuccess: 2 / optimalRate,
    graphStates: graph.length,
    reachablePolicyStates: policyStates.length,
    initialKey: stateKey(emptySlots),
    initialTokens: 2,
    states: policyStates,
  },
};

await fs.mkdir(path.dirname(outputPath), { recursive: true });
await fs.writeFile(outputPath, JSON.stringify(output, null, 2), "utf8");
process.stdout.write(`${JSON.stringify({
  ok: true,
  output: outputPath,
  heroes: heroes.length,
  targetHeroes: usedHeroNames.length,
  targets: targets.length,
  graphStates: graph.length,
  reachablePolicyStates: policyStates.length,
  optimalEligiblePerWheel: optimalRate,
})}\n`);
