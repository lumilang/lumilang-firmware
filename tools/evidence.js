// @req WEB-102
// @req WEB-4
// What a board holds before the page writes to it: partition table, otadata, NVS and the app slots' headers, read through the ROM
// loader; NVS is parsed here and only the values EVIDENCE_KNOWN names leave: nothing about the person, and no name of the board. Inlined into FLOW_JS at __EVIDENCE_JS__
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
const EVIDENCE_ROWS_MAX = 2000, EVIDENCE_SLOTS_MAX = 16, EVIDENCE_SERIAL_MAX = 98304, EVIDENCE_READ_MS = 30000;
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

// Every text the board stores and the report does not give, to take out of its boot log too; one under four characters would blank half the log.
function nvsTexts(partition, boards) {
  const texts = [];
  for (const entry of nvsContents(partition)) {
    const records = evidenceBlobOf(entry);
    if (records) texts.push(...records.filter(record => evidenceValue(entry.namespace, record.key, record.value, boards) === undefined).map(record => record.value));
    else if (entry.type === 'string') {
      const text = new TextDecoder().decode(entry.bytes.filter(byte => byte !== 0));
      if (evidenceValue(entry.namespace, entry.key, text, boards) === undefined) texts.push(text);
    }
  }
  return texts.filter(text => text.length >= 4).sort((left, right) => right.length - left.length);
}

// An integer entry's value as text: its 8 data bytes are little-endian, the type names the width and the sign.
function nvsNumberText(entry) {
  const bits = BigInt(entry.width * 8);
  const value = new DataView(entry.raw.buffer, entry.raw.byteOffset, 8).getBigUint64(0, true) & ((1n << bits) - 1n);
  return String(entry.type[0] === 'i' && value >> (bits - 1n) ? value - (1n << bits) : value);
}

// @req WEB-102 - the values that leave: the panel's own settings a crash loop is read by, each named here. Of every other key the report
// holds the name and the type and nothing made from its value, no hash and no length: a password can be guessed against either.
const EVIDENCE_BOARD_KEYS = ('bat bgr bl_low blhz bsense bus chg ctrl d dldo dldomv dln dmbps dmm dsicopy dw epd epdopt epdstrike exhold exlow exp expa exscl exsda exup gapx gapy h hmm ics '
  + 'invert isck isda k madctl mirror_x mirror_y out part pwr pxa pxby rbb rdeh rhbp rhfp rhpw rhsl rot rotby rotm rpclk rpn rrst rvbp rvfp rvpw rvsl s sdio shape src swap_bytes swap_xy '
  + 'tadr tcal tcs tctrl thz tirq tmirror_x tmirror_y tmiso trst tscl tsda tswap_xy w wake wmm x').split(' ');   // panel_config.c's FIELDS, but the id
const EVIDENCE_KNOWN = {panelcfg: EVIDENCE_BOARD_KEYS, panelprev: EVIDENCE_BOARD_KEYS, setuprvt: ['pend', 'boots', 'src', 'in', 'stay', 'fresh', 'ksrc', 'kfw'],
  ota: ['tried', 'tries', 'floor', 'push_ok', 'crashes', 'rbwhy', 'refused', 'hand', 'src'], nvserased: ['why', 'kept']};
const EVIDENCE_ID_KEYS = {panelcfg: 'id', panelprev: 'id', setuprvt: 'kid'}, EVIDENCE_BLOB_KEY = 'config', EVIDENCE_TEXT_RECORD = 6;
// A text leaves only in a form a person's words cannot take: a word the panel itself writes, a chip's name, a version, or numbers in a list.
const EVIDENCE_WORDS = ('none auto rect round proven tricolour hang install page probe serial mqtt settings control restore touch derived display skipped grandfathered store board '
  + 'ppa dma cpu lvgl panel sw hw push manifest channel lumilang server off bwr bwy controller stretch buzzer current_sign current led relay rgb').split(' ');
const EVIDENCE_CHIP = new RegExp('^(st|ili|gc|gt|cst|ft|ssd|uc|ek|jd|xpt|rm|nv|hx|co|sh|axs|chsc|tca|pca|pcf|aw|ch|xl|otm|icna|spd|ina|veml|rx)\\d[\\da-fx]{2,4}[a-z]{0,4}\\d?$|^pi4ioe5v\\d{4}$', 'i');
const EVIDENCE_VERSION = new RegExp('^\\d{1,4}\\.\\d{1,5}(\\.\\d{1,5})?(-dev|-rc\\d*|-\\d+)?(\\+[0-9a-f]{7,12})?(\\.([0-9a-f]{7,12}|dev))?$'), EVIDENCE_NUMBER = new RegExp('^-?(0x[0-9a-f]{1,8}|\\d{1,8})?$', 'i');
const evidenceText = text => text.length < 256 && (EVIDENCE_VERSION.test(text) || text.split(new RegExp('[:;,=|+/.]')).every(part => EVIDENCE_WORDS.includes(part) || EVIDENCE_CHIP.test(part) || EVIDENCE_NUMBER.test(part)) && !EVIDENCE_NOT_NUMBERS.test(text));
// An address, whatever joins its parts, and a telephone number: digits with a leading zero.
const EVIDENCE_NOT_NUMBERS = new RegExp('(\\d{1,3}\\.){3}\\d|\\d{3}[,:]\\d{1,3}[,:]\\d{1,3}[,:]\\d{1,3}$|([0-9a-f]{2}:){5}|(^|[^\\dx])0\\d{3}', 'i');

// The names that leave: of namespaces, keys, partitions and log tags, only those the panel, ESP-IDF or a common example gives. Any other is '?':
// firmware names such things after a network, a room or a person's phone, or after the board's address.
const EVIDENCE_NAMES = new Set((EVIDENCE_BOARD_KEYS.join(' ') + ' panelcfg panelprev setuprvt ota nvserased wifi ident prefs outputs time plug screenq chain mqtt-link phy misc broker nvs nvs.net80211 phy_init otadata '
  + 'factory loader pluginstore storage spiffs littlefs fatfs ffat coredump nvs_key nvs_keys eeprom uf2 app config cfg id key kid ssid pass password psk token url uri host port user mqtt_pass retries state posix last '
  + 'light dim_s off_s pend boots src in stay fresh kept ksrc kfw tried tries floor push_ok crashes rbwhy refused hand why share confirm next dropped cal_data cal_mac cal_version opmode country').split(' '));
const EVIDENCE_NUMBERED = new RegExp('^((ota|app)_?|r|d)\\d{1,2}$');
const evidenceName = name => (EVIDENCE_NAMES.has(name) || EVIDENCE_NUMBERED.test(name) ? name : '?');

// The panel's one-blob form (panel_config.c, DEV-46): a header of seven bytes, then a record per key. Null when it does not read to its end.
function evidenceBlobRecords(bytes) {
  const records = [];
  for (let at = 7; at < bytes.length;) {
    const kind = bytes[at] & 15, start = at + 1 + (bytes[at] >> 4), text = kind === EVIDENCE_TEXT_RECORD;
    const from = start + (text ? 1 : 0), end = from + (text ? bytes[start] : kind === 5 ? 1 : kind);
    if (start === at + 1 || kind > EVIDENCE_TEXT_RECORD || !(end <= bytes.length)) return null;
    const number = [...bytes.subarray(from, end)].reduceRight((sum, byte) => sum * 256 + byte, 0), negative = kind > 0 && kind < 5 && bytes[end - 1] > 127;
    records.push({key: nvsText(bytes.subarray(at + 1, start)), value: text ? nvsText(bytes.subarray(from, end)) : String(number - (negative ? 256 ** kind : 0))});
    at = end;
  }
  return bytes.length < 7 ? null : records;
}

const evidenceBlobOf = entry => (entry.type === 'blob' && entry.key === EVIDENCE_BLOB_KEY && (entry.namespace === 'panelcfg' || entry.namespace === 'panelprev') ? evidenceBlobRecords(entry.bytes) : null);

// One setting's value where it may leave, else undefined. A board's id is a name somebody may have typed: only one the page lists leaves.
function evidenceValue(namespace, key, text, boards) {
  if (EVIDENCE_ID_KEYS[namespace] === key) return boards.includes(text) ? text : undefined;
  const known = Object.hasOwn(EVIDENCE_KNOWN, namespace) && EVIDENCE_KNOWN[namespace].includes(key.replace(new RegExp('\\d+$'), ''));   // a list of pins is stored one by one
  return known && evidenceText(text) ? text : undefined;
}

const hexOf = bytes => [...bytes].map(byte => byte.toString(16).padStart(2, '0')).join('');

// NVS as the report carries it: every key with its type; the value only where it may leave. The panel's own blob is given as its records.
function evidenceNvs(partition, boards) {
  const rows = [];
  const add = (namespace, key, type, text) => {
    const value = text === null ? undefined : evidenceValue(namespace, key, text, boards);
    rows.push(Object.assign({namespace: evidenceName(namespace), key: evidenceName(key), type}, value === undefined ? {dropped: true} : {value}));
  };
  for (const entry of nvsContents(partition)) {
    const records = evidenceBlobOf(entry);
    if (records) for (const record of records) add(entry.namespace, record.key, 'setting', record.value);
    else add(entry.namespace, entry.key, entry.type, entry.type === 'blob' ? null : entry.bytes ? nvsText(entry.bytes) : nvsNumberText(entry));
  }
  return rows.slice(0, EVIDENCE_ROWS_MAX);
}

// The boot log, read for one thing: why the board does not start. What leaves are the lines of the ROM, the bootloader and a crash, each matched
// to its end, and of a firmware's log lines the time, the level and who spoke. What a firmware says may name a person, a network or a host.
const EVIDENCE_START_LINES = ['ESP-ROM:esp32\\w{0,2}-((eco|api)\\d-)?\\d{8}', 'ets \\w{3} +\\d+ \\d{4} [\\d:]+', 'Build:\\w{3} +\\d+ \\d{4}', 'rst:0x[0-9a-f]+ \\([A-Z0-9_]+\\),boot:0x[0-9a-f]+ \\([A-Z0-9_ ,()/]+\\)', 'SPIWP:0x[0-9a-f]+',
  'mode:(DIO|DOUT|QIO|QOUT|OPI|SLOW READ|FAST READ), clock div:\\d+', 'load:0x[0-9a-f]+,len:(0x)?[0-9a-f]+', 'entry 0x[0-9a-f]+', 'configsip: \\d+, SPIWP:0x[0-9a-f]+', 'clk_drv:0x[0-9a-f]+(,\\w+_drv:0x[0-9a-f]+)+', 'invalid header: 0x[0-9a-f]+', 'flash read err, \\d+',
  'Saved PC:0x[0-9a-f]+', 'waiting for download', 'Brownout detector was triggered', 'Rebooting\\.\\.\\.', 'Core +\\d register dump:', 'Backtrace:( ?0x[0-9a-f]+:0x[0-9a-f]+)+( +\\|<-(CORRUPTED|CONTINUES))?',
  'abort\\(\\) was called at PC 0x[0-9a-f]+ on core \\d', 'Guru Meditation Error: Core +\\d panic.ed \\((LoadProhibited|StoreProhibited|InstrFetchProhibited|IllegalInstruction|IntegerDivideByZero|LoadStoreAlignment|LoadStoreError|Unhandled debug exception|'
  + 'Double exception|Cache (disabled but cached memory region accessed|error)|Interrupt wdt timeout on CPU\\d|Interrupt wdt timeout|Load access fault|Store access fault|Instruction access fault|Illegal instruction|Breakpoint|Memory protection fault|Stack protection fault|Unhandled exception)\\)\\.( Exception was unhandled\\.)? *'];
const EVIDENCE_START_LINE = new RegExp('^(' + EVIDENCE_START_LINES.join('|') + ')$', 'i');
const EVIDENCE_OWN_LINE = new RegExp('^(assert failed: |ELF file SHA256: *[0-9a-f]+$|ESP_ERROR_CHECK failed: |file: |func: |expression: |Debug exception reason: |\\*\\*\\*ERROR\\*\\*\\* A stack overflow in task )');   // of our own builds alone: they quote its source
const EVIDENCE_HEAP_LINE = new RegExp('^CORRUPT HEAP: (Bad head|Bad tail|Invalid data|Multi-heap) at 0x[0-9a-f]+', 'i');
const EVIDENCE_IDF = 'v?\\d+\\.\\d+(\\.\\d+)?(-(dev|rc|beta)\\d*)?(-\\d+)?(-g[0-9a-f]{7,12})?(-dirty)?';
const EVIDENCE_BOOT_MESSAGE = new RegExp('^ *(ESP-IDF ' + EVIDENCE_IDF + ' 2nd stage bootloader|chip revision: v[\\d.]+|Loaded app from partition at offset 0x[0-9a-f]+|No bootable app partitions in the partition table|Factory app partition is not bootable|'
  + 'OTA app partition slot \\d+ is not bootable|ota data partition invalid.{0,3} (and no factory, will try all partitions|falling back to factory)|image at 0x[0-9a-f]+ has invalid magic byte( \\(nothing flashed here\\?\\))?|invalid segment length 0x[0-9a-f]+|'
  + 'Checksum failed\\. Calculated 0x[0-9a-f]+ read 0x[0-9a-f]+|Image hash failed - image is corrupt|Calling app_main\\(\\)|Returned from app_main\\(\\))$');
const EVIDENCE_LOG_LINE = new RegExp('^([EWIDV] \\(\\d+\\) )([^:]{1,24}):(.*)$');
const EVIDENCE_BOOT_TAGS = ['boot', 'esp_image', 'main_task'];
const EVIDENCE_OWN_TAGS = ('boot esp_image bootloader_flash flash_parts efuse_init cpu_start heap_init spi_flash sleep_gpio sleep esp_psram quad_psram octal_psram main_task task_wdt '
  + 'crash disp epd epd_parallel expander expander_lines pixel shift coprocessor').split(' ');   // whose lines an image of ours gives whole
const EVIDENCE_TAGS = new Set(EVIDENCE_OWN_TAGS.concat(('wifi wifi_init phy phy_init pp net80211 mqtt mqtt_client mqtt-link esp-tls esp_netif_handlers esp_netif_lwip main app app_init panel cfg ota otaflash setup setupmqtt '
  + 'store settings gpio lcd_panel i2c i2c.master spi_master nvs HTTP_CLIENT httpd ledc rmt uart i2s touch theme chain ui.server ui.wifi').split(' ')));
// A number out of the board's memory is given where it is small or an address of code or stack, whose bytes are seldom letters; a register that holds
// data, and a stack that was written over, can hold four letters of a password.
const EVIDENCE_REGISTER_NAMES = '(PC|PS|A\\d{1,2}|S\\d{1,2}|S0/FP|T\\d|RA|SP|GP|TP|SAR|EXCCAUSE|EXCVADDR|LBEG|LEND|LCOUNT|EPC\\d|MEPC|MSTATUS|MTVEC|MCAUSE|MTVAL|MHARTID|MSCRATCH)';
const EVIDENCE_REGISTERS = new RegExp('^(' + EVIDENCE_REGISTER_NAMES + ' *: *0x[0-9a-f]{1,8} *)+$'), EVIDENCE_REGISTER = new RegExp('([A-Z][A-Z0-9/]*)( *: *)(0x[0-9a-f]{1,8})', 'gi');
const EVIDENCE_WHERE = new RegExp('^(Backtrace:|Saved PC:|abort\\(\\))'), EVIDENCE_WORD = new RegExp('0x[0-9a-f]{1,8}(:0x[0-9a-f]{1,8})?', 'gi');
const EVIDENCE_ADDRESSES = ['PC', 'MEPC', 'RA', 'SP', 'EXCVADDR', 'MTVAL', 'LBEG', 'LEND', 'MTVEC'], EVIDENCE_CODES = ['PS', 'EXCCAUSE', 'MSTATUS', 'MHARTID', 'SAR', 'LCOUNT'];
const EVIDENCE_RANGES = [[0, 0x10000], [0x3C000000, 0x3C200000], [0x3FC80000, 0x3FD00000], [0x3FFA0000, 0x40000000], [0x40000000, 0x40400000], [0x40800000, 0x40880000], [0x42000000, 0x42400000], [0x4FF00000, 0x50000000]];
const evidenceIsAddress = text => EVIDENCE_RANGES.some(([from, end]) => Number(text) >= from && Number(text) < end);
function evidenceRegisters(line) {
  const addresses = EVIDENCE_ADDRESSES.concat(line.startsWith('PC') ? ['A1'] : []);
  return line.replace(EVIDENCE_REGISTER, (whole, name, gap, value) => {
    const code = (EVIDENCE_CODES.includes(name) && Number(value) < 0x100000) || (name === 'MCAUSE' && Number(value) % 0x80000000 < 0x100);
    return code || (addresses.includes(name) && evidenceIsAddress(value)) ? whole : name + gap + 'redacted';
  });
}

const EVIDENCE_COLOURS = new RegExp('\\x1b\\[[0-9;]*m', 'g'), EVIDENCE_PATH = new RegExp('(?:[A-Za-z]:)?[/\\\\][^\\s:]*[/\\\\]', 'g');
function evidenceCrashLine(line, own) {
  if (EVIDENCE_START_LINE.test(line) && EVIDENCE_WHERE.test(line)) return line.replace(EVIDENCE_WORD, value => (value.split(':').every(evidenceIsAddress) ? value : 'redacted'));
  if (EVIDENCE_START_LINE.test(line) || (own && EVIDENCE_OWN_LINE.test(line))) return line;
  if (EVIDENCE_REGISTERS.test(line)) return evidenceRegisters(line);
  const heap = EVIDENCE_HEAP_LINE.exec(line);
  return heap && heap[0];
}
function evidenceLogLine(raw, secrets, own) {
  const line = raw.replace(EVIDENCE_COLOURS, '').trimEnd(), log = EVIDENCE_LOG_LINE.exec(line);
  const mask = text => (consoleLineMayLeave(text) ? maskedText(text, secrets).replace(EVIDENCE_PATH, '') : null);
  if (!log) { const crash = evidenceCrashLine(line, own); return crash && mask(crash); }
  const ours = own && EVIDENCE_OWN_TAGS.includes(log[2]) && !new RegExp('project name|app version|^ +\\d+ ', 'i').test(log[3]);
  const whole = ours || (EVIDENCE_BOOT_TAGS.includes(log[2]) && EVIDENCE_BOOT_MESSAGE.test(log[3]));
  return (whole && mask(line)) || log[1] + (EVIDENCE_TAGS.has(log[2]) ? log[2] : '?') + ': redacted';
}

function evidenceSerial(capture, secrets, own) {
  if (!capture || !capture.lines.length) return null;
  const kept = [];
  let size = 0, dropped = 0;
  for (const line of capture.lines) {
    const left = evidenceLogLine(line, secrets, own);
    if (left === null || size + left.length + 1 > EVIDENCE_SERIAL_MAX) { dropped++; continue; }
    kept.push(left);
    size += left.length + 1;
  }
  return {seconds: capture.seconds, lines: kept.length, dropped, text: kept.join('\n')};
}

// @req WEB-28 - the probe's console leaves the page as the probe wrote it, and of every other line what the report above gives of one. The probe writes
// records only, of the types named here. It says who it is when it is asked, after its first records: so each stretch between two starts is judged as
// one, and is the probe's when its hello or a record no other firmware writes stands in it. A stretch begins where the page opened the port, for no
// firmware is changed without that, and at a start the board shows; one in which another firmware showed itself is never the probe's.
const PROBE_RECORDS = new Set(('activity answer ask board boot caution charac charac_adc contention couple decay display_id draw drive_slow driver driving dsi efuse err expander expander_step fp fpscan gpio hello help holding '
  + 'i2c i2c_sweep i2cscan init lamp lamp_map listen note observe package panel press rail refused released revision rgb_timing roles scan settling sim stage state step tap tid touch touch_reset unrepresented warn xpt2046').split(' '));
const PROBE_ONLY = ['i2cscan', 'stage'], PROBE_START_TAGS = ['boot', 'cpu_start', 'heap_init'], PROBE_START = new RegExp('^(ESP-ROM:|ets \\w{3} |rst:0x)');
const FOREIGN_TAGS = 'wifi wifi_init phy_init pp net80211 mqtt mqtt_client mqtt-link mqtt_link esp-tls esp_netif_handlers esp_netif_lwip HTTP_CLIENT httpd panel panel_wifi ota otaflash setup setupmqtt store theme chain ui.server ui.wifi'.split(' ');
const PROBE_ECHO = new RegExp('("(?:cmd|got|key)"\\s*:\\s*)"(?:[^"\\\\]|\\\\.)*"', 'g'), PROBE_ECHO_WORDS = new RegExp('(lamp map refused )[^"]*(?=: [^:"]*")', 'g');   // what the probe repeats of a typed line
const PROBE_LINES_MARK = 'page: lines filtered';   // the log's first line: the service filters a log without it again, and more strictly
function probeRecord(line) {
  if (!line.startsWith('{')) return null;
  try { const record = JSON.parse(line); return typeof record.t === 'string' ? record : null; } catch (cut) { return null; }
}
const foreignRecord = record => !PROBE_RECORDS.has(record.t) || (record.t === 'hello' && record.fwk !== 'probe') || (record.t === 'fp' && record.src === 'panel') || (record.t === 'panel' && !('up' in record));
const probeProves = record => record.t === 'hello' || (record.t === 'fp' && record.src === 'probe') || PROBE_ONLY.includes(record.t) || (record.t === 'state' && 'safe_mode' in record && 'run' in record);   // its answer to the page's handshake
// Follows the lines: each belongs to a stretch, whose `probe` is settled once it has ended.
function makeProbeStretches() {
  let stretch = {probe: false};
  const begin = foreign => { stretch.ended = true; stretch = {probe: false, foreign: !!foreign, ended: !!foreign}; };
  function spoken(record) {
    if (foreignRecord(record)) { begin(true); return {stretch, own: false}; }
    if (probeProves(record)) { if (stretch.foreign) begin(); stretch.probe = true; }
    const mine = stretch;
    if (record.t === 'boot') begin();   // it hands the board to the panel
    return {stretch: mine, own: true};
  }
  function follow(raw) {
    const line = raw.replace(EVIDENCE_COLOURS, '').trim(), record = probeRecord(line), log = EVIDENCE_LOG_LINE.exec(line);
    if (record) return spoken(record);
    if (log ? PROBE_START_TAGS.includes(log[2]) : PROBE_START.test(line)) begin();
    else if (log && FOREIGN_TAGS.includes(log[2])) begin(true);
    return {stretch, own: false};
  }
  return {follow, opened: () => begin()};
}
// What leaves of one line, or null: `place` is what the follower said of it.
const probeEcho = text => text.replace(PROBE_ECHO, '$1"?"').replace(PROBE_ECHO_WORDS, '$1?');
const probeLineLeaves = (raw, place) => (place.own ? (place.stretch.probe ? probeEcho(raw) : null) : evidenceLogLine(raw, [], false));

// The start of an app slot. Another firmware's name, version, build time and hash can say whose board this is (a home-made image is named after its
// room), so of those only the ESP-IDF version stays.
const EVIDENCE_OWN_PROJECTS = ['panel', 'board-probe', 'chainload'], EVIDENCE_IMAGE_MAGIC = 0xE9, EVIDENCE_APP_MAGIC = 'abcd5432';
const evidenceDescribed = bytes => bytes[0] === EVIDENCE_IMAGE_MAGIC && hexOf(bytes.slice(0x20, 0x24).reverse()) === EVIDENCE_APP_MAGIC;
const evidenceOwn = bytes => evidenceDescribed(bytes) && EVIDENCE_OWN_PROJECTS.includes(nvsText(bytes.subarray(0x50, 0x70)));
function evidenceHeader(bytes) {
  const kept = Uint8Array.from(bytes);
  if (!evidenceDescribed(kept)) kept.fill(0, 1);
  else if (!evidenceOwn(kept)) {
    kept.fill(0, 0x24, 0x90);
    kept.fill(0, 0xB0);
    if (!new RegExp('^' + EVIDENCE_IDF + '$').test(nvsText(kept.subarray(0x90, 0xB0)))) kept.fill(0, 0x90, 0xB0);
  }
  return hexOf(kept);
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

// Reads the start of each app slot into `slots`; true when every image found is one of ours.
async function evidenceSlots(entries, slots, startOf) {
  const apps = entries.filter(entry => entry.type === EVIDENCE_PARTITION_APP), images = [];
  for (const slot of apps.slice(0, EVIDENCE_SLOTS_MAX)) {
    const read = await startOf(slot), row = {label: evidenceName(slot.label), offset: slot.offset};
    if (!read.bytes || read.bytes[0] === EVIDENCE_IMAGE_MAGIC) images.push(!!read.bytes && evidenceOwn(read.bytes));
    slots.push(Object.assign(row, read.bytes ? {header: evidenceHeader(read.bytes)} : {why: read.why}));
  }
  return images.length > 0 && apps.length <= EVIDENCE_SLOTS_MAX && images.every(Boolean);
}

// A board's typed name that is too short to be taken out of the log's words.
const evidenceShortName = (partition, boards) => nvsContents(partition).flatMap(entry => (evidenceBlobOf(entry) || [{key: entry.key, value: entry.type === 'string' ? nvsText(entry.bytes) : ''}])
  .filter(record => EVIDENCE_ID_KEYS[entry.namespace] === record.key && record.value && record.value.length < 4 && !boards.includes(record.value))).length > 0;

async function evidenceFlash(loader, flasher, budget, keeper) {
  const flash = {slots: []}, notes = [];
  let stored = [], told = true;   // told: every text the board stores is known, so that it can be taken out of its log
  const note = (name, read) => { if (!read.bytes) notes.push(name + ' ' + read.why); return read; };
  const table = note('partition table', await evidenceRead(loader, flasher, TABLE_AT, TABLE_BYTES, budget));
  const entries = boardPartitions(table.bytes);
  flash.table = entries ? {entries: entries.map(entry => Object.assign({}, entry, {label: evidenceName(entry.label)}))} : {why: table.why || 'not a partition table'};
  if (table.bytes && !entries) notes.push('partition table is not one');
  const data = subtype => (entries || []).find(entry => entry.type === EVIDENCE_PARTITION_DATA && entry.subtype === subtype);
  const otadata = data(EVIDENCE_SUBTYPE_OTA), nvs = data(EVIDENCE_SUBTYPE_NVS);
  if (otadata) {
    const read = note('otadata', await evidenceRead(loader, flasher, otadata.offset, Math.min(otadata.size, 2 * EVIDENCE_SECTOR), budget));
    flash.otadata = read.bytes ? {size: otadata.size, entries: [0, EVIDENCE_SECTOR].filter(at => at + 32 <= read.bytes.length).map(at => hexOf(read.bytes.subarray(at, at + 32)))} : {why: read.why};
  }
  if (nvs) {
    told = false;
    const read = note('NVS', await evidenceRead(loader, flasher, nvs.offset, Math.min(nvs.size, EVIDENCE_NVS_MAX), budget));
    flash.nvs = read.bytes ? {size: nvs.size, entries: evidenceNvs(read.bytes, keeper.boards())} : {why: read.why};
    if (read.bytes) {
      stored = nvsTexts(read.bytes, keeper.boards());
      told = nvs.size <= EVIDENCE_NVS_MAX && !evidenceShortName(read.bytes, keeper.boards());
    }
  }
  const own = await evidenceSlots(entries || [], flash.slots, async slot => note('app slot ' + slot.label, await evidenceRead(loader, flasher, slot.offset, EVIDENCE_HEADER_BYTES, budget)));
  return {flash, notes, entries, stored, own: own && told};
}

// @req SEC-24 - no firmware prints a MAC, so this ROM-loader read is the page's only source; `sawMac` hands it back,
// nothing included: a read that failed on this board must not leave the last board's MAC standing for it.
async function evidenceMac(loader, keeper) {
  let mac = null;
  try { mac = await loader.chip.readMac(loader); } catch (unreadable) { /* an older ROM, or a chip module without the call: this run has none */ }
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
  await evidenceMac(loader, keeper);   // for the page alone, never the report; outside the report's try: the page keeps one board's settings from another by it
  try {
    // No name of the board in any form: the id is this one report's, so that a repeated send stores nothing.
    const report = {schema: 'evidence/2', id: keeper.uuid(), client: {version: keeper.version}, chip,
                    serial: evidenceSerial(keeper.serial(), keeper.secrets().concat(flash.stored || []), flash.own), flash: flash.flash, read_seconds: seconds};
    const line = evidenceLine(report, flash.notes);
    flasher.log('evidence - ' + line + ' - read ' + seconds + ' s');
    keeper.keep(report, line);
  } catch (unexpected) { flasher.log('evidence - not kept: ' + String((unexpected && unexpected.message) || unexpected).slice(0, 120)); }
  return {board: flash.entries};
}

if (typeof module !== 'undefined') module.exports = {makeProbeStretches, probeLineLeaves, boardPartitions, nvsContents, nvsText, evidenceNvs, evidenceSerial, evidenceValue, collectEvidence, evidenceLine};
