// @req WEB-35
// @req WEB-39
// The port handover after a flash on a native-USB board, and a reload while a probe already runs (tools/test_page.js runs this; `node tools/test_page_handover.js` alone takes 3 s).
'use strict';
const {detectPage, fpSession, FakePort, HELLO} = require('./pageharness');   // namecheck: ok the harness's own export
const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const BOARD = 'esp32-4848s040c';
const NATIVE = {usbVendorId: 0x303a, usbProductId: 0x1001}, BRIDGE = {usbVendorId: 0x1a86, usbProductId: 0x7523};

// A chip on its own USB: any reset drops the device; the old object dies and a new one is listed `ms` later.
// `silent`: the old object's stream never errors (no event either); `hang`: setSignals on a re-opened port never settles.
function native(page, ms, {silent = false, hang = false, slowOpen = 0} = {}) {
  const wire = port => {
    if (slowOpen && port !== page.port) {   // the first open lands late; a second one meanwhile is refused, as a port that is still opening refuses it
      const open = port.open.bind(port);
      let opening = false, late = true;
      port.open = async () => {
        if (opening) throw new Error('The port is opening.');
        if (late) { late = false; opening = true; await new Promise(resolve => page.clock.setTimeout(resolve, slowOpen)); opening = false; }
        return open();
      };
    }
    const originalSetSignals = port.setSignals.bind(port);
    port.setSignals = async signals => {
      if (port.gone) throw new Error('The device has been lost.');
      const before = port.resets;
      await originalSetSignals(signals);
      if (port.resets > before) {
        page.resetsSeen = (page.resetsSeen || 0) + 1;
        if (silent && port !== page.port) { port.gone = true; port.open_ = false; page.sim.detach(); } else port.unplug();
        const listedAt = page.ports.indexOf(port); if (listedAt >= 0) page.ports.splice(listedAt, 1);
        page.clock.setTimeout(() => { const replacement = new FakePort(page.sim, {info: port.info}); wire(replacement); page.ports.push(replacement); page.fireSerial('connect', replacement); }, ms);
        if (hang && port !== page.port) await new Promise(() => {});
      }
    };
  };
  wire(page.port);
}
const pick = (page, id) => page.$('boardList').querySelectorAll('[data-pick]').concat(page.$('pickUnsupported').querySelectorAll('[data-pick]')).find(button => button.dataset.pick === id).click();
async function installed(delay, options, language) {
  const page = await detectPage({probe: {mode: 'boot-report', hello: HELLO}, builds: BUILDS, port: {info: NATIVE}, lang: language});
  pick(page, BOARD);
  native(page, delay, options);
  await page.install('new', {chip: 'ESP32-S3'});
  return page;
}
// A UART bridge keeps its port object; from the second RTS pulse on (the page's own, after the flasher's) setSignals never settles.
async function bridged(language) {
  const page = await detectPage({probe: {mode: 'boot-report', hello: HELLO}, builds: BUILDS, port: {info: BRIDGE}, lang: language});
  pick(page, BOARD);
  const originalSetSignals = page.port.setSignals.bind(page.port);
  let pulses = 0;
  page.port.setSignals = async signals => { if (signals.requestToSend === true && ++pulses > 1) await new Promise(() => {}); return originalSetSignals(signals); };
  await page.install('new', {chip: 'ESP32-S3'});
  return page;
}
const stale = page => /Getting your board ready/.test(page.progress());
const shown = page => page.progress() + ' | ' + page.$('banner').textContent;
// Samples what the person reads every 100 ms while the clock runs.
const watched = (page, texts) => page.clock.setInterval(() => texts.add(shown(page) + ' | ' + page.$('flashSaid').textContent), 100);

// A fresh page (new JS state, port still granted) in front of a probe that has been up for a while.
async function reloaded(opensResetsChip) {
  return fpSession({fp: null, identify: true, wait: 0, page: {builds: BUILDS, granted: true, session: new Map([['LumiLang:port-sig', '6790:29987']])},
    before: async loaded => {
      await loaded.clock.advance(5000);
      loaded.sim.hello = HELLO;
      if (opensResetsChip) {
        const open = loaded.port.open.bind(loaded.port), line = loaded.sim.line.bind(loaded.sim);
        loaded.sim.line = text => { if (loaded.sim.booted) line(text); else loaded.sim.sent.push(text); };   // a booting chip hears nothing
        loaded.port.open = async () => { await open(); loaded.sim.reset(); };                            // opening the port pulses EN (Windows, many bridges)
      }
    }});
}
const state = page => "writes=" + page.writes.length + " calls=" + page.writes.calls.join(",") + " progress=" + JSON.stringify(page.progress()) + " banner=" + JSON.stringify(page.$("banner").textContent.slice(0, 70)) + " sent=" + page.sim.sent.join(",");
const flashAsked = page => page.writes.length > 0 || /flashUse|Use this board/.test(page.$('banner').innerHTML + page.$('banner').textContent);

module.exports = async function handoverScenarios({check, scenario}) {
  await scenario('A. re-enumeration, the old object dies at once, a new one is listed after 3 s: the page recovers (control)', async () => {
    const page = await installed(3000);
    await page.clock.advance(30000);
    check(!stale(page), 'progress left "Getting your board ready": ' + page.progress());
  });
  await scenario('B. the same with the new object listed after 22 s: a card with a next action after the 20 s bound, and the page goes on when the board is listed', async () => {
    const page = await installed(22000);
    let shownAt = null, offered = false;
    for (let spent = 0; spent < 30000; spent += 500) {
      await page.clock.advance(500);
      if (shownAt === null && page.$('banner').innerHTML.includes('stuckAgain')) { shownAt = shown(page); offered = page.$('banner').innerHTML.includes('stuckOther'); }
    }
    check(shownAt && /Unplug the cable/.test(shownAt) && !/Another program/.test(shownAt) && offered, 'the card offers a next action and does not blame another program: ' + shownAt);
    check(!stale(page) && !page.$('banner').innerHTML.includes('stuckAgain'), 'the board listed at 22 s is taken without a press: ' + shown(page));
  });
  await scenario('C. the second reset kills the page\'s port with no stream error and no event, and setSignals never settles', async () => {
    const page = await installed(1500, {silent: true, hang: true});
    await page.clock.advance(90000);
    check(!stale(page), 'progress left "Getting your board ready" within 90 s: "' + page.progress() + '" banner "' + page.$('banner').textContent.slice(0, 60) + '"');
  });
  await scenario('D. reload with a probe running, opening the port does not reset it: the probe is used, nothing is written (control)', async () => {
    const page = await reloaded(false);
    await page.clock.advance(5000);
    check(!flashAsked(page), 'no flash question: ' + state(page));
  });
  await scenario('E. reload with a probe running, opening the port resets the chip (hello is sent once, into its 1.5 s of silence)', async () => {
    const page = await reloaded(true);
    await page.clock.advance(8000);
    check(!flashAsked(page), 'no flash question: ' + state(page));
  });
  await scenario('F. the page\'s own reset pulse on a UART bridge never settles: the page does not freeze', async () => {
    const page = await bridged();
    await page.clock.advance(60000);
    check(!stale(page), 'progress left "Getting your board ready": ' + shown(page));
    check(/RESET button|Unplug the cable/.test(page.$('banner').textContent), 'a next action is shown: ' + shown(page));
  });
  await scenario('G. a chip on its own USB gets no reset pulse from the page after the flasher\'s: it listens and reaches the probe', async () => {
    const page = await installed(1500);
    await page.clock.advance(20000);
    check(page.resetsSeen === 1, 'the flasher\'s reset is the only one: ' + page.resetsSeen);
    check(!stale(page) && !/did not restart/.test(page.$('banner').innerHTML), 'the page went on: ' + shown(page));
  });
  await scenario('J. the new port opens only after 10 s, past the 8 s bound: the late open is closed and the next try takes it', async () => {
    const page = await installed(1500, {slowOpen: 10000});
    await page.clock.advance(40000);
    check(!stale(page) && !/could not take|Another program/.test(shown(page)), 'the page went on: ' + shown(page));
  });
  await scenario('H. a German page says every handover and fallback state in German', async () => {
    const english = /Getting your board ready|could not take|lost the port|asking the board|board is back|has not come back|not answering|looking for a running|Unplug the cable|Choose another|Try again|not on the cable|reset signals|wrote the|of flash|beside it/;
    for (const [name, make] of [['bridge', () => bridged('de')], ['late board', () => installed(22000, {}, 'de')]]) {
      const texts = new Set(), page = await make();
      watched(page, texts);
      await page.clock.advance(60000);
      const bad = [...texts].filter(text => english.test(text));
      check(texts.size > 0 && bad.length === 0, name + ': English left in a German page: ' + bad.slice(0, 2).join(' // '));
      check(/Kabel ab|RESET-Taste/.test([...texts].join()), name + ': the next action is in German: ' + shown(page));
    }
  });
  await scenario('I. detection asks hello for 6 s and flashes only when nothing answered', async () => {
    const page = await detectPage({probe: {mode: 'silent'}, builds: BUILDS, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, manualGate: true}});
    await page.clock.advance(60);
    page.$('detectOpen').click();
    page.$('fpIdentify').click();
    await page.clock.advance(5000);
    check(/Looking for your board/.test(page.progress()) && !flashAsked(page) && page.sim.sent.filter(line => line === 'hello').length >= 6, 'still looking at 5 s: ' + state(page));
    await page.clock.advance(3000);
    check(flashAsked(page), 'asked about the flash once nothing answered: ' + state(page));
  });
};

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
