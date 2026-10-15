// @req WEB-24
// The detect link under the list, the probe's warning, and the tooltip on the identification choice, against the generated
// page (tools/test_page.js runs this). What a ticked "Skip board identification" writes is tested beside the NVS image there.

'use strict';
const {loadSettled, generatePage} = require('./pageharness');

const TIP = 'While identifying, the board drives its pins with an estimated 0.07 mA for less than 1 ms each. ' +
  'This should have no impact on a display connected only to USB.';
const picks = P => P.$('boardList').querySelectorAll('[data-pick]');
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();

module.exports = async function skipScenarios({check, scenario}) {
  await scenario('"Can\u2019t find your board? Detect it" sits under the list and opens the detect panel with the warning and the safety lines', async function detect() {
    const html = generatePage(), P = await loadSettled({probe: {mode: 'silent'}, html});   // namecheck: ok the page handle this file's scenarios use
    await P.ready;
    await P.clock.advance(60);
    check(picks(P).length > 1 && !picks(P).some(x => x.dataset.pick === '__probe'), 'the list holds boards only');
    check(html.indexOf('id="detectOpen"') > html.indexOf('id="pickUnsupportedBox"') && html.includes('Can’t find your board? Detect it'),
          'the link comes after the list, under that name');
    check(html.includes('<section class="card" id="detectPanel" hidden>'), 'the detect panel is closed until it is asked for');
    P.click('detectOpen');
    check(P.$('detectPanel').hidden === false && P.$('boardCard').hidden === true, 'one click opens it');
    const warning = text(P.$('probeWarn').innerHTML);
    check(warning.includes('The probe can drive pins on your board with a low current'), 'it warns in plain words: ' + warning);
    check(['Power the board from USB only.', 'Disconnect any external equipment from it.',
           'Never flash a board that is connected to mains.'].every(line => warning.includes(line)), 'and carries the three safety lines: ' + warning);
    check(P.$('fpChoice').innerHTML.includes('No board service is set up') && !P.$('fpChoice').innerHTML.includes('id="fpIdentify"'),
          'without the service there is no Start detection: no probe mode outside a session');
    pick(P, 'esp32-4848s040c');
    check(P.$('detectPanel').hidden === true && P.$('boardCard').hidden === false && P.$('installGo'),
          'choosing a board from the list closes it and opens the board card');
    P.$('flow').dataset.view = 'side';
    P.click('sideBack');
    check(P.$('flow').dataset.view === 'list', 'on a phone, Back returns to the list');
  });

  await scenario('the probe warning is a plain sentence, with no legal wording', async function plain() {
    const html = generatePage();
    const warn = JSON.stringify(Object.entries(require('./i18n/fingerprint.en.json')).filter(([key]) => key.startsWith('probe.warn.')));
    check(warn.length > 0 && !new RegExp('liab|warrant|responsib|terms|agree|consent', 'i').test(warn), 'no legal terms: ' + warn.slice(0, 200));
  });

  await scenario('the tooltip carries the estimate exactly, and opens on focus, hover and tap, not on hover alone', async function tooltip() {
    const html = generatePage(), P = await loadSettled({probe: {mode: 'silent'}, html});
    check(html.includes('role="tooltip" id="fpTip" hidden>' + TIP + '</span>'), 'the words, exactly');
    check(!new RegExp('guarantee|certain|safe', 'i').test(TIP), 'an estimate, never a guarantee');
    check(html.includes('<input type="checkbox" id="skipIdent" aria-describedby="fpTip">'), 'the tick box is described by it, unticked');
    check(html.includes('aria-expanded="false" aria-controls="fpTip">'), 'and the button states whether it is open');
    const btn = P.$('fpTipBtn'), open = () => P.$('fpTip').hidden === false;
    check(html.includes('id="fpTip" hidden>') && P.$('skipIdent').checked !== true, 'closed at first');
    btn.fire('focus');
    check(open() && btn.getAttribute('aria-expanded') === 'true', 'keyboard focus opens it');
    btn.fire('blur');
    check(!open() && btn.getAttribute('aria-expanded') === 'false', 'and leaving closes it');
    btn.fire('mouseenter');
    check(open(), 'hover opens it');
    btn.fire('mouseleave');
    check(!open(), 'and leaves');
    btn.fire('mouseenter');
    btn.click();
    btn.fire('mouseleave');
    check(open(), 'a tap pins it open, as a touch screen has no hover to leave');
    btn.fire('keydown', {key: 'Escape'});
    check(!open(), 'Escape closes it');
    btn.click();
    btn.click();
    check(!open(), 'and a second tap');
  });

  function pick(P, id) { const b = picks(P).find(x => x.dataset.pick === id); if (b) b.click(); return !!b; }
};
