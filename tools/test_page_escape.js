// @req SEC-30
// What the board service, a stored record and a network name say goes into the page's HTML as text, in element content and
// in quoted attributes alike, and a link the service names is followed only when it is https (tools/test_page.js runs this).

'use strict';
const fs = require('fs');
const path = require('path');
const {loadSettled, fakeBoards, BOARDS_FIXTURE, API} = require('./pageharness');   // namecheck: ok the harness's own exports

const VALUE = 'zq"\'<>yw';
const AS_IT_CAME = new RegExp('zq["\'<]');
const ESCAPED = 'zq&quot;&#39;&lt;&gt;yw';
const source = name => fs.readFileSync(path.join(__dirname, name), 'utf8');
const functionsOf = (name, wanted) => new Function(source(name) + '\nreturn {' + wanted.join(', ') + '};')();
// The page's own escape, cut out of the script mksite.py writes into both pages.
function pageEscape() {
  const script = source('mksite.py'), from = script.indexOf('  const ENTITY_OF = ');
  return new Function(script.slice(from, script.indexOf('\n\n', from)) + '\nreturn esc;')();
}

// Every piece of markup the page writes from now on that holds the value as it came.
function watchMarkup(page) {
  const found = [], prototype = Object.getPrototypeOf(page.$('boardList'));
  const markup = Object.getOwnPropertyDescriptor(prototype, 'innerHTML');
  Object.defineProperty(prototype, 'innerHTML', {configurable: true, get: markup.get, set(written) {
    const at = String(written).search(AS_IT_CAME);
    if (at >= 0) found.push(this.id + ': ' + String(written).slice(Math.max(0, at - 60), at + 20));
    markup.set.call(this, written);
  }});
  return found;
}

module.exports = async function escapeScenarios({check, scenario}) {
  await scenario('a board list and a stored board whose words hold quotes and angle brackets are shown as text', async function list() {
    const board = Object.assign({}, BOARDS_FIXTURE.boards[0], {name: VALUE, maker: VALUE, controller: VALUE, tier: 'experimental',
                                                               attribution: {source: 'https://x.example/' + VALUE}});
    const odd = Object.assign({}, board, {id: 'x' + VALUE, chip: VALUE});   // an id and a chip the page offers no install for
    const stored = {mac: VALUE, chip: 'ESP32-S3', probed_at: VALUE, board_id: VALUE, controller: VALUE, width: VALUE, height: VALUE, config: {width: VALUE, height: VALUE}};
    const page = await loadSettled({env: {DF_SETUP_API: API, debug: true}, boards: {cards: [board, odd], lines: BOARDS_FIXTURE.lines}, seed: [stored]});
    const found = watchMarkup(page);
    await page.clock.advance(2000);
    const picks = page.$('boardList').querySelectorAll('[data-pick]'), others = page.$('pickUnsupported').querySelectorAll('[data-pick]');
    check(others.some(pick => pick.dataset.pick === odd.id), 'a button holds its id whole: ' + others.map(pick => pick.dataset.pick));
    check(picks.length === 1, 'the other board is offered: ' + page.$('boardList').innerHTML.slice(0, 200));
    if (picks.length) picks[0].click();
    await page.clock.advance(2000);
    const shown = ['boardList', 'pickUnsupported', 'chipFilter', 'fleetBody', 'boardPick', 'boardNote'].map(id => page.$(id).innerHTML).join('\n');
    check(shown.includes(ESCAPED) && page.$('boardNote').innerHTML.includes('href="https://x.example/' + ESCAPED), 'the words are on the page, escaped, in the card\'s link too: ' + page.$('boardNote').innerHTML.slice(0, 300));
    check(found.length === 0 && !AS_IT_CAME.test(shown), 'no markup holds a value as it came: ' + (found[0] || shown.slice(shown.search(AS_IT_CAME) - 60, shown.search(AS_IT_CAME) + 20)));
  });

  await scenario('the consent card, a service step\'s question and the support link hold the service\'s words as text', async function cards() {
    const escapeHtml = pageEscape(), tx = (key, params) => escapeHtml(key + ' ' + Object.values(params || {}).join(' '));
    const {showConsent, questionParts} = functionsOf('fpflow.js', ['showConsent', 'questionParts']);
    const drawn = [];
    showConsent({$: () => ({focus() {}}), environment: {esc: escapeHtml, waiting() {}}, tx, draw: (id, body) => drawn.push(body)},
                {candidate: {}, step: {kind: 'lamp', commands: []}, card: {controller: VALUE}, commands: [], board: 'b', name: VALUE}, {});
    check(drawn[0].includes(ESCAPED) && !AS_IT_CAME.test(drawn[0]), 'the consent card: ' + drawn[0].slice(0, 200));
    const question = {text: VALUE, details: VALUE, preview: {kind: 'blink', rate: VALUE}, options: [{value: VALUE, label: VALUE, colour: VALUE}]};
    const asked = questionParts(question, false, tx, escapeHtml, 3).body;
    check(asked.includes('data-colour="' + ESCAPED + '"') && asked.includes('animation-duration:0ms') && !AS_IT_CAME.test(asked), 'the question: ' + asked.slice(0, 600));
    const {helpLinkHtml} = functionsOf('setupsession.js', ['helpLinkHtml']);
    const help = url => helpLinkHtml(tx, escapeHtml, {url, expires: VALUE}, {post: {title: VALUE, body: VALUE}, forum: {url, name: VALUE}, consent: {text: VALUE}}, VALUE);
    const other = help('javascript:' + VALUE), secure = help('https://forum.example/?a=' + VALUE);
    check(!AS_IT_CAME.test(other + secure), 'the support card: no value as it came');
    check(!other.includes('href=') && (secure.match(/ href="https:\/\/forum\.example/g) || []).length === 2, 'only an https link is a link: ' + other.slice(0, 200));
  });
};
