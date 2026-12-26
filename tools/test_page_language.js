#!/usr/bin/env node
// @req WEB-117
// The page speaks the language the person chose, and a German page holds no English: every text of the page as rendered, in every state the
// scenarios reached, is held against the English pages (tools/test_page.js runs this after every other suite).

'use strict';
const {loadSettled, detectPage, openDetect, textsShown, BOARDS_FIXTURE, HELLO, fpSession, confirmOnGlass} = require('./pageharness');
const {BOARD} = require('./test_page_fp');

const TABLES = Object.fromEntries(['en', 'de'].map(language => [language, new Set(['fingerprint', 'session'].flatMap(table => Object.values(require('./i18n/' + table + '.' + language + '.json'))))]));
const sentences = text => text.split(new RegExp('(?:[.:;?!] | · | — |, )')).map(part => part.replace(new RegExp('^[\\s“”„"(]+|[\\s“”„".:;?!)]+$', 'g'), '')).filter(part => new RegExp('\\p{L}{3,}', 'u').test(part) && part !== 'https://');
// Every string of the board data, which no page translates: names, vendors, chips.
function dataTexts(value, found = new Set()) {
  if (typeof value === 'string') found.add(value);
  else if (value && typeof value === 'object') for (const [key, child] of Object.entries(value)) if (key !== 'strings' && key !== 'sessionStrings') dataTexts(child, found);
  return found;
}

// The German sentences that an English page shows too and that the page itself wrote: they stand in the English table or in `source`, the page without
// its data. What a board, a service or the browser said in its own words is in neither; `names` is the board data, which no page translates.
function untranslated(german, english, names, source) {
  const same = new Set([...TABLES.de].flatMap(sentences)), table = new Set([...TABLES.en].flatMap(sentences)), read = new Set([...english].flatMap(sentences));
  return [...german].flatMap(sentences).filter((part, at, all) => all.indexOf(part) === at && (table.has(part) || (read.has(part) && source.includes(part))) && !same.has(part) && !names.has(part));
}
// Names no page translates: the board data's, and the formats the importer reads (esphome, tasmota ...), where its package is there.
const namesOf = page => new Set([...dataTexts([page.win.FLEET, BOARDS_FIXTURE]), ...Object.keys((page.win.BoardImport || {}).FORMATS || {})].flatMap(text => [text, ...sentences(text)]));

const sourceOf = page => page.html.split('\n').filter(line => !line.includes('window.FLEET =')).join('\n');

// The start page, a board's card and the detection card of one language, without another suite's help.
async function pageOf(language, options = {}) {
  const page = await detectPage(Object.assign({lang: language}, options)), texts = new Set(page.texts());
  const look = () => { for (const text of page.texts()) texts.add(text); };
  page.$('boardList').querySelectorAll('[data-pick]')[0].click();
  await page.clock.advance(100);
  look();
  await openDetect(page);
  look();
  return {page, texts};
}
const speaks = page => page.$('pageHead').textContent;
const GERMAN = 'Panel-Software installieren', ENGLISH = 'Install the panel software', KEPT = 'lumilang-page-language';

module.exports = async function languageScenarios({check, scenario}) {
  await scenario('the address decides, then the choice made on the page, and the browser only when nobody chose (WEB-117)', async function whoDecides() {
    const cases = [['the site\u2019s German address', {lang: 'en-US', path: '/de/install/'}, GERMAN], ['the plain address in a German browser', {lang: 'de-DE', path: '/install/'}, GERMAN], ['the choice made here before, over the browser', {lang: 'de-DE', path: '/install/', seedStore: {[KEPT]: 'en'}}, ENGLISH],
      ['the address over that choice', {lang: 'en-US', path: '/install/', search: '?lang=en', seedStore: {[KEPT]: 'de'}}, ENGLISH],
      ['the address\u2019s own word', {lang: 'en-US', path: '/install/', search: '?lang=de'}, GERMAN], ['the word before the path', {lang: 'de-DE', path: '/de/install/', search: '?lang=en'}, ENGLISH],
      ['a language the page does not have', {lang: 'en-US', search: '?lang=fr'}, ENGLISH], ['another address, German browser', {lang: 'de-DE'}, GERMAN], ['another address, English browser', {lang: 'en-US'}, ENGLISH]];
    for (const [what, options, heading] of cases) { const page = await loadSettled(options); check(speaks(page) === heading, what + ': ' + speaks(page)); }
  });
  await scenario('the switch is on the page, keeps the choice and the board named in the address, and a later visit without a word in the address follows it (WEB-117)', async function switched() {
    const page = await loadSettled({lang: 'en-US', path: '/install/', search: '?board=x'});
    check(page.$('languageEn').getAttribute('aria-current') === 'true' && !page.$('languageDe').getAttribute('aria-current'), 'English is marked');
    page.$('languageDe').onclick();
    check(page.win.assigned === '/install/?board=x&lang=de' && page.store.get(KEPT) === '"de"', 'it opens the German page: ' + page.win.assigned);
    check(speaks(await loadSettled({lang: 'en-US', path: '/install/', seedStore: {[KEPT]: 'de'}})) === GERMAN, 'and /install/ stays German after the person\u2019s own choice');
  });
  await scenario('the site\u2019s link home leads to the site in the page\u2019s language, after the switch too (WEB-117)', async function home() {
    const opened = async (path, search) => { const siteLink = {href: '/'}; return {page: await loadSettled({lang: 'fr', path, search, siteLink}), siteLink}; };
    for (const [language, target, other, afterwards] of [['en', '/', 'languageDe', '/de/'], ['de', '/de/', 'languageEn', '/']]) {
      const {page, siteLink} = await opened('/install/', '?lang=' + language);
      check(siteLink.href === target, language + ': ' + siteLink.href);
      page.$(other).onclick();
      const [path, search] = page.win.assigned.split('?'), switched = await opened(path, '?' + search);
      check(switched.siteLink.href === afterwards, language + ', then the switch: ' + page.win.assigned + ' ' + switched.siteLink.href);
    }
  });
  await scenario('after a finished install the switch works again, and the tab keeps its German title through a wait (WEB-117)', async function afterwards() {
    const install = async (lang, mutate) => {
      const page = await fpSession({fp: BOARD, identify: true, page: {lang, mutate, builds: [{name: 'panel-esp32s3'}, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin']}});
      page.click('fpUse');
      await page.clock.advance(10);
      page.sim.mode = 'panel';
      await page.install('new');
      page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'x', wifi: true});
      await confirmOnGlass(page);
      await page.clock.advance(5000);
      page.$(lang === 'de-DE' ? 'languageEn' : 'languageDe').onclick();
      return {title: page.document.title, assigned: page.win.assigned, said: page.$('languageSaid').textContent};
    };
    for (const [lang, title] of [['en-US', require('./i18n/fingerprint.en.json')['page.tab']], ['de-DE', require('./i18n/fingerprint.de.json')['page.tab']]]) {
      const done = await install(lang);
      check(!!done.assigned && done.title === title, lang + ': ' + done.assigned + ' ' + done.said + ' | ' + done.title);
    }
    check(!(await install('en-US', [['finished: kept => { waiting(false);', 'finished: kept => {'], ['    env.waiting(false);   // the offer was answered; the next question says so itself\n', '']])).assigned, 'mutation: a wait left standing blocks the switch');
  });
  await scenario('an English browser that chose German reads its own setups in German (WEB-117)', async function mine() {
    const page = await loadSettled({lang: 'en-US', search: '?lang=de', seedStore: {'df.identify': [{id: 's1', key: 'k', token: 't', at: '2026-09-18T10:00:00Z'}]}});
    await page.clock.advance(500);
    const said = page.$('ssMine').textContent;
    check(said.includes('Alles löschen'), 'in German: ' + said.slice(0, 200));
  });
  await scenario('while a board is being worked on the switch says it has to wait and loses nothing (WEB-117)', async function busy() {
    for (const [language, other, words] of [['en', 'languageDe', 'Finish this step first'], ['de', 'languageEn', 'Beende erst diesen Schritt']]) {
      const page = await detectPage({lang: language, probe: {mode: 'boot-report', hello: HELLO, steps: () => undefined}});
      await openDetect(page);
      page.click('fpIdentify');
      await page.clock.advance(500);
      page.$(other).onclick();
      check(page.win.assigned === undefined && !page.$('languageSaid').hidden && page.$('languageSaid').textContent.startsWith(words), language + ': no reload, said so: ' + page.$('languageSaid').textContent + ' ' + page.win.assigned);
    }
  });
  await scenario('no text of the German page as rendered is the English page\u2019s, in every state the scenarios reached (WEB-117)', async function everyText() {
    const english = await pageOf('en'), german = await pageOf('de'), names = namesOf(german.page);
    check(german.page.document.title === GERMAN + ' · LumiLang' && german.texts.size > 60, 'the title, and ' + german.texts.size + ' texts read');
    const found = untranslated([...german.texts, ...textsShown.de], [...english.texts, ...textsShown.en], names, sourceOf(german.page));
    check(!found.length, found.length + ' English texts on the German page:\n      ' + found.join('\n      '));
  });
  await scenario('the check sees one planted English word, in the shell, a filter, a placeholder and a card (WEB-117)', async function planted() {
    const english = await pageOf('en');
    const faults = [['Install the panel software', ["['pageHead', 'page.title'], ", '']], ['Round', ["$('roundChip').textContent = FP.say('page.filter.round')", "$('roundChip').textContent = 'Round'"]],
      ['Search', ["$('pickFilter').placeholder = FP.say('page.search')", "$('pickFilter').placeholder = 'Search: name, chip or size'"]], ['Choose your board', ["$('pickHead').textContent = FP.say('cards.select')", "$('pickHead').textContent = 'Choose your board'"]]];
    for (const [text, change] of faults) {
      const german = await pageOf('de', {mutate: [change]}), found = untranslated(german.texts, english.texts, namesOf(german.page), sourceOf(german.page));
      check(found.includes(text), 'planted "' + text + '": ' + (found.join(' | ') || 'unseen'));
    }
  });
  await scenario('what comes after the install is said as the site says it: an early preview anyone can get (WEB-117)', async function preview() {
    for (const [language, words] of [['en', 'integration: early preview on GitHub'], ['de', 'Integration: frühe Vorschau auf GitHub']]) {
      const said = (await loadSettled({lang: language})).$('pickNeeds').textContent;
      check(said.includes(words) && !new RegExp('closed|geschlossen').test(said), language + ': ' + said);
    }
  });
};

if (require.main === module) {
  console.log('usage: node tools/test_page.js language\n  the whole file runs this suite after every other one, so it also judges every text they reached (WEB-117)');
  process.exit(process.argv.includes('--help') || process.argv.includes('-h') ? 0 : 2);
}
