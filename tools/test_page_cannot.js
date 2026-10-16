// @req WEB-24
// @req WEB-34
// A test the probe could not run is not a failed board: the card says nothing is wrong and lets the owner go on, and only a picture answered
// `failed` says the settings did not pass. The consent card of a remembered pick says nothing was measured; its pins sit in a closed disclosure.

'use strict';
const fs = require('fs'), path = require('path');
const {detectPage, fpSession, probeSteps, HELLO, BOARDS_FIXTURE} = require('./pageharness');   // namecheck: ok the harness's own export
const {probe, service} = require('./test_page_probefirst');
const {BOARD: SCANNED} = require('./test_page_fp');

const BOARD = 'esp32-4848s040c', LISTED_LINE = BOARDS_FIXTURE.lines[BOARD].setup;
const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const PLANT = 'planted-service-text-7Q', PLANT_WHY = 'planted-why-9Z';
const MAC = 'C0:4E:30:00:8B:00';

// The probe of the happy path, except for what `behave` does instead on `lamp map` or `draw`.
const odd = behave => (text, simulator) => {
  const verb = text.startsWith('lamp map') && text !== 'lamp map clear' ? 'map' : text.split(' ')[0] === 'draw' ? 'draw' : '';
  return (verb && behave[verb] && behave[verb](text, simulator)) || probe()(text, simulator);
};
const CAUSES = {
  'an error row for the draw': {draw: (text, simulator) => { simulator.say({t: 'err', msg: PLANT}); return true; }, class: 'map'},
  'an unready map': {map: (text, simulator) => { simulator.say({t: 'lamp_map', id: BOARD, ready: false, why: PLANT_WHY}); return true; }, draw: (text, simulator) => { simulator.say({t: 'err', msg: PLANT}); return true; }, class: 'map'},
  'a refused controller name': {map: (text, simulator) => { simulator.say({t: 'lamp_map', id: BOARD, ready: false, why: 'ctrl'}); return true; }, draw: (text, simulator) => { simulator.say({t: 'err', msg: PLANT}); return true; }, class: 'ctrl'},
  'a controller with no driver': {draw: (text, simulator) => { simulator.say({t: 'driver', using: 'none', why: PLANT}); simulator.say({t: 'draw', pattern: text.split(' ')[1], drawn: 'none'}); return true; }, class: 'driver'},
  'no draw row in time': {draw: () => true, class: 'silent'},
};
const TEXT = {
  en: {cannot: 'This test cannot check your display yet. Nothing is wrong with your board. You can continue; the panel software will show the picture.', go: 'Continue installing', stop: 'Stop and install nothing', list: 'Back to the list',
       failed: 'The settings did not pass the test.', head: 'You picked this board earlier. The probe has not measured anything yet; it will now test whether these settings fit.', pins: 'Which pins?'},
  'de-DE': {cannot: 'Dieser Test kann dein Display noch nicht prüfen. An deinem Board ist nichts defekt. Du kannst fortfahren; die Panel-Software zeigt das Bild.', go: 'Weiter installieren', stop: 'Abbrechen und nichts installieren', list: 'Zurück zur Liste',
            failed: 'Die Einstellungen haben den Test nicht bestanden.', head: 'Du hast dieses Board früher gewählt. Die Probe hat noch nichts gemessen; sie prüft jetzt, ob diese Einstellungen passen.', pins: 'Welche Pins?'},
};
const inBox = (page, id) => page.$('fpBox').innerHTML.includes('id="' + id + '"');
const words = page => page.$('fpBox').textContent.replace(/\s+/g, ' ').trim();
const everything = page => page.$('fpBox').innerHTML + page.$('banner').innerHTML + page.$('banner').textContent;

async function tested(behave, language = 'en') {
  const page = await detectPage({lang: language, probe: {mode: 'boot-report', hello: HELLO, steps: odd(behave), chip: 'ESP32-S3'}, builds: BUILDS, service: service()});
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === BOARD).click();
  await page.install('new', {chip: 'ESP32-S3'});
  for (let spent = 0; spent < 120 && !inBox(page, 'testTry'); spent++) await page.clock.advance(250);
  page.click('testTry');
  for (let spent = 0; spent < 400 && !inBox(page, 'fpTestCannot') && !inBox(page, 'fpTestFailed'); spent++) {
    if (inBox(page, 'fpAnswer0')) { page.click('fpAnswer0'); }
    await page.clock.advance(500);
  }
  return page;
}

module.exports = async function cannotScenarios({check, scenario}) {
  await scenario('every cause of a test that could not run gives the cannot-test card in both languages, never the failed card, and no probe or service text', async function causes() {
    for (const [name, cause] of Object.entries(CAUSES)) for (const language of ['en', 'de-DE']) {
      const page = await tested(cause, language), text = words(page), said = TEXT[language];
      check(inBox(page, 'fpTestCannot') && !inBox(page, 'fpTestFailed') && text.includes(said.cannot), language + ' ' + name + ': ' + text);
      check(text.includes(said.go) && text.includes(said.list) && text.includes(said.stop) && inBox(page, 'testGoOn') && inBox(page, 'testPicker') && inBox(page, 'testStop') &&
            page.$('fpBox').innerHTML.includes('class="btn" id="testGoOn"'), language + ' ' + name + ': Continue (primary), the list, cancel');
      check(!text.includes(said.failed) && !everything(page).includes(PLANT) && !everything(page).includes(PLANT_WHY), language + ' ' + name + ': no raw probe text, no "did not pass"');
      check(language === 'en' ? !/[äöüß]|Weiter|Zurück/.test(text) : !/ the | cannot | is wrong /.test(text), language + ' ' + name + ': one language only: ' + text);
    }
  });

  await scenario('Continue installing goes on to the panel, whose own screen check follows; the list and cancel start nothing', async function goesOn() {
    const page = await tested(CAUSES['an error row for the draw']);
    check(!page.sim.sent.includes('boot panel'), 'nothing starts on its own');
    page.click('testGoOn');
    await page.clock.advance(8000);
    check(page.sim.sent.includes('boot panel') && page.sim.sent.some(line => line.startsWith('setup mac=' + page.sim.mac + ' ' + LISTED_LINE)) && page.writes.length === 1, 'the panel starts with the board’s line, no second flash');
    for (const id of ['testStop', 'testPicker']) {
      const other = await tested(CAUSES['no draw row in time']);
      other.click(id);
      await other.clock.advance(5000);
      check(!other.sim.sent.includes('boot panel') && !other.sim.sent.some(line => line.startsWith('setup ')), id + ' starts nothing');
    }
  });

  await scenario('a real failed picture keeps the old card with Test again, in both languages', async function failed() {
    for (const language of ['en', 'de-DE']) {
      const page = await tested({draw: (text, simulator) => { simulator.say({t: 'draw', pattern: text.split(' ')[1], drawn: 'failed', answer: null}); return true; }}, language);
      check(inBox(page, 'fpTestFailed') && !inBox(page, 'fpTestCannot') && inBox(page, 'testAgain') && words(page).includes(TEXT[language].failed) && !page.sim.sent.includes('boot panel'), language + ': ' + words(page));
    }
  });

  await scenario('the cause classes: map, controller, driver, white and silence are cannot-test; a failed picture outranks a later error row', async function classes() {
    const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
    const untestableCause = new Function(source.slice(source.indexOf('function untestableCause'), source.indexOf('// The consent card: the board,')) + '\nreturn untestableCause;')();
    const ready = {t: 'lamp_map', ready: true}, shown = {t: 'draw', pattern: 'bars', drawn: true}, second = {t: 'draw', pattern: 'corner', drawn: true};
    const rows = [['no map', [], null, [shown, second], 'map'], ['unready map', [], {ready: false}, [shown, second], 'map'], ['refused ctrl', [], {ready: false, why: 'ctrl'}, [], 'ctrl'],
      ['no driver', [{t: 'driver', using: 'none'}], ready, [shown, second], 'driver'], ['drawn none', [], ready, [{drawn: 'none'}, {drawn: 'none'}], 'driver'], ['white none', [{t: 'lamp', white: 'none'}], ready, [shown, second], 'driver'],
      ['err', [{t: 'err'}], ready, [null, null], 'map'], ['silent', [], ready, [shown, null], 'silent'], ['failed then err', [{t: 'err'}], ready, [{drawn: 'failed'}, null], null], ['all drawn', [], ready, [shown, second], null]];
    for (const [name, seen, map, drawn, want] of rows) check(untestableCause(seen, map, drawn) === want, name + ': ' + untestableCause(seen, map, drawn));
  });

  await scenario('mutation: routing an error row to the failed card makes the cause check fail', async function mutation() {
    const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
    const build = text => new Function(text.slice(text.indexOf('function untestableCause'), text.indexOf('// The consent card: the board,')) + '\nreturn untestableCause;')();
    const mutated = build(source.replace("if (seen.some(line => line.t === 'err')) return 'map';", ''));
    const ready = {t: 'lamp_map', ready: true};
    check(build(source)([{t: 'err'}], ready, [{drawn: true}, {drawn: true}]) === 'map', 'the real check calls an error row cannot-test');
    check(mutated([{t: 'err'}], ready, [{drawn: true}, {drawn: true}]) !== 'map', 'and the mutant does not, so the scenarios above would fail');
  });

  await scenario('a remembered pick’s consent card says nothing was measured, in both languages, with the pins in the closed disclosure', async function remembered() {
    const known = {mac: MAC, board_id: BOARD, chip: 'ESP32-S3', preset: true, probed_at: null, presetLine: LISTED_LINE, config: {}};
    for (const language of ['en-US', 'de-DE']) {
      const said = TEXT[language === 'en-US' ? 'en' : language];
      for (const [label, record] of [['picked', known], ['detected', Object.assign({}, known, {preset: false, probed_at: '2026-09-18T10:00:00Z'})]]) {
        const page = await fpSession({fp: SCANNED, identify: true, agree: false, wait: 3000, before: started => started.clock.advance(2000), steps: probeSteps(), page: {lang: language, seed: [record], builds: BUILDS}});
        page.click('useKnown');
        await page.clock.advance(3000);
        const html = page.$('fpBox').innerHTML, text = words(page);
        check(inBox(page, 'testTry') && text.includes(said.head) === (label === 'picked'), language + ' ' + label + ' heading: ' + text);
        check(/<details id="fpConsentPins"><summary>[^<]*<\/summary>/.test(html) && !/<details[^>]* open/.test(html) && html.indexOf('id="testTry"') < html.indexOf('<details') && html.includes(said.pins),
              language + ' ' + label + ': the pins sit in a closed disclosure after the buttons');
        check(!html.replace(/<details[\s\S]*?<\/details>/, '').match(/To test this board|Um dieses Board zu testen/), language + ' ' + label + ': the pin list is not outside the disclosure');
      }
    }
  });
};
