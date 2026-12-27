// @req WEB-101
// @req WEB-111
// The record a run keeps of itself: what the page writes under Details, which is what a person copies to someone who helps.
// It is read whether the block is open or shut, and held to the board's own console.
'use strict';

async function evidenceOf(rig) {
  const details = await rig.page.evaluate(() => {
    const element = document.querySelector('#flashDetails');
    return element ? [...element.querySelectorAll('*')].filter(node => !node.children.length).map(node => node.textContent).join('\n') : '';
  });
  return {details, posts: (rig.api && rig.api.requests) || []};
}

// A question the record holds with no answer.
function unansweredQuestions(lines) {
  const isQuestion = line => /^\s*asked\s+(?!and answered\b)\S+\s*:/.test(line);
  const asked = lines.filter(isQuestion), empty = asked.filter(line => /undefined|:\s*$/.test(line));
  return empty.length ? [`${empty.length} of ${asked.length} questions in the record have no answer`] : [];
}

// What the record says was answered, against the answers the probe itself printed: `draw.red: <question> = red`.
function wrongAnswers(lines, board) {
  const from = lines.findIndex(line => /^asked and answered:/.test(line));
  if (from < 0) return [];
  const given = {}, found = [];
  for (const line of board.console) {
    const answer = /^\{"t":"answer"/.test(line) ? JSON.parse(line) : null;
    if (answer) given[answer.id] = String(answer.value === undefined ? answer.answer : answer.value);
  }
  const length = lines.slice(from + 1).findIndex(line => !/^\s/.test(line)), rows = lines.slice(from + 1, length < 0 ? undefined : from + 1 + length);
  const kept = new Map(rows.map(row => /^\s+([\w.]+): .* = (.+)$/.exec(row)).filter(Boolean).map(row => [row[1], row[2]]));
  for (const [id, value] of Object.entries(given)) {
    if (!kept.has(id)) found.push(`the record leaves out the answer to ${id}`);
    else if (kept.get(id) !== value) found.push(`the record says ${id} was answered "${kept.get(id)}" and the probe was told "${value}"`);
  }
  return found;
}

// The chip is known as soon as the loader or a line named it.
function chipFaults(details, board) {
  const named = board.console.map(line => /"chip":"(ESP32[^"]*)"/.exec(line)).filter(Boolean).pop();
  const logged = /\bchip\s+(ESP32(?:-[A-Z0-9]+)?)/i.exec(details);   // the page's own log below the first line
  const known = board.loaderAnswered ? board.chip : (named || logged || [])[1];
  const faults = /chip\s+unknown/i.test(details) && known ? [`the record says the chip is unknown and the board named it (${known})`] : [];
  const wrong = [...details.matchAll(/\bchip\s+(ESP32(?:-[A-Z0-9]+)?)/gi)].map(found => found[1]).find(found => known && found.toUpperCase() !== known.toUpperCase());
  return wrong ? faults.concat(`the record names the chip ${wrong} and the board is an ${known}`) : faults;
}

// No panel firmware prints a MAC (SEC-24): it comes from the probe's fingerprint or the ROM loader's answer, else there is none;
// a run that read a fingerprint has one, and a record that says `unknown` there has lost it.
function macFaults(details, board) {
  const faults = [];
  const claimed = /mac\s+(?:ending\s+)?([0-9a-f]{2}(?::[0-9a-f]{2})+)/i.exec(details);
  if (claimed && ![...board.console, board.loaderMac || ''].some(line => line.toLowerCase().includes(claimed[1].toLowerCase()))) {
    faults.push(`the record names a MAC (${claimed[1]}) that neither the board's console nor its boot loader answered`);
  }
  const fingerprintRead = /^\s*sda \d+ scl \d+/m.test(details) || board.console.some(line => /"t":"fp"/.test(line));
  if (fingerprintRead && /mac[^\n]*\bunknown\b/i.test(details)) {
    faults.push('the record read a fingerprint and still names no MAC: the one place a MAC may come from was not kept');
  }
  return faults;
}

function recordFaults(evidence, board) {
  const lines = evidence.details.split('\n');
  return lines.filter(line => /\bundefined\b|\[object Object\]|\bNaN\b/.test(line)).map(line => `the record stores "undefined" or an unprinted value: ${line.trim().slice(0, 90)}`)
    .concat(unansweredQuestions(lines), wrongAnswers(lines, board), chipFaults(evidence.details, board), macFaults(evidence.details, board));
}

module.exports = {recordFaults, evidenceOf};
