// @req WEB-101
// A real install, replayed as a journey. Every install anyone performs can become a regression test: the run's own
// console - what the board said, what the page wrote, and the record the page kept - is enough to drive the page again
// and judge it by the same property as every other journey.
//
// A stored run (tools/journeys/runs/*.json):
//   {id, title, when, chip, flashMb, boot: [{at, line}], answers: {"<first word>": ["<line>", ...]},
//    repeat: [{everyMs, line}], details: "<what the page's Details held, for the record check>"}
// `boot` is what the board said on its own, `at` in milliseconds from the moment the page's port opened; `answers` is
// what it said in reply to a line the page wrote, keyed by that line's first word; `repeat` is a line it kept saying.
//
// What a replay proves: how the page reads a board that really behaved this way. What it cannot prove: anything about
// the write, the bootloader or the glass, because a recording holds none of those.
'use strict';
const fs = require('fs');
const path = require('path');

const RUNS = path.join(__dirname, 'runs');
const ANSWER_DELAY_MS = 30;   // the user's board answered every `id` poll within about this

// A board that says what a recorded one said, and nothing it did not.
class RecordedBoard {
  constructor(run) {
    this.run = run;
    this.chip = run.chip || 'ESP32-S3';
    this.flashMb = run.flashMb || 16;
    this.flash = Buffer.alloc(this.flashMb << 20, 0xff);
    this.console = [];
    this.sentLines = [];
    this.qemuLog = [];
    this.written = [];
    this.boots = 0;
    this.unplugged = false;
    this.faults = {};
    this.sink = null;
    this.timers = [];
    this.unanswered = [];       // every line the page wrote that the recording has no answer for
    this.dataTerminalReady = false; this.requestToSend = false; this.enLow = false; this.began = false;
  }
  attach(sink) { this.sink = sink; this.begin(); }
  detach() { this.sink = null; }
  show(line) { this.console.push(line); if (this.sink) this.sink(line + '\r\n'); }
  later(ms, action) { const handle = setTimeout(action, ms); if (handle.unref) handle.unref(); this.timers.push(handle); }

  begin() {
    if (this.began) return;
    this.began = true;
    for (const {everyMs, line} of this.run.repeat || []) {
      const handle = setInterval(() => this.show(line), everyMs);
      if (handle.unref) handle.unref();
      this.timers.push(handle);
    }
  }

  fromPage(bytes) {
    for (const line of Buffer.from(bytes).toString('latin1').split('\n')) {
      const text = line.replace(/\r$/, '');
      if (!text) continue;
      this.sentLines.push(text);
      const answer = (this.run.answers || {})[text.split(' ')[0]];
      if (!answer) { this.unanswered.push(text); continue; }
      for (const said of answer) this.later(ANSWER_DELAY_MS, () => this.show(said));
    }
  }

  // The cable and the ROM loader. A recording holds no write, so the loader here accepts one into a buffer and nothing
  // is claimed about the bytes: what is replayed is the console, which is what the page reads a board by. The write
  // itself is judged where it is really performed, on a board.
  async signals(dataTerminalReady, requestToSend) {
    if (dataTerminalReady !== undefined) this.dataTerminalReady = !!dataTerminalReady;
    if (requestToSend !== undefined) this.requestToSend = !!requestToSend;
    const enLow = this.requestToSend && !this.dataTerminalReady;
    if (this.enLow && !enLow && !(this.dataTerminalReady && !this.requestToSend)) { this.boots++; this.replayBoot(); }
    this.enLow = enLow;
  }
  replayBoot() { for (const {at, line} of this.run.boot || []) this.later(at, () => this.show(line)); }
  async romMain() { return this.unplugged ? {error: {name: 'NetworkError', message: 'The device has been lost.'}} : {chip: this.chip}; }
  romId() { return {id: {4: 0x1640ef, 8: 0x1740ef, 16: 0x1840ef}[this.flashMb]}; }
  romRead(address, size) { return {data: this.flash.subarray(address, address + size).toString('base64')}; }
  romWrite(address, data, erase) {
    if (erase) this.flash.fill(0xff);
    const bytes = Buffer.from(data, 'base64');
    bytes.copy(this.flash, address);
    this.written.push({address, bytes});
    this.saidAtWrite = this.console.length;
    return {};
  }
  async romAfter() { this.boots++; this.replayBoot(); return {}; }
  async pressReset() { this.boots++; this.replayBoot(); }
  unplug() { this.unplugged = true; this.unplugs = (this.unplugs || 0) + 1; this.detach(); }
  replug() { this.unplugged = false; }
  async stop() { for (const handle of this.timers) { clearTimeout(handle); clearInterval(handle); } }
}

function storedRuns() {
  if (!fs.existsSync(RUNS)) return [];
  return fs.readdirSync(RUNS).filter(name => name.endsWith('.json')).sort()
    .map(name => ({file: path.join(RUNS, name), ...JSON.parse(fs.readFileSync(path.join(RUNS, name), 'utf8'))}));
}

// A stored run as a journey the suite can execute.
function journeysFromRuns() {
  const {world, pickFromList, openPage, sleep} = require('./world');
  const {judge} = require('./property'), {recordFaults} = require('./record');
  return storedRuns().map(run => ({
    id: 'replay-' + run.id,
    tier: 'replay',
    budgetSeconds: 120,
    title: run.title,
    owner: run.owner || 'did what this stored run records, on a real board',
    seen: 'the page reads this board the way it really behaved, and leaves him somewhere he can act',
    run: async () => {
      const here = await world({board: new RecordedBoard(run), replay: run});
      try {
        await openPage(here);
        if (run.path === 'pick-from-list') await pickFromList(here, here.desk.id);
        await sleep(run.watchMs || 20000);
        await here.walk.settle();
        const verdict = await judge(here.rig, here.board, here.walk, {ends: run.ends});
        if (here.board.unanswered.length) {
          verdict.problems.push(`the page wrote ${here.board.unanswered.length} line(s) this recording has no answer for: ${[...new Set(here.board.unanswered)].slice(0, 4).join(', ')}`);
        }
        if (run.details) {
          const faults = recordFaults({details: run.details, posts: []}, here.board);
          for (const fault of faults) verdict.problems.push('in the stored run\u2019s own record: ' + fault);
        }
        return {...verdict, timing: here.timing.summary(here.api)};
      } finally {
        await here.stop();
      }
    },
  }));
}

module.exports = {RecordedBoard, storedRuns, journeysFromRuns, RUNS};
