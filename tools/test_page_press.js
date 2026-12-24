// @req WEB-39
// The press on a named board answers the question when its chip and flash class match (DEC-145); a smaller flash, an unnamed board or a new port asks.

'use strict';
const {loadSettled} = require('./pageharness');

const FLASH_ID = {8: 0x1740ef, 16: 0x1840ef};
const BOARD = 'esp32-4848s040c';
const NVS_START = 0x9000, NVS_END = 0xf000;
const LEGACY = [{name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
const regions = write => [...write.files].map(([address, data]) => [address, data.length]);
const touchesSettings = write => regions(write).some(([address, length]) => address < NVS_END && address + length > NVS_START);
const manual = rom => Object.assign({manualGate: true}, rom);
const asked = page => text(page.$('banner').innerHTML);
const asking = page => /Use this board/.test(asked(page));

async function connectedForBoard(settings, rom, builds) {
  const page = await loadSettled({probe: {mode: 'silent'}, builds, rom: manual(rom), seedStore: {'LumiLang:flash-baud:1a86:7523': 115200}});
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === BOARD).click();
  await page.install(settings ? 'new' : 'panel', {chip: rom.chip});
  return page;
}

module.exports = async function pressScenarios({check, scenario, PARTS}) {
  await scenario('Install on this board and Update state the fate of the settings at the button, and the press on a matching named board starts the write (DEC-145)', async function pressed() {
    const loaded = await loadSettled({probe: {mode: 'silent'}, builds: LEGACY, rom: manual({chip: 'ESP32-S3', flashId: FLASH_ID[16]})});
    loaded.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === BOARD).click();
    check(/Replaces everything on the board, its settings too/.test(loaded.$('installHint').textContent) && /^Keeps the board/.test(loaded.$('updateHint').textContent),
          'both consequences stand beside their buttons before any press: ' + loaded.$('installHint').textContent);
    const page = await connectedForBoard(true, {chip: 'ESP32-S3', flashId: FLASH_ID[16]}, LEGACY);
    const write = page.writes[0];
    check(!/id="flashUse"/.test(page.$('banner').innerHTML) && !asking(page), 'no second question: ' + asked(page));
    check(page.writes.length === 1 && write.eraseAll === false && write.addresses.includes(NVS_START), 'the write started: the settings area written, no whole-chip erase (WEB-39): ' + write.addresses);
    const update = await connectedForBoard(false, {chip: 'ESP32-S3', flashId: FLASH_ID[16]}, PARTS);
    check(update.writes.length === 1 && update.writes[0].eraseAll === false && !touchesSettings(update.writes[0]) && !asking(update), 'Update starts too, and leaves the settings alone');
  });

  await scenario('a flash smaller than the board’s image class still asks, in English and German, with Use it anyway; a chip mismatch writes nothing', async function mismatch() {
    for (const [language, said, anyway] of [['en', /less, so a smaller image would be written/, /Use it anyway/], ['de-DE', /hat weniger, deshalb würde ein kleineres Image/, /Trotzdem verwenden/]]) {
      const page = await loadSettled({lang: language, probe: {mode: 'silent'}, builds: LEGACY, rom: manual({chip: 'ESP32-S3', flashId: FLASH_ID[8]})});
      page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === BOARD).click();
      await page.install('new', {chip: 'ESP32-S3'});
      check(page.writes.length === 0 && said.test(asked(page)) && anyway.test(asked(page)), language + ': ' + asked(page));
    }
    const wrong = await connectedForBoard(true, {chip: 'ESP32-C3', flashId: FLASH_ID[16]}, LEGACY);
    check(wrong.writes.length === 0 && !asking(wrong) && /needs an ESP32-S3/.test(asked(wrong)), 'another chip: refused, nothing written: ' + asked(wrong));
  });

  await scenario('a retry on a replugged port is a new port: it asks again even though the press was answered', async function portChanged() {
    const page = await connectedForBoard(false, {chip: 'ESP32-S3', flashId: FLASH_ID[16], failAt: 1}, PARTS);
    check(page.writes.length === 1 && page.$('writeAgain') && !asking(page), 'pressed once, no question, the write broke');
    page.rom.failAt = undefined;
    await page.unplug(); await page.replug();
    page.$('writeAgain').click();
    await page.clock.advance(5000);
    check(page.writes.length === 1 && asking(page), 'the new port asks before it writes: ' + asked(page));
  });
};
