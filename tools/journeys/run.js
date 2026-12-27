// @req WEB-101
// @req WEB-111
// Runs the journeys and prints the table: one row per journey, pass or fail, and for a failure the state it died in and
// the words the person would have read there.
//
//     node tools/journeys/run.js [--record N] [--tier host,device,replay] [--only ...] [--jobs N] [--no-held] [--list] [--dump] [--work DIR]
// `--record N` runs each selected journey N times in each language and writes what it showed and did to tools/journeys/stories/;
// with `--widen` it adds to what is there: for a journey whose fleeting lines three runs did not all show.
// `--jobs` runs that many at once (4), each with a browser and a board of its own; the lines of one journey stay together.
// `--dump` prints every state a journey passed through and the record it kept, which is how a failure is read.
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const {JOURNEYS, QEMU_ONLY, GLASS_ONLY} = require('./table');
const {journeysFromRuns} = require('./replay');
const {rows: heldRows} = require('./held');
const {storyFaults, recorded, recordingOf, write: writeStory, wordingNow, wordingRead, writeWording, widened} = require('./story');
const {Fail, inSetting, closeEveryWorld, siteOf} = require('./world');
const timingSaid = require('./timing').said;

if (require.main === module && process.argv.some(word => word === '--help' || word === '-h')) {
  console.log(fs.readFileSync(__filename, 'utf8').split('\n').slice(2, 8).map(line => line.replace(/^\/\/ ?/, '')).join('\n'));
  process.exit(0);
}
function argument(name) { const at = process.argv.indexOf(name); return at >= 0 ? process.argv[at + 1] : null; }
const list = name => (argument(name) || '').split(',').map(part => part.trim()).filter(Boolean);

function allJourneys() { return [...JOURNEYS, ...journeysFromRuns()]; }

async function runOne(journey, work, {repaired = false} = {}) {
  const started = Date.now();
  const budget = new Promise((resolve, reject) => {
    const handle = setTimeout(() => reject(new Fail(`no answer within ${journey.budgetSeconds} s`)), journey.budgetSeconds * 1000);
    if (handle.unref) handle.unref();
  });
  // With a held row's repair in the page (`repaired`) it is not the page the story was recorded on: the property alone judges it.
  const judged = verdict => (verdict.story && !repaired ? {...verdict, problems: [...verdict.problems, ...storyFaults(verdict.story, recorded(journey.story), journey.language ? 'de' : 'en')]} : verdict);
  return inSetting({language: journey.language, width: journey.width, mutant: journey.mutant}, async () => {
  let verdict = null, broke = null;
  try {
    verdict = await Promise.race([journey.run({work: path.join(work, journey.id)}), budget]);
  } catch (error) {
    broke = error instanceof Fail ? error.message : 'the journey broke: ' + String((error && error.stack) || error).split('\n').slice(0, 2).join(' / ');
  }
  await closeEveryWorld();   // a journey that overran its budget is still holding a browser
  const seconds = Math.round((Date.now() - started) / 1000);
  if (verdict && !broke) verdict = judged(verdict);
  if (broke) return {id: journey.id, tier: journey.tier, seconds, passed: false, notRun: /^NOT RUN/.test(broke), problems: [broke], last: '(it did not finish)'};
  return {id: journey.id, tier: journey.tier, seconds, passed: verdict.problems.length === 0, notRun: false, problems: verdict.problems, last: verdict.last, states: verdict.states, done: verdict.done, timing: verdict.timing, dump: verdict.dump, story: verdict.story};
  });
}

function printRow(journey, result) {
  const mark = result.notRun ? 'NOT RUN' : result.passed ? 'PASS   ' : 'FAIL   ';
  console.log(`${mark} ${journey.id.padEnd(28)} [${result.tier}] ${result.seconds} s  ${journey.title}`);
  if (result.dump) console.log(result.dump);
  if (result.timing) console.log(`        time: ${timingSaid(result.timing)}`);
  if (result.passed || result.notRun) {
    if (result.notRun) console.log(`        ${result.problems[0]}`);
    return;
  }
  console.log(`        died in: ${result.last}`);
  for (const problem of result.problems) console.log(`        - ${problem}`);
}

function printList(journeys) {
  for (const journey of journeys) console.log(`${journey.id.padEnd(28)} [${journey.tier}] ${journey.title}`);
  for (const named of QEMU_ONLY) console.log(`${named.id.padEnd(28)} [qemu]  ${named.title} — ${named.why}`);
  for (const named of GLASS_ONLY) console.log(`${named.id.padEnd(28)} [glass] ${named.title} — ${named.why}`);
  return 0;
}

// What a held journey's run says about its row (tools/journeys/held.json): it must still be red, and for the row's reason alone,
// so a hold cannot outlive its fault or hide another one behind it.
function heldVerdict(row, result) {
  if (result.passed) return `it passes and is still held on #${row.issue}: take its row out of tools/journeys/held.json`;
  const other = result.problems.filter(problem => !new RegExp(row.says, 'i').test(problem));
  return other.length ? `held on #${row.issue}, and it is also red for something else: ${other.join(' | ')}` : '';
}

function printSummary(counts) {
  console.log(`\njourneys: ${counts.selected} selected = ${counts.passed} passed + ${counts.failed} failed + ${counts.notRun} without a binary to run + ${counts.held} held, run and still red for the reason held`);
  for (const named of QEMU_ONLY) console.log(`  not at this tier: ${named.id} — ${named.why}`);
  for (const named of GLASS_ONLY) console.log(`  only on a board:  ${named.id} — ${named.why}`);
}

// Both languages of a journey, several times each: what differs between the runs is the clock's, what does not is the page's.
async function record(wanted, times, work) {
  const stories = new Map(), broken = new Set();
  const all = allJourneys().filter(journey => wanted.some(one => one.story && one.story === journey.story));
  await inParallel(all.flatMap(journey => Array.from({length: times}, () => journey)), Number(argument('--jobs')) || 4, async journey => {
    const result = await runOne(journey, work, {repaired: true});
    if (!result.story) { broken.add(journey.story); console.log(`${journey.id}: no story, it broke: ${result.problems.join(' | ')}`); return; }
    if (!result.passed) console.log(`${journey.id}: recorded, and red for: ${result.problems.join(' | ')}`);
    stories.set(journey.story, [...(stories.get(journey.story) || []), {language: journey.language ? 'de' : 'en', story: result.story}]);
  });
  const widening = process.argv.includes('--widen');
  for (const [id, runs] of stories) if (!broken.has(id)) writeStory(id, widening && recorded(id) ? widened(recorded(id), recordingOf(runs)) : recordingOf(runs));
  const now = wordingNow(), then = wordingRead();
  for (const key of Object.keys(now)) if (JSON.stringify(now[key]) !== JSON.stringify(then[key])) console.log(`read this sentence in both languages: ${key}: ${JSON.stringify(now[key])}`);
  writeWording();
  console.log(`journeys: ${stories.size - [...stories.keys()].filter(id => broken.has(id)).length} stories written, ${broken.size} left as they were; read the diff before you commit it`);
  return broken.size ? 1 : 0;
}

// Runs `body` over `items`, `jobs` at a time.
async function inParallel(items, jobs, body) {
  const waiting = [...items];
  await Promise.all(Array.from({length: Math.max(1, jobs)}, async () => { while (waiting.length) await body(waiting.shift()); }));
}

if (require.main !== module) { module.exports = {runOne, printRow, inParallel, heldVerdict, allJourneys}; return; }

(async () => {
  const journeys = allJourneys();
  const tiers = list('--tier'), only = list('--only');
  if (process.argv.includes('--list')) return printList(journeys);
  if (process.argv.includes('--dump')) process.env.JOURNEYS_DUMP = '1';
  const work = argument('--work') || fs.mkdtempSync(path.join(os.tmpdir(), 'journeys-'));
  const wanted = journeys.filter(journey => (!tiers.length || tiers.includes(journey.tier)) && (!only.length || only.includes(journey.id)));
  // A journey this suite cannot keep green yet is held by a row of tools/journeys/held.json, which carries the open
  // issue, the date it must be gone by and the repair that turns it green. It runs like every other one.
  const rowOf = new Map(process.argv.includes('--no-held') ? [] : heldRows().filter(row => row.kind === 'journey').map(row => [row.id, row]));
  if (!wanted.length) { console.log('journeys: nothing selected, so nothing was checked'); return 2; }
  const times = Number(argument('--record'));
  if (times) return record(wanted, times, work);
  const counts = {selected: wanted.length, passed: 0, failed: 0, notRun: 0, held: 0};
  await inParallel(wanted, Number(argument('--jobs')) || 4, async journey => {
    const result = await runOne(journey, work), row = rowOf.get(journey.story || journey.id);
    const wrong = row && !result.notRun ? heldVerdict(row, result) : '';
    if (row && !result.notRun && !wrong) { counts.held++; console.log(`HELD    ${journey.id.padEnd(28)} [${result.tier}] ${result.seconds} s  still red on #${row.issue}, gone by ${row.gone_by}: ${row.why}`); return; }
    printRow(journey, wrong ? {...result, passed: false, problems: [wrong]} : result);
    counts[result.notRun ? 'notRun' : result.passed && !wrong ? 'passed' : 'failed']++;
  });
  printSummary(counts);
  return counts.failed || counts.notRun ? 1 : 0;   // @req CI-14 - a journey with no binary to run did not pass, so the suite does not either
})().then(code => process.exit(code), error => { console.error(error); process.exit(1); });

