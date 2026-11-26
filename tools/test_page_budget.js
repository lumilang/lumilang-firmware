#!/usr/bin/env node
// @req WEB-108
// Every card a published page reached in the scenarios before this one, as tools/cardview.js reads it: at most its words, one primary and one
// secondary action, and no action drawn as a link. Runs last in tools/test_page.js, which CI runs; tools/page_census.js checks the reading in Chromium.

'use strict';
const fs = require('fs');
const path = require('path');
const {cardsShown, loadSettled} = require('./pageharness');

const BUDGET = {words: 35, safetyWords: 70, primary: 1, secondary: 1};   // the safety card keeps the probe's warning and its three safety lines (WEB-76)
// Cards whose wording another requirement pins, allowed over the word budget by name; the file only shrinks.
const BASELINE_FILE = path.join(__dirname, 'page-budget-baseline.json');
const keyOf = seen => seen.language + ' ' + seen.card + ' ' + seen.body.replace(new RegExp('\\d+', 'g'), '#').slice(0, 60);
const LISTED = 'esp32-4848s040c';

function problemsOf(seen, allowed = null) {
  const looking = look => seen.actions.filter(action => action.look === look), problems = [];
  const words = seen.card === 'detect' ? BUDGET.safetyWords : BUDGET.words, named = actions => actions.map(action => action.id || action.text).join(', ');
  if (seen.bodyWords > words && !(allowed && allowed.has(keyOf(seen)))) problems.push(seen.bodyWords + ' words, over ' + words + ': ' + seen.body.slice(0, 160));
  if (looking('primary').length > BUDGET.primary) problems.push(looking('primary').length + ' primary actions: ' + named(looking('primary')));
  if (looking('secondary').length > BUDGET.secondary) problems.push(looking('secondary').length + ' secondary actions: ' + named(looking('secondary')));
  for (const action of looking('link')) problems.push('an action drawn as a link: ' + (action.id || action.text));
  return problems.map(problem => seen.language + ' ' + seen.card + ' "' + seen.heading.slice(0, 50) + '": ' + problem);
}

// The board card of a page built with `mutate`, as a person opens it from the list.
async function boardCard(mutate) {
  const page = await loadSettled({mutate});
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === LISTED).click();
  await page.clock.advance(100);
  return page.cardSeen();
}

async function budgetScenarios({check, scenario}) {
  await scenario('every card the scenarios reached keeps its word budget, one primary and one secondary action, and no action drawn as a link (WEB-108)', async function everyCard() {
    const baseline = JSON.parse(fs.readFileSync(BASELINE_FILE, 'utf8')).cards, allowed = new Set(Object.keys(baseline));
    const shown = [...cardsShown.values()], problems = shown.flatMap(seen => problemsOf(seen, allowed));
    const over = new Set(shown.filter(seen => seen.bodyWords > (seen.card === 'detect' ? BUDGET.safetyWords : BUDGET.words)).map(keyOf));
    const stale = [...allowed].filter(key => !over.has(key));
    check(!stale.length, 'every baseline entry is still over budget; remove the rest from ' + path.basename(BASELINE_FILE) + ': ' + stale.join(' | '));
    check(shown.length >= 100 && shown.some(seen => seen.card === 'board') && shown.some(seen => seen.card === 'ask'), 'the scenarios reached ' + shown.length + ' cards, board and question cards among them');
    check(!problems.length, problems.length + ' problems:\n      ' + problems.join('\n      '));
  });
  await scenario('the budget check catches a planted link, a second primary and a long card (WEB-108)', async function plantedBreaks() {
    const clean = problemsOf(Object.assign(await boardCard([]), {language: 'en'}));
    check(!clean.length, 'the board card as built is in budget: ' + clean.join('; '));
    const planted = [['drawn as a link', [['class="btn ghost" id="installGo"', 'class="link" id="installGo"']]], ['2 primary actions', [['class="btn ghost" id="installGo"', 'class="btn" id="installGo"']]],
      ['words, over', [['<p class="hint" id="installHint">', '<p class="hint">One sentence too many for a card that should say less than it does today.</p><p class="hint">Another line that repeats what the screen already shows to the person.</p><p class="hint" id="installHint">']]]];
    for (const [finding, mutate] of planted) {
      const found = problemsOf(Object.assign(await boardCard(mutate), {language: 'en'}));
      check(found.some(problem => problem.includes(finding)), 'a planted break is caught as "' + finding + '": ' + (found.join('; ') || 'unseen'));
    }
  });
}

module.exports = Object.assign(budgetScenarios, {problemsOf, keyOf, BUDGET});

if (require.main === module) {
  console.log('usage: node tools/test_page.js\n  this module runs last inside tools/test_page.js: it judges every card the page scenarios before it reached (WEB-108)');
  process.exit(process.argv.includes('--help') || process.argv.includes('-h') ? 0 : 2);
}
