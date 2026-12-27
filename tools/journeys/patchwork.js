// @req WEB-111
// One edit, applied to the real thing and taken back off: the page a person is served, or a firmware source that is
// rebuilt before it runs. Both directions of the same machinery - a fault planted into working code
// (tools/journeys/mutants.js) and a repair applied to broken code (tools/journeys/held.js) - go through here, so a
// planted fault and a named cause are proved the same way.
//
// A target string that is gone fails loudly rather than passing: the code moved under the check, and a check nobody has
// re-proved is a check nobody should trust.
'use strict';
const fs = require('fs');
const path = require('path');
const {spawnSync} = require('child_process');
const {createHash} = require('crypto');

const ROOT = path.resolve(__dirname, '..', '..');
// A firmware source the host tier compiles into tools/journeys/panelserve; an edit to one of these needs the rebuild.
const PANEL_SOURCES = /^(panel\/|components\/|plugin\/host\/)/, PROBE_SOURCES = /^(probe|components)\//;   // the probe's go into probe/test/host/build/backtest

let generation = 0;   // counts the times the sources changed under this process: a page built before is not the page now
const sourceGeneration = () => generation;

class PatchFailed extends Error {}

// `from` -> `to` in `file`, with the text it replaced, so it can be put back exactly.
function applyEdit(file, {from, to}) {
  const text = fs.readFileSync(file, 'utf8');
  if (!text.includes(from)) {
    throw new PatchFailed(`target gone: ${path.relative(ROOT, file)} no longer holds ${JSON.stringify(from.slice(0, 70))}`);
  }
  fs.writeFileSync(file, text.split(from).join(to));
  return text;
}

// Plants an edit in a built page and pins its scripts again: the page names each inline script by hash, so an edited one
// is refused by the browser and the page stands dead, which looks like a caught fault and is none.
function applyPageEdit(file, edit) {
  const pinned = text => [...text.matchAll(/<script[^>]*>([\s\S]*?)<\/script>/g)].map(found => 'sha256-' + createHash('sha256').update(found[1]).digest('base64'));
  const before = pinned(applyEdit(file, edit));
  // The edited script says at its end that it ran, so a page the browser refused or that threw is not mistaken for a caught fault.
  const planted = fs.readFileSync(file, 'utf8').replace(/(<script(?![^>]*type="module")[^>]*>)([\s\S]*?)(<\/script>)/g,
    (whole, open, body, close) => (body.includes(edit.to) ? open + body + '\n;globalThis.plantedPageRan = true;\n' + close : whole));
  if (!planted.includes('plantedPageRan')) throw new PatchFailed('the edit is in no script of the page that can say it ran');
  const text = planted, after = pinned(text);
  const repinned = before.reduce((page, pin, script) => page.split(pin).join(after[script]), text);
  if (before.length !== after.length || repinned === text) throw new PatchFailed('the edited page kept its old script pins, so the browser would refuse it');
  fs.writeFileSync(file, repinned);
}

function rebuildPanelserve() {
  const made = spawnSync('bash', [path.join(ROOT, 'tools', 'journeys', 'build_panelserve.sh')], {cwd: ROOT, encoding: 'utf8'});
  if (made.status !== 0) throw new PatchFailed('panelserve did not build with the patch applied: ' + String(made.stderr).slice(-500));
}
function rebuildProbe() {
  const made = spawnSync('make', ['-C', path.join(ROOT, 'probe', 'test', 'host'), 'build/backtest'], {cwd: ROOT, encoding: 'utf8'});
  if (made.status !== 0) throw new PatchFailed('the probe did not build with the patch applied: ' + String(made.stderr).slice(-500));
}
function rebuildFor(files) {
  if (files.some(file => PANEL_SOURCES.test(file))) rebuildPanelserve();
  if (files.some(file => PROBE_SOURCES.test(file))) rebuildProbe();
}

// Runs `body` with each edit applied to this checkout, then puts every file back - whatever `body` did. A firmware
// source is rebuilt into panelserve before `body` runs and rebuilt again after it, so the next run is the shipped one.
async function withSource(edits, body) {
  const before = new Map();
  try {
    for (const edit of edits) {
      const file = path.join(ROOT, edit.file);
      const was = applyEdit(file, edit);   // every edit is checked, so a second one on the same file cannot pass silently
      if (!before.has(file)) before.set(file, was);
    }
    generation++;
    rebuildFor(edits.map(edit => edit.file));
    return await body();
  } finally {
    for (const [file, text] of before) fs.writeFileSync(file, text);
    generation++;
    if (before.size) { try { rebuildFor(edits.map(edit => edit.file)); } catch (ignored) { /* the shipped tree builds; the next run says so */ } }
  }
}

module.exports = {withSource, sourceGeneration, applyEdit, applyPageEdit, PatchFailed, ROOT};
