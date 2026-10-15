// @req WEB-4
// @req WEB-24
// The update path writes only an application slot and otadata, and refuses what it cannot keep the board's settings safe by;
// the Install button and the probe alone are the only writes that replace them (tools/test_page.js runs this).

'use strict';
const fs = require('fs');
const path = require('path');
const {loadSettled, csvTable, MERGED_BUILDS} = require('./pageharness');

const FLASH_16 = 0x1840ef;
const NVS = {offset: 0x9000, size: 0x6000};
const TABLES = fs.readdirSync(path.join(__dirname, '..', 'panel')).filter(name => /^partitions.*\.csv$/.test(name)).map(name => 'panel/' + name);
// What the board must keep: NVS and every data partition but otadata and phy_init, as the table says.
const kept = rows => rows.filter(row => row.type === 1 && row.subtype > 1).concat([NVS]);
const overlaps = (file, range) => file.address < range.offset + range.size && range.offset < file.address + file.data.length;

const source = fs.readFileSync(path.join(__dirname, 'fpflow.js'), 'utf8');
const updateWrites = new Function(source.slice(source.indexOf('const NVS_RANGE'), source.indexOf('// One ROM-loader session')) + '; return updateWrites;')();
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

  await scenario('Install is the write that erases: the whole chip, then the parts and the new NVS, and its button says so', async function install() {
    const {page, written} = await update([{name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin'], 'new');   // no probe build: nothing tests the board first
    check(written && written.eraseAll === true && written.addresses.includes(0x9000), 'erased, and NVS written: ' + (written && written.eraseAll));
    check(/Replaces everything on the board, including its settings/.test(page.$('installHint').textContent) &&
          /Keeps the board’s settings/.test(page.$('updateHint').textContent), 'each button says what it does to the settings');
    check(page.$('updateGo').className === page.$('installGo').className, 'and the two buttons carry the same weight');
  });
};
