#!/usr/bin/env node
// @req WEB-114
// What "untested" means, said above the list and on the board's card before anything can be written (tools/test_page.js runs this).

'use strict';
const {loadSettled, BOARDS_FIXTURE} = require('./pageharness');

const WORDS = {
  en: {badge: 'untested', list: '“untested”: nobody has seen its screen work. If yours stays dark, choose another or detect it.', card: 'Untested. Nobody has seen its screen work yet. Its settings come from '},
  de: {badge: 'ungetestet', list: '„ungetestet“: Der Bildschirm lief noch bei niemandem. Bleibt er dunkel, wähle neu oder erkenne das Board.', card: 'Ungetestet. Seinen Bildschirm hat noch niemand laufen sehen. Die Einstellungen stammen aus '},
};
const UNTESTED = 'esp32-4848s040c';
const explained = page => (page.$('pickUntested').hidden ? '' : page.$('pickUntested').textContent);

module.exports = async function untestedScenarios({check, scenario}) {
  await scenario('"untested" is explained above the list and on the card, in the words of the badge, in both languages (WEB-114)', async function said() {
    for (const language of ['en', 'de']) {
      const page = await loadSettled({lang: language}), words = WORDS[language];
      check(page.$('boardList').innerHTML.includes('>' + words.badge + '<') && explained(page) === words.list, language + ': above the list: ' + explained(page));
      check(!/\d/.test(explained(page)), language + ': and no count of boards');
      page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === UNTESTED).click();
      await page.clock.advance(100);
      const card = page.cardSeen().body, button = page.$('installGo');
      check(card.includes(words.card) && !button.disabled && page.writes.length === 0, language + ': on the card, before the press: ' + card);
    }
  });
  await scenario('a list whose boards were all seen working explains nothing (WEB-114)', async function silent() {
    const page = await loadSettled({boards: {cards: BOARDS_FIXTURE.boards.map(board => Object.assign({}, board, {tier: 'verified'})), lines: BOARDS_FIXTURE.lines}});
    check(explained(page) === '' && !page.$('boardList').innerHTML.includes('>untested<'), 'no badge, no sentence: ' + explained(page));
    page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === UNTESTED).click();
    await page.clock.advance(100);
    check(!/untested/i.test(page.cardSeen().body), 'nor does the card of such a board call it untested: ' + page.cardSeen().body.slice(0, 200));
  });
};
