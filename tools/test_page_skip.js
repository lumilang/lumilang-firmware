// @req WEB-24
// The board picker's last entry, the probe's warning, and the tooltip on the identification choice, against the generated
// page (tools/test_page.js runs this). What a ticked "Skip board identification" writes is tested beside the NVS image there.

'use strict';
const {loadPage, loadSettled, generatePage} = require('./pageharness');

const TIP = 'While identifying, the board drives its pins with an estimated 0.07 mA for less than 1 ms each. ' +
  'This should have no impact on a display connected only to USB.';
const picks = P => P.$('boardList').querySelectorAll('[data-pick]');
const text = html => html.replace(new RegExp('<[^>]*>', 'g'), ' ').replace(new RegExp('\\s+', 'g'), ' ').trim();

module.exports = async function skipScenarios({check, scenario}) {
  await scenario('the picker ends with "Detect my board: use the probe", which shows the warning and the safety lines', async function detect() {
    const html = generatePage(), P = await loadSettled({probe: {mode: 'silent'}, html});
    await P.ready;
    await P.clock.advance(60);
    const all = picks(P), last = all[all.length - 1];
    check(all.length > 1 && last.dataset.pick === '__probe', 'the probe entry follows the boards on file: ' + all.map(x => x.dataset.pick).join(' '));
    check(P.$('boardList').innerHTML.includes('Detect my board: use the probe'), 'under that name');
    check(html.includes('<div id="probeWay" hidden>'), 'the probe way is closed until the entry is chosen');
    last.click();
    check(P.$('probeWay').hidden === false, 'choosing it opens the probe way');
    for (const id of ['probeWarn', 'probeWarn1']) {
      const w = text(P.$(id).innerHTML);
      check(w.includes('The probe can drive pins on your board with a low current'), id + ' warns in plain words: ' + w);
      check(['Power the board from USB only.', 'Disconnect any external equipment from it.',
             'Never flash a board that is connected to mains.'].every(l => w.includes(l)), id + ' carries the three safety lines: ' + w);
    }
    check(P.$('boardList').innerHTML.includes('drives pins with a low current'), 'and the entry itself says so');
    check(P.$('fpChoice').innerHTML.includes('No board service is set up') && !P.$('fpChoice').innerHTML.includes('id="fpProbeGo"'),
          'the identify choice sits in the probe way, with no probe mode outside a session');
    check(picks(P).find(x => x.dataset.pick === '__probe').getAttribute('aria-pressed') === 'true', 'and the entry shows as chosen');
    pick(P, 'esp32-4848s040c');
    check(P.$('probeWay').hidden === true && P.$('boardPick').innerHTML.includes('Use this board'),
          'choosing a board on file closes it and continues as before');
  });

  await scenario('the probe warning is a plain sentence, with no legal wording', async function plain() {
    const html = generatePage();
    const warn = html.slice(html.indexOf('const PROBE_WARN'), html.indexOf('const DETECT'));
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
