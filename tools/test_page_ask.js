// @req WEB-52
// @req WEB-44
// @req WEB-63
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
const primaries = page => (page.$('fpBox').innerHTML.match(BUTTON) || []).filter(tag => !/ghost/.test(tag)).length;
const sentLines = page => asked(page).flatMap(body => body.probe || []);
const posts = (page, tail) => page.requests.filter(request => request.method === 'POST' && request.url.endsWith(tail));
const askPage = (steps, options = {}) => fpSession(Object.assign({fp: BOARD, identify: true, agree: false, steps: probeSteps(), svc: fpSession.service({candidates: [STRONG, STRONG, STRONG], steps})}, options));
const stateOf = page => page.$('progress').dataset.state;
const file = (name, type = 'image/jpeg') => new File(['x'], name, {type});
// WEB-63: the questions the service chooses over the shortlist, with options that are ids and numbers only.
const QUESTIONS = {
  diagonal: {options: ['3.5', '7', 'other', 'dont_know'], en: ['About 3.5 in', 'About 7 in'], de: ['Etwa 3,5 Zoll', 'Etwa 7 Zoll'], text: ['How large is the screen diagonal?', 'Wie groß ist die Bildschirmdiagonale?']},
  shape: {options: ['rect', 'round', 'dont_know'], en: ['Rectangular', 'Round'], de: ['Rechteckig', 'Rund'], text: ['What shape is the screen?', 'Welche Form hat der Bildschirm?']},
  tech: {options: ['epaper', 'colour', 'dont_know'], en: ['E-paper', 'Colour LCD or OLED'], de: ['E-Paper', 'Farb-LCD oder OLED'], text: ['What kind of screen is it?', 'Was für ein Bildschirm ist es?']},
  resolution: {options: ['480x320', '800x480', 'dont_know'], en: ['480 × 320', '800 × 480'], de: ['480 × 320', '800 × 480'], text: ['What is the screen resolution?', 'Wie hoch ist die Bildschirmauflösung?']},
};
const askOf = (question, extra = {}) => Object.assign({kind: 'ask', id: 'ask.' + question, question_key: 'step.ask.' + question, options: QUESTIONS[question].options, answer: question, why: LEAK}, extra);
const labels = page => (page.$('fpBox').innerHTML.match(new RegExp('id="fpAskSize\\d+">([^<]*)<', 'g')) || []).map(tag => tag.replace(new RegExp('^.*">|<$', 'g'), ''));
// The card's skeleton: its slots in order and the size of the option grid; this is what must not move.
const skeleton = page => (page.$('fpBox').innerHTML.match(new RegExp('(?:id|class)="(?:fpAsk[A-Za-z]*|fpaskgrid|hint fpaskmsg)"|data-options="\\d+"', 'g')) || []).join(' ');
const NOT_HIDDEN = page => page.$('fpAskBad') && page.$('fpAskBad').hidden !== true;

module.exports = async function askScenarios(harness) {
  await sizeScenarios(harness);
  await adaptiveScenarios(harness);
  await photoScenarios(harness);
};

async function sizeScenarios({check, scenario}) {
  await scenario('the page announces step_ask, and an ask card is an owner-waits state with one primary action and nothing driven', async function announcesAndWaits() {
    for (const [language, question] of LANGUAGES) {
      for (const [step, card] of [[diagonalStep(), 'ask.diagonal'], [photoStep(), 'ask.photo']]) {
        const page = await askPage([step, SCAN], {page: {lang: language}});
        const bodies = asked(page);
        check(bodies.length >= 1 && bodies.every(body => JSON.stringify(body.panel) === '{"caps":["step_ask","step_touch"]}'), language + ': every candidates request announces step_ask: ' + JSON.stringify(bodies.map(body => body.panel)));
        check(inBox(page, 'fpAsk') && page.$('fpBox').innerHTML.includes('data-ask="' + card + '"') && primaries(page) === 1, language + ' ' + card + ': one ask card, one primary: ' + plain(page).join(' | '));
        check(stateOf(page) === 'waiting' && page.document.title.startsWith('●') && page.$('progPct').textContent === '', language + ' ' + card + ': waiting for the owner, no bar: ' + stateOf(page));
        check(page.sim.sent.filter(line => /^(lamp|draw|step|touchrst|expander|rail|xpt2046|i2cscan) /.test(line)).length === 0 && !inBox(page, 'fpTry'), language + ' ' + card + ': nothing is driven and no consent is asked');
        check(!page.$('fpBox').innerHTML.includes('LEAK') && (card !== 'ask.diagonal' || plain(page).includes(question)), language + ' ' + card + ': the page’s own words only: ' + plain(page).join(' | '));
      }
    }
  });

  await scenario('a size button posts the diagonal and the asked line, and the loop goes on', async function sizeButton() {
    for (const [language, , unknown] of LANGUAGES) {
      const page = await askPage([diagonalStep(), SCAN, SIGNED('nm-epd-420', '2,1')], {page: {lang: language}});
      check(page.$('fpBox').innerHTML.includes('id="fpAskSize6"') && !page.$('fpBox').innerHTML.includes('id="fpAskSize7"') && plain(page).join(' ').includes('[' + unknown + ']'), language + ': seven sizes and the way out: ' + plain(page).join(' | '));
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

async function photoScenarios({check, scenario}) {
  await scenario('the photo card takes several photos with a preview, uploads only after the consent is ticked, and Skip uploads nothing', async function photoCard() {
    for (const [language, , , skip] of LANGUAGES) {
      const page = await askPage([photoStep(), SCAN], {page: {lang: language}});
      const back = file('back.jpg'), chip = file('chip.png', 'image/png');
      check(page.$('fpBox').innerHTML.includes('accept="image/*" multiple') && page.$('fpBox').innerHTML.includes('id="fpAskSend" disabled') && plain(page).join(' ').includes('[' + skip + ']'), language + ': ' + plain(page).join(' | '));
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
      check(!page.$('fpBox').innerHTML.includes('LEAK') && !page.$('fpBox').innerHTML.includes('<b>raw') && page.$('fpBox').innerHTML.includes('data-ask="unknown"'), language + ': no service text in the card');
      page.click('fpAskSkip');
      await page.clock.advance(16000);
      check(sentLines(page).some(line => line.t === 'asked' && line.id === 'ask.evil') && page.sim.sent.some(line => line.startsWith('i2cscan ')), language + ': skipped with its id, the loop goes on');
      const odd = await askPage([Object.assign({}, hostile, {id: LEAK}), SCAN], {page: {lang: language}});
      odd.click('fpAskSkip');
      await odd.clock.advance(16000);
      check(!sentLines(odd).some(line => line.t === 'asked') && !JSON.stringify(asked(odd)).includes('LEAK') && odd.sim.sent.some(line => line.startsWith('i2cscan ')), language + ': an id that is not an id is never echoed back');
      const known = await askPage([diagonalStep({options: [LEAK, '3to4', 'gt99999'], question_key: 'step.ask.diagonal'})], {page: {lang: language}});
      check(!known.$('fpBox').innerHTML.includes('LEAK') && known.$('fpBox').innerHTML.includes('id="fpAskSize0"') && !known.$('fpBox').innerHTML.includes('id="fpAskSize1"'), language + ': an option the page has no words for is not shown');
    }
  });

  await scenario('the simulated owner answers an ask card from the true board\u2019s declared size and photo, or skips it', async function simulatedOwner() {
    const truth = {id: 'dis03024h', line: '', inches: 2.4, stated: {}};
    const play = async (steps, board, options = {}) => {
      const page = await askPage(steps);
      const world = Object.assign({now: () => page.clock.now, journal: () => [], consent: async () => {}, answer: async () => {}, install: async () => {}, pick: async () => {}, probe: async () => {}, wait: async () => {},
        snapshot: () => ({card: inBox(page, 'fpAsk') ? 'ask' : 'other', ask: {id: askIdOf(page.$('fpBox').innerHTML)}, question: null, pickable: [], candidate: null}),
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
      if (!inBox(page, 'fpAsk') || !page.$('fpBox').innerHTML.includes('data-ask="ask.' + question + '"')) problems.push(question + ' ' + language + ': no card');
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
    const wrongLabels = await questionProblems([['String(Number(option)).replace', 'String(Math.round(Number(option))).replace']]);
    check(wrongLabels.length > 0, 'mutation: a size label rounded to the next inch is caught: ' + wrongLabels.length);
    const noWay = await questionProblems([["skip('step.ask.dontknow')", "''"]]);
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
      check(new RegExp('id="fpAskSkip"[^>]*>[^<]*</button></p></div>$').test(page.$('fpBox').innerHTML), question + ': I don’t know is the last control');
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
        if (skeleton(page) !== before || !NOT_HIDDEN(page) || (question === 'diagonal' ? page.$('fpAskBad').style.visibility !== 'visible' : !page.$('fpBox').innerHTML.includes('id="fpAskBad" style="visibility:hidden"'))) found.push(question);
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
