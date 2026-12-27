// @req WEB-111
// The rows this suite cannot keep green, each with the issue it waits on, the date it must be gone by, and the repair
// that turns it green. Nothing is excused by a sentence: a row is held only while it still fails as shipped, its issue
// is open, its date has not passed, and the cause it names really is the cause - which is checked by applying the named
// repair and requiring the row to pass.
//
// `tools/owner_flows/expected-red.json` was the opposite of this and is gone: nine flows, six of them red for 31 days,
// each with a sentence and no issue, no date and no repair. A guarantee that is permanently excused looks like cover.
//
//   node tools/journeys/held.js             the rows, their shape, their dates and the things they name (offline, 1 s)
//   node tools/journeys/held.js --issues    ... and that every issue is open, asked of GitHub; unreadable is not open
//   node tools/journeys/held.js --prove     ... and each row run as shipped (must fail) and repaired (must pass)
//   node tools/journeys/held.js --only ID   one row
//   node tools/journeys/held.js --selftest  every finding above, planted and then removed (offline, under a second)
'use strict';
const fs = require('fs');
const path = require('path');
const {spawnSync} = require('child_process');
const {withSource, PatchFailed, ROOT} = require('./patchwork');

const FILE = path.join(__dirname, 'held.json');
// `elsewhere`: a row only another tier can judge (a built site, a board). It still needs an issue, a date and
// the command that does judge it, so it is a named gap and not a silence.
const KINDS = ['journey', 'flow', 'check', 'elsewhere'];

function rows() { return JSON.parse(fs.readFileSync(FILE, 'utf8')).held; }

// What a row must carry before it holds anything. A row missing one of these is not a hold, it is an excuse.
const DATE = /^\d{4}-\d{2}-\d{2}$/;
const today = () => new Date().toISOString().slice(0, 10);

// One row per thing a hold must be, so a new rule is a line and none of them hides behind another.
const MUST_BE = [
  [row => !row.id, at => `${at} has no id`],
  [row => !KINDS.includes(row.kind), (at, row) => `${at} has kind ${JSON.stringify(row.kind)}, not one of ${KINDS.join(', ')}`],
  [row => !Number.isInteger(row.issue), at => `${at} names no issue: a row nobody filed is a row nobody will take off`],
  [row => !row.why || row.why.length < 20, at => `${at} does not say in plain words what is wrong`],
  [row => ['journey', 'flow'].includes(row.kind) && !row.says, at => `${at} does not say which finding it holds, so another fault could hide behind it`],
  [row => !DATE.test(row.since || ''), at => `${at} has no since date`],
  [row => !DATE.test(row.gone_by || ''), at => `${at} names no date it must be gone by`],
  [row => DATE.test(row.gone_by || '') && row.gone_by < today(),
   (at, row) => `${at} was to be gone by ${row.gone_by} and is still here: fix it, or say on #${row.issue} why the date moves`],
  [row => row.kind === 'check' && !Array.isArray(row.command), at => `${at} is a check and names no command to run`],
  [row => row.kind === 'elsewhere' && !row.proved_by, at => `${at} is judged elsewhere and does not say where`],
  [row => !row.repair && !row.no_repair && row.kind !== 'elsewhere',
   at => `${at} names neither a repair nor why it cannot name one`],
  [row => row.repair && !(row.repair.file && row.repair.from && row.repair.to),
   at => `${at}'s repair needs file, from and to`],
];

function shapeFaults(row, index) {
  const at = row.id ? `held.json row ${row.id}` : `held.json row ${index}`;
  return MUST_BE.filter(([wrong]) => wrong(row)).map(([, said]) => said(at, row));
}

// A row naming a journey or a flow that does not exist: the row survived the thing it held.
function rowsNamingNothing(held) {
  const said = [];
  const journeys = new Set([...require('./table').JOURNEYS, ...require('./replay').journeysFromRuns()].map(one => one.id));
  const flows = new Set(require('../owner_flows/flows').FLOWS.map(one => one.id));
  for (const row of held) {
    if (row.kind === 'journey' && !journeys.has(row.id)) said.push(`held.json row ${row.id} names no journey of tools/journeys/table.js or tools/journeys/runs/`);
    if (row.kind === 'elsewhere' && (journeys.has(row.id) || flows.has(row.id))) said.push(`held.json row ${row.id} is judged here after all: give it kind journey or flow`);
    if (row.kind === 'flow' && !flows.has(row.id)) said.push(`held.json row ${row.id} names no flow of tools/owner_flows/flows.js`);
  }
  return said;
}

// Every issue's state, from issues.py beside this file, which asks this checkout's own repository with or without `gh`. A
// question that could not be asked is not an answer: it fails.
function issueStates(numbers) {
  if (!numbers.length) return {};
  const asked = spawnSync('python3', [path.join(__dirname, 'issues.py')], {cwd: ROOT, encoding: 'utf8', maxBuffer: 64 * 1024 * 1024});
  if (asked.status !== 0) throw new Error('held: the issues could not be read, so no row could be checked: ' + String(asked.stderr || asked.error).slice(-300));
  const seen = JSON.parse(asked.stdout);
  const states = {};
  for (const number of numbers) states[number] = seen[number] || {state: 'MISSING', title: ''};
  return states;
}

function issueFaults(row, states) {
  const issue = states[row.issue] || {state: 'MISSING'};
  if (issue.state === 'MISSING') return [`held.json row ${row.id} names issue #${row.issue}, which this repository does not have`];
  if (issue.state !== 'OPEN') return [`held.json row ${row.id} waits on #${row.issue}, which is ${issue.state.toLowerCase()}: take the row off`];
  return [];
}

// ---- running a row, as shipped and repaired ------------------------------------------------------

// A row passes when its command exits 0, its journey reports no problem, or its owner flow passes.
async function runRow(row) {
  if (row.kind === 'check') {
    const done = spawnSync(row.command[0], row.command.slice(1), {cwd: ROOT, encoding: 'utf8'});
    return {passed: done.status === 0, saw: (done.stdout + done.stderr).trim().split('\n').slice(-2).join(' / ').slice(0, 200)};
  }
  if (row.kind === 'journey') {
    const {JOURNEYS} = require('./table');
    const {closeEveryWorld} = require('./world');
    const {journeysFromRuns} = require('./replay');
    const journey = [...JOURNEYS, ...journeysFromRuns()].find(one => one.id === row.id);
    if (!journey) return {passed: false, saw: `no journey ${row.id}`, missing: true};
    try {
      const {inSetting} = require('./world');
      const verdict = await inSetting({language: journey.language, width: journey.width}, () => journey.run());
      return {passed: verdict.problems.length === 0, saw: verdict.problems.join(' | ').slice(0, 200)};
    } catch (error) {
      return {passed: false, saw: String((error && error.message) || error).slice(0, 200)};
    } finally {
      await closeEveryWorld();
    }
  }
  const done = spawnSync('node', [path.join(ROOT, 'tools', 'owner_flows', 'run.js'), '--only', row.id, '--no-held'],
                         {cwd: ROOT, encoding: 'utf8'});
  return {passed: / PASS /.test(done.stdout), saw: (done.stdout || '').trim().split('\n').slice(-2).join(' / ').slice(0, 200)};
}

// Shipped it must fail, repaired it must pass. A row whose repair changes nothing names the wrong cause, which is how a
// guard written around a bug comes to report green while the bug is live.
async function proveRow(row) {
  if (row.kind === 'elsewhere') return {row, verdict: 'judged at another tier', ok: true, detail: row.proved_by};
  const asShipped = await runRow(row);
  if (asShipped.passed) return {row, verdict: 'passes as shipped', ok: false, detail: 'take it off the held list'};
  if (row.says && !new RegExp(row.says, 'i').test(asShipped.saw)) return {row, verdict: 'red for something else', ok: false, detail: asShipped.saw};
  if (!row.repair) return {row, verdict: 'still red, no repair named', ok: true, detail: row.no_repair};
  let repaired;
  try {
    repaired = await withSource([row.repair], () => runRow(row));
  } catch (error) {
    const why = error instanceof PatchFailed ? error.message : String((error && error.message) || error);
    return {row, verdict: 'the repair could not be applied', ok: false, detail: why.slice(0, 220)};
  }
  if (!repaired.passed) {
    return {row, verdict: 'the named repair does not turn it green', ok: false,
            detail: `#${row.issue} is not the cause, or not all of it: ${repaired.saw}`};
  }
  return {row, verdict: 'red as shipped, green with its repair', ok: true, detail: asShipped.saw};
}


// ---- proving it can fail -------------------------------------------------------------------------

const A_GOOD_ROW = {id: 'probe-first', kind: 'journey', issue: 1, why: 'a sentence long enough to say what is wrong',
                    since: '2026-12-25', gone_by: '2099-01-01', says: 'a finding', no_repair: 'the cause is not known yet'};

// Each finding `shapeFaults` and `issueFaults` claim, broken on purpose; a check nobody has watched fail is not a check.
function selftest() {
  const broken = [
    ['no id', {...A_GOOD_ROW, id: ''}],
    ['a kind nothing runs', {...A_GOOD_ROW, kind: 'someday'}],
    ['no issue', {...A_GOOD_ROW, issue: null}],
    ['an issue that is not a number', {...A_GOOD_ROW, issue: '#1'}],
    ['no words saying what is wrong', {...A_GOOD_ROW, why: 'broken'}],
    ['a journey that does not say which finding it holds', {...A_GOOD_ROW, says: ''}],
    ['no since date', {...A_GOOD_ROW, since: 'a while ago'}],
    ['no date it must be gone by', {...A_GOOD_ROW, gone_by: null}],
    ['a date that has passed', {...A_GOOD_ROW, gone_by: '2026-01-01'}],
    ['a check with no command', {...A_GOOD_ROW, kind: 'check'}],
    ['neither a repair nor why there is none', {...A_GOOD_ROW, no_repair: null}],
    ['a repair with no replacement', {...A_GOOD_ROW, no_repair: null, repair: {file: 'a.c', from: 'x'}}],
    ['judged elsewhere and not saying where', {...A_GOOD_ROW, kind: 'elsewhere', no_repair: null}],
  ];
  let wrong = 0;
  const said = shapeFaults(A_GOOD_ROW, 0);
  console.log(`held selftest: ${said.length ? 'FAIL ' : 'ok   '} a row with nothing wrong` + (said.length ? ' -> ' + said[0] : ''));
  if (said.length) wrong++;
  for (const [what, row] of broken) {
    const found = shapeFaults(row, 0);
    console.log(`held selftest: ${found.length ? 'ok   ' : 'FAIL '} ${what}` + (found.length ? ' -> ' + found[0] : ' -> nothing said'));
    if (!found.length) wrong++;
  }
  for (const [what, states] of [['a closed issue', {1: {state: 'CLOSED', title: 't'}}], ['an issue this repository does not have', {}]]) {
    const found = issueFaults(A_GOOD_ROW, states);
    console.log(`held selftest: ${found.length ? 'ok   ' : 'FAIL '} ${what}` + (found.length ? ' -> ' + found[0] : ' -> nothing said'));
    if (!found.length) wrong++;
  }
  const open = issueFaults(A_GOOD_ROW, {1: {state: 'OPEN', title: 't'}});
  console.log(`held selftest: ${open.length ? 'FAIL ' : 'ok   '} an open issue is not a fault`);
  if (open.length) wrong++;
  const gone = rowsNamingNothing([{...A_GOOD_ROW, id: 'a-journey-nobody-wrote'}]);
  console.log(`held selftest: ${gone.length ? 'ok   ' : 'FAIL '} a row naming no journey` + (gone.length ? ' -> ' + gone[0] : ' -> nothing said'));
  if (!gone.length) wrong++;
  console.log(`held selftest: ${broken.length + 5 - wrong} of ${broken.length + 5} as claimed`);
  return wrong ? 1 : 0;
}

// ---- the command -----------------------------------------------------------------------------

const USAGE = `held - the rows the flashing page's suite cannot keep green, each with the repair that turns it green.

    node tools/journeys/held.js              the rows, their shape, dates and ids (offline, about a second)
    node tools/journeys/held.js --issues     also ask gh whether each row's issue is still open
    node tools/journeys/held.js --prove      run each row as shipped (it must fail) and with its repair (it must pass)
    node tools/journeys/held.js --only ID    one row
    node tools/journeys/held.js --selftest   every finding above, planted and watched fail

The list is tools/journeys/held.json. A row carries an open issue, a date it must be gone by, why it is held, and
either the repair that turns it green or a reason none can be named yet. Run through python3 tools/journeys.py held,
which fetches the browser --prove needs. @req WEB-111`;

function printRows(held, states) {
  for (const row of held) {
    const issue = states[row.issue] || {};
    console.log(`HELD ${String(row.id).padEnd(28)} [${row.kind}] #${row.issue}${issue.state ? ' ' + issue.state.toLowerCase() : ''}, gone by ${row.gone_by}`);
    console.log(`     ${row.why}`);
  }
}

async function proveEvery(held) {
  const faults = [];
  for (const row of held) {
    const proof = await proveRow(row);
    console.log(`${proof.ok ? 'PROVED ' : 'WRONG  '} ${String(row.id).padEnd(28)} ${proof.verdict}`);
    if (proof.detail) console.log(`        ${proof.detail}`);
    if (!proof.ok) faults.push(`held.json row ${row.id}: ${proof.verdict} — ${proof.detail}`);
  }
  return faults;
}

// Reading an issue needs a token a lab may not hold, so `--issues` is its own flag: the shape half runs anywhere.
function issueFindings(held) {
  const states = issueStates([...new Set(held.map(row => row.issue).filter(Number.isInteger))]);
  return {states, faults: held.flatMap(row => issueFaults(row, states))};
}

async function main(argv) {
  if (argv.includes('--help') || argv.includes('-h')) { console.log(USAGE); return 0; }
  if (argv.includes('--selftest')) return selftest();
  const at = argv.indexOf('--only');
  const only = (at < 0 ? '' : argv[at + 1] || '').split(',').filter(Boolean);
  const held = rows().filter(row => !only.length || only.includes(row.id));
  if (!held.length) {
    console.log(rows().length ? `held: no row named ${only.join(',')}, so nothing was checked` : 'held: the list is empty');
    return rows().length ? 2 : 0;
  }
  const faults = held.flatMap((row, index) => shapeFaults(row, index)).concat(rowsNamingNothing(held));
  const asked = argv.includes('--issues') ? issueFindings(held) : {states: {}, faults: []};
  faults.push(...asked.faults);
  printRows(held, asked.states);
  if (argv.includes('--prove')) faults.push(...await proveEvery(held));
  for (const fault of faults) console.log('held: ' + fault);
  const skipped = ['--issues', '--prove'].filter(flag => !argv.includes(flag));
  console.log(`held: ${held.length} row(s), ${faults.length} not as a hold must be`
    + (skipped.length ? `; ${skipped.join(' and ')} not asked here` : ''));
  return faults.length ? 1 : 0;
}

module.exports = {rows, shapeFaults, issueFaults, rowsNamingNothing, proveRow, runRow, selftest, FILE};

if (require.main === module) {
  main(process.argv.slice(2)).then(code => process.exit(code), error => { console.error(String(error && error.stack || error)); process.exit(2); });
}
