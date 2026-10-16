// @req WEB-35
// @req WEB-28
// A probe run starts clean (DEC-152): a remembered pick, the saved-board index, earlier setups and an undelivered record from an earlier run
// change no card, no request and no test; the record is delivered on its own and never joins the run (tools/test_page.js runs this).
'use strict';
const {fpSession, probeSteps, BOARDS_FIXTURE, API} = require('./pageharness');   // namecheck: ok the harness's own export
const {BOARD, STRONG, SCAN, SIGNED} = require('./test_page_fp');

const MAC = 'C0:4E:30:00:8B:00', EARLIER = 'nm-epd-420';
const BUILDS = ['probe-esp32s3.bin', {name: 'panel-esp32s3'}, {name: 'panel-esp32s3-4mb', chain: true}, 'panel-ota-esp32s3.bin'];
const LISTED = 'esp32-4848s040c', LINE = BOARDS_FIXTURE.lines[LISTED].setup;
const earlierBoards = [
  {mac: MAC, board_id: EARLIER, chip: 'ESP32-S3', preset: true, probed_at: null, presetLine: LINE, config: {width: 400, height: 300, controller: 'SSD1683', bus: 'spi'}},
  {mac: 'C0:4E:30:00:8B:01', board_id: EARLIER, chip: 'ESP32-S3', preset: false, probed_at: '2026-09-18T10:00:00Z', config: {width: 400, height: 300, controller: 'SSD1683', bus: 'spi'}},
];
const earlierSetups = [{id: 'earlier-setup', key: 'earlier-key', token: 'earlier-token', at: '2026-09-18T10:00:00Z'}];
const strong = Object.assign({}, STRONG, {weak: false, why: 'library sample'});
const posts = page => page.requests.filter(request => request.method === 'POST');
const remembersNothing = page => !page.$('banner').innerHTML.includes('useKnown') && !page.$('fpBox').innerHTML.includes('fpEarlier');

// A record the service never took, as an earlier visit would have left it in the queue.
async function leftBehind() {
  const base = fpSession.service();
  const down = await fpSession({fp: BOARD, identify: true, svc: async (url, init) => {
    if (init.method === 'POST' && url.endsWith('/v1/identify')) throw new TypeError('Failed to fetch');
    return base(url, init);
  }});
  return down.idb.rows;
}

async function visit(rows, mutate) {
  return fpSession({fp: BOARD, identify: true, agree: false, wait: 16000, before: page => page.clock.advance(2000), steps: probeSteps(),
    svc: fpSession.service({candidates: [strong], steps: [SCAN, SIGNED(strong.board, '2,1')]}),
    page: {builds: BUILDS, seed: earlierBoards, seedStore: {'df.identify': earlierSetups}, idbRows: rows, mutate: mutate || []}});
}
// What an earlier run could have leaked: the card, the board named in any request, a claim, a remembered test.
function leaks(page, earlierId) {
  const found = [];
  if (!remembersNothing(page)) found.push('a remembered-board card or note is shown');
  if (!page.sim.sent.includes('fingerprint silicon')) found.push('the run did not start by itself');
  const bodies = posts(page).filter(request => !request.url.endsWith('/v1/identify') || !request.body.includes(earlierId));
  if (bodies.some(request => /claimed_board|nm-epd-420/.test(request.body))) found.push('a request carries the remembered board');
  if (page.sim.sent.some(line => line.startsWith('setup ') || line.startsWith('draw ') || line === 'boot panel')) found.push('a test or write came from memory');
  return found;
}

module.exports = async function forgetScenarios({check, scenario}) {
  await scenario('earlier picks, the saved-board index, earlier setups and a queued record change no card, request or test of a probe run (DEC-152)', async function clean() {
    const rows = await leftBehind(), stale = [...rows.keys()][0];
    check(rows.size === 1, 'an earlier visit left one record undelivered');
    const page = await visit(rows);
    const found = leaks(page, stale);
    check(found.length === 0, found.join('; '));
    const identify = posts(page).filter(request => request.url === API + '/v1/identify');
    check(identify.filter(request => JSON.parse(request.body).client_id === stale).length === 1 && identify.length === 2, 'the old record is delivered once, on its own, beside this run’s: ' + identify.length);
    check(page.$('fpBox').innerHTML.includes('fpTry') && !/earlier-setup/.test(page.$('fpBox').innerHTML), 'the run goes on to its own first question');
  });

  await scenario('mutation: reading the remembered board into a probe run is caught', async function mutation() {
    const read = "if (msg.mac) { S.mac = msg.mac; const known = mem.get(msg.mac); if (known) banner('', '<button id=\"useKnown\">' + esc(known.board_id) + '</button>'); }";
    const page = await visit(await leftBehind(), [['if (msg.mac) S.mac = msg.mac;', read]]);
    check(leaks(page, 'none').length > 0, 'the mutant shows the remembered board, so the check above would fail');
  });
};

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
