// @req WEB-102
// @req WEB-4
// What a board holds before the page writes to it: partition table, otadata, NVS and the app slots' headers, read through the ROM
// loader; NVS is parsed here and every secret value dropped before the report leaves. Inlined into FLOW_JS at __EVIDENCE_JS__
// after fpqueue.js, whose credential pattern it shares; tools/test_page_evidence.js loads both.

// The board's own partition table, 0xC00 bytes at 0x8000 (entries of 32 bytes, then an MD5 entry or erased flash); null for anything else,
// so a board whose table cannot be read is treated as one that differs.
const TABLE_AT = 0x8000, TABLE_BYTES = 0xC00;
function boardPartitions(bytes) {
  if (!bytes || bytes.length < 32) return null;
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength), entries = [];
  for (let at = 0; at + 32 <= bytes.length; at += 32) {
    const magic = view.getUint16(at, true);
    if (magic === 0xEBEB || bytes.subarray(at, at + 32).every(byte => byte === 0xFF)) return entries.length ? entries : null;
    if (magic !== 0x50AA) return null;
    const label = String.fromCharCode(...bytes.subarray(at + 12, at + 28).filter(byte => byte > 0 && byte < 0x7F));
    entries.push({type: bytes[at + 2], subtype: bytes[at + 3], offset: view.getUint32(at + 4, true), size: view.getUint32(at + 8, true), label});
  }
  return null;
}

const EVIDENCE_PARTITION_APP = 0, EVIDENCE_PARTITION_DATA = 1, EVIDENCE_SUBTYPE_OTA = 0, EVIDENCE_SUBTYPE_NVS = 2;
// esp_app_desc_t ends at 0x20 + 256: magic, versions, project name, build time and date, IDF version, the ELF's sha256.
const EVIDENCE_HEADER_BYTES = 0x120, EVIDENCE_NVS_MAX = 1048576, EVIDENCE_SECTOR = 4096;
const EVIDENCE_SERIAL_MAX = 98304, EVIDENCE_READ_MS = 30000, EVIDENCE_SERIAL_BAUD = 115200;
// @req WEB-110 - a hidden tab's timers wake about once a second, and esptool-js measures its own read deadline on the wall
// clock while polling through one, so it gives up with the board's answer already in its buffer. Hidden time is not time this
// page could use: the first region broken that way waits this long for the tab to come back and is then read again. One wait
// serves the whole pass, so a person who does not come back holds the install up once rather than once a region.
const EVIDENCE_SHOWN_WAIT_MS = 30000, TAB_HIDDEN_SLACK_MS = 250, EVIDENCE_WALL_MS = 90000;
const tabClock = flasher => ({wall: flasher.now(), shown: flasher.visibleMs()});
// Whether the tab was hidden while that ran: hidden time passes on the wall clock and not on the shown one.
const tabWasHidden = (flasher, since) => (flasher.now() - since.wall) - (flasher.visibleMs() - since.shown) > TAB_HIDDEN_SLACK_MS;

const NVS_INTEGER_WIDTH = {0x01: 1, 0x11: 1, 0x02: 2, 0x12: 2, 0x04: 4, 0x14: 4, 0x08: 8, 0x18: 8};
const NVS_TYPE_NAMES = {0x01: 'u8', 0x11: 'i8', 0x02: 'u16', 0x12: 'i16', 0x04: 'u32', 0x14: 'i32', 0x08: 'u64', 0x18: 'i64', 0x21: 'string', 0x41: 'blob', 0x48: 'blob'};
const nvsText = bytes => new TextDecoder('latin1').decode(bytes.filter(byte => byte !== 0));   // never spread a blob into arguments: a long one overflows the stack

// Every live entry of an NVS partition, the newest page's last. A page that is not ACTIVE, FULL or FREEING is skipped, and so is an entry
// whose state is not "written"; a string or blob reads the entries its span covers after it.
function nvsContents(bytes) {
  const names = new Map(), latest = new Map(), chunks = new Map(), pages = [];
  for (let page = 0; page + EVIDENCE_SECTOR <= bytes.length; page += EVIDENCE_SECTOR) {
    const view = new DataView(bytes.buffer, bytes.byteOffset + page, EVIDENCE_SECTOR), state = view.getUint32(0, true);
    if (state === 0xFFFFFFFE || state === 0xFFFFFFFC || state === 0xFFFFFFF8) pages.push({page, sequence: view.getUint32(4, true)});
  }
  pages.sort((earlier, later) => earlier.sequence - later.sequence);
  for (const {page} of pages) {
    const sector = bytes.subarray(page, page + EVIDENCE_SECTOR), view = new DataView(sector.buffer, sector.byteOffset, EVIDENCE_SECTOR);
    for (let index = 0; index < 126; index++) {
      const at = 64 + index * 32, written = ((sector[32 + (index >> 2)] >> ((index & 3) * 2)) & 3) === 2;
      const span = Math.max(1, sector[at + 2]), type = sector[at + 1], owner = sector[at], key = nvsText(sector.subarray(at + 8, at + 24));
      if (!written) continue;
      const data = at + 24, size = view.getUint16(data, true), tail = sector.subarray(at + 32, at + 32 + (span - 1) * 32), slot = owner + '\0' + key;
      if (owner === 0) names.set(sector[data], key);
      else if (type === 0x42) chunks.set(slot + '\0' + sector[at + 3], tail.slice(0, size));
      else if (type === 0x21 || type === 0x41) latest.set(slot, {owner, key, type, bytes: tail.slice(0, size)});
      else if (type === 0x48) latest.set(slot, {owner, key, type, count: sector[data + 4], start: sector[data + 5]});
      else if (NVS_INTEGER_WIDTH[type]) latest.set(slot, {owner, key, type, raw: sector.slice(data, data + 8)});
      index += span - 1;
    }
  }
  return [...latest.values()].map(item => {
    let bytes = item.bytes;
    if (item.type === 0x48) {
      const parts = [];
      for (let chunk = item.start; chunk < item.start + item.count; chunk++) parts.push(...(chunks.get(item.owner + '\0' + item.key + '\0' + chunk) || []));
      bytes = Uint8Array.from(parts);
    }
    return {namespace: names.get(item.owner) || '#' + item.owner, key: item.key, type: NVS_TYPE_NAMES[item.type], bytes, raw: item.raw, width: NVS_INTEGER_WIDTH[item.type]};
  });
}

// The network names the board holds, to take out of its boot log too; a name under four characters would blank half the log.
const nvsNetworkNames = partition => nvsContents(partition).filter(entry => entry.namespace === 'wifi' && entry.key === 'ssid' && entry.bytes)
  .map(entry => new TextDecoder().decode(entry.bytes.filter(byte => byte !== 0))).filter(name => name.length >= 4);

// An integer entry's value as text: its 8 data bytes are little-endian, the type names the width and the sign.
function nvsNumberText(entry) {
  const bits = BigInt(entry.width * 8);
  const value = new DataView(entry.raw.buffer, entry.raw.byteOffset, 8).getBigUint64(0, true) & ((1n << bits) - 1n);
  return String(entry.type[0] === 'i' && value >> (bits - 1n) ? value - (1n << bits) : value);
}

// The values the page never uploads: everything in Wi-Fi and identity, any key named for a credential, a string with a login or a
// credential's shape, and any string or blob outside the namespaces the panel itself keeps its settings in.
const EVIDENCE_SECRET_NAMESPACES = ['wifi', 'ident'];
const EVIDENCE_SECRET_KEY = new RegExp('pass|pwd|psk|secret|token|auth|cred|cert|priv|pkey|sign|ssid|user|mail|bearer|salt|seed|(^|[_.-])key($|[_.-])', 'i');
const EVIDENCE_TEXT_NAMESPACES = ['setuprvt', 'panelcfg', 'panelprev', 'ota'], EVIDENCE_BLOB_NAMESPACES = ['panelcfg', 'panelprev'];
const EVIDENCE_LOGIN_URL = new RegExp('//[^/\\s]*@');
function evidenceValueMayLeave(namespace, key, type, text) {
  if (EVIDENCE_SECRET_NAMESPACES.includes(namespace) || EVIDENCE_SECRET_KEY.test(key)) return false;
  if (type === 'string') return EVIDENCE_TEXT_NAMESPACES.includes(namespace) && !FP_SECRET.test(text) && !EVIDENCE_LOGIN_URL.test(text);
  if (type === 'blob') return EVIDENCE_BLOB_NAMESPACES.includes(namespace) && !FP_SECRET.test(text);
  return true;
}

const hexOf = bytes => [...bytes].map(byte => byte.toString(16).padStart(2, '0')).join('');

// NVS as the report carries it: every key with its type, length and the first four bytes of the value's sha256; the value only where it may leave.
async function evidenceNvs(partition, sha256) {
  const rows = [];
  for (const entry of nvsContents(partition)) {
    const text = entry.bytes ? nvsText(entry.bytes) : nvsNumberText(entry), valueBytes = entry.bytes || new TextEncoder().encode(text);
    const row = {namespace: entry.namespace, key: entry.key, type: entry.type, length: entry.bytes ? entry.bytes.length : null, hash: (await sha256(valueBytes)).slice(0, 8)};
    if (evidenceValueMayLeave(entry.namespace, entry.key, entry.type, text)) row.value = entry.type === 'blob' ? hexOf(valueBytes) : text;
    else row.dropped = true;
    rows.push(row);
  }
  return rows;
}

// The board's boot log as the report carries it: a credential-shaped line dropped, addresses and network names masked, at most EVIDENCE_SERIAL_MAX characters.
function evidenceSerial(capture, secrets) {
  if (!capture || !capture.lines.length) return null;
  const kept = [];
  let size = 0, dropped = 0;
  for (const line of capture.lines) {
    const masked = consoleLineMayLeave(line) ? maskedText(line, secrets) : null;
    if (masked === null || size + masked.length + 1 > EVIDENCE_SERIAL_MAX) { dropped++; continue; }
    kept.push(masked);
    size += masked.length + 1;
  }
  return {seconds: capture.seconds, baud: EVIDENCE_SERIAL_BAUD, lines: kept.length, dropped, text: kept.join('\n')};
}

// esptool-js reads flash only with its stub running: without it every read throws. One read bounded by what is left of the
// whole read's deadline; a failure is the region's note, never an exception.
async function evidenceOneRead(loader, flasher, address, size, left) {
  const work = loader.readFlash(address, size);
  work.catch(() => { /* a read that ends after the race is lost has nobody to tell */ });
  try {
    return {bytes: await Promise.race([work, flasher.wait(left).then(() => { throw new Error('no answer within ' + EVIDENCE_READ_MS / 1000 + ' s'); })])};
  } catch (error) { return {why: String((error && error.message) || error).slice(0, 120)}; }
}

// @req WEB-110 - the budget is the time the tab was shown, and a region the tab's throttled timers broke is read again
// rather than lost: the port stayed open, only the timers stopped. `budget.waits` is the pass's one wait for the tab.
async function evidenceRead(loader, flasher, address, size, budget) {
  for (;;) {
    const left = budget.until - flasher.visibleMs();
    const wall = budget.wallUntil - flasher.now();   // @req WEB-75 - shown time alone would leave a hidden tab holding the port
    if (left <= 0 || wall <= 0) return {why: 'the read time was used'};
    const since = tabClock(flasher);
    const read = await evidenceOneRead(loader, flasher, address, size, Math.min(left, wall));
    if (read.bytes || !tabWasHidden(flasher, since)) return read;
    if (budget.waits < 1) return {why: 'this tab was hidden while it was read'};
    budget.waits--;
    await Promise.race([flasher.shown(), flasher.wait(EVIDENCE_SHOWN_WAIT_MS)]);
  }
}

async function evidenceFlash(loader, flasher, budget, keeper) {
  const flash = {slots: []}, notes = [];
  let networks = [];
  const note = (name, read) => { if (!read.bytes) notes.push(name + ' ' + read.why); return read; };
  const table = note('partition table', await evidenceRead(loader, flasher, TABLE_AT, TABLE_BYTES, budget));
  const entries = boardPartitions(table.bytes);
  flash.table = entries ? {hex: hexOf(table.bytes), entries} : {why: table.why || 'not a partition table'};
  if (table.bytes && !entries) notes.push('partition table is not one');
  const data = subtype => (entries || []).find(entry => entry.type === EVIDENCE_PARTITION_DATA && entry.subtype === subtype);
  const otadata = data(EVIDENCE_SUBTYPE_OTA), nvs = data(EVIDENCE_SUBTYPE_NVS);
  if (otadata) {
    const read = note('otadata', await evidenceRead(loader, flasher, otadata.offset, Math.min(otadata.size, 2 * EVIDENCE_SECTOR), budget));
    flash.otadata = read.bytes ? {size: otadata.size, entries: [0, EVIDENCE_SECTOR].filter(at => at + 32 <= read.bytes.length).map(at => hexOf(read.bytes.subarray(at, at + 32)))} : {why: read.why};
  }
  if (nvs) {
    const read = note('NVS', await evidenceRead(loader, flasher, nvs.offset, Math.min(nvs.size, EVIDENCE_NVS_MAX), budget));
    flash.nvs = read.bytes ? {size: nvs.size, entries: await evidenceNvs(read.bytes, keeper.sha256)} : {why: read.why};
    if (read.bytes) networks = nvsNetworkNames(read.bytes);
  }
  for (const slot of (entries || []).filter(entry => entry.type === EVIDENCE_PARTITION_APP)) {
    const read = note('app slot ' + slot.label, await evidenceRead(loader, flasher, slot.offset, EVIDENCE_HEADER_BYTES, budget));
    flash.slots.push(read.bytes ? {label: slot.label, offset: slot.offset, header: hexOf(read.bytes)} : {label: slot.label, offset: slot.offset, why: read.why});
  }
  return {flash, notes, entries, networks};
}

// @req SEC-24 - no firmware prints a MAC, so this ROM-loader read is the page's only source; `sawMac` hands it back,
// nothing included: a read that failed on this board must not leave the last board's MAC standing for it.
async function evidenceMac(loader, keeper) {
  if (!loader.chip.readMac) return keeper.mac();   // an esptool-js chip module that cannot be asked, the same for every board
  let mac = null;
  try { mac = await loader.chip.readMac(loader); } catch (unreadable) { /* an older ROM: this run has none */ }
  try { keeper.sawMac(mac); } catch (nowhere) { /* a keeper with nowhere to put it: a MAC that was read never breaks the write */ }
  return mac;
}

const evidenceKilobytes = bytes => Math.max(1, Math.round(bytes / 1024)) + ' KB';
// @req WEB-102 - the Details line as two statements: what was read, then what was not. One comma list beginning "no boot log"
// read as though every region had failed when three of five were read.
function evidenceLine(report, notes) {
  const flash = report.flash, slots = flash.slots.filter(slot => slot.header).length;
  const read = [];
  if (report.serial) read.push('boot log ' + report.serial.seconds + ' s');
  if (flash.table.entries) read.push('table');
  if (flash.nvs && flash.nvs.entries) read.push('NVS ' + evidenceKilobytes(flash.nvs.size));
  if (flash.otadata && flash.otadata.entries) read.push('otadata');
  if (slots) read.push(slots + (slots === 1 ? ' app slot' : ' app slots'));
  const missing = (report.serial ? [] : ['no boot log']).concat(notes);
  return (missing.length ? 'evidence partly saved' : 'evidence saved') + '. Read: ' + (read.length ? read.join(', ') : 'nothing')
    + (missing.length ? '. Not read: ' + missing.join('; ') : '');
}

// Reads the board, hands the report to `flasher.evidence.keep` without waiting for the service, and returns the board's table for the plans
// that compare it. Never throws: a failure is a note in the line.
async function collectEvidence(loader, flasher, chip) {
  const keeper = flasher.evidence;
  const budget = {until: flasher.visibleMs() + EVIDENCE_READ_MS, wallUntil: flasher.now() + EVIDENCE_WALL_MS, waits: 1};   // @req WEB-110 - shown time, and one wait for the tab
  const started = flasher.now(), flash = await evidenceFlash(loader, flasher, budget, keeper).catch(error => ({
    flash: {table: {why: 'read failed'}, slots: []}, notes: ['read failed: ' + String((error && error.message) || error).slice(0, 120)], entries: null}));
  const seconds = Math.round((flasher.now() - started) / 100) / 10;
  try {
    const id = keeper.uuid(), mac = await evidenceMac(loader, keeper);
    const report = {schema: 'evidence/1', id, board: await keeper.sha256(new TextEncoder().encode(String(mac || id).toLowerCase())), client: {kind: 'page', version: keeper.version},
                    chip, serial: evidenceSerial(keeper.serial(), keeper.secrets().concat(flash.networks || [])), flash: flash.flash, read_seconds: seconds};
    const line = evidenceLine(report, flash.notes);
    flasher.log('evidence - ' + line + ' - read ' + seconds + ' s');
    keeper.keep(report, line);
  } catch (unexpected) { flasher.log('evidence - not kept: ' + String((unexpected && unexpected.message) || unexpected).slice(0, 120)); }
  return {board: flash.entries};
}

if (typeof module !== 'undefined') module.exports = {boardPartitions, nvsContents, nvsText, evidenceNvs, evidenceSerial, evidenceValueMayLeave, collectEvidence, evidenceLine};
