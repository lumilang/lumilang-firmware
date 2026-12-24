// @req WEB-39
// @req HW-71
// Detection's own flash: on a board that does not answer `hello`, Start detection writes the first-manifest build the
// ROM loader's flash ID (and the eFuse capacity, where the chip has one) picks: the probe in ota_1 beside the panel, or the
// probe alone (tools/test_page.js runs this).

'use strict';
const {detectPage, wiped} = require('./pageharness');

// Both panel layouts and the S3 probe, so the S3 has a first flash for 4, 8 and 16 MB; the ESP32 has the chain layout, 4 MB only.
const BUILDS = ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true},
                {name: 'panel-esp32-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const FLASH_ID = {4: 0x1640ef, 8: 0x1740ef, 16: 0x1840ef};

async function flashed(rom, options = {}) {
  const page = await detectPage({probe: {mode: 'boot-report'}, builds: options.builds || BUILDS, rom, missingParts: options.missing,
                                  env: options.erase ? {debug: true} : {}, lang: options.language});
  if (options.erase) page.$('probeErase').checked = true;
  const write = await page.install('probe', {chip: rom.chip});
  return {page, write: write || {addresses: []}, said: page.$('flashSaid').textContent + ' ' + page.$('banner').textContent};
}

module.exports = async function firstFlashScenarios({check, scenario}) {
  await scenario('an 8 MB ESP32-S3 gets the A/B layout, the probe in ota_1 and the bootloader told 8 MB (WEB-39)', async function eight() {
    const {page, write, said} = await flashed({chip: 'ESP32-S3', flashId: FLASH_ID[8]});
    check(write.addresses.includes(0x320000) && write.addresses.includes(0x20000) && write.addresses.includes(0xf000),
          'probe at 0x320000, panel at 0x20000, otadata at 0xf000: ' + write.addresses.map(address => address.toString(16)));
    check(page.parts.includes('firmware/first-esp32s3/bootloader-8mb.bin') && page.parts.includes('firmware/first-esp32s3/probe.bin'),
          'its own bootloader and the probe: ' + page.parts);
    check(/8 MB of flash/.test(said) && /probe and the panel beside it/.test(said), 'and it says so: ' + said);
    check(!write.addresses.some(address => address >= 0x9000 && address < 0xf000), 'nvs is not written');
    check(page.port.resets - page.port.resetsAtHandover === 1, 'the page restarts the board itself after the write');
  });

  await scenario('a 4 MB ESP32-S3 gets the chain table, the probe in the loader slot', async function four() {
    const {write} = await flashed({chip: 'ESP32-S3', flashId: FLASH_ID[4]});
    check(write.addresses.includes(0x2c0000) && write.addresses.includes(0x10000) && write.addresses.includes(0x3b0000),
          'probe at 0x2c0000, panel at 0x10000, otadata at 0x3b0000: ' + write.addresses.map(address => address.toString(16)));
  });

  await scenario('a 4 MB classic ESP32 gets the chain table, the probe in the loader slot and otadata selecting it (WEB-39)', async function classic() {
    const {page, write, said} = await flashed({chip: 'ESP32', flashId: FLASH_ID[4]});
    check(write.addresses.includes(0x2c0000) && write.addresses.includes(0x10000) && write.addresses.includes(0x3b0000),
          'probe at 0x2c0000, panel at 0x10000, otadata at 0x3b0000: ' + write.addresses.map(address => address.toString(16)));
    check(page.parts.includes('firmware/first-esp32-4mb/probe.bin') && page.parts.includes('firmware/first-esp32-4mb/otadata.bin'), 'the probe and its otadata: ' + page.parts);
    check(/4 MB of flash/.test(said) && /probe and the panel beside it/.test(said) && !/probe alone/.test(said), 'and it says so: ' + said);
    check(!write.addresses.some(address => address >= 0x9000 && address < 0xf000) && !write.addresses.includes(0x3b2000), 'neither nvs nor storage is written');
  });

  await scenario('a 16 MB ESP32-S3 keeps the bootloader as built', async function sixteen() {
    const {page} = await flashed({chip: 'ESP32-S3', flashId: FLASH_ID[16]});
    check(page.parts.includes('firmware/panel-esp32s3/bootloader/bootloader.bin') && !page.parts.some(part => /bootloader-\d+mb/.test(part)),
          'the panel build’s own bootloader: ' + page.parts);
  });

  await scenario('when the eFuse and the flash chip disagree, the smaller size is used and both are said', async function disagree() {
    const {write, said} = await flashed({chip: 'ESP32-S3', flashId: FLASH_ID[16], flashCap: 2});
    check(write.addresses.includes(0x2c0000), 'the 4 MB layout: ' + write.addresses.map(address => address.toString(16)));
    check(/says 16 MB, the eFuse 4 MB/.test(said), said);
  });

  await scenario('a flash too small for any panel layout gets the probe alone, as before, and an unknown size does too', async function alone() {
    const {write, said} = await flashed({chip: 'ESP32', flashId: 0x1540ef});
    check(write.addresses.join() === '0', 'the merged probe from 0: ' + write.addresses);
    check(/The probe goes on first\. After it passed, the panel is written/.test(said) && /replaced everything on the board, including its settings/.test(said), said);
    const unknown = await flashed({chip: 'ESP32-S3', flashId: 0xffffff});
    check(unknown.write.addresses.join() === '0' && /unknown size/.test(unknown.said), unknown.said);
  });

  await scenario('erasing is a choice: unticked keeps what the board stored', async function erase() {
    const kept = await flashed({chip: 'ESP32-S3', flashId: FLASH_ID[8]});
    const erased = await flashed({chip: 'ESP32-S3', flashId: FLASH_ID[8]}, {erase: true});
    check(kept.write.eraseAll === false && !wiped(kept.write) && wiped(erased.write), [kept.write.eraseAll, erased.write.eraseAll].join());
  });

  await scenario('a chip the probe has no build for is told what to do, and nothing is written (HW-71)', async function noProbeBuild() {
    const {page, said} = await flashed({chip: 'ESP32-C2', flashId: FLASH_ID[4]});
    check(/ESP32-C2/.test(said) && /probe is built for ESP32/.test(said) && /nothing was written/.test(said)
          && /Choose the board from the list/.test(said), 'it names the chip, the probe’s chips and the way on: ' + said);
    check(page.writes.length === 0, 'and writes nothing');
  });

  await scenario('a board that already runs the probe is detected as it is: nothing is flashed', async function already() {
    const page = await detectPage({probe: {mode: 'boot-report', hello: {fwk: 'probe', build: '0123456789abcdef'}}, builds: BUILDS, rom: {chip: 'ESP32-S3', flashId: FLASH_ID[8]}});
    await page.install('probe');
    check(page.writes.length === 0 && page.sim.sent.includes('hello') && page.sim.sent.includes('!sync'), 'hello answered, so no write: ' + page.sim.sent.slice(0, 4));
  });

  await scenario('a part that does not load is never written: the flash stops before it starts', async function missingPart() {
    const {page, said} = await flashed({chip: 'ESP32-S3', flashId: FLASH_ID[8]}, {missing: ['firmware/first-esp32s3/probe.bin']});
    check(page.writes.length === 0 && /probe\.bin is not available \(HTTP 404\)/.test(said), said);
  });

  await scenario('a board that never reaches its ROM loader is told how to get there', async function unreachable() {
    const {page, said} = await flashed({chip: 'ESP32-S3', flashId: FLASH_ID[8], unreachable: true});
    check(/Hold BOOT on the board, tap RESET/.test(said) && page.writes.length === 0 && !page.port.held, said);
  });

  await scenario('a chip that answers but is not identified gets the cold-download steps, not the generic stop (WEB-39)', async function unidentified() {
    const {page, said} = await flashed({chip: 'ESP32-P4', flashId: FLASH_ID[8], unidentified: true});
    check(/could not tell which chip/.test(said) && /Wait Download/.test(said) && /Try again/.test(said) && page.writes.length === 0 && page.$('writeAgain') && !page.port.held, said);
    check(!/Keep the cable in|Hold BOOT on the board, tap RESET/.test(said), 'neither the keep-the-cable stop nor the BOOT-and-RESET card: ' + said);
    const german = await flashed({chip: 'ESP32-P4', flashId: FLASH_ID[8], unidentified: true}, {language: 'de-DE'});
    check(/nicht erkennen/.test(german.said) && /Wait Download/.test(german.said) && /Noch einmal versuchen/.test(german.said), german.said);
  });
};
