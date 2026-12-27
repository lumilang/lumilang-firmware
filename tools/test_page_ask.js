// @req WEB-52
// @req WEB-44
// @req WEB-63
// @req WEB-67
// The ask steps the service may put before a probe step: the page announces them, shows its own words for the question key in both languages,
// answers or skips with the lines the service expects, drives nothing, and prints no service text.

'use strict';
const {fpSession, probeSteps} = require('./pageharness');   // namecheck: ok the harness's own export
const {SimulatedOwner, staticPolicy, askActions, askIdOf} = require('./simulated_owner');
const {BOARD, STRONG, SCAN, SIGNED, plain, inBox, asked} = require('./test_page_fp');

const LEAK = 'LEAK-service-text <b>raw</b>';
const diagonalStep = (extra = {}) => Object.assign({kind: 'ask', id: 'ask.diagonal', question_key: 'step.ask.diagonal', options: ['lt2', '2to3', '3to4', '4to5', '5to6', '6to8', 'gt8'], answer: 'diagonal', why: LEAK}, extra);
const photoStep = (extra = {}) => Object.assign({kind: 'ask', id: 'ask.photo', question_key: 'step.ask.photo', why: LEAK}, extra);
const LANGUAGES = [['en-US', 'How large is the screen diagonal?', 'I don’t know', 'Skip'], ['de-DE', 'Wie groß ist die Bildschirmdiagonale?', 'Weiß ich nicht', 'Überspringen']];
const BUTTON = new RegExp('<button class="btn( [^"]*)?"[^>]*>', 'g');
const primaries = page => (page.step().match(BUTTON) || []).filter(tag => !/ghost/.test(tag)).length;
const sentLines = page => asked(page).flatMap(body => body.probe || []);
const posts = (page, tail) => page.requests.filter(request => request.method === 'POST' && request.url.endsWith(tail));
const askPage = (steps, options = {}) => fpSession(Object.assign({fp: BOARD, identify: true, agree: false, steps: probeSteps(), svc: fpSession.service({candidates: [STRONG, STRONG, STRONG], steps})}, options));
const stateOf = page => page.$('progress').dataset.state;
const file = (name, type = 'image/jpeg') => new File(['x'], name, {type});
// WEB-63: the questions the service chooses over the shortlist, with options that are ids and numbers only.
const QUESTIONS = {
  // WEB-63: every size carries centimetres beside the inches, derived from the option's own number, in both languages.
  diagonal: {options: ['3.5', '7', 'other', 'dont_know'], en: ['About 3.5 in (8.9 cm)', 'About 7 in (17.8 cm)'], de: ['Etwa 3,5 Zoll (8,9 cm)', 'Etwa 7 Zoll (17,8 cm)'], text: ['How large is the screen diagonal?', 'Wie groß ist die Bildschirmdiagonale?']},
  shape: {options: ['rect', 'round', 'dont_know'], en: ['Rectangular', 'Round'], de: ['Rechteckig', 'Rund'], text: ['What shape is the screen?', 'Welche Form hat der Bildschirm?']},
  tech: {options: ['epaper', 'colour', 'dont_know'], en: ['E-paper', 'Colour LCD or OLED'], de: ['E-Paper', 'Farb-LCD oder OLED'], text: ['What kind of screen is it?', 'Was für ein Bildschirm ist es?']},
  resolution: {options: ['480x320', '800x480', 'dont_know'], en: ['480 × 320', '800 × 480'], de: ['480 × 320', '800 × 480'], text: ['What is the screen resolution?', 'Wie hoch ist die Bildschirmauflösung?']},
};
const askOf = (question, extra = {}) => Object.assign({kind: 'ask', id: 'ask.' + question, question_key: 'step.ask.' + question, options: QUESTIONS[question].options, answer: question, why: LEAK}, extra);
const labels = page => (page.step().match(new RegExp('id="fpAskSize\\d+">([^<]*)<', 'g')) || []).map(tag => tag.replace(new RegExp('^.*">|<$', 'g'), ''));
// The card's skeleton: its slots in order and the size of the option grid; this is what must not move.
const skeleton = page => (page.step().match(new RegExp('(?:id|class)="(?:fpAsk[A-Za-z]*|fpaskgrid|hint fpaskmsg)"|data-options="\\d+"', 'g')) || []).join(' ');
const NOT_HIDDEN = page => page.$('fpAskBad') && page.$('fpAskBad').hidden !== true;

module.exports = async function askScenarios(harness) {
  await sizeScenarios(harness);
  await adaptiveScenarios(harness);
  await photoScenarios(harness);
  await phoneScenarios(harness);
};

async function sizeScenarios({check, scenario}) {
  await scenario('the page announces step_ask, and an ask card is an owner-waits state with one primary action and nothing driven', async function announcesAndWaits() {
    for (const [language, question] of LANGUAGES) {
      for (const [step, card] of [[diagonalStep(), 'ask.diagonal'], [photoStep(), 'ask.photo']]) {
        const page = await askPage([step, SCAN], {page: {lang: language}});
        const bodies = asked(page);
        check(bodies.length >= 1 && bodies.every(body => JSON.stringify(body.panel) === '{"caps":["step_ask","step_touch","step_touch_issue","step_display_id"]}'), language + ': every candidates request announces step_ask: ' + JSON.stringify(bodies.map(body => body.panel)));
        check(inBox(page, 'fpAsk') && page.step().includes('data-ask="' + card + '"') && primaries(page) === 1, language + ' ' + card + ': one ask card, one primary: ' + plain(page).join(' | '));
        check(stateOf(page) === 'waiting' && page.document.title.startsWith('●') && page.$('progPct').textContent === '', language + ' ' + card + ': waiting for the owner, no bar: ' + stateOf(page));
        check(page.sim.sent.filter(line => /^(lamp|draw|step|touchrst|expander|rail|xpt2046|i2cscan) /.test(line)).length === 0 && !inBox(page, 'fpTry'), language + ' ' + card + ': nothing is driven and no consent is asked');
        check(!page.step().includes('LEAK') && (card !== 'ask.diagonal' || plain(page).includes(question)), language + ' ' + card + ': the page’s own words only: ' + plain(page).join(' | '));
      }
    }
  });

  await scenario('a size button posts the diagonal and the asked line, and the loop goes on', async function sizeButton() {
    for (const [language, , unknown] of LANGUAGES) {
      const page = await askPage([diagonalStep(), SCAN, SIGNED('nm-epd-420', '2,1')], {page: {lang: language}});
      check(page.step().includes('id="fpAskSize6"') && !page.step().includes('id="fpAskSize7"') && plain(page).join(' ').includes('[' + unknown + ']'), language + ': seven sizes and the way out: ' + plain(page).join(' | '));
      page.click('fpAskSize2');
      await page.clock.advance(16000);
      const answer = posts(page, '/v1/identify/s1/answers');
      check(answer.length === 1 && answer[0].body === '{"answers":{"diagonal":"3to4"},"asked":["diagonal"]}', language + ': the answer: ' + answer.map(request => request.body));
      check(sentLines(page).some(line => line.t === 'asked' && line.id === 'ask.diagonal') && page.sim.sent.some(line => line.startsWith('i2cscan ')), language + ': the asked line went with the next request and the probe step ran');
      check(!inBox(page, 'fpAsk'), language + ': the ask card is gone');
    }
  });

  await scenario('a typed size maps to the option that holds it; nonsense posts nothing; I don’t know skips and the loop goes on', async function typedAndSkipped() {
    const typed = await askPage([diagonalStep(), SCAN]);
    typed.$('fpAskInches').value = 'abc';
    typed.click('fpAskUse');
    check(typed.$('fpAskBad').style.visibility === 'visible' && posts(typed, '/answers').length === 0 && inBox(typed, 'fpAsk'), 'not a number: said, nothing posted');
    typed.$('fpAskInches').value = '2,4';
    typed.click('fpAskUse');
    await typed.clock.advance(100);
    check(posts(typed, '/answers')[0].body.includes('"diagonal":"2to3"'), 'a decimal comma: ' + posts(typed, '/answers').map(request => request.body));
    const edge = await askPage([diagonalStep(), SCAN]);
    edge.$('fpAskInches').value = '8';
    edge.click('fpAskUse');
    await edge.clock.advance(100);
    check(posts(edge, '/answers')[0].body.includes('"diagonal":"gt8"'), 'a bucket starts at its lower edge: ' + posts(edge, '/answers').map(request => request.body));
    const skipped = await askPage([diagonalStep(), SCAN]);
    skipped.click('fpAskSkip');
    await skipped.clock.advance(16000);
    check(posts(skipped, '/answers').length === 0 && sentLines(skipped).filter(line => line.t === 'asked').length === 1 && skipped.sim.sent.some(line => line.startsWith('i2cscan ')),
          'skipped: no answer, one asked line, the probe step ran');
  });

}

// WEB-67: the photo card's phone path, against a fake service that follows the API's routes (mint a link, list photos, serve one, delete; confirm only counted).
const SHA = digit => digit.repeat(64);
const WORDS = {'en-US': {via: 'Via phone', removeLabel: 'aria-label="Remove photo 1"', more: 'Add more', alt: 'alt="Photo 1 of this setup"'},
  'de-DE': {via: 'Per Handy', removeLabel: 'aria-label="Foto 1 entfernen"', more: 'Mehr hinzufügen', alt: 'alt="Foto 1 dieser Einrichtung"'}};
function phoneService(options = {}) {
  const base = fpSession.service({candidates: [STRONG], steps: [photoStep(), SCAN]});
  const service = {photos: [], minted: 0, page: null};
  const hash = '([0-9a-f]{64})';
  const routes = [
    ['POST', '^/upload$', () => {
      service.minted++;
      const expires = new Date(service.page.clock.EPOCH + service.page.clock.now + (options.expiresIn || 15 * 60000)).toISOString();
      return options.mintFails ? {status: 503, body: {}} : {status: 200, body: {upload: {url: 'https://api.test/u/L' + service.minted, expires}}};
    }],
    ['GET', '^$', () => ({status: 200, body: {photos: service.photos}})],
    ['GET', '^/photos/' + hash + '$', () => ({status: 200, body: null, bytes: 'webp', headers: {'content-type': 'image/webp'}})],
    ['POST', '^/photos/' + hash + '/confirm$', () => ({status: 200, body: {}})],
    ['DELETE', '^/photos/' + hash + '$', match => { service.photos = service.photos.filter(item => item.sha256 !== match[1]); return {status: 204, body: null}; }],
  ];
  service.handler = async (url, init) => {
    const found = new RegExp('^/v1/setups/([^/?]+)(/.*)?$').exec(url.slice(url.indexOf('/', 8))), tail = found && found[2] || '';
    const route = found && found[1] !== 'consent' && routes.map(([method, pattern, answer]) => [method, new RegExp(pattern).exec(tail), answer]).find(([method, match]) => match && method === (init.method || 'GET'));
    return route ? route[2](route[1]) : base(url, init);
  };
  return service;
}
const listPolls = page => page.requests.filter(request => request.method === 'GET' && new RegExp('^https://api\\.stand-in\\.local/v1/setups/(?!consent$)[^/]+$').test(request.url)).length;
const calls = (page, method, tail) => page.requests.filter(request => request.method === method && request.url.endsWith(tail));
const phoneCard = async (options = {}, language = 'en-US', mutate) => {
  const service = phoneService(options), page = await askPage([photoStep(), SCAN], {svc: service.handler, page: {lang: language, mutate}});
  service.page = page;
  return {service, page};
};
const opened = async (options, language, mutate) => {
  const card = await phoneCard(options, language, mutate);
  card.page.click('fpAskPhoneOpen');
  await card.page.clock.advance(100);
  return card;
};

// What the phone path must do, as a list of problems (empty when right); `mutate` shows each check can fail.
async function phoneProblems(language, mutate) {
  const problems = [], note = (ok, what) => { if (!ok) problems.push(language + ': ' + what); };
  const {service, page} = await phoneCard({}, language, mutate);
  await phoneOpening(page, note, WORDS[language]);
  await phoneArrival(service, page, note, WORDS[language]);
  await phoneClosing(service, page, note);
  return problems;
}
async function phoneOpening(page, note, words) {
  note(page.step().includes('>' + words.via + '<') && listPolls(page) === 0 && !page.$('fpAskPhone').innerHTML.includes('<svg') && primaries(page) === 1, 'Via phone is offered, and nothing is minted or polled before it is pressed');
  page.click('fpAskPhoneOpen');
  await page.clock.advance(100);
  const first = page.$('fpAskPhone').innerHTML, mint = calls(page, 'POST', '/upload');
  note(first.includes('<svg') && first.includes('role="img"') && first.includes('aria-label="') && first.includes('<code>https://api.test/u/L1</code>'), 'the QR code has a text alternative and the link is shown as text: ' + first.slice(0, 80));
  note(mint.length === 1 && String(mint[0].headers.authorization).startsWith('Bearer '), 'one link minted with the session key');
}
async function phoneArrival(service, page, note, words) {
  service.photos.push({sha256: SHA('a'), width: 64, height: 64, via: 'phone'});
  await page.clock.advance(3000);
  const arrived = page.$('fpAskPhone').innerHTML, fetched = calls(page, 'GET', '/photos/' + SHA('a'));
  note(arrived.includes('<img ' + words.alt) && arrived.includes('src="blob:') && fetched.length === 1 && String(fetched[0].headers.authorization).startsWith('Bearer '), 'polling adds a thumbnail with alt text, fetched with the key: ' + arrived.slice(0, 120));
  note(arrived.includes(words.removeLabel) && !arrived.includes('fpAskUse') && page.$('fpAskSend').disabled === false && primaries(page) === 1, 'a phone photo offers Remove and nothing to confirm, and Continue is the one primary at once');
  note(!arrived.includes('<svg') && arrived.includes('>' + words.more + '<'), 'the used link is replaced by ' + words.more);
  page.click('fpAskMore');
  await page.clock.advance(100);
  note(page.$('fpAskPhone').innerHTML.includes('<code>https://api.test/u/L2</code>') && calls(page, 'POST', '/upload').length === 2, 'a new link after each use');
}
async function phoneClosing(service, page, note) {
  service.photos.push({sha256: SHA('b'), width: 64, height: 64, via: 'phone'});
  await page.clock.advance(3000);
  page.click('fpAskRemove1');
  await page.clock.advance(3100);
  note(calls(page, 'DELETE', '/photos/' + SHA('b')).length === 1 && !page.$('fpAskPhone').innerHTML.includes('fpAskRemove1') && service.photos.length === 1, 'Remove deletes the photo and it stays gone after the next poll');
  page.click('fpAskSend');
  await page.clock.advance(16000);
  const stopped = listPolls(page);
  note(!posts(page, '/evidence').some(request => typeof request.body !== 'string') && calls(page, 'POST', '/confirm').length === 0 && sentLines(page).some(line => line.t === 'asked' && line.id === 'ask.photo') && page.sim.sent.some(line => line.startsWith('i2cscan ')), 'Continue uploads and confirms nothing, asks the next question');
  await page.clock.advance(12000);
  note(listPolls(page) === stopped && page.blobs.size === 0, 'polling stops and the thumbnails are released when the card closes: ' + (listPolls(page) - stopped) + ' polls after, ' + page.blobs.size + ' blobs');
}

async function phoneScenarios({check, scenario}) {
  await scenario('Via phone shows the link as a QR code and as text, polling lists photos as thumbnails, a phone photo counts as soon as it arrives, Remove deletes, and polling stops with the card (WEB-67)', async function viaPhone() {
    for (const language of Object.keys(WORDS)) {
      const problems = await phoneProblems(language);
      check(problems.length === 0, language + ': ' + problems.join('; '));
    }
    const waiting = await phoneProblems('en-US', [['photoCount: () => phone.photos.length', 'photoCount: () => phone.photos.filter(photo => photo.confirmed).length']]);
    check(waiting.length > 0, 'mutation: a phone photo that waits for a confirmation is caught: ' + waiting.join('; '));
    const kept = await phoneProblems('en-US', [['const finish = () => { if (phone) phone.stop(); done(); };', 'const finish = () => { done(); };'], ["if (!phone.open || $('fpAskPhone') !== host) { stop(); return; }", '']]);
    check(kept.length > 0, 'mutation: polling that outlives the card is caught: ' + kept.join('; '));
  });

  await scenario('the poll waits while the tab is hidden, and a link is renewed 30 s before it expires and only while unused (WEB-67)', async function hiddenAndRenewed() {
    const {service, page} = await opened({expiresIn: 60000});
    page.document.hidden = true;
    const before = listPolls(page);
    await page.clock.advance(10000);
    check(listPolls(page) === before, 'a hidden tab does not poll: ' + (listPolls(page) - before));
    page.document.hidden = false;
    await page.clock.advance(3000);
    check(listPolls(page) > before, 'a visible tab polls again');
    await page.clock.advance(30000);
    check(service.minted === 2 && page.$('fpAskPhone').innerHTML.includes('/u/L2'), 'the unused link is renewed 30 s early: ' + service.minted);
    service.photos.push({sha256: SHA('c'), width: 64, height: 64, via: 'phone'});
    await page.clock.advance(3000);
    await page.clock.advance(60000);
    check(service.minted === 2, 'a used link is not renewed on its own: ' + service.minted);
  });

  await scenario('a link that cannot be made says so and can be asked again; photos from the page and the phone count at once, and Skip goes on (WEB-67)', async function failuresAndSkip() {
    const down = await opened({mintFails: true});
    check(down.page.$('fpAskPhone').innerHTML.includes('No phone link') && down.page.$('fpAskPhone').innerHTML.includes('id="fpAskMore"') && !down.page.$('fpAskPhone').innerHTML.includes('<svg'), 'a refused link: said, with Try again: ' + down.page.$('fpAskPhone').innerHTML.slice(0, 100));
    const known = await opened();
    known.service.photos.push({sha256: SHA('d'), width: 64, height: 64, via: 'page'}, {sha256: SHA('e'), width: 64, height: 64, via: 'phone'});
    await known.page.clock.advance(3000);
    check(known.page.$('fpAskPhone').innerHTML.includes('id="fpAskRemove1"') && known.page.$('fpAskSend').disabled === false, 'both photos are listed with Remove, and Continue is on');
    known.page.click('fpAskSkip');
    await known.page.clock.advance(16000);
    check(calls(known.page, 'POST', '/confirm').length === 0 && sentLines(known.page).some(line => line.t === 'asked' && line.id === 'ask.photo'), 'Skip confirms nothing and goes on');
  });
}

async function photoScenarios({check, scenario}) {
  await scenario('the photo card takes several photos with a preview, uploads only after the consent is ticked, and Skip uploads nothing', async function photoCard() {
    for (const [language, , , skip] of LANGUAGES) {
      const page = await askPage([photoStep(), SCAN], {page: {lang: language}});
      const back = file('back.jpg'), chip = file('chip.png', 'image/png');
      check(page.step().includes('accept="image/*" multiple') && page.step().includes('id="fpAskSend" disabled') && plain(page).join(' ').includes('[' + skip + ']'), language + ': ' + plain(page).join(' | '));
      page.$('fpAskFile').files = [back, file('doc.pdf', 'application/pdf')];
      await page.$('fpAskFile').onchange();
      page.$('fpAskFile').files = [chip];
      await page.$('fpAskFile').onchange();
      check(page.$('fpAskPreview').innerHTML.includes('back.jpg') && page.$('fpAskPreview').innerHTML.includes('chip.png') && !page.$('fpAskPreview').innerHTML.includes('doc.pdf'), language + ': preview of the two images: ' + page.$('fpAskPreview').innerHTML);
      check(page.$('fpAskSend').disabled === true && posts(page, '/evidence').length === 0, language + ': no upload before the consent');
      page.$('fpAskConsent').checked = true;
      page.$('fpAskConsent').onchange();
      check(page.$('fpAskSend').disabled === false && primaries(page) === 1, language + ': the tick enables the one primary');
      page.click('fpAskSend');
      await page.clock.advance(16000);
      const upload = posts(page, '/v1/setups/t1/evidence').concat(posts(page, '/v1/setups/s1/evidence')).filter(request => typeof request.body !== 'string');
      check(upload.length === 1 && upload[0].body.get('consent') && upload[0].body.getAll('photo').length === 2, language + ': one multipart upload with the consent version and two photos');
      check(sentLines(page).some(line => line.t === 'asked' && line.id === 'ask.photo') && page.sim.sent.some(line => line.startsWith('i2cscan ')), language + ': asked line, then the loop goes on');
    }
    const skipped = await askPage([photoStep(), SCAN]);
    skipped.click('fpAskSkip');
    await skipped.clock.advance(16000);
    check(!posts(skipped, '/evidence').some(request => typeof request.body !== 'string') && sentLines(skipped).some(line => line.t === 'asked' && line.id === 'ask.photo') && skipped.sim.sent.some(line => line.startsWith('i2cscan ')), 'skip: nothing uploaded, asked line, the loop goes on');
  });

  await scenario('a photo taken off the list again is not sent', async function photoDropped() {
    const page = await askPage([photoStep(), SCAN]);
    page.$('fpAskFile').files = [file('back.jpg'), file('chip.jpg')];
    await page.$('fpAskFile').onchange();
    const listed = page.step().includes('back.jpg') && page.step().includes('chip.jpg');
    page.click('fpAskDrop0');
    check(listed && !page.step().includes('back.jpg') && page.step().includes('chip.jpg'), 'only the other photo is left: ' + plain(page).join(' | '));
  });

  await scenario('a photo the service refuses keeps the card and says so', async function photoRefused() {
    const base = fpSession.service({candidates: [STRONG], steps: [photoStep(), SCAN]});
    const page = await askPage([], {svc: (url, init) => (url.endsWith('/evidence') && init.method === 'POST' ? {status: 422, body: {code: 'setup-photos-full'}} : base(url, init))});
    page.$('fpAskFile').files = [file('back.jpg')];
    await page.$('fpAskFile').onchange();
    page.$('fpAskConsent').checked = true;
    page.$('fpAskConsent').onchange();
    page.click('fpAskSend');
    await page.clock.advance(100);
    check(inBox(page, 'fpAsk') && page.$('fpAskMessage').hidden === false && page.$('fpAskSend').disabled === false && !sentLines(page).some(line => line.t === 'asked'), 'the card stays, with the message and a retry');
  });

  await scenario('an unknown question key shows the generic sentence and Skip, and none of the service’s text reaches a card', async function unknownKey() {
    const hostile = {kind: 'ask', id: 'ask.evil', question_key: 'step.ask.' + LEAK, options: [LEAK, 'x'], question: {text: LEAK}, text: LEAK, why: LEAK};
    for (const [language, , , skip] of LANGUAGES) {
      const sentence = language === 'en-US' ? 'The service asks a question this page does not know.' : 'Der Dienst stellt eine Frage, die diese Seite nicht kennt.';
      const page = await askPage([hostile, SCAN], {page: {lang: language}});
      check(inBox(page, 'fpAsk') && plain(page).includes(sentence) && plain(page).join(' ').includes('[' + skip + ']') && primaries(page) === 1, language + ': ' + plain(page).join(' | '));
      check(!page.step().includes('LEAK') && !page.step().includes('<b>raw') && page.step().includes('data-ask="unknown"'), language + ': no service text in the card');
      page.click('fpAskSkip');
      await page.clock.advance(16000);
      check(sentLines(page).some(line => line.t === 'asked' && line.id === 'ask.evil') && page.sim.sent.some(line => line.startsWith('i2cscan ')), language + ': skipped with its id, the loop goes on');
      const odd = await askPage([Object.assign({}, hostile, {id: LEAK}), SCAN], {page: {lang: language}});
      odd.click('fpAskSkip');
      await odd.clock.advance(16000);
      check(!sentLines(odd).some(line => line.t === 'asked') && !JSON.stringify(asked(odd)).includes('LEAK') && odd.sim.sent.some(line => line.startsWith('i2cscan ')), language + ': an id that is not an id is never echoed back');
      const known = await askPage([diagonalStep({options: [LEAK, '3to4', 'gt99999'], question_key: 'step.ask.diagonal'})], {page: {lang: language}});
      check(!known.step().includes('LEAK') && known.step().includes('id="fpAskSize0"') && !known.step().includes('id="fpAskSize1"'), language + ': an option the page has no words for is not shown');
    }
  });

  await scenario('the simulated owner answers an ask card from the true board\u2019s declared size and photo, or skips it', async function simulatedOwner() {
    const truth = {id: 'dis03024h', line: '', inches: 2.4, stated: {}};
    const play = async (steps, board, options = {}) => {
      const page = await askPage(steps);
      const world = Object.assign({now: () => page.clock.now, journal: () => [], consent: async () => {}, answer: async () => {}, install: async () => {}, pick: async () => {}, probe: async () => {}, wait: async () => {},
        snapshot: () => ({card: inBox(page, 'fpAsk') ? 'ask' : 'other', ask: {id: askIdOf(page.step())}, question: null, pickable: [], candidate: null}),
      }, askActions(page, () => page.clock.advance(16000)));
      const owner = new SimulatedOwner(world).reset(board), action = staticPolicy(board, options)(owner.observe());
      check((await owner.act(action)).ok, 'the page lets the owner do ' + JSON.stringify(action));
      return {page, score: owner.score()};
    };
    const sized = await play([diagonalStep(), SCAN], truth);
    check(sized.score.asks[0].did === 'inches' && posts(sized.page, '/answers')[0].body.includes('"diagonal":"2to3"'), 'the declared 2.4 in is typed and lands in 2 to 3: ' + JSON.stringify(sized.score.asks));
    const skipping = await play([diagonalStep(), SCAN], truth, {skipAsks: true});
    check(skipping.score.asks[0].did === 'skip' && posts(skipping.page, '/answers').length === 0 && sentLines(skipping.page).some(line => line.t === 'asked'), 'a skipping owner posts no answer and the asked line');
    const noPhoto = await play([photoStep(), SCAN], truth);
    check(noPhoto.score.asks[0].did === 'skip' && !posts(noPhoto.page, '/evidence').some(request => typeof request.body !== 'string'), 'a board file with no photo skips the photo ask');
    const photographed = await play([photoStep(), SCAN], Object.assign({}, truth, {stated: {photo: true}}));
    check(photographed.score.asks[0].did === 'photo' && posts(photographed.page, '/evidence').some(request => typeof request.body !== 'string'), 'a board file with a photo uploads it');
  });
}

// WEB-63 problems a page shows on the four questions in both languages; empty when it is right.
async function questionProblems(mutate) {
  const problems = [];
  for (const [at, language] of [[0, 'en-US'], [1, 'de-DE']]) {
    for (const [question, entry] of Object.entries(QUESTIONS)) {
      const page = await askPage([askOf(question), SCAN], {page: {lang: language, mutate}});
      const text = plain(page), key = language === 'en-US' ? 'en' : 'de';
      if (!inBox(page, 'fpAsk') || !page.step().includes('data-ask="ask.' + question + '"')) problems.push(question + ' ' + language + ': no card');
      if (!text.includes(entry.text[at])) problems.push(question + ' ' + language + ': question text ' + text.join(' | '));
      if (labels(page).join('|') !== entry[key].join('|')) problems.push(question + ' ' + language + ': labels ' + labels(page).join('|'));
      const unknown = language === 'en-US' ? 'I don’t know' : 'Weiß ich nicht';
      if (!text.join(' ').includes('[' + unknown + ']') || !page.$('fpAskSkip')) problems.push(question + ' ' + language + ': no way out');
    }
  }
  return problems;
}

async function adaptiveScenarios({check, scenario}) {
  await scenario('every question the service may choose shows the page’s own labels made from its ids and sizes, and I don’t know, in both languages (WEB-63)', async function everyQuestion() {
    const problems = await questionProblems();
    check(problems.length === 0, 'size 3.5 against 7, rectangular against round, e-paper against colour, two resolutions: ' + problems.join('; '));
    const wrongLabels = await questionProblems([['const decimalIn = (number, tx) => String(number)', 'const decimalIn = (number, tx) => String(Math.round(number))']]);
    check(wrongLabels.length > 0, 'mutation: a size label rounded to the next whole unit is caught: ' + wrongLabels.length);
    const noCentimetres = await questionProblems([["tx('step.ask.diagonal.sized', {size: decimalIn(Number(option), tx), cm: decimalIn(centimetresOf(Number(option)), tx)})", "tx('step.ask.diagonal.about', {size: decimalIn(Number(option), tx)})"]]);
    check(noCentimetres.length > 0, 'mutation: a size given in inches alone is caught: ' + noCentimetres.length);
    const noWay = await questionProblems([["skip('step.ask.dontknow')", "'<span id=\"fpAskSkip\"></span>'"]]);
    check(noWay.length > 0, 'mutation: a card without I don’t know is caught: ' + noWay.length);
  });

  await scenario('a printed size or any other option posts its id, a typed size posts the number, and nothing the page has no words for is shown', async function posts_() {
    for (const [question, entry] of Object.entries(QUESTIONS)) {
      const page = await askPage([askOf(question, {options: entry.options.concat(['bogus', LEAK])}), SCAN]);
      check(labels(page).length === entry.options.length - 1 - (question === 'diagonal' ? 1 : 0), question + ': only options the page has words for: ' + labels(page));
      page.click('fpAskSize1');
      await page.clock.advance(16000);
      const body = posts(page, '/answers').map(request => request.body);
      check(body.length === 1 && body[0] === JSON.stringify({answers: {[question]: entry.options[1]}, asked: [question]}), question + ': posted as before: ' + body);
      check(sentLines(page).some(line => line.t === 'asked' && line.id === 'ask.' + question) && page.sim.sent.some(line => line.startsWith('i2cscan ')), question + ': asked line, the loop goes on');
    }
    const typed = await askPage([askOf('diagonal'), SCAN]);
    typed.$('fpAskInches').value = '6,94';
    typed.click('fpAskUse');
    await typed.clock.advance(100);
    check(posts(typed, '/answers')[0].body === '{"answers":{"diagonal":"6.94"},"asked":["diagonal"]}', 'a typed size is posted as the number: ' + posts(typed, '/answers').map(request => request.body));
  });

  await scenario('I don’t know skips every question without an answer, sits last, and is never asked again (WEB-63)', async function unknownAnswer() {
    for (const question of Object.keys(QUESTIONS)) {
      const page = await askPage([askOf(question), SCAN]);
      check(new RegExp('class="btn ghost" id="fpAskSkip"[^>]*>[^<]*</button>$').test(page.$('slotSecondary').innerHTML) && !page.$('fpBox').innerHTML.includes('fpAskSkip'), question + ': I don’t know is the secondary button, the bar’s last action');
      page.click('fpAskSkip');
      await page.clock.advance(16000);
      check(posts(page, '/answers').length === 0 && sentLines(page).filter(line => line.t === 'asked' && line.id === 'ask.' + question).length === 1 && page.sim.sent.some(line => line.startsWith('i2cscan ')), question + ': nothing posted, one asked line, the loop goes on');
    }
  });

  await scenario('the card does not move: the same slots, a reserved message and a grid of its options’ size before and after a bad size (WEB-63)', async function noShift() {
    const shape = async mutate => {
      const found = [];
      for (const question of Object.keys(QUESTIONS)) {
        const page = await askPage([askOf(question), SCAN], {page: {mutate}}), before = skeleton(page);
        if (question === 'diagonal') { page.$('fpAskInches').value = 'abc'; page.click('fpAskUse'); }
        if (skeleton(page) !== before || !NOT_HIDDEN(page) || (question === 'diagonal' ? page.$('fpAskBad').style.visibility !== 'visible' : !page.step().includes('id="fpAskBad" style="visibility:hidden"'))) found.push(question);
        if (!new RegExp('data-options="' + (QUESTIONS[question].options.length - 1 - (question === 'diagonal' ? 1 : 0)) + '"').test(before)) found.push(question + ' grid');
      }
      return found;
    };
    check((await shape()).length === 0, 'nothing is added, removed or resized: ' + (await shape()));
    check((await shape([['style="visibility:hidden"', 'hidden']])).length > 0, 'mutation: a message that is removed until needed is caught');
  });

  await scenario('the ask card shows after the free measurements and before any drive, and a late or missing answer loses no probe line (WEB-63)', async function lateAnswer() {
    const page = await askPage([askOf('diagonal'), SCAN, SIGNED('nm-epd-420', '2,1')]);
    check(inBox(page, 'fpAsk') && page.sim.sent.some(line => /^fingerprint /.test(line)) && page.sim.sent.filter(line => /^(lamp|draw|step|touchrst|expander|rail|xpt2046) /.test(line)).length === 0, 'the card follows the measurements and nothing is driven: ' + page.sim.sent.slice(0, 6));
    const before = asked(page).length;
    page.sim.say({t: 'i2cscan', sda: 4, scl: 5, outcome: 'ok', confirmed: {}, acked_only: []});
    await page.clock.advance(20 * 60 * 1000);
    check(inBox(page, 'fpAsk') && asked(page).length === before && stateOf(page) === 'waiting', 'unanswered for twenty minutes: the card stays, nothing is dropped or sent');
    page.click('fpAskSize1');
    await page.clock.advance(16000);
    check(sentLines(page).some(line => line.t === 'i2cscan' && line.sda === 4) && sentLines(page).some(line => line.t === 'asked' && line.id === 'ask.diagonal'), 'answered late: the line that arrived meanwhile goes with the asked line: ' + JSON.stringify(sentLines(page).map(line => line.t)));
  });
}
