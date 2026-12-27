// @req WEB-49
// What the flashing page shows after a press is worded from tools/i18n/fingerprint.<lang>.json: a call that shows text (banner, prog, showResult,
// renderSend, copy, confirm, setLink, stuckCard, a .textContent / .innerHTML assignment) holds no English word of its own (tools/test_page.js runs this).

'use strict';
const fs = require('fs');
const path = require('path');
const {loadSettled} = require('./pageharness');   // namecheck: ok the harness's own export

const SINK_CALLS = ['banner', 'prog', 'showResult', 'renderSend', 'copy', 'confirm', 'alert', 'setLink', 'stuckCard', 'stepCard', 'testCard', 'card', 'draw', 'button'];
const SINK = new RegExp('(?<!function )(?<![\\w.$])(?:' + SINK_CALLS.join('|') + ')\\(|\\.(?:textContent|innerHTML|placeholder|title)\\s*=(?!=)|\\b(?:factsOf|badges)\\s*=|\\breturn\\s', 'g');
// Words that name a state, a class or an attribute, never text a person reads.
const CODE_WORDS = ['warn', 'good', 'bad', 'err', 'ghost', 'hidden', 'selected', 'open', 'disabled', 'live', 'gone', 'retry', 'writing', 'decay', 'delete', 'string', 'skipped', 'unknown', 'link', 'btn ghost',
  'probing', 'ask', 'look', 'touch', 'listen', 'offer', 'none', 'test'];   // the run's card names (WEB-58)
// A string key, an attribute, or an element id in camelCase (a card's name and slot ids are code, never prose).
const KEY_SHAPE = new RegExp('^[a-z0-9-]*(\\.[a-z0-9-]*)+$|^\\s*[\\w-]+=["\']?$|^[a-z]+(?:[A-Z][a-z0-9]*)+$');

const OPENERS = '([{', CLOSERS = ')]}';
// The literal that opens at `at`: its text and where it ends.
function readLiteral(source, at) {
  const quote = source[at];
  let end = at + 1, text = '';
  while (end < source.length && source[end] !== quote) { if (source[end] === '\\') { text += source[end++]; } text += source[end++]; }
  return {text, end: end + 1};
}
// A call ends at its closing bracket; an assignment or a return at a semicolon or comma, or at the bracket that closes what holds it.
const endsStatement = (character, depth, isCall) => (CLOSERS.includes(character) && depth === 0) || (!isCall && depth === 0 && (character === ';' || character === ','));

// The string literals of `source` from `start` to the end of the statement or call there, skipping comments.
function literalsFrom(source, start, isCall) {
  const found = [];
  let depth = 0, at = start;
  while (at < source.length) {
    const character = source[at];
    if (character === '/' && source[at + 1] === '/') { at = source.indexOf('\n', at); if (at < 0) break; continue; }
    if (character === '\'' || character === '"' || character === '`') {
      const literal = readLiteral(source, at);
      if (source.slice(at - 2, at) !== '$(') found.push({text: literal.text, line: source.slice(0, at).split('\n').length});
      at = literal.end;
      continue;
    }
    if (endsStatement(character, depth, isCall)) break;
    depth += OPENERS.includes(character) - CLOSERS.includes(character);
    at++;
  }
  return found;
}
// Every literal in a text-showing call that carries an English word once its tags and escapes are gone.
function englishLiterals(source) {
  const bad = []; let sinks = 0;
  for (const sink of source.matchAll(SINK)) {
    sinks++;
    const isCall = sink[0].endsWith('(');
    const literals = literalsFrom(source, sink.index + sink[0].length, isCall);
    if (sink[0].startsWith('return') && !literals.some(literal => literal.text.includes('<'))) continue;   // a return is text only when it builds markup
    for (const literal of literals) {
      const words = literal.text.replace(new RegExp('^[^<>]*[\'"]>'), ' ').replace(new RegExp('<[^>]*(>|$)', 'g'), ' ')
        .replace(new RegExp('[\\w-]+="[^"]*"?', 'g'), ' ').replace(new RegExp('&\\w+;|\\\\u[0-9a-f]{4}|\\\\.', 'gi'), ' ').trim();
      const prose = new RegExp('^[A-Z]|[a-z]{2,}[^a-z<>=]+[a-z]{2,}').test(words);   // a lone lowercase word in markup is a state or an attribute
      if (CODE_WORDS.includes(words) || KEY_SHAPE.test(literal.text) || !new RegExp('[a-z]{3,}').test(words) || sink[0].startsWith('return') && !prose) continue;
      bad.push(literal.line + ': ' + literal.text.slice(0, 70));
    }
  }
  return {bad, sinks};
}
const flowScript = python => python.match(new RegExp('\nFLOW_JS = r"""([^]*?)\n"""'))[1];

module.exports = async function stringScenarios({check, scenario}) {
  const tools = __dirname, python = fs.readFileSync(path.join(tools, 'mksite.py'), 'utf8'), fpflow = fs.readFileSync(path.join(tools, 'fpflow.js'), 'utf8');
  const flow = flowScript(python);

  await scenario('no call that shows text in the flashing page holds an English word of its own (WEB-49)', async function noLiterals() {
    const started = Date.now();
    const page = englishLiterals(flow), flasher = englishLiterals(fpflow);
    check(page.sinks > 100 && flasher.sinks > 40, 'the scan reaches the calls: ' + page.sinks + ' and ' + flasher.sinks);
    check(page.bad.length === 0, 'mksite.py page script: ' + page.bad.join(' | '));
    check(flasher.bad.length === 0, 'fpflow.js: ' + flasher.bad.join(' | '));
    check(Date.now() - started < 2000, 'the scan takes under 2 s: ' + (Date.now() - started) + ' ms');
    const mutants = [[flow, "esc(FP.say('page.reset.none'))", "'Nothing is connected to reset.'"], [flow, "FP.say('page.send.noport')", "'not connected'"],
                     [fpflow, "tx(section === 'decay' ? 'read.decay' : 'read.now')", "'The probe is measuring.'"], [fpflow, "tx('choice.identify')", "'Start detection'"]];
    check(englishLiterals("banner('', esc(say('page.x')) + ' English words');").bad.length === 1 && englishLiterals("banner('', esc(say('page.x')));").bad.length === 0,
          'a literal after a nested call is seen, a clean call is not');
    for (const [source, key, literal] of mutants) {
      check(source.includes(key) && englishLiterals(source.replace(key, literal)).bad.length > 0, 'mutation: ' + literal + ' in place of ' + key + ' is caught');
    }
  });

  await scenario('the removed P4 card paragraph stays removed (WEB-4)', async function removedCardParagraph() {
    const sources = ['mksite.py', 'fpflow.js', 'i18n/fingerprint.en.json', 'i18n/fingerprint.de.json'].map(name => fs.readFileSync(path.join(tools, name), 'utf8'));
    check(sources.every(text => !text.includes('card.p4')), 'a reference to the removed key card.p4 remains');
  });

  await scenario('every sentence of the page has a German text of its own (WEB-49)', async function germanDiffers() {
    const read = language => JSON.parse(fs.readFileSync(path.join(tools, 'i18n', 'fingerprint.' + language + '.json'), 'utf8'));
    const en = read('en'), de = read('de');
    const words = text => (text.replace(/\{[^}]*\}/g, '').match(/[A-Za-z]{2,}/g) || []).length;
    const same = Object.keys(en).filter(key => en[key] === de[key] && words(en[key]) > 1);
    check(same.length === 0, 'a key whose German is the English text: ' + same);
    const ENGLISH = /\b(the|this|and|with|your|will|does|not)\b/i, half = Object.keys(de).filter(key => (de[key].replace(/\{[^}]*\}/g, '').match(new RegExp(ENGLISH, 'gi')) || []).length > 1);
    check(half.length === 0, 'a German text with English sentences in it: ' + half);
  });

  await scenario('in German, the card for a browser without Web Serial and the fleet table hold no English sentence (WEB-49)', async function germanCards() {
    const page = await loadSettled({probe: {mode: 'silent'}, noSerial: true, lang: 'de'}), banner = page.$('banner').innerHTML;   // namecheck: ok the harness's option name
    check(banner.includes('Die Installation funktioniert in Chrome und Edge') && banner.includes('Bitte öffne diese Seite in Chrome oder Edge') && banner.includes('Adresse dieser Seite kopieren') && !/Installing works|Please open|Copy this/.test(banner), banner);
    check(page.$('fleetBody').innerHTML.includes('Noch nichts.') && !/Nothing yet/.test(page.$('fleetBody').innerHTML), page.$('fleetBody').innerHTML);
  });
};
