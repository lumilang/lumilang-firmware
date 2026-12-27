// @req WEB-101
// @req WEB-41
// @req WEB-111
// Each check of this suite, put to the page with the fault it exists to find planted back in it. A check that cannot
// fail is worse than none, so every one of them is proved here against a deliberately broken page rather than against a
// fabricated state: the mutant is applied to the built index.html, the journey is run, and the named check must speak.
//
//     node tools/journeys/mutants.js [--only claims-silence-always]
//
// A mutant whose target string is gone fails with "target gone" rather than passing: the page changed under it, and a
// check nobody has re-proved is a check nobody should trust.
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const {JOURNEYS} = require('./table');
const {inParallel, runOne} = require('./run');

// `sources`: edits to the firmware, rebuilt before the run; `command`: a check run on them in place of a journey. `from`/`to`: the edit to the built page. `journey`: the journey to run against it. `mustSay`: what the property check
// has to report, or the mutant has gone unnoticed.
// The chip table #57 took out of the panel, put back into the code that replaced it: every chip but four is `unknown` again.
const FOUR_CHIPS = [
  {file: 'panel/main/panel_setup.c', from: '#include "esp_app_desc.h"\n', to: '#include "esp_app_desc.h"\n#include "esp_chip_info.h"\n'},
  {file: 'panel/main/panel_setup.c', from: '    char chip_json[BFP_CHIP_KEY_BYTES];\n', to: `    char chip_json[BFP_CHIP_KEY_BYTES];
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    snprintf(chip_json, sizeof(chip_json), "\\"chip\\":\\"%s\\",", chip.model == CHIP_ESP32S3 ? "ESP32-S3" : chip.model == CHIP_ESP32 ? "ESP32"
             : chip.model == CHIP_ESP32S2 ? "ESP32-S2" : chip.model == CHIP_ESP32C3 ? "ESP32-C3" : "unknown");\n`},
  {file: 'panel/main/panel_setup.c', from: 'bfp_chip_key_json(PANEL_TARGET, chip_json, sizeof(chip_json))', to: 'chip_json'},
];

const wordsIn = language => JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'i18n', `fingerprint.${language}.json`), 'utf8'))['flash.layout.text'];
const GERMAN_LAYOUT = JSON.stringify(wordsIn('de')), ENGLISH_LAYOUT = JSON.stringify(wordsIn('en'));

const MUTANTS = [
  {
    name: 'the-panel-names-only-four-chips',
    why: 'the fault of 2026-10-18: every ESP32-P4, C6, C2 and H2 board announced `chip: "unknown"`',
    sources: FOUR_CHIPS,
    command: ['python3', '-I', 'tools/journeys/chipnames.py', 'announced'],
    mustSay: /ESP32-P4 announces "unknown"/,
  },
  {
    name: 'a-button-too-narrow-for-its-word',
    why: 'the fault of issue 35: button labels broke in the middle of a word and no check looked',
    from: '  const boardSpeaking = () => S.lines > 0',
    to: "  document.head.insertAdjacentHTML('beforeend', '<style>.btn{width:3em !important;white-space:normal !important;overflow-wrap:anywhere !important}</style>');\n  const boardSpeaking = () => S.lines > 0",
    journey: 'announces-normally',
    mustSay: /a button text nobody can read whole/,
  },
  {
    name: 'claims-silence-always',
    why: 'the fault of 2026-12-25: the page told a person to press RESET while the board was answering every poll',
    from: '  const boardSpeaking = () => S.lines > 0 && Date.now() - S.lastAt < SPOKE_RECENTLY_MS;',
    to: '  const boardSpeaking = () => false;   /* mutant */',
    journey: 'talks-but-never-says-where-it-is',
    mustSay: /does not answer[^]*while the board printed a line of its own/i,
  },
  {
    name: 'no-way-out-of-the-unannounced-card',
    why: 'a card that says what went wrong and offers nothing to press',
    from: "silent ? '<div class=\"notice warn\"><strong>'",
    to: "silent ? '<style>button,a.btn{display:none !important}</style><div class=\"notice warn\"><strong>'",
    journey: 'silent-after-the-install',
    mustSay: /sendCfg could not be pressed: it is hidden/i,
  },
  {
    name: 'a-part-missing-note-that-never-clears',
    why: 'the other fault of 2026-12-25: a late fingerprint part left the run unable to install for ever',
    from: '  const probeRecordWhole = () => !!(F.session && F.hello && F.raw && !F.sectionsMissing.length);',
    to: '  const probeRecordWhole = () => false;   /* mutant */',
    journey: 'answered-test-installs',
    mustSay: /did not offer to install|nothing to press|led anywhere/i,
  },
  {
    name: 'the-identity-path-gated-on-a-mac',
    why: 'the fault of 2026-12-25: no panel announce was processed without a `mac`, and no firmware prints one (SEC-24)',
    from: '  function onPanelIdentity(m) {',
    to: '  function onPanelIdentity(m) {\n    if (!m.mac) return;   /* mutant */',
    journey: 'no-configuration',
    mustSay: /did not say who it is|nothing to press|sends the settings the board says it lacks.*did not happen/i,
  },
  {
    name: 'the-pass-gate-compares-whole-lines',
    why: 'a board whose passing taps corrected its line stopped matching its own board file, so Install tested it again',
    from: 'testedAs(F.passedLine.line) === testedAs(line)',
    to: 'F.passedLine.line === line   /* mutant */',
    journey: 'tested-board-installed-again',
    mustSay: /tested again/,
  },
  {
    name: 'the-panel-s-chip-believed-over-the-loader',
    sources: FOUR_CHIPS,
    why: 'the fault of 2026-12-25: a board was refused because the panel named a chip the page had already read itself; the guards #239 put here (`!S.chipRead`, `chipNamed`) are what this plants past',
    from: "!S.sending && S.pending.chip && !S.chipRead && chipNamed(m.chip) && m.chip !== S.pending.chip) {",
    to: "!S.sending && S.pending.chip && m.chip && m.chip !== S.pending.chip) {   /* mutant */",
    journey: 'p4-board-installs',
    mustSay: /has an unknown chip.*believed over it/i,
  },
  {
    name: 'a-skipped-touch-test-called-a-pass',
    why: 'the fault of 2026-12-25: a touch test skipped before the first tap printed "The test passed"',
    from: "testGoOn('test.touch.going.skipped'); }",
    to: 'testGoOn(false); }   /* mutant */',
    journey: 'touch-test-skipped',
    mustSay: /test passed.*no touch record said it passed/i,
  },
  {
    name: 'a-failed-touch-test-called-a-pass',
    why: 'the fault of 2026-12-25: a touch test whose taps all missed printed "The test passed"',
    from: "touchSkip: () => testGoOn(untouched ? 'test.touch.going.skipped' : failed ? 'test.touch.going.failed' : 'test.touch.going.cannot')",
    to: 'touchSkip: () => testGoOn(false)   /* mutant */',
    journey: 'touch-test-failed',
    mustSay: /test passed.*no touch record said it passed/i,
  },
  {
    name: 'not-knowing-called-a-failure',
    why: 'the fault of 2026-12-25: "I do not know" printed "The settings did not pass the test"',
    from: "{ testCannot('unanswered'); return; }",
    to: "{ testFailed('test.fail'); return; }   /* mutant */",
    journey: 'answers-not-known',
    mustSay: /did not pass the test.*not knowing an answer is not the board failing/i,
  },
  // ---- planted by a second reader on 2026-12-26, when eleven of these twelve passed unnoticed
  {
    name: 'success-said-after-a-lost-write',
    why: 'a write the pulled cable cut short was called "The settings are on the board"',
    from: 'if (lostPort) { banner(\'warn\', esc(FP.say(error.boardTouched ? \'flash.lost.writing\' : \'flash.lost\', {again: label})) + hiddenToo); again(); return; }',
    to: 'if (lostPort) { prog(100, FP.say(\'page.flash.setup\')); showResult(\'<div class="notice good"><strong>\' + esc(FP.say(\'page.settings.on\')) + \'</strong></div>\'); setPhase(\'complete\'); return; }',
    journey: 'port-lost-mid-write',
    mustSay: /settings are on the board.*never said it holds settings/i,
  },
  {
    name: 'the-second-try-is-dead',
    why: 'the button offered after a lost cable did nothing',
    from: '$(\'writeAgain\').onclick = () => retry(true); };',
    to: '$(\'writeAgain\').onclick = () => {}; };',
    journey: 'port-lost-mid-write',
    mustSay: /led nowhere|did not happen|offered no second try|no verdict|ended null/i,
  },
  {
    name: 'stored-settings-never-acknowledged',
    why: 'the page took no notice of a panel that came back with its settings stored, and never said so',
    from: '    if (S.settled && m.cfg === \'stored\') {',
    to: '    if (S.settled && m.cfg === \'stored\') { return;',
    journey: 'picked-board-tested',
    mustSay: /never said that the settings are on the board/i,
  },
  {
    name: 'another-boards-settings-sent',
    why: 'the settings of another model went to the picked board',
    from: 'try { sealed = sealSetup(setupLine(rec)); }',
    to: 'try { sealed = sealSetup(setupLine(rec).replace(\'id=dlc35010r\', \'id=esp32_s3_box\').replace(\'sig=10,11,12,46,4,5,38\', \'sig=7,6,-1,5,4,48,45\')); }',
    journey: 'picked-board-tested',
    mustSay: /settings that are not the picked board/i,
  },
  {
    name: 'german-card-throws-on-a-silent-panel',
    why: 'a text missing in German broke the card for a panel that says nothing',
    from: '    const silent = ident === WAITED_IN_SILENCE,',
    to: '    if (PAGE_LANG === \'de\' && ident === WAITED_IN_SILENCE) throw new TypeError(\'no such text\');\n    const silent = ident === WAITED_IN_SILENCE,',
    journey: 'silent-after-the-install-in-german',
    mustSay: /threw in the browser.*no such text/i,
  },
  {
    name: 'german-page-throws-while-storing',
    why: 'a text missing in German broke the page while the settings were stored',
    from: '      prog(90, FP.say(\'page.send.stored\'));',
    to: '      if (PAGE_LANG === \'de\') throw new TypeError(\'no such text\');\n      prog(90, FP.say(\'page.send.stored\'));',
    journey: 'picked-board-tested-in-german',
    mustSay: /threw in the browser.*no such text/i,
  },
  {
    name: 'an-update-erases-the-settings',
    why: 'Update erased the settings it promises to keep, and the page quietly sent its own in their place',
    from: '  const erasing = !!flasher.erase && !picked.update;',
    to: '  const erasing = true;',
    journey: 'update-keeps-settings',
    mustSay: /came up without the settings it had/i,
  },
  {
    name: 'development-ignored',
    why: 'Development was chosen and the production image written',
    from: '    S.dev = dev; S.devAgreed = false;',
    to: '    S.dev = false; S.devAgreed = false;',
    journey: 'dev-channel',
    mustSay: /production image was written/i,
  },
  {
    name: 'the-chip-check-is-gone',
    why: 'the page no longer said that the chip it found is not the picked board\'s',
    from: 'if (flasher.want && chip !== flasher.want) return {build: null, wrong: true};',
    to: 'if (false) return {build: null, wrong: true};',
    journey: 'wrong-chip',
    mustSay: /says that this is another chip|had to leave alone/i,
  },
  {
    name: 'the-send-button-is-dead',
    why: 'the only button on the card of a silent panel did nothing',
    from: '    $(\'sendCfg\').onclick = () => doSend(rec);\n    if (waited)',
    to: '    $(\'sendCfg\').onclick = () => {};\n    if (waited)',
    journey: 'silent-after-the-install',
    mustSay: /never offered to send the settings again/i,
  },
  {
    name: 'a-pane-over-every-button',
    why: 'an invisible layer over the page took every press',
    from: '  const boardSpeaking = () => S.lines > 0',
    to: '  document.head.insertAdjacentHTML(\'beforeend\', \'<style>body::after{content:"";position:fixed;inset:0;z-index:2147483647}</style>\');\n  const boardSpeaking = () => S.lines > 0',
    journey: 'picked-board-tested',
    mustSay: /could not be pressed.*lies over it/i,
  },
  {
    name: 'the-kept-check-never-told',
    why: 'the panel kept the settings and the page never said so',
    from: '  function onConfirm(message) {',
    to: '  function onConfirm(message) {\n    if (message && message.state === \'kept\') return;',
    journey: 'picked-board-tested',
    mustSay: /did not reach its end/i,
  },
  {
    name: 'the-record-loses-its-answers',
    why: 'the record a person sends to a helper held `undefined` and an unknown chip',
    from: '    put($(\'flashLog\'), text);',
    to: '    put($(\'flashLog\'), text + \'\\nasked bars: undefined\\nchip unknown, mac ending unknown\');',
    journey: 'picked-board-tested',
    mustSay: /record stores "undefined"/i,
  },
  // ---- planted by the suite's own author on the same day; none was noticed before a run was compared with its recording
  {
    name: 'the-image-is-written-damaged',
    why: 'one byte of every image was changed on its way to the board',
    from: '    file.data = held.get(file.part.path);',
    to: '    file.data = held.get(file.part.path).slice(); file.data[file.data.length - 1] ^= 255;',
    journey: 'picked-board-tested',
    mustSay: /the page wrote on the board/i,
  },
  {
    name: 'settings-sent-twice',
    why: 'the board was given its settings twice and restarted twice',
    from: '    write(sealed);   // no Wi-Fi',
    to: '    write(sealed); write(sealed);   // no Wi-Fi',
    journey: 'picked-board-tested',
    mustSay: /the page sent the board/i,
  },
  {
    name: 'the-password-kept-in-the-browser',
    why: 'the typed Wi-Fi password stayed in the browser for whoever uses it next',
    from: "    environment.send('setup ssid=' +",
    to: "    localStorage.setItem('lastNetwork', password); environment.send('setup ssid=' +",
    journey: 'wifi-typed-after-the-install',
    mustSay: /typed password is in/i,
  },
  {
    name: 'english-on-a-german-page',
    why: 'one sentence of the German page was English',
    from: 'String(own(key) || (env.strings[env.lang] || {})[key]',
    to: "String(own(key) || (key === 'confirm.kept' ? '' : (env.strings[env.lang] || {})[key])",
    journey: 'picked-board-tested-in-german',
    mustSay: /what the page showed|did not reach its end/i,
  },
  {
    name: 'another-boards-name-on-the-card',
    why: 'the card of the picked board carried the name of another',
    from: "'<span class=\"head-name\">' + esc(b.name) + '</span>' + badges(b);",
    to: "'<span class=\"head-name\">' + 'Some other board 7' + '</span>' + badges(b);",
    journey: 'picked-board-tested',
    mustSay: /what the page showed/i,
  },
  {
    name: 'the-copy-of-the-flash-is-short',
    why: 'the copy of the flash a person keeps lacked its last block',
    from: "URL.createObjectURL(new Blob(parts))",
    to: "URL.createObjectURL(new Blob(parts.slice(0, -1)))",
    journey: 'flash-copied-first',
    mustSay: /copy of the flash is not what the board held/i,
  },
  {
    name: 'not-this-port-writes-anyway',
    why: 'the answer that this is another board was taken for a yes',
    from: "[['flashUse', true], ['flashNot', false]]",
    to: "[['flashUse', true], ['flashNot', true]]",
    journey: 'not-this-port',
    mustSay: /after a no the page offers no other port|had to leave alone/i,
  },
  {
    name: 'the-refusal-to-share-is-lost',
    why: "the person refused to share and the settings written with the image did not say so",
    from: "NVS.trial()) : []).concat(NVS.share(shareOff())",
    to: "NVS.trial()) : []).concat(NVS.share(false)",
    journey: 'refused-to-share-on-the-second-install',
    mustSay: /the page wrote on the board/,
  },
  {
    name: 'the-password-is-trimmed',
    why: "a password that ends in a space was written without it",
    from: "password = field('wifiPass');",
    to: "password = field('wifiPass').trim();",
    journey: 'wifi-typed-after-the-install',
    mustSay: /another Wi-Fi than the person typed/,
  },
  {
    name: 'the-wrong-mirror-is-turned',
    why: "the person said the picture is mirrored and the page turned the other mirror",
    from: "'mirror_x=' + wiring[1], 'mirror_y=' + wiring[2]).join",
    to: "'mirror_x=' + wiring[2], 'mirror_y=' + wiring[1]).join",
    journey: 'picture-stands-mirrored',
    mustSay: /after "mirrored" the panel was sent/,
  },
  {
    name: 'the-copied-address-is-short',
    why: "the address for another browser lost its path",
    from: "copy(location.href, FP.say(",
    to: "copy(location.origin, FP.say(",
    journey: 'browser-without-a-cable',
    mustSay: /not the address of the page/,
  },
  {
    name: 'a-size-lists-the-wrong-boards',
    why: "a size in the menu listed other boards",
    from: "'3-4': [3, 4]",
    to: "'3-4': [4, 4]",
    journey: 'list-narrowed-by-size-and-chip',
    mustSay: /the list holds/,
  },
  {
    name: 'the-second-write-stays-fast',
    why: "an adapter that loses bytes at high speed was written at high speed again",
    from: "try { result = await romSession(flasher, choose, ROM_BAUD, true);",
    to: "try { result = await romSession(flasher, choose, baud, true);",
    journey: 'write-fails-at-high-speed',
    mustSay: /test of a working board ended/,
  },
  {
    name: 'the-blue-tile-is-red',
    why: "the answer Blue stood on a red tile",
    sources: [{file: 'tools/mksite.py', from: "[data-colour=blue]{--swatch:#3b8ef0;", to: "[data-colour=blue]{--swatch:#e8402c;"}],
    journey: 'picked-board-tested',
    mustSay: /232, 64, 44/,
  },
  {
    name: 'the-consent-stays-ticked',
    why: "Development chosen a second time was already agreed to",
    from: "S.dev = dev; S.devAgreed = false;",
    to: "S.dev = dev;",
    journey: 'channel-chosen-and-taken-back',
    mustSay: /its consent is already ticked/,
  },
  {
    name: 'a-failed-deletion-is-forgotten',
    why: "the service did not delete the record and the page never asked again",
    from: ".map(held => (failed.has(held.id) ? Object.assign({}, held, {del: true}) : held)));",
    to: ".filter(held => !failed.has(held.id)));",
    journey: 'record-not-deleted-at-first',
    mustSay: /the page asks for the deletion again/,
  },
  {
    name: 'a-forgotten-board-comes-back',
    why: "Forget left the board in the browser",
    from: "      this.drop('board:' + mac);\n      this.write('index', this.index().filter(m => m !== mac));",
    to: "",
    journey: 'kept-setup-looked-up-and-forgotten',
    mustSay: /forgotten board leaves the list/,
  },
  {
    name: 'the-shop-address-is-dropped',
    why: "the description of a board went out without the shop's address",
    from: "model: m.model, shop_url: m.shop_url, licence",
    to: "model: m.model, licence",
    journey: 'board-described-for-the-database',
    mustSay: /the service was sent/,
  },
  {
    name: 'the-memory-kinds-are-swapped',
    why: "the small memory was taken for the large one",
    from: "{1: 'oct', 2: 'quad'}",
    to: "{1: 'quad', 2: 'oct'}",
    journey: 'little-memory-in-the-package',
    mustSay: /had to leave alone/,
  },
  {
    name: 'a-skipped-check-is-not-named',
    why: "the person skipped the check and the page never said that nothing was confirmed",
    from: "    F.proof = {url: null}; if (env.enter) env.enter('check');   // the card that says so, after the Wi-Fi step hid it\n",
    to: "    F.proof = {url: null};\n",
    journey: 'the-panel-check-is-skipped',
    mustSay: /never said that the setup was kept without a check|did not reach its end/,
  },
  {
    name: 'a-german-sentence-says-the-opposite',
    why: 'the German page said the settings stay while the install erases them',
    sources: [{file: 'tools/i18n/fingerprint.de.json', from: 'Alles auf dem Board wird gelöscht, auch die gespeicherten Einstellungen;', to: 'Die gespeicherten Einstellungen auf dem Board bleiben erhalten;'}],
    command: ['node', 'tools/journeys/property_selftest.js'],
    mustSay: /flash\.settings\.replaced/,
  },
  {
    name: 'the-second-install-has-no-verdict',
    why: "a board installed a second time in the same tab stood on Waiting for your answer with nothing to press",
    sources: [{file: 'tools/fpflow.js', from: 'run.confirm = run.proof = null;', to: '{ }'},
              {file: 'tools/fpflow.js', from: ".includes(flow.confirm.state)) flow.confirm = flow.proof = null;", to: ".includes(flow.confirm.state)) { }"}],
    journey: 'tested-board-installed-again',
    mustSay: /did not reach its end|threw/,
  },
  {
    name: 'the-second-install-forgets-its-verdict',
    why: "the board named itself only after its check, and the page took Kept or the Wi-Fi question off the screen",
    from: "if (S.oneGo && !S.settled && m.cfg === 'stored'",
    to: "if (false && !S.settled && m.cfg === 'stored'",
    journey: 'tested-board-installed-again',
    mustSay: /did not reach its end/,
  },
  {
    name: 'the-panel-is-started-for-ever',
    why: "a panel that never stayed was started again and again, and the person was never told",
    from: "if (S.handoverRetries++ >= 1) {",
    to: "if (false) {",
    journey: 'the-panel-does-not-stay',
    mustSay: /never offered a way on/,
  },
  {
    name: 'a-hung-panel-leaves-the-wifi-question',
    why: 'after a panel that hung and went back, the detection card had no button to start with',
    from: "FP.forgetVerdict(); WIFI.reset();   // what was asked or said of these settings",
    to: "FP.forgetVerdict();   // what was asked or said of these settings",
    journey: 'the-panel-hangs-and-does-not-stay',
    mustSay: /nothing to start the detection with/,
  },
  {
    name: 'the-parts-are-counted-from-zero',
    why: 'the page said that part 0 of 8 is being installed',
    sources: [{file: 'tools/fpflow.js', from: "say('flash.writing', {part: part + 1, parts", to: "say('flash.writing', {part, parts"}],
    journey: 'picked-board-tested',
    mustSay: /counts part 0 of/,
  },
  {
    name: 'a-failure-looks-like-progress',
    why: 'a failed step was written in the colour of one that goes well',
    sources: [{file: 'tools/mksite.py', from: '.prog.err .msg{color:var(--warn)}', to: ''}],
    journey: 'port-lost-mid-write',
    mustSay: /in the colour of a step that goes well/,
  },
  {
    name: 'export-saves-no-file',
    why: 'Export showed the list and saved no file',
    sources: [{file: 'tools/mksite.py', from: '    a.click();\n    setTimeout(() => URL.revokeObjectURL(a.href), 1000);', to: '    setTimeout(() => URL.revokeObjectURL(a.href), 1000);'}],
    journey: 'kept-setup-looked-up-and-forgotten',
    mustSay: /Export saved no file/,
  },
  {
    name: 'an-imported-backlight-is-inverted',
    why: 'an imported board was given its backlight the wrong way round',
    sources: [{file: 'tools/fpflow.js', from: "if (src.backlight_active === 'low') pins", to: "if (src.backlight_active !== 'low') pins"}],
    command: ['node', 'tools/test_page.js', 'test_page_fp'],
    mustSay: /its backlight is lit by a low pin/,
  },
  {
    name: 'a-kept-network-is-called-none',
    why: 'the page said that a board with Wi-Fi settings has none, after the person kept them',
    sources: [{file: 'tools/fpflow.js', from: "say(card.board === 'had' ? 'wifi.board.had' : 'wifi.offline');", to: "say('wifi.offline');"}],
    command: ['node', 'tools/test_page.js', 'test_page_wifi'],
    mustSay: /still says that the board has them/,
  },
  {
    name: 'a-german-sentence-says-the-opposite',
    why: 'the German page said that a deletion was confirmed when the service had not confirmed it, in a list no journey opens',
    sources: [{file: 'tools/i18n/session.de.json', from: 'hat die Löschung nicht bestätigt;', to: 'hat die Löschung bestätigt;'}],
    command: ['node', 'tools/journeys/property_selftest.js'],
    mustSay: /sentences nobody has read since they changed.*session\.ss\.delfail/,
  },
  {
    name: 'the-box-on-the-detection-card-counts-for-nothing',
    why: 'the person refused to share before the detection and the page shared all the same',
    sources: [{file: 'tools/mksite.py', from: "$('shareOff').checked = $('detectShareOff').checked; ", to: ''}],
    journey: 'nothing-shared-from-the-detection-card',
    mustSay: /told the service that the person shares, after they refused/,
  },
  {
    name: 'a-filter-stays-lit',
    why: 'a filter of the list that was switched off again still looked chosen',
    sources: [{file: 'tools/mksite.py', from: "setAttribute('aria-pressed', String(toggles[key]))", to: "setAttribute('aria-pressed', 'true')"}],
    journey: 'board-found-by-search',
    mustSay: /still looks chosen/,
  },
  {
    name: 'the-second-board-is-taken-for-the-first',
    why: "the board plugged in after a finished one was not asked which board it is",
    from: '  function unknownBoard() {',
    to: '  function unknownBoard() {\n    return;',
    journey: 'a-second-board-is-detected',
    mustSay: /page\.other\.unnamed/,
  },
  {
    name: 'a-damaged-file-is-written',
    why: "a file that arrived damaged was written to the board",
    from: "      if (await partDigest(flasher, data) !== part.sha256) throw failed('flash.download.hash');\n",
    to: "",
    journey: 'a-file-arrives-damaged',
    mustSay: /leave alone|did not reach its end/,
  },
  {
    name: 'a-busy-server-ends-the-install',
    why: "one refused download ended the install",
    from: "if (attempt === PART_BACKOFF_MS.length) throw failed",
    to: "if (attempt === 0) throw failed",
    journey: 'the-server-is-busy-for-a-moment',
    mustSay: /test of a working board ended/,
  },
  {
    name: 'the-boot-header-is-rewritten',
    why: "the write forced a flash mode the board may not be wired for",
    from: "flashMode: 'keep'",
    to: "flashMode: 'qio'",
    journey: 'picked-board-tested',
    mustSay: /boot header rewritten/,
  },
  {
    name: 'the-board-is-left-in-its-loader',
    why: "nothing restarted the board after the write",
    from: "loader.after('hard_reset')",
    to: "loader.after('no_reset')",
    journey: 'picked-board-tested',
    mustSay: /test of a working board ended/,
  },
  {
    name: 'a-long-card-does-not-scroll',
    why: "buttons below the edge of a card could not be reached",
    sources: [{file: "tools/mksite.py", from: ".card-body{overflow:auto;", to: ".card-body{overflow:hidden;"}],
    journey: 'channel-chosen-and-taken-back-in-german',
    mustSay: /does not scroll/,
  },
  {
    name: 'the-bar-has-no-share-of-its-width',
    why: "the progress bar hardly moved",
    from: "Math.max(0, Math.min(100, pct)) + '%';",
    to: "Math.max(0, Math.min(100, pct)) + 'px';",
    journey: 'picked-board-tested',
    mustSay: /progress bar has no share/,
  },
  {
    name: 'no-warning-while-it-writes',
    why: "the page did not say to leave the cable in while it wrote",
    from: "$('unplug').hidden = !what || asks",
    to: "$('unplug').hidden = !what || what === 'writing' || asks",
    journey: 'picked-board-tested',
    mustSay: /leave the cable in/,
  },
  {
    name: 'austria-reads-english',
    why: "only de-DE was taken for German",
    from: "(String(navigator.language || 'en').slice(0, 2) === 'de' ? 'de' : 'en');",
    to: "(String(navigator.language || 'en') === 'de-DE' ? 'de' : 'en');",
    journey: 'announces-normally-in-german',
    mustSay: /lacks "\{cards\.select\}"/,
  },
  {
    name: 'the-repair-forgets-the-refusal',
    why: "a person who refused to share was reported as sharing when the colours were put right",
    from: "{client: payloadClient(), share: !env.shareOff(), claimed_board: job.board}",
    to: "{client: payloadClient(), share: true, claimed_board: job.board}",
    journey: 'colours-put-right-without-sharing',
    mustSay: /after they refused/,
  },
  {
    name: 'the-panel-stores-the-refusal-the-wrong-way-round',
    why: "the panel shared its reports when the person had refused",
    sources: [{file: "panel/main/panel_setup.c", from: "screen_confirm_share(share[0] == '1');", to: "screen_confirm_share(share[0] == '0');"}],
    journey: 'nothing-shared-nothing-identified',
    mustSay: /although the person refused/,
  },
  {
    name: 'the-repaired-board-ends-in-an-error',
    why: "after a repaired test the page threw before it offered help",
    from: "B().suggestLabels(ids, F.lib || {});",
    to: "B().suggestLabels(ids, F.lib);",
    journey: 'colours-put-right',
    mustSay: /reading 'catalogue'/,
  },
  {
    name: 'a-settings-line-in-one-burst',
    why: 'a panel on native USB lost part of a settings line sent faster than it reads',
    from: "const LINE_CHUNK = 64, LINE_PACE_MS = 10;",
    to: "const LINE_CHUNK = 4096, LINE_PACE_MS = 0;",
    journey: 'picked-board-tested',
    mustSay: /bytes went out at once/,
  },
  {
    name: 'copy-gives-the-first-boards-line',
    why: "Copy on the second kept board gave the first board's settings",
    from: "const rec = mem.get(b.dataset.copy);",
    to: "const rec = mem.all()[0];",
    journey: 'kept-setup-looked-up-and-forgotten',
    mustSay: /another board's line/,
  },
  {
    name: 'square-to-touch-not-marked',
    why: "the touch map no longer showed which square to touch",
    from: '  const boardSpeaking = () => S.lines > 0',
    to: "  document.head.insertAdjacentHTML('beforeend', '<style>.fpmap i[data-state=now]{background:none !important;border:3px dashed var(--line-2) !important;outline:none !important}</style>');\n  const boardSpeaking = () => S.lines > 0",
    journey: 'answered-test-installs',
    mustSay: /does not mark the square/,
  },
  {
    name: 'browser-reasons-swapped',
    why: "a browser without a serial port was told that it is Firefox",
    from: "FIREFOX ? 'page.browser.firefox' : 'page.browser.text'",
    to: "FIREFOX ? 'page.browser.text' : 'page.browser.firefox'",
    journey: 'browser-without-a-cable',
    mustSay: /page\.browser/,
  },
  {
    name: 'revert-reason-names-swapped',
    why: "the panel gave taps that missed as the reason of a check nobody touched",
    sources: [{file: "panel/main/screen_confirm.c", from: "return reason == CONFIRM_REASON_TIMEOUT ? \"timeout\" : reason == CONFIRM_REASON_RESTARTED ? \"restarted\"\n         : reason == CONFIRM_REASON_DIGITS ? \"digits\" : reason == CONFIRM_REASON_MISSES ? \"misses\"", to: "return reason == CONFIRM_REASON_TIMEOUT ? \"misses\" : reason == CONFIRM_REASON_RESTARTED ? \"restarted\"\n         : reason == CONFIRM_REASON_DIGITS ? \"digits\" : reason == CONFIRM_REASON_MISSES ? \"timeout\""}],
    journey: 'glass-check-reverts',
    mustSay: /nobody tapped beside a mark/,
  },
  {
    name: 'corners-touched-named-as-missed',
    why: "the panel named the corners that were reached as the missed ones",
    sources: [{file: "panel/main/screen_confirm.c", from: "corner_list(unreached, sizeof(unreached), \"unreached\", ~ask->reached & CONFIRM_ALL_CORNERS);", to: "corner_list(unreached, sizeof(unreached), \"unreached\", ask->reached & CONFIRM_ALL_CORNERS);"}],
    journey: 'glass-check-reverts',
    mustSay: /as not reached/,
  },
  {
    name: 'clipboard-refused-says-nothing',
    why: "the browser refused the clipboard and Copy did nothing at all",
    from: "navigator.clipboard.writeText(text).then(done, () => fallback());",
    to: "navigator.clipboard.writeText(text).then(done, () => {});",
    journey: 'kept-setup-looked-up-and-forgotten',
    mustSay: /copy the line by hand after the browser refused/,
  },
  {
    name: 'forget-without-asking',
    why: "one press lost a kept board, with no question",
    from: "if (confirm(FP.say('page.forget', {board: b.dataset.forget}))) {",
    to: "{",
    journey: 'kept-setup-looked-up-and-forgotten',
    mustSay: /was never asked/,
  },
  {
    name: 'reopens-the-other-board',
    why: "after the write the page opened the other board that was plugged in",
    from: "const rank = p => (p === installPort ? 0 : sameDevice(sigOf(p), portSig) ? 1 : 2);",
    to: "const rank = p => (p === installPort ? 2 : sameDevice(sigOf(p), portSig) ? 1 : 0);",
    journey: 'another-board-stays-plugged-in',
    mustSay: /turned to the other board/,
  },
  {
    name: 'any-code-keeps-the-screen',
    why: "the panel took any two digits for the number on its glass",
    sources: [{file: "panel/main/screen_confirm.c", from: "    if (!strcmp(typed, ask->digits)) {", to: "    if (strlen(typed) == 2) {"}],
    journey: 'a-wrong-number-first',
    mustSay: /took a number that is not the one/,
  },
  {
    name: 'the-kept-check-is-forgotten',
    why: 'after a second install the page took back that the screen had kept the setup and asked to confirm it again',
    from: "FP.glassKept() && WIFI.phase() !== 'stored'",
    to: 'false',
    journey: 'touch-test-skipped',
    mustSay: /did not reach its end/,
  },
  {
    name: 'imported-porches-swapped',
    why: 'the two porches of an imported RGB screen were given to the board the wrong way round',
    sources: [{file: 'tools/fpflow.js', from: 'hbp: timing.hsync_back', to: 'hbp: timing.hsync_front'}],
    command: ['node', 'tools/test_page.js', 'test_page_fp'],
    mustSay: /the panel is sent the imported timing/,
  },
  {
    name: 'missed-touch-counts-swapped',
    why: 'the page counted a first missed touch as three of one',
    from: "{n: Number(message.misses) || 1, of: Number(message.of) || 3}",
    to: "{n: Number(message.of) || 3, of: Number(message.misses) || 1}",
    journey: 'the-first-touch-misses',
    mustSay: /confirm\.missed n=3 of=1/,
  },
  {
    name: 'the-asked-bar-is-not-marked',
    why: 'the picture of the bars did not show which one the question means',
    sources: [{file: 'tools/mksite.py', from: '.fpprev[data-asking] .fpsw:not([data-asked]){opacity:.3}', to: ''},
              {file: 'tools/mksite.py', from: '.fpprev .fpsw[data-asked]{outline:3px solid var(--accent);outline-offset:1px}', to: ''}],
    journey: 'answered-test-installs',
    mustSay: /does not show which bar is asked/,
  },
  {
    name: 'an-untried-board-warns-in-english',
    why: 'a German reader was warned in English that a board will hardly work',
    sources: [{file: 'tools/mksite.py', from: 'untried.unlikely[PAGE_LANG]', to: 'untried.unlikely.en'}],
    command: ['node', 'tools/test_page.js', 'test_page_session'],
    mustSay: /de: the callout/,
  },
  {
    name: 'greyed-buttons-look-live',
    why: 'a button that takes no press was drawn like one that does',
    sources: [{file: 'tools/mksite.py', from: '#cards :disabled{opacity:.45;cursor:not-allowed}', to: ''}, {file: 'tools/mksite.py', from: '.btn:disabled{{opacity:.45;cursor:default}}', to: ''}],
    journey: 'record-deleted',
    mustSay: /takes no press and looks as if it did/,
  },
  {
    name: 'the-delete-button-covers-the-card',
    why: 'the button that deletes the record lay over the buttons of the card',
    sources: [{file: 'tools/mksite.py', from: '#fpDelete{position:fixed;right:16px;bottom:16px;', to: '#fpDelete{position:fixed;right:16px;bottom:110px;'}],
    journey: 'record-deleted',
    mustSay: /lies over/,
  },
  {
    name: 'a-german-sentence-is-english',
    why: 'the German page showed the English sentence on the card for another layout',
    sources: [{file: 'tools/i18n/fingerprint.de.json', from: GERMAN_LAYOUT, to: ENGLISH_LAYOUT}],
    command: ['node', 'tools/test_page.js', 'test_page_strings'],
    mustSay: /German is the English text: flash\.layout\.text/,
  },
  {
    name: 'sync-flags-reversed',
    why: 'the image written to an RGB board held its sync and clock polarities in the wrong order',
    sources: [{file: 'tools/nvsimage.js', from: '(all[7] >> bit) & 1', to: '(all[7] >> (3 - bit)) & 1'}],
    command: ['node', 'tools/test_page.js', 'core'],
    mustSay: /rgb flags 1 set rhsl and nothing else/,
  },
  {
    name: 'the-green-square-is-red',
    why: 'the page asked for a tap on a green square and the board drew a red one',
    sources: [{file: 'probe/main/touch.c', from: 'probe_mark_corner(mark, 0x07E0)', to: 'probe_mark_corner(mark, 0xF800)'}],
    journey: 'picked-board-tested',
    mustSay: /the test of a working board ended|did not reach its end/,
  },
];

const storyOf = mutant => (mutant.journey ? journeyNamed(mutant.journey).story : '');
function journeyNamed(id) {
  const found = JOURNEYS.find(journey => journey.id === id);
  if (!found) throw new Error('mutants.js names a journey the table does not have: ' + id);
  return found;
}

// The edits of source files a plant needs before the site is built. A journey held on a fault of the page is red before
// anything is planted, so the plant goes on top of the row's repair.
function sourceEdits(mutant) {
  const row = mutant.journey && require('./held').rows().find(one => one.kind === 'journey' && one.id === journeyNamed(mutant.journey).story && one.repair);
  return (mutant.sources || []).concat(row ? [row.repair] : []);
}

async function runMutant(mutant) {
  const {withSource} = require('./patchwork');
  if (mutant.command) {
    try {
      return await withSource(mutant.sources, async () => {
        const ran = require('child_process').spawnSync(mutant.command[0], mutant.command.slice(1), {cwd: require('./patchwork').ROOT, encoding: 'utf8'}), said = String(ran.stdout) + ran.stderr;
        return {name: mutant.name, caught: ran.status !== 0 && mutant.mustSay.test(said), saw: said.slice(0, 420) || 'nothing'};
      });
    } catch (error) { return {name: mutant.name, caught: false, saw: String(error.message)}; }
  }
  // The journey as the runner runs it, against a site built with the mutant in it and judged as every journey is.
  let said = '';
  try {
    const journey = {...journeyNamed(mutant.journey), mutant: {from: mutant.from, to: mutant.to}}, edits = sourceEdits(mutant);
    const work = fs.mkdtempSync(path.join(os.tmpdir(), 'mutant-')), run = () => runOne(journey, work, {repaired: edits.length > (mutant.sources || []).length});
    said = (edits.length ? await withSource(edits, run) : await run()).problems.join(' | ');
  } catch (error) {
    said = String((error && error.message) || error);
  }
  if (/did not run in the browser|target gone|NOT RUN|no answer within/.test(said)) return {name: mutant.name, caught: false, saw: said.slice(0, 420)};
  return {name: mutant.name, caught: mutant.mustSay.test(said), saw: said.slice(0, 420) || 'nothing'};
}

async function main() {
  const at = process.argv.indexOf('--only');   // not indexOf + 1: with no --only that is argv[0], the node binary
  const only = (at < 0 ? '' : process.argv[at + 1] || '').split(',').filter(Boolean);
  // A mutant whose journey is held with no repair cannot be planted: the journey does not reach a verdict even unplanted. It is named
  // with the row holding it rather than counted as caught, which is the one thing a silent skip must never do.
  const heldJourneys = new Map(require('./held').rows().filter(row => row.kind === 'journey' && !row.repair).map(row => [row.id, row]));
  const chosen = MUTANTS.filter(one => !only.length || only.includes(one.name));
  const holding = only.length ? [] : chosen.filter(one => heldJourneys.has(storyOf(one)));
  const planting = chosen.filter(one => !holding.includes(one));
  for (const one of holding) {
    const row = heldJourneys.get(storyOf(one));
    console.log(`HELD    ${one.name.padEnd(36)} its journey ${one.journey} is held on #${row.issue} until ${row.gone_by}`);
  }
  if (!planting.length) { console.error(`mutants: no mutant to plant${only.length ? ' named ' + only.join(',') : ''}, so nothing was checked`); return 2; }
  let missed = 0;
  const plant = async mutant => {
    const result = await runMutant(mutant);
    console.log(`${result.caught ? 'CAUGHT ' : 'MISSED '} ${mutant.name.padEnd(36)} ${mutant.why}\n        the suite said: ${result.saw}`);
    if (!result.caught) missed++;
  };
  // Plants in the built page share nothing and run side by side; one that edits the sources waits until nobody else reads them.
  await inParallel(planting.filter(one => !sourceEdits(one).length), 4, plant);
  for (const mutant of planting.filter(one => sourceEdits(one).length)) await plant(mutant);
  console.log(missed ? `mutants: ${missed} planted fault(s) the suite did not notice`
    : `mutants: every one of the ${planting.length} planted faults was caught`
      + (holding.length ? `; ${holding.length} could not be planted, each named above` : ''));
  return missed ? 1 : 0;
}

if (require.main === module) main().then(code => process.exit(code), error => { console.error(error); process.exit(1); });

module.exports = {MUTANTS, runMutant};
