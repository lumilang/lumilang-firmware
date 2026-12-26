// @req WEB-102
// The page saves what a board holds before it writes: a crash loop's boot text, the partition table, otadata, NVS and the slots' headers,
// with no secret in the upload, and an install that goes on when a read fails (tools/test_page.js runs this).

'use strict';
const fs = require('fs');
const path = require('path');
const {fpSession, detectPage, csvTable, partsTable} = require('./pageharness');

const read = name => fs.readFileSync(path.join(__dirname, name), 'utf8');
const GOLDEN = path.join(__dirname, 'testdata', 'evidence-report.json');
const lineOf = (text = read('evidence.js')) => new Function(read('fpqueue.js') + text + '; return evidenceLine;')();
const unitOf = (text = read('evidence.js')) => new Function(read('fpqueue.js') + text + '; return {evidenceNvs, evidenceSerial, evidenceValueMayLeave, nvsContents, nvsText};')();
const sha256 = async bytes => require('crypto').createHash('sha256').update(bytes).digest('hex');

// A silent board with one region that failed: the line must read it as three read and one not, never as one list of five.
const SILENT_BOARD = {flash: {table: {entries: [1]}, nvs: {why: 'read failed at nvs'}, otadata: {entries: ['a']}, slots: [{header: 'x'}]}, serial: null};
const NVS_FAILED = ['NVS read failed at nvs'];
const plantedAbsence = () => lineOf(read('evidence.js').replace("const missing = (report.serial ? [] : ['no boot log']).concat(notes);",
  "const missing = notes.slice(); if (!report.serial) read.unshift('no boot log');"))(SILENT_BOARD, NVS_FAILED);

const GRID = csvTable('panel/partitions.csv');
const slotAt = label => GRID.rows.find(row => row.label === label);
const PLANTED = ['PLANTED-HOME-SSID', 'PLANTED-WIFI-PASSWORD', 'PLANTED-IDENT-ID', '5141a5c2d3e4f5061728394a5b6c7d8e9fa0b1c2d3e4f50617283940', 'PLANTED-URL-PASSWORD',
  'planted-user', 'PLANTED-BROKER-PASSWORD', 'PLANTED-TOKEN', 'PLANTED-SERIAL-PASSWORD', 'c0:4e:30:00:8b:00', 'C0:4E:30:00:8B:00'];

// esp_app_desc_t behind an image header and one segment header, as a slot starts.
function appHeader(version, project, elfSha) {
  const out = Buffer.alloc(0x120, 0xFF);
  out.fill(0, 0, 0x20);
  out[0] = 0xE9; out[1] = 1;
  out.writeUInt32LE(0xABCD5432, 0x20);
  out.fill(0, 0x24, 0x120);
  out.write(version, 0x30, 32, 'ascii');
  out.write(project, 0x50, 32, 'ascii');
  out.write('12:00:00', 0x70, 16, 'ascii');
  out.write('Nov 24 2026', 0x80, 16, 'ascii');
  out.write('v5.5', 0x90, 32, 'ascii');
  Buffer.from(elfSha, 'hex').copy(out, 0xB0);
  return out;
}
const ELF_SHA = 'aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899';
function otadataEntry(sequence, state) {
  const out = Buffer.alloc(32, 0xFF);
  out.writeUInt32LE(sequence, 0);
  out.writeUInt32LE(state, 24);
  out.writeUInt32LE(require('zlib').crc32(out.subarray(0, 4), 0xFFFFFFFF), 28);
  return out;
}
// The flash of a board that crash-looped after an update: ota_1 pending verify and newer, ota_0 valid and older.
function crashedFlash() {
  const flash = Buffer.alloc(slotAt('ota_1').offset + 0x200, 0xFF);
  GRID.bin.copy(flash, 0x8000);
  fs.readFileSync(path.join(__dirname, 'testdata', 'evidence-nvs.bin')).copy(flash, slotAt('nvs').offset);
  const otadata = slotAt('otadata').offset;
  flash.fill(0xFF, otadata, otadata + 0x2000);
  otadataEntry(1, 2).copy(flash, otadata);
  otadataEntry(2, 1).copy(flash, otadata + 0x1000);
  appHeader('1.4.0', 'panel', ELF_SHA).copy(flash, slotAt('ota_0').offset);
  appHeader('1.5.0-dev', 'panel', ELF_SHA.replace(/^aa/, 'bb')).copy(flash, slotAt('ota_1').offset);
  return flash;
}
const LOOP_LINES = ['ESP-ROM:esp32s3-20210327', 'rst:0x3 (RTC_SW_SYS_RST),boot:0x8 (SPI_FAST_FLASH_BOOT)', 'I (312) cpu_start: Project name:     panel',
  'I (330) wifi: STA MAC c0:4e:30:00:8b:00', 'I (331) wifi: pass=PLANTED-SERIAL-PASSWORD', 'Guru Meditation Error: Core  1 panic\'ed (LoadProhibited). Exception was unhandled.',
  'Backtrace: 0x42012345:0x3fc9a0b0 0x42001234:0x3fc9a0d0', 'ELF file SHA256: bbbbccddeeff0011', 'Rebooting...'];
const FIRST = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin'];
const evidenceRequests = page => page.requests.filter(request => request.url.endsWith('/v1/evidence-reports'));
const leaks = text => PLANTED.filter(secret => text.includes(secret));

async function crashLoopRun(rom = {}, extra = {}, loop = {lines: LOOP_LINES, every: 2500, times: 4}) {
  const page = await detectPage(Object.assign({probe: {mode: 'loop', loop}, builds: FIRST,
    rom: Object.assign({flashId: 0x1840ef, flash: crashedFlash(), mac: 'c0:4e:30:00:8b:00'}, rom)}, extra));
  await page.install('probe');
  await page.clock.advance(8000);
  return page;
}

// `crashLoopRun` and `evidenceRequests` are also what the QEMU proof drives with a real panic loop's text (the PR names the command).
module.exports = Object.assign(evidenceScenarios, {crashLoopRun, evidenceRequests, crashedFlash, FIRST});
async function evidenceScenarios({check, scenario}) {
  let loop = null;   // one crash-loop run serves the three scenarios that read it
  const crashed = async () => {
    loop = loop || await crashLoopRun();
    return {page: loop, sent: evidenceRequests(loop), report: JSON.parse(evidenceRequests(loop)[0].body)};
  };

  await scenario('a board in a crash loop is listened to for 10 s and its report carries the table, otadata, NVS and slots by the table\'s own sizes (WEB-102)', async function captured() {
    const {sent, report} = await crashed();
    check(sent.length === 1, 'one evidence report: ' + sent.length);
    check(report.schema === 'evidence/1' && /^[0-9a-f]{32}$/.test(report.id) && /^[0-9a-f]{64}$/.test(report.board), 'schema, id and board key: ' + report.board);
    check(report.board === require('crypto').createHash('sha256').update('c0:4e:30:00:8b:00').digest('hex'), 'the board key is the sha256 of the MAC, not the MAC');
    const serial = report.serial;
    check(serial.seconds >= 9.8 && serial.seconds <= 10.2, 'about 10 s of the loop: ' + serial.seconds);
    check(/Backtrace: 0x42012345/.test(serial.text) && /ELF file SHA256: bbbbccdd/.test(serial.text), 'with its backtrace and ELF line');
    check(report.flash.table.entries.some(entry => entry.label === 'nvs' && entry.offset === 0x9000), 'the table it read');
    check(report.flash.nvs.size === 0x6000 && report.flash.otadata.entries.length === 2, 'NVS and otadata sized by that table');
    check(report.flash.slots.length === 2 && report.flash.slots.every(slot => slot.header.length === 0x240), '0x120 bytes of each slot');
  });

  await scenario('every read comes before the first write, the install goes on as without evidence, and Details says what was saved (WEB-102)', async function beforeWrites() {
    const {page, sent, report} = await crashed();
    const afterFirstWrite = page.writes.order.indexOf('write');
    check(afterFirstWrite > 0 && !page.writes.order.slice(afterFirstWrite).includes('read'), 'every read came before the first write: ' + page.writes.order.join());
    check(page.writes.length === 1 && page.writes.stray.length === 0, 'the install wrote once');
    check(page.writes.reads.every(([address]) => [0x8000, 0x9000, 0xf000, 0x20000, 0x320000].includes(address)), 'only the table, NVS, otadata and the slots were read: ' + JSON.stringify(page.writes.reads));
    const details = page.$('flashLog').textContent;
    check(/evidence saved\. Read: boot log 10(\.\d)? s, table, NVS 24 KB, otadata, 2 app slots$/m.test(details), 'the Details line, what was read: ' + (details.match(/evidence[^\n]*/) || ['none'])[0]);
    check(leaks(sent[0].body).length === 0 && leaks(details).length === 0, 'no planted secret in the upload or the Details: ' + leaks(sent[0].body + details));
    const golden = Object.assign({}, report, {id: '0'.repeat(32), client: {kind: 'page', version: 'local'}});   // CI's page version is the commit's
    if (process.env.EVIDENCE_GOLDEN === 'write') fs.writeFileSync(GOLDEN, JSON.stringify(golden, null, 1) + '\n');
    check(JSON.stringify(golden) === JSON.stringify(JSON.parse(read('testdata/evidence-report.json'))), 'the report is the one tools/test_evidence_decode.py decodes (EVIDENCE_GOLDEN=write refreshes it)');
  });

  await scenario('a probe that answers, and a board that says nothing, are not listened to for longer, and send no boot log (WEB-102)', async function notListened() {
    const quiet = await detectPage({probe: {mode: 'silent'}, builds: FIRST, rom: {flashId: 0x1840ef, flash: crashedFlash()}});
    await quiet.install('probe');
    const sent = evidenceRequests(quiet);
    check(sent.length === 1 && JSON.parse(sent[0].body).serial === null && /Read: table.*Not read: no boot log/.test(quiet.$('flashLog').textContent), 'a silent board: flash read, no boot log, each said on its own: '
      + (quiet.$('flashLog').textContent.match(/evidence[^\n]*/) || ['none'])[0]);
    check(quiet.writes.length === 1, 'and written inside the 9.5 s a start already takes: ' + quiet.writes.length);
  });

  await scenario('a read that fails is noted, the rest is kept, and the install goes on (WEB-102)', async function failedRead() {
    const page = await crashLoopRun({readError: address => (address === 0x9000 ? new Error('read failed at nvs') : null)});
    const report = JSON.parse(evidenceRequests(page)[0].body);
    check(report.flash.nvs.why === 'read failed at nvs' && report.flash.otadata.entries.length === 2 && report.flash.slots.length === 2, 'NVS is noted, the rest read: ' + JSON.stringify(report.flash.nvs));
    const line = (page.$('flashLog').textContent.match(/evidence[^\n]*/) || ['none'])[0];
    check(/evidence partly saved\. Read: boot log [\d.]+ s, table, otadata, 2 app slots\. Not read: NVS read failed at nvs/.test(line), 'the line reads what was read, then what was not: ' + line);
    const planted = plantedAbsence(), asBuilt = lineOf()(SILENT_BOARD, NVS_FAILED);
    check(/Read: no boot log/.test(planted) && !/Read: no boot log/.test(asBuilt), 'mutation: an absence put back at the head of what was read is caught: ' + planted);
    check(page.writes.length === 1, 'the install wrote');
    const unreadable = await crashLoopRun({table: new Error('no stub')});
    const noTable = JSON.parse(evidenceRequests(unreadable)[0].body);
    check(!noTable.flash.nvs && noTable.flash.slots.length === 0 && noTable.serial && unreadable.writes.length === 1, 'no table: nothing sized from constants, the boot log kept, the install went on');
  });

  await scenario('a service that refuses or does not answer is noted in Details and the install goes on; sharing off sends nothing (WEB-102)', async function serviceDown() {
    const refused = await crashLoopRun({}, {service: async (url, init) => (url.endsWith('/v1/evidence-reports') ? {status: 503, body: {}} : fpSession.service()(url, init))});
    check(/not uploaded/.test(refused.$('flashLog').textContent) && refused.writes.length === 1, 'no service: said, and installed');
    const off = await detectPage({probe: {mode: 'loop', loop: {lines: LOOP_LINES, every: 2500, times: 4}}, builds: FIRST, rom: {flashId: 0x1840ef, flash: crashedFlash()}});
    off.$('shareOff').checked = true;
    await off.install('probe');
    await off.clock.advance(8000);
    check(evidenceRequests(off).length === 0 && /sharing is switched off/.test(off.$('flashLog').textContent) && off.writes.length === 1, 'sharing off: nothing sent, said, installed');
  });

  const nvsPartition = () => fs.readFileSync(path.join(__dirname, 'testdata', 'evidence-nvs.bin'));

  await scenario('NVS is parsed on the page and no secret value is uploaded, whatever the entry holds (WEB-102)', async function secrets() {
    const rows = await unitOf().evidenceNvs(nvsPartition(), sha256);
    const find = (namespace, key) => rows.find(row => row.namespace === namespace && row.key === key);
    check(rows.length === 20 && leaks(JSON.stringify(rows)).length === 0, 'every key listed, no planted secret in them: ' + rows.length + ' ' + leaks(JSON.stringify(rows)));
    for (const [namespace, key] of [['wifi', 'ssid'], ['wifi', 'pass'], ['ident', 'key'], ['ident', 'id'], ['ota', 'url'], ['broker', 'mqtt_pass'], ['broker', 'token'], ['broker', 'host']]) {
      const row = find(namespace, key);
      check(row && row.dropped === true && !('value' in row) && /^[0-9a-f]{8}$/.test(row.hash) && row.type, namespace + '/' + key + ' is dropped and keeps type, hash: ' + JSON.stringify(row));
    }
    check(find('wifi', 'pass').length === 'PLANTED-WIFI-PASSWORD'.length + 1 && find('ident', 'key').length === 28, 'string length (with its NUL) and blob length are kept');
    check(find('ident', 'key').type === 'blob' && find('wifi', 'pass').type === 'string', 'and their types');
  });

  await scenario('the panel\'s own settings and counters are kept, the boot log loses its credential line and its address, and a mutation that leaks is caught (WEB-102)', async function kept() {
    const unit = unitOf(), rows = await unit.evidenceNvs(nvsPartition(), sha256);
    const value = (namespace, key) => rows.find(row => row.namespace === namespace && row.key === key).value;
    check(value('panelcfg', 'id') === 'esp32-4848s040c' && value('panelcfg', 'w') === '480' && value('panelcfg', 'cfg') === '0a0b0c0d0e0f10111213141516171819', 'panelcfg');
    check(value('setuprvt', 'src') === 'hang' && value('setuprvt', 'pend') === '1' && value('ota', 'tried') === '0.9.9' && value('ota', 'floor') === '-5' && value('broker', 'retries') === '4', 'setuprvt, ota and a counter');
    const leaky = unitOf(read('evidence.js').replace('function evidenceValueMayLeave(namespace, key, type, text) {', 'function evidenceValueMayLeave(namespace, key, type, text) {\n  return true;'));
    const leaked = JSON.stringify(await leaky.evidenceNvs(nvsPartition(), sha256));
    check(leaks(leaked).length >= 5, 'mutation: a page that keeps every value is caught by the same search: ' + leaks(leaked).length);
    check(unit.nvsText(new Uint8Array(600000).fill(65)).length === 600000, 'a blob of 600,000 bytes is read as text without overflowing the stack');
    const serial = unit.evidenceSerial({lines: LOOP_LINES, seconds: 10}, []);
    check(!/PLANTED|c0:4e/i.test(serial.text) && serial.dropped === 1 && /Backtrace/.test(serial.text), 'the boot log drops the credential line and masks the address: dropped ' + serial.dropped);
  });

  await networkScenario({check, scenario});
};

// The lines panel_wifi.c and the Wi-Fi driver print, and one that names the network NVS holds after no word the page knows.
async function networkScenario({check, scenario}) {
  const NETWORK_LINES = ['I (312) cpu_start: Project name:     panel', 'I (400) wifi: credentials stored for Nachbar Netz - restarting', 'I (500) wifi: joining Nachbar Netz',
    '\u001b[0;32mI (900) wifi:connected with Nachbar Netz, aid = 1, channel 6, BW20\u001b[0m', 'I (990) wifi: joined Nachbar Netz as 192.168.178.23',
    'I (995) esp_netif_handlers: sta ip: 192.168.178.23, mask: 255.255.255.0, gw: 192.168.178.1', 'W (999) app: lost PLANTED-HOME-SSID', 'I (999) wifi: no credentials stored - join "panel-setup-8B00" and open http://192.168.4.1',
    'Backtrace: 0x42012345:0x3fc9a0b0'];
  await scenario('the boot log leaves with no IP address and no network name, whoever printed it (WEB-102)', async function network() {
    const page = await crashLoopRun({}, {}, {lines: NETWORK_LINES, every: 2500, times: 4});
    const serial = JSON.parse(evidenceRequests(page)[0].body).serial;
    const left = ['Nachbar', 'PLANTED-HOME-SSID', '192.168', '255.255', 'panel-setup-8B00'].filter(word => serial.text.includes(word));
    check(left.length === 0, 'none of them left: ' + left + ' in ' + serial.text.slice(0, 600));
    check(/Project name:     panel/.test(serial.text) && /joined redacted/.test(serial.text) && /Backtrace: 0x42012345/.test(serial.text) && serial.dropped === 0, 'and the rest of each line stays: ' + serial.dropped);
  });
}
