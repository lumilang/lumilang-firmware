// @req WEB-57
// @req WEB-16
// The Wi-Fi step and card (WEB-57) on the flashing page against a fake board: that nothing asks before the screen test,
// the order, skip, the planted password, the board that already has settings, English and German. Run by tools/test_page.js.

'use strict';
const {fpSession, confirmOnGlass, loadPage, API} = require('./pageharness');   // namecheck: ok the harness's own exports
const {pickedAndStored, BOARD} = require('./test_page_fp');

const SSID = 'Workshop Net 7', PASS = 'planted-Pass-Ü-4711', ENCODED = 'planted-Pass-%C3%9C-4711';
const ENGLISH = new RegExp('\\b(the|and|your|skip|password|connect|network|settings|replace|stored|saved|device|panel works)\\b', 'i');
const setups = page => page.sim.sent.filter(line => line.startsWith('setup '));
const wifiLines = page => page.sim.sent.filter(line => / ssid=/.test(line));
const stepHtml = page => page.$('wifiStepHost').innerHTML;
// The markup the page ships, without the script: the card's own HTML lives in there as a string the step writes out.
const withoutScript = html => html.replace(new RegExp('<script[^]*?</script>', 'g'), '');
const visible = page => [page.$('wifiStepHost').textContent, page.$('wifiStatus').textContent, page.$('sendBox').textContent].join(' ');
const checkEnded = page => page.$('ssHelp').hidden === false && !page.sim.sent.some(line => line.startsWith('proof '));   // Get help follows the check (WEB-37)
// A key keeps the setup here, so the check ends after the Wi-Fi step with no proof (WEB-25).
const BY_KEY = {state: 'kept', input: 'keys'};
// Everything a server, a store or a log could have kept of the password.
const everything = page => [...page.requests.map(request => request.url + ' ' + (typeof request.body === 'string' ? request.body : '')),
  ...page.store.values(), ...page.session.values(), ...page.consoleLines, page.$('log').textContent, page.screen()].join('\n');
const leaked = page => [PASS, ENCODED].some(form => everything(page).includes(form));
const kept = (options = {}) => pickedAndStored(Object.assign({env: {debug: true}, wifi: false}, options));
async function typeAndSend(page, ssid = SSID, pass = PASS) {
  page.$('wifiSsid').value = ssid;
  page.$('wifiPass').value = pass;
  page.click('wifiSend');
  await page.clock.advance(50);
}

async function stepScenarios({check, scenario}) {
  await scenario('the first setup line has no Wi-Fi; the step follows the glass, nothing animates while the owner decides, and sending is one masked line (WEB-57)', async function order() {
    const page = await kept();
    check(setups(page).length === 1 && !/ ssid=| pass=/.test(setups(page)[0]), 'the first line is the configuration alone: ' + setups(page).join('|').slice(0, 80));
    check(stepHtml(page) === '' && !checkEnded(page), 'no Wi-Fi card before the glass has spoken');
    await confirmOnGlass(page, BY_KEY, 'wait');
    check(stepHtml(page).includes('id="wifiSend"') && /Wi-Fi \(optional\)/.test(visible(page)) && !checkEnded(page), 'then the card, and the check waits: ' + visible(page).slice(0, 120));
    check(page.$('progress').dataset.state === 'waiting' && page.$('progPct').textContent === '', 'the indicator is the one static waiting state, no progress');
    check(page.sim.sent.includes('wifi scan'), 'and the panel is asked what it hears');
    page.sim.say({t: 'wifi', ap: 'Cafe%20Net', rssi: -40, open: false});
    page.sim.say({t: 'wifi', scan: 1});
    await page.clock.advance(50);
    check(page.$('wifiNets').innerHTML.includes('value="Cafe Net"'), 'its answer becomes suggestions');
    await typeAndSend(page);
    const line = wifiLines(page)[0] || '';
    check(line === 'setup ssid=Workshop%20Net%207 pass=planted-Pass-%C3%9C-4711 mac=' + page.sim.mac, 'one setup line carries the Wi-Fi, percent-encoded, and the board it is for: ' + line.replace(PASS, '*'));
    check(page.$('log').textContent.includes('> setup ssid=Workshop%20Net%207 pass=********') && page.$('wifiPass').value === '', 'the log masks it and the field is emptied');
    page.sim.say({t: 'setup', stored: true, wifi: SSID, note: 'saved'});
    await page.clock.advance(50);
    check(/Saved on the board/.test(visible(page)) && !checkEnded(page), 'stored, the panel restarts');
    page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'x', panel: '480x480', wifi: true});
    await page.clock.advance(50);
    check(checkEnded(page) && /Wi-Fi: saved on the board/.test(page.cardSeen().body), 'the check ends and the card left on screen says so (WEB-116): ' + page.cardSeen().body.slice(0, 200));
  });

  await scenario('skipping sends nothing, says the panel shows its own screen, and the check ends; a refused line can be retried', async function skip() {
    const page = await kept();
    await confirmOnGlass(page, BY_KEY, 'wait');
    page.click('wifiSkip');
    await page.clock.advance(50);
    check(wifiLines(page).length === 0 && /Without Wi-Fi the panel shows its own screen/.test(page.cardSeen().body) && checkEnded(page), 'skipped, on the card left on screen (WEB-116): ' + page.cardSeen().body.slice(0, 200));
    check(page.$('progress').dataset.state !== 'waiting', 'the owner no longer waits');
    const failing = await kept();
    await confirmOnGlass(failing, BY_KEY, 'wait');
    await typeAndSend(failing);
    failing.sim.say({t: 'setup', stored: false, err: 'bad ssid'});
    await failing.clock.advance(50);
    check(/did not take it: bad ssid/.test(visible(failing)) && !checkEnded(failing), 'a refusal is named on the card, the step stays');
    await typeAndSend(failing);
    check(wifiLines(failing).length === 2, 'and it can be sent again');
    failing.sim.say({t: 'setup', stored: false, err: 'wrong board', note: 'refused.'});
    await failing.clock.advance(50);
    check(/This is another board; it stored nothing/.test(visible(failing)), 'a board swapped before this step is told as another board (WEB-115): ' + visible(failing).slice(0, 160));
    await confirmOnGlass(failing, BY_KEY, 'wait');
    await failing.clock.advance(500);
    check(!checkEnded(failing) && failing.$('side').dataset.view === 'wifi', 'a second verdict after a refusal still leaves the question open: ' + failing.$('side').dataset.view + ' ' + checkEnded(failing) + ' ' + failing.cardSeen().body.slice(0, 200));
  });

  await scenario('a board that already holds Wi-Fi says so, offers Change, and the page never claims it added it', async function had() {
    const page = await kept({wifi: true});
    await confirmOnGlass(page, BY_KEY, 'wait');
    check(/This board already had Wi-Fi settings/.test(visible(page)) && page.$('wifiFields').hidden === true && page.$('wifiChange').hidden === false, 'named, fields folded: ' + visible(page).slice(0, 200));
    page.click('wifiChange');
    check(page.$('wifiFields').hidden === false, 'Change opens the fields');
    page.click('wifiSkip');
    await page.clock.advance(50);
    check(wifiLines(page).length === 0 && checkEnded(page), 'and keeping them sends nothing');
    check(/already had Wi-Fi settings/.test(page.cardSeen().body) && !/Without Wi-Fi/.test(page.cardSeen().body), 'and the card left on screen still says that the board has them: ' + page.cardSeen().body.slice(0, 200));
  });

};

async function sharedScenarios({check, scenario}) {
  await scenario('no card before the screen test asks for a network, and no image the page writes can carry one (WEB-57)', async function askedLate() {
    const page = await kept();
    check(!/id="wifiSsid"|id="wifiPass"/.test(withoutScript(page.html)), 'the page’s own markup holds no credential field at all');
    check(!/wifiSsid|wifiPass/.test(page.screen()), 'and nothing on screen asks for one while the board is being installed: ' + page.screen().slice(0, 100));
    await confirmOnGlass(page, BY_KEY, 'wait');
    check(stepHtml(page).includes('id="wifiSsid"') && stepHtml(page).includes('id="wifiSkip"') && !stepHtml(page).includes('wifiDevice'),
          'the step is where it is asked, with Connect and Skip both offered (WEB-108)');
    const typed = await fpSession.oneGo({identify: true, fp: BOARD, ssid: SSID, pass: PASS, shareOff: true});
    check(wifiLines(typed).length === 1 && !typed.nvs.includes(Buffer.from(SSID)) && !typed.nvs.includes(Buffer.from('ssid')),
          'answered in the step, it goes as one serial line and the written NVS image names no ssid key');
    check(checkEnded(typed) && /Wi-Fi: saved on the board/.test(visible(typed)), 'and the board’s own answer is what the page reports: ' + visible(typed).slice(0, 120));
    const bare = await fpSession.oneGo({identify: true, fp: BOARD});
    check(checkEnded(bare) && wifiLines(bare).length === 0 && /Wi-Fi: not set/.test(visible(bare)), 'skipped, the board says not set: ' + visible(bare).slice(0, 120));
  });

  await scenario('the planted password reaches the board once and no server, store, log or screen, on both paths; the check can fail', async function planted() {
    const step = await kept();
    await confirmOnGlass(step, BY_KEY, 'wait');
    await typeAndSend(step);
    const carriers = step.sim.sent.filter(line => line.includes(PASS) || line.includes('%C3%9C'));
    check(!leaked(step) && carriers.length === 1 && carriers[0].startsWith('setup ssid='), 'the step: only the one serial line');
    const whole = await fpSession.oneGo({identify: true, fp: BOARD, ssid: SSID, pass: PASS, shareOff: true, env: {debug: true}});
    check(!leaked(whole) && !whole.nvs.includes(Buffer.from(PASS)), 'a whole run through the first flash: not in the image either');
    const mutant = await kept({mutate: [["address: () => S.mac, send: line => write(line, false),", "address: () => S.mac, send: line => { fetch(D.fp.api + '/v1/oops', {method: 'POST', body: line}); write(line, false); },"]]});
    await confirmOnGlass(mutant, BY_KEY, 'wait');
    await typeAndSend(mutant);
    check(leaked(mutant), 'with the password put into an API call, the same check fails');
  });
  await scenario('a board that prints the password while it stands in the field puts it into no log a person can copy (WEB-93)', async function echoed() {
    const echo = async mutate => {
      const page = await kept({mutate});
      await confirmOnGlass(page, BY_KEY, 'wait');
      page.$('wifiPass').value = PASS;
      page.sim.raw('joined with ' + PASS + ' on 7c:df:a1:00:48:48');
      await page.clock.advance(300);
      page.$('flashLogCopy').click();
      await page.clock.advance(5);
      return page.$('flashLog').textContent;
    };
    const text = await echo();
    check(/joined with/.test(text) && !text.includes(PASS), 'the line stands in the report, masked: ' + text.slice(-200));
    check((await echo([['maskedText(line, [typedPassword()])', 'line'], ["return maskedText(text.join('\\n'), secrets);", "return text.join('\\n');"]])).includes(PASS), 'mutation: without the masks it is there');
  });

};

async function storedScenarios({check, scenario}) {
  await scenario('a board that already holds settings gets a card with two buttons, and nothing is sent until one is pressed (WEB-57)', async function storedBranch() {
    const unknown = await fpSession({fp: BOARD, identify: true});
    unknown.sim.mode = 'panel';
    unknown.sim.say({t: 'panel', mac: unknown.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'old-board', panel: '480x480', wifi: false});
    await unknown.clock.advance(20000);
    const sendBox = page => page.$('banner').textContent + ' ' + page.$('sendBox').textContent;
    check(setups(unknown).length === 0 && /This board already has settings/.test(sendBox(unknown)) && unknown.$('storedUse') && !/Replace them/.test(sendBox(unknown)),
          'a board this browser has no record of: only Use the stored settings, nothing sent: ' + sendBox(unknown).slice(0, 160));
    const page = await loadPage({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: fpSession.service({})});
    await page.ready;
    await page.clock.advance(60);
    page.$('boardList').querySelectorAll('[data-pick]').find(x => x.dataset.pick === 'esp32-4848s040c').click();
    page.sim.mode = 'panel';
    await page.install('panel');
    page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'old-board', panel: '480x480', wifi: false});
    await page.clock.advance(20000);
    check(setups(page).length === 0 && /This board already has settings/.test(sendBox(page)) && /Use the stored settings/.test(sendBox(page)) && /Replace them with/.test(sendBox(page)),
          'with its record: both buttons, and twenty seconds later still nothing sent: ' + sendBox(page).slice(0, 200));
    page.click('storedReplace');
    await page.clock.advance(50);
    check(setups(page).length === 1 && setups(page)[0].startsWith('setup mac='), 'Replace sends the configuration, on the press');
    check(!/already has settings/.test(sendBox(page)), 'and the question it answered is gone: ' + sendBox(page).slice(0, 160));
    const using = await loadPage({probe: {mode: 'silent'}, env: {DF_SETUP_API: API}, service: fpSession.service({})});
    await using.ready;
    await using.clock.advance(60);
    using.$('boardList').querySelectorAll('[data-pick]').find(x => x.dataset.pick === 'esp32-4848s040c').click();
    using.sim.mode = 'panel';
    await using.install('panel');
    using.sim.say({t: 'panel', mac: using.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'old-board', panel: '480x480', wifi: false});
    await using.clock.advance(50);
    using.click('storedUse');
    await using.clock.advance(50);
    check(setups(using).length === 0 && /Using the settings stored/.test(sendBox(using)) && !/already has settings/.test(sendBox(using)), 'Use sends nothing, goes on to the glass and leaves no question behind');
  });

  const ONE_CARD = {
    en: {stored: /This board already has settings.*Nothing is sent until you press a button\./, use: 'Use the stored settings', none: /has no settings in this browser\. Choose it from the list, or detect it\./, ways: 'Choose the board from the list|Detect it'},
    de: {stored: /Dieses Board hat schon Einstellungen.*Es wird nichts gesendet, bis du eine Schaltfläche drückst\./, use: 'Gespeicherte Einstellungen verwenden', none: /hat in diesem Browser keine Einstellungen\. Wähle es aus der Liste oder erkenne es\./, ways: 'Board aus der Liste wählen|Erkennen'},
  };
  // Every button a person can see, the way back left out.
  const labels = page => page.cardSeen().actions.filter(action => action.look !== 'back').map(action => action.text).join('|');
  for (const [language, words] of Object.entries(ONE_CARD)) {
    await scenario('a panel that answers while the page offers to install it gets one card, not two that contradict each other (WEB-82, ' + language + ')', async function oneCard() {
      for (const [cfg, said, buttons] of [['stored', words.stored, words.use], ['none', words.none, words.ways]]) {
        const page = await fpSession({fp: BOARD, identify: true, page: {lang: language}});
        const before = labels(page);
        page.sim.mode = 'panel';
        page.sim.say({t: 'panel', mac: page.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg, id: cfg === 'none' ? '' : 'old-board', panel: '480x480', wifi: false});
        await page.clock.advance(20000);
        check(before !== '' && said.test(page.cardSeen().body) && labels(page) === buttons && setups(page).length === 0,
              cfg + ': first ' + before + '; then ' + page.cardSeen().body + ' [' + labels(page) + ']');
      }
    });
  }

  await scenario('the step and the stored-settings card speak German with none of the English left', async function german() {
    const page = await kept({lang: 'de'});
    await confirmOnGlass(page, BY_KEY, 'wait');
    check(/WLAN \(freiwillig\)/.test(page.$('wifiStepHost').textContent) && /Jetzt überspringen/.test(page.$('wifiStepHost').textContent), 'the step card: ' + page.$('wifiStepHost').textContent.slice(0, 100));
    check(!ENGLISH.test(page.$('wifiStepHost').textContent), 'no English on the step card: ' + page.$('wifiStepHost').textContent);
    page.$('wifiSsid').value = SSID;
    page.click('wifiSend');
    await page.clock.advance(50);
    const sending = page.$('wifiStepHost').textContent + page.$('wifiStatus').textContent;
    page.click('wifiSkip');
    const skipped = page.$('wifiStepHost').textContent + page.$('wifiStatus').textContent;
    check(/WLAN-Daten werden/.test(sending) && /Übersprungen/.test(skipped) && !ENGLISH.test(sending + skipped), 'the step in every state: ' + sending + ' | ' + skipped);
    const lone = await fpSession({fp: BOARD, identify: true, page: {lang: 'de'}});
    lone.sim.mode = 'panel';
    lone.sim.say({t: 'panel', mac: lone.sim.mac, chip: 'ESP32-S3', version: '0.1.0', cfg: 'stored', id: 'old-board', panel: '480x480'});
    await lone.clock.advance(50);
    check(/Dieses Board hat schon Einstellungen/.test(lone.$('banner').textContent) && /Gespeicherte Einstellungen verwenden/.test(lone.$('banner').textContent) && !ENGLISH.test(lone.$('banner').textContent),
          'the stored-settings card: ' + lone.$('banner').textContent);
  });
};

async function silenceScenarios({check, scenario}) {
  // @req WEB-57
  await scenario('an empty network name sends nothing, and a panel that never answers the Wi-Fi line is said after 20 s with the step still open (WEB-57)', async function unanswered() {
    const empty = await kept();
    await confirmOnGlass(empty, BY_KEY, 'wait');
    await typeAndSend(empty, '', PASS);
    check(wifiLines(empty).length === 0 && /type the network’s name first/.test(visible(empty)) && !checkEnded(empty), 'no name, nothing sent: ' + visible(empty).slice(0, 160));
    const silent = await kept();
    await confirmOnGlass(silent, BY_KEY, 'wait');
    await typeAndSend(silent);
    await silent.clock.advance(19000);
    check(!/the panel did not answer/.test(visible(silent)), 'not before its time');
    await silent.clock.advance(2000);
    check(/the panel did not answer/.test(visible(silent)) && !checkEnded(silent), 'said, and the step stays: ' + visible(silent).slice(0, 160));
    await typeAndSend(silent);
    check(wifiLines(silent).length === 2, 'and it can be sent again');
  });}

module.exports = async function wifiScenarios(runner) {
  await stepScenarios(runner);
  await silenceScenarios(runner);
  await sharedScenarios(runner);
  await storedScenarios(runner);
};
