// @req WEB-4
// @req WEB-24
// @req OTA-1
// The update path writes only an application slot and otadata, and refuses what it cannot keep the board's settings safe by;
// the Install button and the probe alone are the only writes that replace them (tools/test_page.js runs this).

'use strict';
const fs = require('fs');
const path = require('path');
const {loadSettled, csvTable, partsTable, MERGED_BUILDS, wiped} = require('./pageharness');

const FLASH_16 = 0x1840ef;
const NVS = {offset: 0x9000, size: 0x6000};
const TABLES = fs.readdirSync(path.join(__dirname, '..', 'panel')).filter(name => /^partitions.*\.csv$/.test(name)).map(name => 'panel/' + name);
// What the board must keep: NVS and every data partition but otadata and phy_init, as the table says.
const kept = rows => rows.filter(row => row.type === 1 && row.subtype > 1).concat([NVS]);
const overlaps = (file, range) => file.address < range.offset + range.size && range.offset < file.address + file.data.length;

const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
const evidenceSource = fs.readFileSync(path.join(__dirname, 'evidence.js'), 'utf8');
const unit = text => new Function(evidenceSource + text.slice(text.indexOf('const NVS_RANGE'), text.indexOf('// One ROM-loader session')) + '; return {updateWrites, boardPartitions, sameLayout};')();
const {updateWrites, boardPartitions, sameLayout} = unit(source);
const inFlash = csv => Uint8Array.from(Buffer.concat([partsTable(csv), Buffer.alloc(0xC00, 0xFF)]).subarray(0, 0xC00));   // the 0xC00 bytes a read returns
const OLD_TABLE = 'panel/partitions.esp32-4mb.csv', CHAIN_TABLE = 'panel/partitions.chain-4mb.csv';
const OLD_BUILD = {name: 'panel-esp32s3', csv: OLD_TABLE}, CHAIN_BUILD = {name: 'panel-esp32s3', csv: CHAIN_TABLE};
const ESP32S3_TABLE = 'panel/partitions.csv', ESP32P4_TABLE = 'panel/partitions.esp32p4.csv';   // the P4 moved off the S3's table, so a board on one is not the other's
const ESP32S3_BUILD = {name: 'panel-esp32s3', csv: ESP32S3_TABLE}, ESP32P4_BUILD = {name: 'panel-esp32s3', csv: ESP32P4_TABLE};
const say = key => key;

function pick(page, id) {
  const button = page.$('boardList').querySelectorAll('[data-pick]').find(x => x.dataset.pick === id);
  button.click();
}
async function update(builds, which = 'panel') {
  const page = await loadSettled({probe: {mode: 'silent'}, builds, rom: {flashId: FLASH_16}});
  pick(page, 'esp32-4848s040c');
  const written = await page.install(which);
  return {page, written};
}

module.exports = async function updateScenarios({check, scenario}) {
  await scenario('an update writes the application slot and otadata and nothing else, for every partition table the panel has (WEB-4)', async function perTable() {
    for (const csv of TABLES) {
      const grid = csvTable(csv);
      const {written} = await update([{name: 'panel-esp32s3', csv}, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin']);
      const want = [grid.otadata, grid.app].filter(address => address !== undefined).sort((earlier, later) => earlier - later);
      check(written && written.eraseAll === false && written.addresses.join() === want.join(), csv + ' writes ' + (written && written.addresses.map(address => address.toString(16))) + ', not erasing');
      const files = [...written.files].map(([address, data]) => ({address, data}));
      check(!files.some(file => kept(grid.rows).some(range => overlaps(file, range))), csv + ': no write touches NVS, storage or pluginstore');
    }
  });

  await scenario('whatever size the parts are, no table lets an update write over what the board keeps, and a merged image is refused', async function worstCase() {
    for (const csv of TABLES) {
      const {rows} = csvTable(csv), image = (address, size) => ({address, data: {length: size}});
      const slots = rows.filter(row => row.type === 0 || (row.type === 1 && row.subtype === 0));
      const full = [image(0, 0x8000), image(0x8000, 0x1000), ...slots.map(row => image(row.offset, row.size))];
      const verdict = updateWrites(full, rows, say);
      check(verdict.files && verdict.files.length === slots.length && !verdict.files.some(file => kept(rows).some(range => overlaps(file, range))),
            csv + ': only the slots survive, at full size');
      const end = Math.max(...rows.filter(row => row.type === 0).map(row => row.offset + row.size));
      check(updateWrites([image(0, end)], rows, say).why === 'flash.update.overlap', csv + ': one image from 0x0 is refused');
      check(updateWrites([image(0xa000, 16)], rows, say).why === 'flash.update.overlap', csv + ': a write inside NVS is refused');
      check(updateWrites([image(0xa000, 16)], [], say).why === 'flash.update.merged', csv + ': no table, no write');
    }
  });

  await scenario('an update of a build published as one merged image is refused with a reason and writes nothing', async function merged() {
    const {page, written} = await update(MERGED_BUILDS);
    check(!written && page.writes.length === 0, 'no write reached the flasher');
    check(/Nothing was written/.test(page.$('banner').innerHTML) && /one merged image, which would replace the board’s settings/.test(page.$('banner').innerHTML), page.$('banner').innerHTML);
  });

  await scenario('Install is the write that erases: every data partition, then the parts and the new NVS, and its button says so (WEB-39)', async function install() {
    const {page, written} = await update([{name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin'], 'new');   // no probe build: nothing tests the board first
    check(wiped(written) && written.addresses.includes(0x9000), 'erased, and NVS written: ' + (written && written.eraseAll));
    check(/Replaces everything on the board, its settings too/.test(page.$('installHint').textContent) &&
          /Keeps the board’s settings/.test(page.$('updateHint').textContent), 'each button says what it does to the settings');
    check(page.html.includes('class="btn" id="updateGo"') && page.html.includes('class="btn ghost" id="installGo"'), 'Update is the primary and the erasing Install the secondary button (WEB-82, WEB-108)');
  });

  await scenario('an update reads the board’s table and writes when it matches the build’s, for every partition table the panel has', async function sameTable() {
    for (const csv of TABLES) {
      const {page, written} = await update([{name: 'panel-esp32s3', csv}, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin']);
      check(written && page.writes.reads.filter(([address]) => address === 0x8000).length === 1, csv + ': the table was read once, then the update written');
    }
  });

  await scenario('a board whose table differs from the build’s, either way, or cannot be read, gets the card and nothing is written', async function differs() {
    const cases = [['old board, chain build', {table: partsTable(OLD_TABLE), builds: CHAIN_BUILD}, 'different'], ['chain board, old build', {table: partsTable(CHAIN_TABLE), builds: OLD_BUILD}, 'different'],
      ['P4 board on partitions.csv, P4 build', {table: partsTable(ESP32S3_TABLE), builds: ESP32P4_BUILD}, 'different'], ['P4 board on its own table, partitions.csv build', {table: partsTable(ESP32P4_TABLE), builds: ESP32S3_BUILD}, 'different'],
      ['unreadable table', {table: new Error('read failed'), builds: OLD_BUILD}, 'unreadable'], ['erased flash', {table: Buffer.alloc(0), builds: OLD_BUILD}, 'unreadable'],
      ['garbage', {table: Buffer.alloc(0xC00, 0x5A), builds: OLD_BUILD}, 'unreadable']];
    for (const [name, {table, builds}, kind] of cases) {
      for (const [language, say] of [['en-US', {head: kind === 'different' ? 'different flash layout' : 'could not be read', erase: 'Replaces everything on the board, its settings too', go: 'Install with this software’s layout', cancel: 'Cancel'}],
                                 ['de-DE', {head: kind === 'different' ? 'anderes Flash-Layout' : 'konnte nicht gelesen werden', erase: 'Ersetzt alles auf dem Board, auch seine Einstellungen', go: 'Mit dem Layout dieser Software installieren', cancel: 'Abbrechen'}]]) {
        const page = await loadSettled({probe: {mode: 'silent'}, lang: language, builds: [builds, 'probe-esp32s3.bin', 'panel-ota-esp32s3.bin'], rom: {flashId: FLASH_16, table}});
        pick(page, 'esp32-4848s040c');
        const written = await page.install('panel'), html = page.$('banner').innerHTML;
        check(!written && page.writes.length === 0 && !page.writes.calls.some(call => /write|erase/i.test(call)), name + ' ' + language + ': nothing written or erased');
        check(html.includes(say.head) && html.includes(say.erase) && html.includes('id="layoutInstall">' + say.go + '<') && html.includes('id="layoutCancel">' + say.cancel + '<'),
              name + ' ' + language + ': the card names the layout, what the install erases, and both buttons: ' + html.slice(-500));
        if (language === 'en-US' && name === 'old board, chain build') {
          page.$('layoutCancel').click();
          check(page.$('banner').hidden && page.writes.length === 0, 'Cancel closes the card and writes nothing');
        }
      }
    }
  });

  await scenario('Install with this software’s layout is the full install: its data partitions blanked, the parts and the new NVS written (WEB-39)', async function layoutInstall() {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: [CHAIN_BUILD, 'panel-ota-esp32s3.bin'], rom: {flashId: FLASH_16, table: partsTable(OLD_TABLE)}});   // no probe build: nothing tests the board first
    pick(page, 'esp32-4848s040c');
    await page.install('panel');
    page.$('layoutInstall').click();
    await page.clock.advance(5000);
    check(page.writes.length === 1 && wiped(page.writes[0]) && page.writes[0].addresses.includes(0x9000), 'erased, and NVS written: ' + JSON.stringify(page.writes.map(write => write.addresses)));
  });

  await scenario('the table parser reads MD5-ended and erased-ended tables and rejects the rest', async function parser() {
    const published = boardPartitions(inFlash(null)), old = boardPartitions(inFlash(OLD_TABLE));
    check(published && published.length >= 3 && published.every(entry => Number.isInteger(entry.offset) && entry.size > 0), 'the published table reads');
    check(old.length === 6 && old.find(entry => entry.type === 1 && entry.subtype === 2).offset === 0x9000, 'a table ended by erased flash reads: ' + JSON.stringify(old));
    const full = new Uint8Array(0xC00);
    for (let at = 0; at < full.length; at += 32) full.set(inFlash(OLD_TABLE).subarray(0, 32), at);
    for (const [name, bytes] of [['empty', new Uint8Array(0)], ['all erased', new Uint8Array(0xC00).fill(0xFF)], ['bad magic', Uint8Array.from(inFlash(OLD_TABLE), (byte, index) => (index === 0 ? 0 : byte))], ['no end', full]])
      check(boardPartitions(bytes) === null, name + ' is refused');
    check(sameLayout(old, boardPartitions(inFlash(OLD_TABLE))) && !sameLayout(old, boardPartitions(inFlash(CHAIN_TABLE))) && !sameLayout(null, old), 'the same table matches, another does not, nothing does not');
  });

  await scenario('mutation: skipping the comparison lets a different table through, so the scenarios above would fail', async function mutation() {
    const mutated = unit(source.replace('layoutKey(board) === layoutKey(build)', 'true'));
    const read = csv => boardPartitions(inFlash(csv));
    check(!sameLayout(read(OLD_TABLE), read(CHAIN_TABLE)), 'the real comparison refuses old against chain');
    check(mutated.sameLayout(read(OLD_TABLE), read(CHAIN_TABLE)), 'and the mutant accepts it');
  });
};
