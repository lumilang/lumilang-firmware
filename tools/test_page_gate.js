// @req WEB-39
// The page erases and writes nothing until the owner presses "Use this board" (DEC-131): each start path stops at the question
// with no erase or write on the fake flasher, confirm starts exactly one run, cancel writes nothing, and nothing but the one
// guarded function in tools/fpflow.js calls the flasher (tools/test_page.js runs this).

'use strict';
const fs = require('fs');
const path = require('path');
const {loadSettled, detectPage} = require('./pageharness');

const FLASH_ID = {4: 0x1640ef, 8: 0x1740ef, 16: 0x1840ef};
const FIRST = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const NVS_START = 0x9000, NVS_END = 0xf000;
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
const regions = write => [...write.files].map(([address, data]) => [address, data.length]);
const touchesSettings = write => regions(write).some(([address, length]) => address < NVS_END && address + length > NVS_START);
const manual = rom => Object.assign({manualGate: true}, rom);
const asked = page => text(page.$('banner').innerHTML);
const asking = page => /Use this board/.test(asked(page));   // the fake DOM keeps a removed button, so the card's text is what says it is open

async function connectedForProbe(rom, extra = {}) {
  const page = await detectPage(Object.assign({probe: {mode: 'boot-report'}, builds: FIRST, rom: manual(rom), seedStore: {'LumiLang:flash-baud:1a86:7523': 115200}}, extra));
  await page.install('probe', {chip: rom.chip});
  return page;
}
async function connectedForBoard(settings, rom, builds) {
  const page = await loadSettled({probe: {mode: 'silent'}, builds, rom: manual(rom), seedStore: {'LumiLang:flash-baud:1a86:7523': 115200}});
  page.$('boardList').querySelectorAll('[data-pick]').find(button => button.dataset.pick === 'esp32-4848s040c').click();
  await page.install(settings ? 'new' : 'panel', {chip: rom.chip});
  return page;
}

// @req WEB-39 - a first install writes the data partitions blank instead of erasing the whole chip.
async function blankScenario({check, scenario, PARTS}) {
  await scenario('an install erases no whole chip: every data partition of the image\'s table that no part covers is written blank, no app slot is (WEB-39)', async function blanks() {
    const page = await connectedForBoard(true, {chip: 'ESP32-S3', flashId: FLASH_ID[16]}, PARTS);
    const write = page.writes[0], manifest = JSON.parse(page.files.get('install-esp32-4848s040c.json'));
    const table = manifest.builds[0].table, blank = data => data.every(byte => byte === 0xff);
    const at = address => write.files.get(address);
    check(page.writes.length === 1 && write.eraseAll === false, 'one write, no erase-all: ' + page.writes.length + ' ' + write.eraseAll);
    for (const entry of table.filter(entry => entry.type === 1)) {
      const data = at(entry.offset);
      check(!!data && data.length >= entry.size && (entry.subtype === 2 || entry.label === 'otadata' || blank(data)),
            entry.label + ' at 0x' + entry.offset.toString(16) + ' is written (blank unless a part or the new settings hold it): ' + (data ? data.length : 'not written'));
    }
    const apps = table.filter(entry => entry.type === 0);
    check(apps.every(entry => ![...write.files].some(([address, data]) => address >= entry.offset && address < entry.offset + entry.size && blank(data))), 'no app slot is blanked');
  });
}

module.exports = async function gateScenarios({check, scenario, PARTS}) {
  await scenario('detection on a board in download mode asks first, starts nothing, and starts once on confirm (DEC-131)', async function detection() {
    const page = await connectedForProbe({chip: 'ESP32-S3', flashId: FLASH_ID[8]});
    check(page.writes.length === 0 && page.writes.stray.length === 0, 'no erase or write before the answer');
    check(/Board in flash mode: ESP32-S3, 8 MB of flash\. Use it\? Installing replaces what is on it\./.test(asked(page)), asked(page));
    check(/Use this board/.test(asked(page)) && /Not this board \(choose another port or stop\)/.test(asked(page)), 'both controls: ' + asked(page));
    check(!/[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}/.test(page.$('banner').innerHTML), 'no MAC on it');
    check(/Its saved settings are kept/.test(asked(page)), 'the combined flash writes no settings area: ' + asked(page));
    const use = page.$('flashUse');
    use.click(); use.click();
    await page.clock.advance(5000);
    check(page.writes.length === 1 && page.writes.stray.length === 0, 'one run after confirm, and a second press starts none: ' + page.writes.length);
    const write = page.writes[0];
    check(write.eraseAll === false && !touchesSettings(write) && write.addresses.includes(0x320000),
          'regions: ' + JSON.stringify(regions(write).map(([address, length]) => [address.toString(16), length])));
  });

  await blankScenario({check, scenario, PARTS});

  await scenario('a board whose table is not the build\'s is warned about, and a copy of its flash can be read first (WEB-79)', async function backup() {
    const ours = await connectedForProbe({chip: 'ESP32-S3', flashId: FLASH_ID[8]});
    check(!/cannot be brought back/.test(asked(ours)), 'a board with the build\'s own table gets no warning: ' + asked(ours));
    const page = await connectedForProbe({chip: 'ESP32-S3', flashId: FLASH_ID[8], table: Buffer.alloc(0)});
    check(/cannot be brought back/.test(asked(page)) && /up to \d+ min/.test(asked(page)) && /8 MB/.test(asked(page)) && page.$('flashBackup'), 'warning and offer: ' + asked(page));
    page.$('flashBackup').click();
    await page.clock.advance(5000);
    check(page.writes.reads.filter(([, size]) => size === 1048576).length === 8 && page.writes.length === 0 && page.writes.stray.length === 0,
          'eight 1 MiB reads, nothing written: ' + JSON.stringify(page.writes.reads.slice(-2)));
    check(/The copy is read/.test(text(page.$('flashBackupState').innerHTML)) && !page.$('flashUse').disabled, 'done, and Use this board is back: ' + page.$('flashBackupState').innerHTML);
    page.$('flashUse').click();
    await page.clock.advance(5000);
    check(page.writes.length === 1, 'the install still runs after the copy');
    const unreadable = await connectedForProbe({chip: 'ESP32-S3', flashId: FLASH_ID[8], table: new Error('read needs the stub')});
    check(/cannot be brought back/.test(asked(unreadable)), 'a table that cannot be read warns as well: ' + asked(unreadable));
  });

  await scenario('cancel leaves the board untouched and offers another port', async function cancel() {
    const page = await connectedForProbe({chip: 'ESP32-S3', flashId: FLASH_ID[8]});
    page.$('flashNot').click();
    await page.clock.advance(5000);
    check(page.writes.length === 0 && page.writes.stray.length === 0 && !page.port.held, 'no write, the port let go');
    check(/Nothing was written to the board/.test(asked(page)) && page.$('declinedAgain'), asked(page));
    page.$('declinedAgain').click();
    await page.clock.advance(7000);
    check(asking(page) && page.writes.length === 0, 'another port asks again before any write');
  });

  await scenario('the erasing probe flash says the settings are erased; the probe alone from 0 does too (merged image)', async function erasing() {
    const wiped = await connectedForProbe({chip: 'ESP32-S3', flashId: FLASH_ID[8]}, {env: {debug: true}});
    check(/are kept/.test(asked(wiped)), 'unticked: kept');
    const ticked = await detectPage({probe: {mode: 'boot-report'}, builds: FIRST, rom: manual({chip: 'ESP32-S3', flashId: FLASH_ID[8]}), env: {debug: true}});
    ticked.$('probeErase').checked = true;
    await ticked.install('probe', {chip: 'ESP32-S3'});
    check(/Its saved settings are erased/.test(asked(ticked)) && ticked.writes.length === 0, 'ticked erase-all: ' + asked(ticked));
    const merged = await connectedForProbe({chip: 'ESP32', flashId: FLASH_ID[4], partBytes: 0x10000});
    check(/are erased/.test(asked(merged)) && merged.writes.length === 0, 'a merged image from 0 covers the settings area: ' + asked(merged));
    merged.$('flashUse').click();
    await merged.clock.advance(5000);
    check(merged.writes.length === 1 && touchesSettings(merged.writes[0]), 'and it does write over it');
  });

  await scenario('a reset-reconnect in the confirmed run does not ask again; a different chip or a new press does', async function session() {
    const page = await connectedForBoard(false, {chip: 'ESP32-S3', flashId: FLASH_ID[16], failAt: 1}, PARTS);
    await page.clock.advance(5000);
    check(page.writes.length === 1 && page.$('writeAgain'), 'the write broke after the answer');
    page.rom.failAt = undefined;
    page.$('writeAgain').click();
    await page.clock.advance(5000);
    check(page.writes.length === 2 && !asking(page), 'the retry wrote without a second question: ' + asked(page));
    const other = await connectedForProbe({chip: 'ESP32-S3', flashId: FLASH_ID[8], failAt: 1});
    other.$('flashUse').click();
    await other.clock.advance(5000);
    other.rom.failAt = undefined; other.rom.chip = 'ESP32';
    other.$('writeAgain').click();
    await other.clock.advance(5000);
    check(other.writes.length === 1 && asking(other), 'another chip on the same port asks again, writing nothing yet: ' + asked(other));
  });

  await scenario('only one function calls the flasher to erase or write, and it asks first', async function oneCaller() {
    const call = new RegExp('\\.(writeFlash|eraseFlash|eraseRegion|flashBegin|flashData|flashDeflBegin|flashDeflBlock)\\(', 'g');
    const flow = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8'), site = fs.readFileSync(path.join(__dirname, 'mksite.py'), 'utf8');
    const inFlow = flow.match(call) || [], inSite = site.match(call) || [];
    check(inFlow.length === 1 && inFlow[0] === '.writeFlash(' && inSite.length === 0, 'one call site in all: ' + inFlow + ' / ' + inSite);
    const body = flow.slice(flow.indexOf('async function romSession(')), writers = flow.match(new RegExp('writeImage\\(', 'g')) || [];
    const chosen = flow.match(new RegExp('writeChosen\\(', 'g')) || [], chooser = flow.slice(flow.indexOf('async function writeChosen('));
    check(body.indexOf('ownerConfirmed(flasher, picked)') > 0 && body.indexOf('ownerConfirmed(flasher, picked)') < body.indexOf('await writeChosen(') && chosen.length === 2 &&
          writers.length === 2 && chooser.indexOf('await writeImage(') > 0 && chooser.indexOf('await writeImage(') < chooser.indexOf('\n}'),
          'and it comes after the question: romSession asks, then writeChosen, the one caller of writeImage, writes');
    check(flow.match(/romFlash\(/g).length === 3 && /new flasher\.esptool\.ESPLoader/.test(flow) && flow.match(/new flasher\.esptool\.ESPLoader/g).length === 1,
          'every flash goes through romFlash, which opens the one loader');
  });
};
