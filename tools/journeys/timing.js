// @req WEB-101
// @req MEA-1
// What a journey cost in time, as a number in the table rather than a feeling. The property check judges whether a
// person is left somewhere they can act; it says nothing about a page that gets there slowly, and two kinds of waste
// measured on the owner's real run of 2026-12-25 are invisible to it: the map is re-staged and the panel brought up
// again before every single picture (ten times in one session, each with a settling hold), and the service re-ranks
// every candidate after every answer (sixteen times, with the same verdict each time).
//
// So a journey records its phases - connect, baud, the part downloads, erase, write, reset - and the two counts whose
// repetition is the waste: one bring-up per picture, one re-rank per answer. Neither is a fault and neither fails the
// suite; both are printed, so a change that doubles them is seen.
'use strict';

const BRING_UP_SENT = /^lamp map\b/;
const PICTURE_SENT = /^draw\b/;

class Timing {
  constructor(board, rig) {
    this.started = Date.now();
    this.phases = {};          // name -> milliseconds, summed over every call
    this.calls = {};           // name -> how many times
    this.writeBytes = 0;
    this.downloads = [];       // {url, ms}
    this.board = board;
    this.watchRom(board);
    if (rig) this.watchDownloads(rig);
  }

  mark(name, ms) {
    this.phases[name] = (this.phases[name] || 0) + ms;
    this.calls[name] = (this.calls[name] || 0) + 1;
  }

  // The ROM loader's own steps, timed where the page calls them.
  watchRom(board) {
    const timed = (name, original) => async (...given) => {
      const at = Date.now();
      try { return await original.apply(board, given); } finally { this.mark(name, Date.now() - at); }
    };
    for (const [name, method] of [['connect', 'romMain'], ['flash id', 'romId'], ['read', 'romRead'], ['write', 'romWrite'], ['reset', 'romAfter']]) {
      if (typeof board[method] !== 'function') continue;
      const original = board[method];
      board[method] = timed(name, original);
    }
    const write = board.romWrite;
    board.romWrite = (address, data, erase) => {
      this.writeBytes += data ? Buffer.from(data, 'base64').length : 0;
      if (erase) this.mark('erase', 0);
      return write.call(board, address, data, erase);
    };
  }

  // Every part the page fetched, and how long it waited for it.
  watchDownloads(rig) {
    const at = new Map();
    rig.page.on('request', request => at.set(request, Date.now()));
    const finish = request => {
      const started = at.get(request);
      if (started === undefined) return;
      at.delete(request);
      const url = request.url();
      if (!/\.(bin|json)(\?|$)/.test(url)) return;
      const ms = Date.now() - started;
      this.downloads.push({url: url.split('/').pop(), ms});
      this.mark('download', ms);
    };
    rig.page.on('requestfinished', finish);
    rig.page.on('requestfailed', finish);
  }

  // The work the page repeats: one panel bring-up per picture, one re-rank per answer.
  repetition() {
    const sent = this.board.sentLines || [];
    const bringUpCount = sent.filter(line => BRING_UP_SENT.test(line)).length;
    const pictures = sent.filter(line => PICTURE_SENT.test(line)).length;
    return {bringUpCount, pictures};
  }

  summary(api) {
    const repetition = this.repetition();
    if (api && api.requests) repetition.reRanks = api.requests.filter(line => /\/candidates$/.test(line)).length;
    return {
      totalMs: Date.now() - this.started,
      phases: this.phases,
      calls: this.calls,
      writeBytes: this.writeBytes,
      downloads: this.downloads.length,
      ...repetition,
    };
  }
}

// One line for the table: the phases that took time, then the work that was repeated.
function said(summary) {
  const parts = Object.entries(summary.phases)
    .filter(([, ms]) => ms >= 50)
    .sort((left, right) => right[1] - left[1])
    .map(([name, ms]) => `${name} ${(ms / 1000).toFixed(1)} s${summary.calls[name] > 1 ? ` x${summary.calls[name]}` : ''}`);
  if (summary.writeBytes) parts.push(`${summary.writeBytes.toLocaleString('en')} B written`);
  if (summary.pictures) parts.push(`${summary.pictures} picture(s), ${summary.bringUpCount} panel bring-up(s)`);
  if (summary.reRanks) parts.push(`${summary.reRanks} re-rank(s) of the candidates`);
  return `${(summary.totalMs / 1000).toFixed(1)} s total` + (parts.length ? ': ' + parts.join(', ') : '');
}

module.exports = {Timing, said};
