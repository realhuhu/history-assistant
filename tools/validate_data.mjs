import crypto from "node:crypto";
import fs from "node:fs/promises";
import path from "node:path";

const strategyPath = path.resolve(process.argv[2] || "data/strategy_policy.json");
const csvPath = path.resolve(process.argv[3] || "data/普通模式千秋万代50%组合_不含国策.csv");
const [strategyText, csvText] = await Promise.all([
  fs.readFile(strategyPath, "utf8"),
  fs.readFile(csvPath, "utf8"),
]);
const data = JSON.parse(strategyText);
const fail = (message) => { throw new Error(message); };
const keyOf = (lineup) => lineup.map((name) => name || "_").join("|");
const stateKey = (key, tokens) => `${key}\u001f${tokens}`;
const sha256 = (text) => crypto.createHash("sha256").update(text).digest("hex");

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

if (data.schemaVersion !== 1) fail("Unexpected schemaVersion");
if (data.assumptions?.mode !== "normal") fail("Strategy is not ordinary mode");
if (data.assumptions?.targetLineups !== 323 || data.targets?.length !== 323) fail("Target count is not 323");
if (data.assumptions?.rerolls !== 2) fail("Strategy does not model two rerolls");
if (data.assumptions?.rerollActions?.some((action) => !["faction", "stroke"].includes(action))) {
  fail("Strategy includes an unavailable reroll action");
}
if (data.sources?.appservice !== "appservice.app.js") fail("Strategy source is not appservice.app.js");
const csvSha256 = sha256(csvText);
if (data.sources?.targetsSha256 !== csvSha256) fail("Strategy target CSV hash does not match the checked-in CSV");
if (!data.heroes || Object.keys(data.heroes).length < 1000) fail("Runtime candidate dictionary is incomplete");
const candidateBuckets = new Set(Object.values(data.heroes).map((hero) => `${hero.faction}#${hero.stroke}`));
if (candidateBuckets.size !== 80) fail(`Runtime candidate bucket count is ${candidateBuckets.size}, expected 80`);
if (!data.heroes["高颎"] || data.heroes["高颎"].faction !== "隋·十国" || data.heroes["高颎"].stroke !== 3) {
  fail("Rare-name OCR reference data is missing 高颎");
}

const positions = ["君主", "丞相", "主帅", "谋臣", "先锋", "使节"];
const csvRows = parseCsv(csvText);
const header = csvRows[0] || [];
const positionColumns = positions.map((position) => header.indexOf(position));
const probabilityColumn = header.indexOf("千秋万代概率");
const scoreColumn = header.indexOf("触发后霸业值");
if (positionColumns.some((column) => column < 0) || probabilityColumn < 0 || scoreColumn < 0) {
  fail("Target CSV is missing required columns");
}
const lineupRows = csvRows.slice(1).filter((row) => row.some((cell) => cell.trim()));
if (lineupRows.length !== 323) fail(`Target CSV row count is ${lineupRows.length}, expected 323`);

const targets = new Set();
for (let index = 0; index < lineupRows.length; index += 1) {
  const row = lineupRows[index];
  const slots = positionColumns.map((column) => row[column]);
  const targetKey = keyOf(slots);
  if (slots.some((name) => !name) || new Set(slots).size !== 6) fail(`Invalid CSV lineup at row ${index + 2}`);
  if (row[probabilityColumn] !== "50%") fail(`Non-50% target at row ${index + 2}`);
  if (targets.has(targetKey)) fail(`Duplicate CSV lineup: ${targetKey}`);
  targets.add(targetKey);
  for (let position = 0; position < slots.length; position += 1) {
    const hero = data.heroes[slots[position]];
    if (!hero || !hero.positions.includes(position)) {
      fail(`Hero ${slots[position]} cannot occupy ${positions[position]}`);
    }
  }
  const strategyTarget = data.targets[index];
  if (!strategyTarget || keyOf(strategyTarget.slots) !== targetKey) fail(`Strategy/CSV target mismatch at row ${index + 2}`);
  if (Number(row[scoreColumn]) !== strategyTarget.score) fail(`Strategy/CSV score mismatch at row ${index + 2}`);
}
const states = new Map(data.strategy.states.map((state) => [stateKey(state.key, state.tokens), state]));
if (!states.has(stateKey("_|_|_|_|_|_", 2))) fail("Initial two-token state is missing");

let decisionCount = 0;
const actionCounts = { pick: 0, faction: 0, stroke: 0 };
for (const state of data.strategy.states) {
  if (!Array.isArray(state.slots) || state.slots.length !== 6) fail(`Invalid lineup state ${state.key}`);
  if (state.tokens < 0 || state.tokens > 2) fail(`Invalid token count ${state.tokens}`);
  for (const [bucket, decision] of Object.entries(state.decisions)) {
    decisionCount += 1;
    if (!(decision.type in actionCounts)) fail(`Unexpected action ${decision.type}`);
    actionCounts[decision.type] += 1;
    if (!bucket.includes("#")) fail(`Invalid bucket ${bucket}`);
    if (decision.type === "pick") {
      if (!decision.hero || decision.position < 0 || decision.position > 5) fail("Invalid pick action");
      if (state.slots[decision.position]) fail(`Pick overwrites occupied position in ${state.key}`);
      const child = state.slots.slice();
      child[decision.position] = decision.hero;
      const childKey = keyOf(child);
      if (child.every(Boolean)) {
        if (!targets.has(childKey)) fail(`Completed lineup is not a target: ${childKey}`);
      } else if (!states.has(stateKey(childKey, state.tokens))) {
        fail(`Reachable child policy is missing: ${childKey}, tokens=${state.tokens}`);
      }
    } else {
      if (state.tokens <= 0) fail(`Reroll exists with no token: ${state.key}`);
      if (!states.has(stateKey(state.key, state.tokens - 1))) {
        fail(`Post-reroll policy is missing: ${state.key}, tokens=${state.tokens - 1}`);
      }
    }
  }
}

process.stdout.write(`${JSON.stringify({
  ok: true,
  strategyPath,
  csvPath,
  csvSha256,
  targets: targets.size,
  states: states.size,
  decisionCount,
  actionCounts,
})}\n`);
