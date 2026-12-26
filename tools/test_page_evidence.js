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
const unitOf = (text = read('evidence.js')) => new Function('require', read('fpqueue.js') + text + '; return {evidenceNvs, evidenceSerial, nvsContents, nvsText};')(require);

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
const BOARDS = ['esp32-4848s040c'];
// Everything a report could give away about the planted values: the value in any form, or a hash of it cut to any length from four bytes.
const HELD = [['PLANTED-HOME-SSID'], ['PLANTED-WIFI-PASSWORD'], ['PLANTED-IDENT-ID'], ['PLANTED-BROKER-PASSWORD'], ['PLANTED-TOKEN'], ['c0:4e:30:00:8b:00'], ['C0:4E:30:00:8B:00'], ['c04e30008b00'], ['C04E30008B00'],
  [Buffer.from('c04e30008b00', 'hex')], ['broker.example.test'], [Buffer.from('5141a5c2d3e4f5061728394a5b6c7d8e9fa0b1c2d3e4f50617283940', 'hex')]].map(([value]) => Buffer.from(value));
function derivedFrom(text) {
  const found = [];
  for (const value of HELD) {
    for (const bytes of [value, Buffer.concat([value, Buffer.alloc(1)])]) {
      const forms = [bytes.toString('latin1'), bytes.toString('hex'), bytes.toString('base64').replace(/=+$/, ''), encodeURIComponent(bytes.toString('latin1'))]
        .concat(['sha256', 'sha1', 'md5'].flatMap(name => { const hash = require('crypto').createHash(name).update(bytes).digest(); return [hash.toString('hex').slice(0, 8), hash.toString('base64').slice(0, 6)]; }))
        .concat([(require('zlib').crc32(bytes) >>> 0).toString(16).padStart(8, '0')]);
      for (const form of forms) if (text.toLowerCase().includes(form.toLowerCase())) found.push(value.toString('latin1') + ' as ' + form);
    }
  }
  return found.concat(/"(length|hash|board)":/.test(text) ? ['a field of a length, a hash or a board'] : []);
}
const MUTATIONS = [
  ['a page that sends every value', '  if (EVIDENCE_ID_KEYS[namespace] === key)', '  return text;\n  if (EVIDENCE_ID_KEYS[namespace] === key)'],
  ['a hash beside the name', "{dropped: true} : {value}", "{dropped: true, sum: require('crypto').createHash('sha256').update(String(text)).digest('hex').slice(0, 8)} : {value}"],
  ['a length beside the name', "{dropped: true} : {value}", "{dropped: true, length: String(text).length} : {value}"]];
// An NVS partition that holds the panel's settings as its one blob (DEV-46): [name, kind, value] a record.
function settingsPartition(records, namespace = 'panelcfg') {
  const body = Buffer.concat(records.map(([name, kind, value]) => {
    const bytes = kind === 6 ? Buffer.concat([Buffer.from([value.length]), Buffer.from(value)]) : Buffer.from(Array.from({length: kind}, (_, at) => (value >> (8 * at)) & 255));
    return Buffer.concat([Buffer.from([name.length << 4 | kind]), Buffer.from(name), bytes]);
  }));
  const blob = Buffer.concat([Buffer.from([1, 0, 0, 0, 0, 0, 0]), body]), span = 1 + Math.ceil(blob.length / 32), page = Buffer.alloc(4096, 0xFF);
  page.writeUInt32LE(0xFFFFFFFE, 0); page.writeUInt32LE(0, 4);
  const entry = (index, owner, type, size, key, data) => {
    const at = 64 + index * 32;
    page.fill(0, at, at + 32);
    page[at] = owner; page[at + 1] = type; page[at + 2] = size; page[at + 3] = 0xFF;
    page.write(key, at + 8, 'latin1');
    data.copy(page, at + 24);
    for (let covered = index; covered < index + size; covered++) page[32 + (covered >> 2)] &= ~(1 << ((covered & 3) * 2));
  };
  entry(0, 0, 0x01, 1, namespace, Buffer.from([1]));
  entry(1, 1, 0x41, span, 'config', Buffer.from([blob.length & 255, blob.length >> 8]));
  blob.copy(page, 64 + 2 * 32);
  return page;
}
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

// What of the stored values and of the boot log leaves the page.
async function valueScenarios({check, scenario, crashed}) {
  const nvsPartition = () => fs.readFileSync(path.join(__dirname, 'testdata', 'evidence-nvs.bin'));

  await scenario('NVS is parsed on the page: of a value that may not leave the report holds the key\'s name and type and nothing made from it (WEB-102)', async function secrets() {
    const rows = unitOf().evidenceNvs(nvsPartition(), BOARDS);
    const find = (namespace, key) => rows.find(row => row.namespace === namespace && row.key === key);
    check(rows.length === 20 && leaks(JSON.stringify(rows)).length === 0, 'every key listed, no planted secret in them: ' + rows.length + ' ' + leaks(JSON.stringify(rows)));
    for (const [namespace, key] of [['wifi', 'ssid'], ['wifi', 'pass'], ['ident', 'key'], ['ident', 'id'], ['ota', 'url'], ['broker', 'mqtt_pass'], ['broker', 'token'], ['broker', 'host'], ['broker', 'retries'], ['panelcfg', 'cfg']]) {
      check(Object.keys(find(namespace, key)).join() === 'namespace,key,type,dropped', namespace + '/' + key + ': name and type alone: ' + JSON.stringify(find(namespace, key)));
    }
  });

  await scenario('what is sent for a board that holds a network, its password and a broker login has none of them, in no form (WEB-102)', async function sentBytes() {
    const {sent} = await crashed();
    const found = derivedFrom(sent[0].body);
    check(found.length === 0, 'the bytes sent hold no value, no hash of one and no length: ' + found.join(' | '));
    for (const [what, from, to] of MUTATIONS) {
      check(read('evidence.js').includes(from), what + ': the line the mutation changes is there');
      const rows = await Promise.all(unitOf(read('evidence.js').replace(from, to)).evidenceNvs(nvsPartition(), BOARDS));
      check(derivedFrom(JSON.stringify(rows)).length > 0, 'mutation: ' + what + ' is found');
    }
  });

  await scenario('the panel\'s own settings and counters are kept, from single keys and from its one blob, and a board\'s id only when the page lists it (WEB-102)', async function kept() {
    const unit = unitOf(), rows = unit.evidenceNvs(nvsPartition(), BOARDS);
    const value = (namespace, key) => rows.find(row => row.namespace === namespace && row.key === key).value;
    check(value('panelcfg', 'id') === 'esp32-4848s040c' && value('panelcfg', 'w') === '480' && value('panelprev', 'id') === undefined, 'panelcfg, and an id no board has stays here');
    check(value('setuprvt', 'src') === 'hang' && value('setuprvt', 'pend') === '1' && value('ota', 'tried') === '0.9.9' && value('ota', 'floor') === '-5', 'setuprvt and ota');
    const records = unit.evidenceNvs(settingsPartition([['id', 6, 'annas-lamp'], ['w', 2, 480], ['x', 1, -3], ['rst', 0, 0], ['ctrl', 6, 'st7796'], ['note', 6, 'Anna']]), BOARDS);
    check(JSON.stringify(records.map(row => [row.key, row.value])) === JSON.stringify([['id', undefined], ['w', '480'], ['x', '-3'], ['?', undefined], ['ctrl', 'st7796'], ['?', undefined]]), 'the blob, record by record: ' + JSON.stringify(records));
    check(unit.evidenceNvs(settingsPartition([]).fill(0xEE, 32 * 5, 32 * 5 + 4), BOARDS).every(row => row.dropped), 'a blob that does not read is not sent');
    const words = unit.evidenceNvs(settingsPartition([['ctrl', 6, 'Anna Smith 12 Maple Lane'], ['part', 6, '192.168.1.5'], ['out', 6, 'hunter2'], ['pwr', 6, '43:1;44:0'], ['src', 6, 'page']]), BOARDS);
    const versions = ['0.1.1+7c0eacd6.4dfa0c7', '0.1.1+7c0eacd6.dev', '2.4'], real = unit.evidenceNvs(settingsPartition(versions.concat('pcf85063:touch:0x51:-', 'EK9716BD3+EK73002ACGB', 'GC9A01').map(text => ['part', 6, text])), BOARDS);
    check(real.every(row => row.value), 'real versions, parts and controllers do: ' + JSON.stringify(real));
    check(unit.evidenceNvs(settingsPartition(['5ccf7f001122', '01701234567', '0170.1234567', '192,168,1,5', '192:168:1:5', '12:34:56:78:90:12', 'st1234annaspassword'].map(text => ['part', 6, text])), BOARDS).every(row => row.dropped), 'an address, a telephone number and a chip\u2019s name with more behind it do not');
    check(words.map(row => row.value || '').join() === ',,,43:1;44:0,page', 'a text leaves only in a form no person\u2019s words have: ' + JSON.stringify(words));
    const names = unit.evidenceNvs(settingsPartition([['w', 2, 480]], 'MapleLaneNet'), BOARDS);
    check(names.length === 1 && names[0].namespace === '?' && names[0].dropped, 'a name no firmware we know gives is not given: ' + JSON.stringify(names));
    check(unit.nvsText(new Uint8Array(600000).fill(65)).length === 600000, 'a blob of 600,000 bytes is read as text without overflowing the stack');
  });

  await scenario('a slot that cannot be read is not taken for one of ours: what the log says in words stays here (WEB-102)', async function slotUnread() {
    const loop = {lines: ['I (5) disp: Hello Anna', 'Rebooting...'], every: 2500, times: 4};
    const textOf = async rom => JSON.parse(evidenceRequests(await crashLoopRun(rom, {}, loop))[0].body).serial.text;
    check((await textOf({})).includes('disp: Hello Anna'), 'every slot read and ours: a hardware line stays whole');
    check(!(await textOf({readError: address => (address === 0x320000 ? new Error('no answer') : null)})).includes('Anna'), 'one unread: it does not');
    check(!(await textOf({readError: address => (address === 0x9000 ? new Error('no answer') : null)})).includes('Anna'), 'NVS unread: it does not, for a typed board name could stand in it');
  });

  await scenario('of the boot log leave the lines of the ROM, the bootloader and a crash; of what a firmware says, who and when (WEB-102)', async function bootLines() {
    const unit = unitOf(), of = (lines, own, secrets = []) => (unit.evidenceSerial({lines, seconds: 10}, secrets, own) || {}).text.split('\n');
    const crashed = ['ESP-ROM:esp32s3-20210327', 'rst:0x3 (RTC_SW_SYS_RST),boot:0x8 (SPI_FAST_FLASH_BOOT)', 'load:0x3fce2820,len:0x1188', 'I (24) boot: ESP-IDF v5.5 2nd stage bootloader', 'E (30) esp_image: invalid segment length 0xffffffff',
      'Guru Meditation Error: Core  1 panic\'ed (LoadProhibited). Exception was unhandled.', 'PC      : 0x42012345  PS      : 0x00060030  A1      : 0x3fc9a0b0', 'EXCVADDR: 0x00000004  LBEG    : 0x400014fd', 'Backtrace: 0x42012345:0x3fc9a0b0 0x40212345:0x3ffb5e50', 'abort() was called at PC 0x42012345 on core 0',
      'Rebooting...'];
    const whole = crashed.concat('assert failed: draw main.c:12 (x > 0)', 'ELF file SHA256: bbbbccddeeff0011');
    check(of(crashed, false).join('\n') === crashed.join('\n'), 'whole: ' + of(crashed, false).join('\n'));
    check(of(whole, true).join('\n') === whole.join('\n') && of(whole, false).length === crashed.length, 'of an image of ours also what quotes its source');
    check(of(['W (12) crash: fault: {"reset":4,"fault":{"pc":"0x42"}}', 'E (13) disp: no answer'], true).join('|') === 'W (12) crash: fault: {"reset":4,"fault":{"pc":"0x42"}}|E (13) disp: no answer', 'the panel\'s own crash record and hardware lines');
    const said = ['Hello Anna', 'I (5) main: Anna\'s lamp is ready', '[I][app:100]: ESPHome on annas-lamp', 'I (7) cpu_start: Project name:     annas-lamp', '\u001b[0;32mI (8) mqtt: anna@broker.example.org\u001b[0m', 'E (9) disp: Anna',
      '3fc9a0b0: 0x616e6e61 0x00000000', 'A2      : 0x616e6e61  A3      : 0x00000001', 'S0/FP   : 0x616e6e61  S1      : 0x00000000', 'assert failed: draw /home/anna/lamp/main.c:12 (x)', 'I (9) boot: Anna',
      'mode: Anna sleeps', 'entry Anna 14:02', 'Build: annas-lamp', 'T1 : Anna room', 'file: "/spiffs/anna.jpg"', 'I (9) psram: host annas-nas.local', 'I (3) AnnasLamp: up', 'I (3) wifi_pass: ok', 'CORRUPT HEAP: Bad tail at 0x3ffb1234. Expected 0xbaad5678 got 0x616e6e61',
      'MEPC    : 0x42012345  RA      : 0x616e6e61', 'EXCVADDR: 0x616e6e61  LBEG    : 0x400014fd', 'Backtrace: 0x42012345:0x3fc9a0b0 0x616e6e61:0x3fc9a0d0 |<-CORRUPTED',
      'abort() was called at PC 0x616e6e61 on core 0', 'I (9) boot: image at 0x20000 has invalid magic byte for Anna', 'Anna : 0x00000001', 'anna2pw: 0x00'];
    const left = of(said, false, ['Anna']).join('\n');
    check(!/anna|616e6e61|broker/i.test(left) && /^I \(5\) main: redacted$/m.test(left) && /^I \(8\) mqtt: redacted$/m.test(left) && /^I \(3\) \?: redacted$/m.test(left) && /^MEPC {4}: 0x42012345 {2}RA {6}: redacted$/m.test(left), 'nothing anybody typed: ' + left);
  });
}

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
    check(/^I \(990\) wifi: redacted$/m.test(serial.text) && /Backtrace: 0x42012345/.test(serial.text) && serial.dropped === 0, 'and who spoke when stays: ' + serial.dropped);
  });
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
    check(report.schema === 'evidence/2' && /^[0-9a-f]{32}$/.test(report.id) && Object.keys(report).sort().join() === 'chip,client,flash,id,read_seconds,schema,serial', 'schema, the report\u2019s own id, and no name of the board: ' + Object.keys(report));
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
    const golden = Object.assign({}, report, {id: '0'.repeat(32), client: {version: 'local'}});   // CI's page version is the commit's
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

  await valueScenarios({check, scenario, crashed});
  await networkScenario({check, scenario});
}
