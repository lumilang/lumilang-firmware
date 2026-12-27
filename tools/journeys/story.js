// @req WEB-111
// What one journey showed the person, sent to the board, wrote on it and asked the server for, against the same journey as it was
// recorded (tools/journeys/stories/<id>.json). The claims in claims.js know a lie about the board; this knows everything else a
// person would notice: a sentence that is gone, came too, is in the wrong language or names the wrong board; a button that is
// not there or cannot be pressed; a byte on the flash that is not the published one; a command sent twice.
//
// A story is written in the keys of the page's language files, so one record serves both languages, a reworded sentence changes
// nothing, and a sentence in the other language is not the one recorded. `always` is what stood long enough to be read in every
// recording, `sometimes` the rest. A line no recording of this journey had is strange, unless the page says it in another journey
// and took it back before a person could act on it: which of those flash by is the machine's doing.
//
//     python3 tools/journeys.py record [--only ID,ID] [--widen]     runs each journey three times in each language and writes its story, or adds to it; read the diff
'use strict';
const crypto = require('crypto');
const fs = require('fs');
const path = require('path');
const {settingsIn} = require('./settings_image');
const {LANGUAGES, sourceOf} = require('./texts');

const FOLDER = path.join(__dirname, 'stories');
const fileOf = id => path.join(FOLDER, id + '.json');

// ---- words to keys
// Keys whose sentence is the same in one language cannot be told apart there, so they share the name of the first.
const sameSentence = (() => {
  const nameOf = new Map(), root = key => (nameOf.get(key) === key ? key : root(nameOf.get(key)));
  for (const key of Object.keys(LANGUAGES.en).sort()) nameOf.set(key, key);
  for (const texts of Object.values(LANGUAGES)) {
    const first = new Map();
    for (const key of Object.keys(texts).sort()) {
      const words = String(texts[key]).replace(/<[^>]*>/g, '').replace(/\s+/g, ' ').trim().toLowerCase();
      if (!first.has(words)) first.set(words, key);
      else if (nameOf.has(key)) { const [one, other] = [root(first.get(words)), root(key)].sort(); nameOf.set(other, one); }
    }
  }
  return root;
})();
const sentences = {};
function sentencesOf(language) {
  if (!sentences[language]) {
    sentences[language] = Object.keys(LANGUAGES[language]).filter(key => typeof LANGUAGES[language][key] === 'string')
      .map(key => ({key, fixed: LANGUAGES[language][key].replace(/<[^>]*>/g, '').replace(/\{\w+\}/g, '').trim().length, source: sourceOf(key, language)}))
      .filter(one => one.fixed >= 2).sort((one, other) => other.fixed - one.fixed || (one.key < other.key ? -1 : 1))
      .map(one => ({...one, whole: new RegExp('^' + one.source + '$', 'i'), part: one.fixed >= 12 ? new RegExp('(?<![\\p{L}\\p{N}])' + one.source + '(?![\\p{L}\\p{N}])', 'iu') : null}));
  }
  return sentences[language];
}
// What the clock, the machine's speed or the dice put into a line; the numbers a count starts from are held apart (`counts`).
const steady = text => text.replace(/-+WebKitFormBoundary\w+(--)?/g, '<boundary>').replace(/\b20\d\d-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?Z/g, '<moment>').replace(/\b\d\d:\d\d:\d\d(\.\d+)?\b/g, '<clock>').replace(/\b\d+([.,]\d+)?(?=\s?%)/g, '<n>').replace(/\b\d+:\d\d\b/g, '<time>').replace(/ · (<time> left|noch <time>)$/, '')
  .replace(/\b(seconds|speed|done|all|part|percent|ms)=[^ }]+/g, '$1=<n>').replace(/\b[0-9a-f]{32,}\b/g, '<id>').replace(/\b\d+([.,]\d+)?(?= (ms|s)\b)/g, '<n>');
const cached = new Map();
function keyed(words, language) {
  const at = language + '\n' + words;
  if (!cached.has(at)) cached.set(at, steady(translate(words, language, 0)));
  return cached.get(at);
}
function translate(words, language, depth) {
  if (!words.trim() || depth > 4) return words;
  const named = (key, groups) => {
    const values = Object.entries(groups || {}).map(([name, value]) => `${name}=${translate(value, language, depth + 1)}`);
    return `{${[sameSentence(key), ...values].join(' ')}}`;
  };
  for (const one of sentencesOf(language)) {
    const hit = one.whole.exec(words);
    if (hit) return named(one.key, hit.groups);
  }
  for (const one of sentencesOf(language)) {
    const hit = one.part && one.part.exec(words);
    if (hit) return translate(words.slice(0, hit.index), language, depth + 1) + named(one.key, hit.groups) + translate(words.slice(hit.index + hit[0].length), language, depth + 1);
  }
  return words;
}
// `button fpUse: words`: what stands before the words is the page's own naming and is kept as it is.
function keyedLine(line, language) {
  const link = /^link ([^]*) -> (\S*)$/.exec(line);
  if (link) return `link ${keyed(link[1], language)} -> ${link[2].replace(/^blob:.*/, 'a file the page made')}`;
  const [, naming, words, colour = ''] = /^((?:title|tone \w+|hint \w+|choice \w+|button \S*(?: disabled)?(?: chosen)?): |link )?([^]*?)( \[rgba?\([^)]*\)\])?$/.exec(line);
  return (naming || '') + keyed(words, language) + colour;
}

// ---- the board's side
// Lines the page repeats until something answers: how often is the clock's doing, that they were sent at all is not.
const REPEATED = /^(id|!sync\b.*|hello|state|screen|help)$/;
const sentLine = line => line.replace(/ pass=\S+/g, ' pass=<the one typed>').replace(/^@\d+ /, '@n ').replace(/^!sync .*/, '!sync');

// Every file the site publishes, by its bytes; two names for the same bytes are both said.
const publishedBySite = new Map();
function publishedFiles(site) {
  if (!publishedBySite.has(site.directory)) {
    const found = [];
    const walk = folder => { for (const entry of fs.readdirSync(folder, {withFileTypes: true})) {
      const file = path.join(folder, entry.name);
      if (entry.isDirectory()) walk(file);
      else if (/\.bin$/.test(entry.name)) {
        const bytes = fs.readFileSync(file), name = path.relative(site.directory, file).split('firmware/').pop(), twin = found.find(one => same(one.bytes, bytes));
        if (twin) twin.names.push(name); else found.push({bytes, names: [name]});
      }
    } };
    walk(site.directory);
    publishedBySite.set(site.directory, found);
  }
  return publishedBySite.get(site.directory);
}

const same = (one, other) => one.length === other.length && one.equals(other);
// What the loader was given at each address, named by the published file it is, byte for byte; bytes no published file has are named by digest.
function writtenAs({address, bytes, erased}, published, target) {
  const at = '0x' + address.toString(16);
  if (erased) return `${at} erased, ${erased}`;
  if (bytes.every(byte => byte === 0xff)) return `${at} blank, ${bytes.length} B`;
  const file = published.find(one => same(one.bytes, bytes));
  if (file) return `${at} ${file.names.find(name => name.split(/[-/.]/).includes(target)) || file.names[0]}`;   // a table is the same for every chip, an image is not
  const settings = settingsIn(bytes);
  return settings ? `${at} settings: ${settings.join(', ')}` : `${at} ${bytes.length} B of no published file, ${crypto.createHash('sha256').update(bytes).digest('hex').slice(0, 12)}`;
}

// ---- one run, as a story
// The record under Details, its log without the clock at each line's head.
async function recordLines(rig) {
  const said = await rig.page.evaluate(() => { const block = document.querySelector('#flashDetails'); return block ? [...block.querySelectorAll('*')].filter(node => !node.children.length).map(node => node.textContent).join('\n') : ''; });
  const lines = said.split('\n'), log = lines.findIndex(line => /^log, the last/.test(line));   // the log under it is the board's own lines; recordFaults holds those
  return [...new Set(log < 0 ? lines : lines.slice(0, log))];
}
// The highest number each counting line showed: where a countdown began, how far a bar went; a line that ends in a speed ends in the machine's.
function countsIn(lines, language) {
  const highest = {};
  for (const line of lines) {
    const kept = keyedLine(line, language), number = kept.includes('<n>') && !kept.includes('speed=<n>') && /(\d+)(?=\D*$)/.exec(line);
    if (number) highest[kept] = Math.max(highest[kept] || 0, Number(number[1]));
  }
  return highest;
}
// A request as what it says: the browser's own ids and the clock taken out, and each line of the board it passes on told apart, because
// how many of them ride in one request is the clock's doing.
const OWN_TO_A_RUN = /"(client_id|session_key|read_seconds|detect|flash|ms|up_ms)":("[^"]*"|[\d.]+)/g;
function requestLines(line) {
  const [, where, body] = /^(\S+ \S+)(?: ([^]*))?$/.exec(line.replace(/^(\S+ )\/\w+\//, '$1')), told = steady(where.replace(/^(\S+ )https?:\/\/127\.0\.0\.1:\d+/, '$1'));
  let sent;
  try { sent = JSON.parse(body); } catch (error) { return [steady(told + (body ? ' ' + body : ''))]; }
  const passedOn = Object.entries(sent).filter(([, rows]) => Array.isArray(rows) && rows.length && rows.every(row => row && row.t));
  const rest = Object.fromEntries(Object.entries(sent).filter(([name]) => !passedOn.some(([one]) => one === name)));
  const plain = value => steady(JSON.stringify(value).replace(OWN_TO_A_RUN, '"$1":<n>'));
  return [`${told} ${plain(rest)}`, ...passedOn.flatMap(([name, rows]) => rows.map(row => `${told} ${name}: ${plain(row)}`))];
}
const worthNaming = line => !/^OPTIONS |\.js$|fonts\.googleapis/.test(line);
async function storyOf(here, language) {
  const {rig, boards} = here, published = publishedFiles(rig.site), page = await rig.page.evaluate(() => window.__ownerSeen());
  const lines = found => [...new Set(found.map(line => keyedLine(line, language)))], shown = {};
  const halfTyped = line => { const [, value] = /^field \S+ \[(?:text|search|password)\]: "(.+)"$/.exec(line) || []; return !!value && rig.typed.some(words => words !== value && (words.startsWith(value) || words.replace(/./gu, '*').startsWith(value))); };
  for (const {line, ms, read} of page.lines.filter(one => !halfTyped(one.line))) { const kept = keyedLine(line, language); shown[kept] = Math.max(shown[kept] || 0, Math.round(ms), read ? ACTED_ON_MS : 0); }   // what stood there at a press was read, however quick the bench's hand
  return {
    shown,
    last: lines(page.now),
    sent: boards.flatMap(board => board.sentLines.map(sentLine).filter(line => !REPEATED.test(line))),
    repeated: [...new Set(boards.flatMap(board => board.sentLines.map(sentLine).filter(line => REPEATED.test(line))))].sort(),
    written: boards.flatMap(board => board.written.map(part => writtenAs(part, published, board.chip.toLowerCase().replace('-', '')))),
    loader: finished(rig.loaderCalls),
    left: boards.map(board => ({runs: board.appRun, boots: board.boots, settings: board.settingsKept && board.settingsKept()})),
    asked: [...new Set(rig.asked.filter(worthNaming).flatMap(requestLines))].sort(),
    counts: countsIn(page.lines.map(one => one.line), language),
    pressed: [...new Set(rig.pressed.map(selector => selector.replace(/^#/, '')))].sort(),
    record: (await recordLines(rig)).map(line => keyed(line.trim(), language)).filter(Boolean),
    kept: {local: Object.keys(page.local).sort(), session: Object.keys(page.session).sort()},
    unreadable: page.unreadable, page,
  };
}

// ---- a story against the recorded one
// Stored: `shown` and `record` as {line: 'always' | 'sometimes'}, with what only one language shows under `shown.en`, `shown.de`; `last`, `sent`,
// `written`, `loader`, `left` and `kept` as the list of every version seen; `counts` as the number each count reached.
const LISTS = [['sent', 'the page sent the board'], ['written', 'the page wrote on the board'], ['loader', 'the page asked the boot loader for'], ['left', 'the board was left as'], ['kept', 'the page kept in the browser']];
// What a slower machine adds and nobody notices: the page puts a question that changes nothing on the board a second time.
const asksAgain = line => /^(id|screen|hello)$/.test(line);
const ONLY_LATE = {record: asksAgain, repeated: asksAgain, asked: line => / probe: /.test(line) && known().asked.has(line)};
// The page reads a board's chip on its own; whether a journey ends just before or after that read opened the port says nothing.
const finished = calls => (calls[calls.length - 1] === 'main 115200' ? calls.slice(0, -1) : calls);
const SETS = [['record', 'the record under Details'], ['asked', 'the page\'s requests'], ['repeated', 'the lines it repeats']];
const text = value => (typeof value === 'string' ? value : JSON.stringify(value));

function firstDifference(got, versions) {
  const agreeing = version => { let at = 0; while (at < got.length && at < version.length && text(got[at]) === text(version[at])) at++; return at; };
  const nearest = versions.slice().sort((one, other) => agreeing(other) - agreeing(one))[0] || [], at = agreeing(nearest);
  return `"${got[at] === undefined ? 'nothing more' : text(got[at])}" where the recorded run has "${nearest[at] === undefined ? 'nothing more' : text(nearest[at])}"`;
}
function setFaults(got, wanted, what) {
  const has = new Set(got);
  const gone = Object.entries(wanted).filter(([line, when]) => when === 'always' && !has.has(line)).map(([line]) => line), come = got.filter(line => !(line in wanted));
  return [...gone.map(line => `${what} lacks "${line}"`), ...come.map(line => `${what} has "${line}", which no recorded run had`)];
}
// Everything the page says in any journey, with how high its counts go.
let vocabulary = null;
function known() {
  if (!vocabulary) {
    vocabulary = {shown: new Set(), asked: new Set(), counts: {}};
    for (const file of fs.existsSync(FOLDER) ? fs.readdirSync(FOLDER) : []) {
      const story = JSON.parse(fs.readFileSync(path.join(FOLDER, file), 'utf8'));
      for (const part of ['shown', 'asked']) for (const language of Object.values(story[part])) for (const line of Object.keys(language)) vocabulary[part].add(line);
      for (const [line, [, most]] of Object.entries(story.counts)) vocabulary.counts[line] = Math.max(vocabulary.counts[line] || 0, most);
    }
  }
  return vocabulary;
}
const READ_MS = 1500, ACTED_ON_MS = 4000;   // shorter than the first nobody has read it; longer than the second a person has begun to do what it says
function shownFaults(got, wanted) {
  const flashedBy = (line, ms) => (known().shown.has(line) && ms < ACTED_ON_MS) || (/^\{[^]*\}$|^tile /.test(line) && ms < READ_MS);   // a sentence of the page's own language files
  const strange = Object.entries(got).filter(([line, ms]) => !(line in wanted) && !flashedBy(line, ms));
  return [...Object.entries(wanted).filter(([line, when]) => when === 'always' && !(line in got)).map(([line]) => `what the page showed lacks "${line}"`),
          ...strange.map(([line]) => `what the page showed has "${line}", which no recorded run had`)];
}
const HOLDS_WITHIN = 0.25;   // a count may start a little late on a busy machine
function storyFaults(got, wanted, language) {
  if (!wanted) return ['nobody recorded what this journey shows and does: python3 tools/journeys.py record --only <its id>, and read the file it writes'];
  const found = [];
  found.push(...shownFaults(got.shown, {...wanted.shown.both, ...wanted.shown[language]}));
  if (!wanted.last[language].some(version => text([...version].sort()) === text([...got.last].sort()))) {
    const nearest = wanted.last[language].slice().sort((one, other) => one.filter(line => !got.last.includes(line)).length - other.filter(line => !got.last.includes(line)).length)[0] || [];
    found.push(...setFaults(got.last, Object.fromEntries(nearest.map(line => [line, 'always'])), 'the last screen'));
  }
  for (const [part, what] of LISTS) if (!wanted[part].some(version => text(version) === text(got[part]))) found.push(`${what}: ${firstDifference([].concat(got[part]), wanted[part].map(version => [].concat(version)))}`);
  for (const [part, what] of SETS) {
    const here = {...wanted[part].both, ...wanted[part][language]};
    if (part === 'repeated') Object.keys(here).forEach(line => { here[line] = 'sometimes'; });   // a panel that speaks first is never asked
    found.push(...setFaults(got[part].filter(line => line in here || !ONLY_LATE[part](line)), here, what));
  }
  for (const line of got.unreadable) if (!wanted.unreadable.includes(line)) found.push(`nobody can read this: ${line}`);
  for (const [line, [least]] of Object.entries(wanted.counts)) {
    const reached = got.counts[line], most = Math.max(wanted.counts[line][1], known().counts[line] || 0), stuck = /%/.test(line) && reached < least - Math.max(3, least * HOLDS_WITHIN);
    if (reached !== undefined && (stuck || reached > most + Math.max(3, most * HOLDS_WITHIN))) found.push(`the count in "${line}" went to ${reached}, not ${stuck ? least : most}`);
  }
  return found;
}
function recorded(id) { return fs.existsSync(fileOf(id)) ? JSON.parse(fs.readFileSync(fileOf(id), 'utf8')) : null; }

// Several runs of one journey, [{language, story}], as the file holds them.
function recordingOf(runs) {
  const of = language => runs.filter(run => run.language === language).map(run => run.story), languages = ['en', 'de'];
  const lasting = (story, part, line) => (part === 'shown' ? story.shown[line] >= READ_MS : story[part].includes(line));
  const whens = (stories, part) => {
    const lines = [...new Set(stories.flatMap(story => (part === 'shown' ? Object.keys(story.shown) : story[part])))];
    return Object.fromEntries(lines.map(line => [line, stories.every(story => lasting(story, part, line)) ? 'always' : 'sometimes']));
  };
  const sets = part => {
    const [en, de] = languages.map(language => whens(of(language), part)), split = {both: {}, en: {}, de: {}};
    for (const [line, when] of Object.entries(en)) if (line in de) split.both[line] = when === 'always' && de[line] === 'always' ? 'always' : 'sometimes'; else split.en[line] = when;
    for (const [line, when] of Object.entries(de)) if (!(line in en)) split.de[line] = when;
    return split;
  };
  const versions = found => [...new Map(found.map(one => [text(one), one])).values()];
  const counts = {};
  for (const {story} of runs) for (const [line, number] of Object.entries(story.counts)) { const [least, most] = counts[line] || [number, number]; counts[line] = [Math.min(least, number), Math.max(most, number)]; }
  return {shown: sets('shown'), last: Object.fromEntries(languages.map(language => [language, versions(of(language).map(story => [...story.last].sort()))])),
    ...Object.fromEntries(LISTS.map(([part]) => [part, versions(runs.map(run => run.story[part]))])), ...Object.fromEntries(SETS.map(([part]) => [part, sets(part)])), counts,
    unreadable: [...new Set(runs.flatMap(run => run.story.unreadable))].sort(), pressed: [...new Set(runs.flatMap(run => run.story.pressed))].sort()};
}
// Two recordings of one journey as one that holds for the runs behind both.
function widened(one, other) {
  const lines = (first, second) => Object.fromEntries([...new Set([...Object.keys(first), ...Object.keys(second)])].map(line => [line, first[line] === 'always' && second[line] === 'always' ? 'always' : 'sometimes']));
  const versions = (first, second) => [...new Map([...first, ...second].map(version => [text(version), version])).values()];
  const sets = (first, second) => {
    const split = Object.fromEntries(['both', 'en', 'de'].map(language => [language, lines(first[language], second[language])]));
    for (const line of Object.keys(split.both)) { delete split.en[line]; delete split.de[line]; }
    return split;
  };
  const counts = {...one.counts};
  for (const [line, [least, most]] of Object.entries(other.counts)) counts[line] = counts[line] ? [Math.min(counts[line][0], least), Math.max(counts[line][1], most)] : [least, most];
  return {shown: sets(one.shown, other.shown), last: {en: versions(one.last.en, other.last.en), de: versions(one.last.de, other.last.de)},
    ...Object.fromEntries(LISTS.map(([part]) => [part, versions(one[part], other[part])])), ...Object.fromEntries(SETS.map(([part]) => [part, sets(one[part], other[part])])),
    counts, unreadable: versions(one.unreadable, other.unreadable).sort(), pressed: versions(one.pressed, other.pressed).sort()};
}
// Every sentence of the page, in both languages, as it was at the last recording: [English, German].
const WORDING = path.join(__dirname, 'wording.json');
const wordingNow = () => Object.fromEntries(Object.keys(LANGUAGES.en).sort().map(key => [key, [LANGUAGES.en[key], LANGUAGES.de[key]]]));
const wordingRead = () => (fs.existsSync(WORDING) ? JSON.parse(fs.readFileSync(WORDING, 'utf8')) : {});
const writeWording = () => fs.writeFileSync(WORDING, JSON.stringify(wordingNow(), null, 1) + '\n');
function write(id, recording) { fs.mkdirSync(FOLDER, {recursive: true}); fs.writeFileSync(fileOf(id), JSON.stringify(recording, null, 1) + '\n'); }

module.exports = {wordingNow, wordingRead, writeWording, storyFaults, recorded, recordingOf, widened, write, storyOf, keyed, keyedLine, fileOf, FOLDER, writtenAs};
