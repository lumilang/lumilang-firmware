#!/usr/bin/env node
// @req WEB-37
// The log a help request offers: complete, with only secret values replaced. Two ways to fail: a password, login, code, token or
// server address stays in it, or a line, or a word that is no secret, is missing from it. Run by tools/test_page.js, and alone.
'use strict';
const fs = require('fs'), path = require('path');
const {makeSerialLog} = require('./seriallog.js');
// The pages' own line reader, out of the script both are built from, so chunk joining is the shipped one.
const source = fs.readFileSync(path.join(__dirname, 'mksite.py'), 'utf8');
const reader = source.slice(source.indexOf('  async function readLines('), source.indexOf('\n"""', source.indexOf('  async function readLines(')));

const SECRETS = ['correct-horse-7', 'Y29ycmVjdC1ob3JzZS03', 'Zebra 99', 'Zebra%2099', 'bk-user-5', 'brokerPass!23', 'mqtt.maple.example', '482913', 'clm_9f8e7d6c5b4a39281706',
  'eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJtYWRlLXVwIn0.c2lnbmF0dXJl', '192.168.77.31', 'fe80::a6cf:12ff:fe00:aa01', 'someone@mail.example', 'ha-box.local', 'madeuphome.duckdns.example', 'hunter22', 'hunter23', 'other pass 5'];
const SENT = ['wifi Maple%20Lane%20Net correct-horse-7', 'setup len=80 id=esp32-4848s040c ssid=Maple%20Lane%20Net pass=Zebra%2099 mac=a4:cf:12:00:aa:01',
  'keep set panel uri mqtts://bk-user-5:brokerPass!23@mqtt.maple.example:8883', 'keep secret panel pass brokerPass!23', 'screen confirm 42', 'wifi scan'];
const BOARD = [
  'rst:0x1 (POWERON),boot:0x4 (SPI_FLASH_BOOT)', 'I (44) boot.esp32s3: SPI Flash Size : 16MB', 'Backtrace: 0x4037a1b2:0x3fc9e0a0 0x42012345:0x3fc9e0c0',
  'I (900) wifi:connected with Maple Lane Net, aid = 1, channel 6, BW20, bssid = a4:cf:12:00:aa:01',
  'I (1200) panel_wifi: joined Maple Lane Net as 192.168.77.31',
  '{"t":"wifi","joined":false,"ssid":"Maple Lane Net","why":"password"}', '{"t":"wifi","ap":"SmithFamily","rssi":-70,"open":false}', '{"t":"wifi","ap":"caf%C3%A9-home","rssi":-71,"open":true}',
  '@@NET {"up":true,"if":"sta","ip":"192.168.77.31","gw":"192.168.77.1"}', 'WiFi: Connecting to Neighbour Net ...', '@@SET {"canon":"base=0.1.2;set=launcher@1.0.0"}', 'SSID=Neighbour Net PASSWORD=other pass 5 channel=3', 'pwd: hunter22', 'pw=hunter23, retry 2',
  'setup len=80 ssid=Maple%20Lane%20Net pass=Zebra%2099', '> wifi Maple%20Lane%20Net correct-horse-7', 'I (1300) mqtt_link: broker mqtts://mqtt.maple.example:8883 account bk-user-5',
  'E (1301) MQTT_CLIENT: not authorised, user bk-user-5 password brokerPass!23', 'E (10) esp-tls: couldn\'t get hostname for :madeuphome.duckdns.example: getaddrinfo() returns 202',
  'pairing code: 482913', 'I (1400) join: code 482913 shown', '{"t":"panel","claim":"clm_9f8e7d6c5b4a39281706","mac":"a4:cf:12:00:aa:01"}',
  'Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJtYWRlLXVwIn0.c2lnbmF0dXJl', 'I (1500) net: fe80::a6cf:12ff:fe00:aa01 up', 'reach someone@mail.example or http://ha-box.local:8123/api', 'discovered ha-box.local',
  'correct-horse-7',                       // an echo of typed input, alone on its line
  'unknown command Zebra 99', 'auth Y29ycmVjdC1ob3JzZS03', '{"t":"wifi","pass":"correct-ho',   // a line cut short by a reset
  'rse-7 and on', 'E (1600) wifi:state: auth -> init, reason: 15', 'I (1700) board: display st7796 320x480 touch ft6336 at 0x38', '{"t":"i2c","sda":8,"scl":9,"addr":["0x38"]}', 'SDA 38 SCL 39 no newline after this'];
const KEPT = ['set=launcher@1.0.0', 'Maple Lane Net', 'SmithFamily', 'caf%C3%A9-home', 'Neighbour Net', 'a4:cf:12:00:aa:01', 'reason: 15', 'channel=3', ', retry 2', 'id=esp32-4848s040c', '"why":"password"', '> screen confirm 42', '> wifi scan',
  'aid = 1, channel 6, BW20', 'display st7796 320x480 touch ft6336 at 0x38', 'getaddrinfo() returns 202', '# writing at 0x10000', 'SDA 38 SCL 39 no newline after this', 'Backtrace: 0x4037a1b2:0x3fc9e0a0 0x42012345:0x3fc9e0c0'];

async function read(size) {
  const log = makeSerialLog();
  log.page('writing at 0x10000');
  SENT.forEach(log.sent);
  const all = BOARD.join('\r\n'), chunks = [];
  for (let at = 0; at < all.length; at += size) chunks.push(all.slice(at, at + size));
  const port = {read: async () => (chunks.length ? {value: chunks.shift(), done: false} : {done: true})};
  await new Function('SERIAL_LOG', reader + '; return readLines;')(log)(port, line => log.page(line));   // the page logs each line again: once is enough
  return log.text([]);
}

// Lines of the panel, ESP-IDF and other makers' firmware (Arduino, ESPHome, Tasmota, WLED) with a password or a login at @, and any at ~.
const SHAPES = ['PASSWORD=@', 'pass: @', 'pw=@ next=1', '{"t":"x","pass":"@","n":1}', '{"wifi":{"psk":"@"}}', 'psk = "@"', "password '@'", 'mqtt://user1:@~host.example:1883', 'wifi_pass=@', '{"token":"@"}', 'api_key: @',
  '\x1b[0;32mI (5) app: password: @\x1b[0m', 'E (4) x: passphrase is @', '{"password":"@', '{"line":"{\\"pass\\":\\"@\\"}"}', 'setup ssid=Net pass=@'];
// What the review of 2026-12-26 found standing in the log, and what it found emptied: the line, and what must be left of it.
const SPOKEN = [
  ['handshake with broker.example.org:8883 failed', 'handshake with <host-1>:8883 failed'], ['broker.example.org does not resolve', '<host-1> does not resolve'],
  ['CMD: MqttPassword dolphin', 'CMD: MqttPassword <password-1>'], ['CMD: Backlog SSID1 N; Password1 sunshine', 'CMD: Backlog SSID1 N; Password1 <password-1>'], ['WiFi pass Xy12345z', 'WiFi pass <password-1>'],
  ['Password -> Xy12345z', 'Password -> <password-1>'], ['Wifi password (8 chars): Xy12345z', 'Wifi password (8 chars): <password-1>'], ['wifi_pass_1=Xy12345z', 'wifi_pass_1=<password-1>'],
  ['x-password: Xy12345z', 'x-password: <password-1>'], ['WLAN-Passwort: Xy12345z', 'WLAN-Passwort: <password-1>'], ['wpa key: Xy12345z', 'wpa key: <token-1>'], ['{"ssid":"a","key":"Xy12345z"}', '{"ssid":"a","key":"<password-1>"}'],
  ['WiFi.begin("N", "Xy12345z")', 'WiFi.begin("N", "<password-1>")'], ['AT+CWJAP="N","Xy12345z"', 'AT+CWJAP="N","<password-1>"'], ['WIFI:T:WPA;S:N;P:Xy12345z;;', 'WIFI:T:WPA;S:N;P:<password-1>;;'], ['PIN: 482913', 'PIN: <code-1>'],
  ['mqtt://u:pa@ss12345@box.lan:1', 'mqtt://<login-1>:<password-1>@<host-1>:1'], ['password: hunter2222 (from nvs)', 'password: <password-1> (from nvs)'], ['{"psk":"x y"}', '{"psk":"<password-1>"}'],
  // Its second round: logins and passwords of plain words, values in quotes, one-word servers, and other ways to write a name.
  ['broker from keep, account thomas7', 'broker from keep, account <login-1>'], ['CMD: MqttUser thomas', 'CMD: MqttUser <login-1>'], ['login thomas ok', 'login <login-1> ok'], ["Password: 'main street 12'", "Password: '<password-1>'"], ['password: main street 12', 'password: <password-1>'],
  ['{"pass":"ok computer 97"}', '{"pass":"<password-1>"}'], ['{"user":"mqtt","password":"mqtt"}', '{"user":"<login-1>","password":"<password-1>"}'], ['{"password":"panel"}', '{"password":"<password-1>"}'], ['joining N with password dolphins', 'joining N with password <password-1>'],
  ['using password sunshine for Net', 'using password <password-1> for Net'], ['handshake with homeassistant:8883 failed', 'handshake with <host-1>:8883 failed'], ['homeassistant does not resolve', '<host-1> does not resolve'], ['connect broker.mydomain.family:8883', 'connect <host-1>:8883'],
  ['Server Address: h.example.org:1883', 'Server Address: <host-1>:1883'], ['key=Xy12345z', 'key=<token-1>'], ['ota_key: Xy12345z', 'ota_key: <token-1>'], ['Key: "abcdEFGH1234="', 'Key: "<token-1>"'], ['PMK: 0011223344556677', 'PMK: <password-1>'], ['password["Xy12345z"]', 'password["<password-1>"]'],
  ['password: [Xy12345z]', 'password: [<password-1>]'], ['password was Xy12345z', 'password was <password-1>'], ['pass|Xy12345z', 'pass|<password-1>'], ['wifi password (hunter2)', 'wifi password (<password-1>)'], ['password (Xy12345z) ok', 'password (<password-1>) ok'], ['password (Xy12$45z).', 'password (<password-1>).'], ['password ("Xy12345z")', 'password ("<password-1>")'], ["password ('Xy12345z')", "password ('<password-1>')"], ['password ( Xy12345z )', 'password ( <password-1> )'], ['Password dolphins, ssid N', 'Password <password-1>, ssid N'], ['using password dolphins.', 'using password <password-1>.'], ['account thomas7, pass Xy12345z, id 3', 'account <login-1>, pass <password-1>, id 3'], ['password: {Xy12345z}', 'password: {<password-1>}'], ['run --password Xy12345z', 'run --password <password-1>'], ['\\\\\\"password\\\\\\":\\\\\\"Xy12345z\\\\\\"', '\\\\\\"password\\\\\\":\\\\\\"<password-1>\\\\\\"'], ['password:            Xy12345z', 'password:            <password-1>']];
const PLAIN = ['the password page did not render', 'password length: 12', 'password is not set', 'Token: valid', 'user: main', 'compass: 120deg north', 'bypass: enabled now', 'low_pass: 20 Hz', 'host=SPI2_HOST', 'broker: retry in 5 s',
  'version 1.2.3.4', '[C][i2c.arduino:096] on', 'main.cpp:12 foo.c:3', 'wrong password for Net', 'SELFTEST: PASS', 'key: 0x38', 'pin: 38', 'login ok', '{"t":"keep","key":"uri","ok":true}', 'detected chip: gd', '{"chip":"ESP32-S3"}',
  'password: 8 to 63 characters', 'password is correct', 'credentials: found in NVS', 'user: button pressed', 'exit code: 4096', 'fw 10.4.2.1', 'a::b', 'user partition at 0x9000', 'token count: 12', 'the password field is empty', 'main.cpp:120 done', 'password was changed', 'password (missing)', 'wifi password (not set)', 'self-test PASS (12 bytes, 3 parts)', 'self-test PASS (12 blocks)', 'secret or cn name', 'the board file claims pins this chip has not', '{"auth":{"mode":"wpa2"}}'];

function attack(check) {
  let seed = 20261226;
  const random = below => { seed = (Math.imul(seed, 1103515245) + 12345) >>> 0; return (seed >>> 16) % below; }, one = from => [...from][random([...from].length)];
  const LETTERS = 'bcdfghjkmnpqrstvwxzBCDFGHJKLMNPQRSTVWXZ23456789äöüß網路🐈', SIGNS = '!#$%&()*+-./:;<=>?@[]^_{|}~';
  const secret = () => Array.from({length: 8 + random(20)}, (_, index) => (index % 4 === 3 ? one(SIGNS) : one(LETTERS))).join('');
  const leaked = (text, value) => { for (let at = 0; at + 4 <= value.length; at++) if (text.includes(value.slice(at, at + 4))) return value.slice(at, at + 4); return ''; };
  const wrong = [];
  for (let round = 0; round < 6000; round++) {
    const value = secret(), log = makeSerialLog(), encoded = encodeURIComponent(value), base64 = Buffer.from(value).toString('base64');
    log.sent(random(2) ? 'wifi Net ' + encoded : 'setup ssid=Net pass=' + encoded);   // a password this page sent, whatever then prints it, whole or cut in two
    const line = SHAPES[random(SHAPES.length)].replace('@', () => value), cut = line.indexOf(value) + 4 + random(value.length - 7);
    if (random(3)) log.received(line); else { log.received(line.slice(0, cut)); log.received(line.slice(cut)); }
    for (const form of [value, encoded, base64, JSON.stringify(value)]) log.received('said ' + form + ' again');
    const text = log.text([]), left = leaked(text, value) || (encoded === value ? '' : leaked(text, encoded)) || leaked(text, base64.replace(/=+$/, ''));
    if (left || !text.includes('again')) wrong.push(JSON.stringify([value, left, line]) + '\n' + text);
    // One the page never saw, of plain words: found by the place it stands in.
    const foreign = value.replace(/[^\p{L}\d]/gu, '') + '7', other = makeSerialLog(), whole = SHAPES[random(SHAPES.length)].replace('@', () => foreign).replace('~', '@');
    other.received('later: ' + foreign); other.received(whole);
    if (leaked(other.text([]), foreign)) wrong.push('never seen before: ' + whole + '\n' + other.text([]));
  }
  check(!wrong.length, '12000 lines hold no four characters of a password: ' + wrong.length + ' do\n' + wrong.slice(0, 6).join('\n'));
}

async function suite({check, scenario}) {
  await scenario('the log of a help request replaces every secret and loses no line (WEB-37)', async function complete() {
    let first = '';
    for (const size of [100000, 1, 7, 64]) {
      const text = await read(size), left = SECRETS.filter(secret => text.includes(secret)), bare = text.replace(/^\S+ /gm, '');
      check(!left.length, 'no secret survives chunks of ' + size + (left.length ? ': ' + left.join(', ') + '\n' + text : ''));
      check(text.split('\n').length === 1 + SENT.length + BOARD.length, 'every line is there, once: ' + text.split('\n').length);
      check(!first || first === bare, 'the same log however the bytes arrived');
      first = bare;
    }
    const lost = KEPT.filter(part => !first.includes(part));
    check(!lost.length, 'and what is no secret stays as it was: ' + lost.join(' | ') + '\n' + first);
    // Word by word: apart from the values replaced, each line is the board's own.
    const shown = first.split('\n').slice(1 + SENT.length), changed = BOARD.filter((line, index) => {
      const parts = shown[index].slice(2).split(/<[a-z]+-\d+>/);
      let at = 0;
      return !parts.every(part => { const found = line.indexOf(part, at); at = found + part.length; return found >= 0; });
    });
    check(!changed.length, 'no word is changed or left out: ' + changed.join(' | '));
  });
  await scenario('one name per secret, also where it stood before the page knew it, and what the fields hold now (WEB-37)', async function names() {
    const log = makeSerialLog();
    ['echo hunter2hunter', 'PASSWORD=Sesame77', 'again Sesame77', 'my hat'].forEach(log.received);
    const text = log.text([['password', 'hunter2hunter'], ['login', '']], 'panel 1.2.3 Sesame77').replace(/^\S+ < /gm, '');
    check(text === 'panel 1.2.3 <password-1>\necho <password-2>\nPASSWORD=<password-1>\nagain <password-1>\nmy hat', text);
    check(makeSerialLog().text([]) === '' && log.size() === 4, 'an empty log is empty');
  });
  const shown = (received, sent) => { const log = makeSerialLog(); (sent || []).forEach(log.sent); received.forEach(log.received); return log.text([]).split('\n').slice((sent || []).length).map(line => line.replace(/^\S+ < /, '')); };
  await scenario('each way a firmware names a secret, and the technical words that only look like one (WEB-37)', async function spoken() {
    const wrong = SPOKEN.filter(([line, left]) => shown([line])[0] !== left).map(([line]) => line + ' -> ' + shown([line])[0]);
    check(!wrong.length, 'only the secret is replaced: ' + wrong.join(' | '));
    const emptied = PLAIN.filter(line => shown([line, 'the page in the header of app_main() is valid']).join('\n') !== line + '\nthe page in the header of app_main() is valid');
    check(!emptied.length, 'and nothing where there is none: ' + emptied.join(' | '));
    check(shown(['user: thomas', 'client thomas connected', 'thomasina'])[1] === 'client <login-1> connected' && shown(['pass: sesame', 'got sesame again'])[1] === 'got <password-1> again', 'a short plain word is found in the other lines as a word of its own');
    const goesOn = [['password file missing', 'file opened'], ['user memory 1', 'memory ok'], ['login flow start', 'flow done'], ['user logged in', 'logged 4 lines'], ['first pass complete', 'complete image'], ['self-test PASS (4096 bytes)', 'heap 4096 free']];
    check(goesOn.every(lines => shown(lines)[1] === lines[1]), 'a word a sentence goes on with is left in every other line');
    check(shown(['user thomas7, go', 'x thomas7 y'])[1] === 'x <login-1> y' && shown(['password dolphins', 'x dolphins', 'pass: dolphins'])[1] === 'x <password-1>', 'a name with a digit, and a word a field names too, are not');
    const sentences = [['dolphins', 'x dolphins y', 'x <password-1> y'], ['connectme', 'wifi connecting to N', 'wifi connecting to N'], ['connectme', 'connection lost', 'connection lost'], ['connectme', 'echo connecESP-ROM:esp32s3', 'echo <password-1>ESP-ROM:esp32s3']];
    check(sentences.every(([word, line, left]) => shown([line], ['wifi N ' + word])[0] === left), 'and a sent one whole, never as a piece of another word: ' + sentences.map(([word, line]) => shown([line], ['wifi N ' + word])[0]).join(' | '));
    check(shown(['password: hunter2222 rssi -70', 'got hunter2222 again'])[1] === 'got <password-1> again', 'the first word is found alone too');
    check(shown(['x h%C3%A4userhaus%21', 'x h%c3%a4userhaus!'], ['wifi Net h%C3%A4userhaus!']).every(line => line === 'x <password-1>'), 'in every way of percent-encoding');
    const cut = shown(['echo correct-hoESP-ROM:esp32s3', 'correct-I (5) x: y', 'horse-7 done', 'I corr'], ['wifi Net correct-horse-7']);
    check(cut.join('|') === 'echo <password-1>ESP-ROM:esp32s3|<password-1>I (5) x: y|<password-1> done|I <password-1>', 'a reset or another line in its middle leaves no piece: ' + cut.join('|'));
    check(shown(['got <abcdefgh>'], ['wifi Net <abcdefgh>'])[0] === 'got <password-1>', 'a password shaped like a placeholder is one');
  });
  await scenario('every step the page takes stands in the log, and a limit is said (WEB-37)', async function steps() {
    const log = makeSerialLog();
    ['Touch missed (1 of 3)', 'Touch missed (2 of 3)', 'Touch missed (2 of 3)'].forEach(log.step);
    check(log.size() === 2, 'each change is one line');
    for (let line = 0; line < 200000; line++) log.received('x');
    log.received('\x1b[0;32mlast\x1b[0m');
    const text = log.text([]);
    check(text.startsWith('[the first 3 lines of this visit are no longer held]\n[the codes that colour a terminal are not shown]\n') && text.endsWith('< last'), 'what is not shown is said: ' + text.slice(0, 160));
  });
  await scenario('a log of many lines and many secrets is drawn while a person waits (WEB-37)', async function speed() {
    const many = makeSerialLog(), tokens = makeSerialLog(), took = log => { const from = Date.now(); log.text([]); return Date.now() - from; };
    many.sent('wifi N correct-horse-7');
    for (let line = 0; line < 20000; line++) many.received('I (' + line + ') app: sensor ' + line + ' value=17 state=ok ip=10.0.0.' + line % 250);
    for (let line = 0; line < 3000; line++) tokens.received('I (' + line + ') app: token=tok' + line + 'abcdef');
    const first = took(many), second = took(tokens);
    check(first < 15000 && second < 15000, '20,000 lines in ' + first + ' ms, 3,000 tokens in ' + second + ' ms');
  });
  await scenario('a password of any letters, signs or length is found by any firmware’s words for it, whole, encoded or cut (WEB-37)', async function attacked() { attack(check); });
}
module.exports = suite;

if (require.main === module) {
  let failed = 0;
  const check = (ok, what) => { console.log((ok ? '  ok  ' : '  FAIL ') + (ok ? String(what).split('\n')[0] : what)); if (!ok) failed++; };
  suite({check, scenario: async (name, run) => { console.log(name); await run(); }}).then(() => { console.log(failed ? failed + ' FAILED' : 'all ok'); process.exit(failed ? 1 : 0); });
}
