// @req WEB-109
// A cable pulled in the middle of a write: the board may be only partly written, no later card denies it, and one pulled before the
// write says nothing of the sort, in English and German (tools/test_page.js runs this).
'use strict';
const {loadSettled} = require('./pageharness');

const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();

module.exports = async function lostCableScenarios({check, scenario, PARTS}) {
  const LOST = {
    en: {wrote: /This board needs a finished install/, denied: /Nothing was written/, during: /^The cable or USB connection was lost during the write\. The board may be only partly written and may not start\. Plug it in again while you hold BOOT, then press Try again( slowly)?\./, before: /^The cable or USB connection was lost\. Check the cable/, partly: /partly written|incomplete/},
    de: {wrote: /Dieses Board braucht noch eine vollständige Installation/, denied: /Es wurde nichts geschrieben/, during: /^Die Kabel- oder USB-Verbindung ist beim Schreiben abgebrochen\. Das Board ist vielleicht nur teilweise beschrieben und startet womöglich nicht\. Steck es bei gedrücktem BOOT wieder ein und drücke dann „Noch einmal (langsam )?versuchen“\./, before: /^Die Kabel- oder USB-Verbindung ist abgebrochen\. Prüfe das Kabel/, partly: /teilweise beschrieben|unvollständig/},
  };
  const lostError = () => Object.assign(new Error('The device has been lost.'), {name: 'NetworkError'});
  for (const [language, words] of Object.entries(LOST)) {
    await scenario('a cable pulled in the middle of a write says the board may be only partly written and what to do; one pulled before it does not (WEB-35, ' + language + ')', async function pulled() {
      const start = async (rom, lost) => {
        const page = await loadSettled({probe: {mode: 'silent'}, lang: language, builds: PARTS, rom: Object.assign({chip: 'ESP32-S3', flashId: 0x1740ef}, rom)});
        if (lost) Object.defineProperty(page.rom, 'flashId', {get() { throw lostError(); }});   // gone while the chip is still being read
        page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
        await page.install('new', {chip: 'ESP32-S3'});
        await page.unplug();
        await page.clock.advance(30000);
        return page;
      };
      const page = await start({failAt: 1, failError: lostError()}), said = text(page.$('banner').innerHTML);
      check(words.during.test(said) && page.$('writeAgain'), 'mid-write: ' + said);
      check(page.$('ssHelp').hidden === false && page.$('ssHelp').innerHTML.includes('id="ssLogSave"'), 'and offers help with the complete log (WEB-37)');
      await page.replug();
      Object.assign(page.rom, {failAt: undefined, failError: undefined});
      page.click('writeAgain');
      await page.clock.advance(30000);
      check(page.writes.length === 2 && !words.partly.test(text(page.$('banner').innerHTML)), 'after the write that succeeds nothing calls the board partly written: ' + page.writes.length + ' ' + text(page.$('banner').innerHTML));
      const unnamed = await start({failAt: 1, failError: lostError()});
      await unnamed.replug();
      Object.assign(unnamed.rom, {failAt: undefined, failError: undefined, unidentified: true});
      unnamed.click('writeAgain');
      await unnamed.clock.advance(30000);
      const after = text(unnamed.$('banner').innerHTML);
      check(words.wrote.test(after) && !words.denied.test(after), 'a later card on that board does not say nothing was written: ' + after);
      const early = await start({}, true), saidEarly = text(early.$('banner').innerHTML);
      check(early.$('ssHelp').hidden !== false, 'a write that never began offers none');
      check(early.writes.length === 0 && words.before.test(saidEarly) && !words.partly.test(saidEarly), 'before the write: ' + early.writes.length + ' writes, ' + saidEarly);
    });
  }
};
