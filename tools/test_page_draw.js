// @req WEB-68
// @req HW-111
// The cards of the lamp and the colour checks: the page's own words in both languages, a preview of what the probe drew with an alternative text, a
// blink that runs at the period the probe was told, the stripes numbered for the position card, and "I do not know" on each; planted slips turn them red.

'use strict';
const fs = require('fs');
const path = require('path');
const {fpSession, probeSteps} = require('./pageharness');   // namecheck: ok the harness's own exports
const {BOARD, STRONG, SCAN, BLINKING, consentPage, plain, inBox, asked} = require('./test_page_fp');
const {clickValue, answerValue, BARS_PATH} = require('./pageanswer');

const drawStep = pattern => ({kind: 'draw', commands: ['lamp map clear', 'lamp map id=nm-epd-420.1a2b3c4d ctrl=SSD1683 bus=spi', 'draw ' + pattern + ' hold=60000'], why: 'its colours'});
const open = (pattern, options = {}) => fpSession(Object.assign({fp: BOARD, identify: true, steps: probeSteps(), svc: fpSession.service({candidates: [STRONG, STRONG, STRONG], steps: [drawStep(pattern)]})}, options));
const html = page => page.step();
const attributes = (page, name) => Array.from(html(page).matchAll(new RegExp(name + '="([^"]*)"', 'g')), found => found[1]);
const buttons = page => Array.from(html(page).matchAll(/<button[^>]*id="fpAnswer\d+"[^>]*>([^<]*)<\/button>/g), found => found[1]);
const WORDS = {
  'en-US': {bars: 'Four vertical bars, from left to right: red, green, blue, white.', question: 'Do you see coloured vertical stripes on the screen?', labels: ['Yes, coloured stripes', 'No, the screen is dark or empty', 'Something else, such as noise or other shapes', 'I do not know'],
            fill: {blue: 'A completely blue screen.', red: 'A completely red screen.', green: 'A completely green screen.', white: 'A completely white screen.'}, stripes: 'Sixteen vertical stripes numbered 1 to 16', at: 'Which stripe is black, counting from the left?', steady: 'A fully lit white screen.', blink: 'takes 1 s', blinkTwo: 'takes 2 s'},
  'de-DE': {bars: 'Vier senkrechte Balken, von links nach rechts: Rot, Grün, Blau, Weiß.', question: 'Siehst du farbige senkrechte Streifen auf dem Bildschirm?', labels: ['Ja, farbige Streifen', 'Nein, der Bildschirm ist dunkel oder leer', 'Etwas anderes, zum Beispiel Rauschen oder andere Formen', 'Ich weiß es nicht'],
            fill: {blue: 'Ein ganz blauer Bildschirm.', red: 'Ein ganz roter Bildschirm.', green: 'Ein ganz grüner Bildschirm.', white: 'Ein ganz weißer Bildschirm.'}, stripes: 'Sechzehn senkrechte Streifen', at: 'Welcher Streifen ist schwarz, von links gezählt?', steady: 'Ein voll leuchtender weißer Bildschirm.', blink: 'dauert 1 s', blinkTwo: 'dauert 2 s'}};

// What a bars card must show, as booleans; the planted slips below each turn one false.
const barsChecks = async (language, mutate) => {
  const words = WORDS[language], page = await open('bars', {page: {lang: language, mutate}});
  const text = plain(page).join(' | ');
  return [attributes(page, 'data-colour').join() === 'red,green,blue,white' && attributes(page, 'data-preview').join() === 'bars',
          attributes(page, 'aria-label').includes(words.bars),
          text.includes(words.question) && words.labels.every(label => buttons(page).includes(label)) && !text.includes('Four bars were drawn'),
          !inBox(page, 'fpUnsure') && buttons(page).length === 4];
};

module.exports = async function drawScenarios({check, scenario}) {
  await scenario('the bars card shows the four bars red, green, blue, white in order, worded in both languages, with its own I do not know', async function bars() {
    for (const language of Object.keys(WORDS)) {
      const results = await barsChecks(language);
      check(results.every(Boolean), language + ': ' + results.join());
    }
  });

  await scenario('the four fill cards show the fill and one sentence, and offer the same eleven colour names, in both languages (WEB-78)', async function fills() {
    const names = {'en-US': ['Blue', 'Yellow', 'White', 'Black', 'Cyan or light blue', 'Magenta, pink or purple', 'Grey', 'Red', 'Green', 'Another colour', 'I do not know'],
                   'de-DE': ['Blau', 'Gelb', 'Weiß', 'Schwarz', 'Cyan oder Hellblau', 'Magenta, Rosa oder Violett', 'Grau', 'Rot', 'Grün', 'Eine andere Farbe', 'Ich weiß es nicht']};
    for (const [language, words] of Object.entries(WORDS)) {
      for (const colour of ['blue', 'red', 'green', 'white']) {
        const page = await open(colour, {page: {lang: language}});
        check(attributes(page, 'data-preview').join() === 'fill-' + colour && attributes(page, 'aria-label').includes(words.fill[colour]) && attributes(page, 'data-colour')[0] === colour &&
              buttons(page).join() === names[language].join() && !plain(page).join(' ').includes('The whole panel'),
              language + ' ' + colour + ': ' + buttons(page).join() + ' ' + html(page).slice(0, 200));
      }
    }
  });

  await scenario('a colour test the service ends as failed shows the reason and the way back, in both languages, and offers no install (WEB-78)', async function colourFailed() {
    for (const [language, words] of [['en-US', ['The colour test failed', 'The colours you named do not fit']], ['de-DE', ['Der Farbtest ist fehlgeschlagen', 'Die genannten Farben passen']]]) {
      const page = await fpSession({fp: BOARD, identify: true, steps: probeSteps(), page: {lang: language},
        svc: fpSession.service({candidates: [STRONG], steps: [{kind: 'none', failed: 'colour', commands: [], why: 'x'}]})});
      const text = plain(page).join(' ');
      check(html(page).includes('id="fpColourFailed"') && words.every(word => text.includes(word)) && !html(page).includes('id="fpUse"') && !html(page).includes('id="fpTry"'), language + ': ' + text.slice(0, 300));
    }
  });

  await scenario('the bars are asked as three cards, the preview marks the bar asked about, and each way through them reaches the probe as one of its answers (WEB-88)', async function barsCards() {
    const marked = page => attributes(page, 'data-asked').length + ':' + (html(page).match(/<span class="fpsw" data-colour="(\w+)" data-asked="1">/) || [])[1];
    for (const [value, path] of Object.entries(BARS_PATH)) {
      const page = await open('bars');
      for (const choice of path) clickValue(page, choice);
      await page.clock.advance(100);
      check(page.sim.sent.includes('@1 ' + value), value + ' is sent after ' + path.join(' > ') + ': ' + page.sim.sent.slice(-2).join(' | '));
    }
    const page = await open('bars');
    clickValue(page, 'yes');
    check(plain(page).join(' ').includes('third bar from the left? It should be blue') && marked(page) === '1:blue' && attributes(page, 'data-asking').length === 1 && !page.sim.sent.includes('@1 yes'),
          'the third bar is asked, marked blue, nothing sent yet: ' + marked(page) + ' ' + page.sim.sent.slice(-1));
    clickValue(page, 'blue');
    check(plain(page).join(' ').includes('bar on the right? It should be white') && marked(page) === '1:white', 'then the right bar, marked white: ' + marked(page));
    // The owner's photo: the third bar yellow and the right bar orange-red, which fits no row, goes on as garbled, not as an answer a row names.
    const lilac = await open('bars');
    for (const choice of ['yes', 'yellow', 'other']) clickValue(lilac, choice);
    await lilac.clock.advance(100);
    check(lilac.sim.sent.includes('@1 garbled') && !lilac.sim.sent.includes('@1 inverted'), 'yellow and another colour is garbled: ' + lilac.sim.sent.slice(-2).join(' | '));
    const mixed = await open('bars');
    for (const choice of ['yes', 'blue', 'black']) clickValue(mixed, choice);
    await mixed.clock.advance(100);
    check(mixed.sim.sent.includes('@1 garbled'), 'blue and black fit no row: ' + mixed.sim.sent.slice(-2).join(' | '));
  });

  await scenario('every colour answer is a button in its colour with its name as text, and the fills are drawn blue, white, red, green (WEB-88)', async function tiles() {
    const page = await open('blue');
    const tilesOf = Array.from(html(page).matchAll(/<button[^>]*id="fpAnswer\d+" data-value="(\w+)"( data-colour="(\w+)")?[^>]*>([^<]*)<\/button>/g), found => ({value: found[1], colour: found[3], label: found[4]}));
    check(tilesOf.filter(tile => tile.colour).every(tile => tile.colour === tile.value && tile.label.length > 2) && tilesOf.filter(tile => tile.colour).length === 9 && !tilesOf.find(tile => tile.value === 'other').colour,
          'nine coloured tiles, each with a name: ' + JSON.stringify(tilesOf).slice(0, 300));
    check(tilesOf.slice(0, 4).map(tile => tile.value).join() === 'blue,yellow,white,black' && tilesOf.slice(7, 9).map(tile => tile.value).join() === 'red,green', 'blue, yellow, white, black first and red, green late: ' + tilesOf.map(tile => tile.value));
  });

  await scenario('the stripes card numbers sixteen stripes; black asks the position on a card of sixteen numbered buttons and unknown, each answer reaches the probe', async function stripes() {
    for (const [language, words] of Object.entries(WORDS)) {
      const page = await open('stripes', {page: {lang: language}});
      check(attributes(page, 'data-position').join() === Array.from({length: 16}, (_, index) => index + 1).join() && attributes(page, 'aria-label')[0].includes(words.stripes) && buttons(page).length === 6,
            language + ': sixteen numbered stripes and six answers: ' + buttons(page).join(' | '));
      page.click('fpAnswer1');   // black
      await page.clock.advance(100);
      const numbers = buttons(page);
      check(plain(page).join(' ').includes(words.at) && numbers.slice(0, 16).join() === Array.from({length: 16}, (_, index) => String(index + 1)).join() && numbers.length === 17 && attributes(page, 'data-position').length === 16,
            language + ': the position card: ' + numbers.join(','));
      page.click('fpAnswer6');   // 7
      await page.clock.advance(100);
      const record = asked(page).flatMap(body => body.probe || []).find(row => row.t === 'draw');
      check(page.sim.sent.includes('@1 black') && page.sim.sent.includes('@2 7') && (!record || record.at === '7'), language + ': black, then 7: ' + page.sim.sent.slice(-3).join(' | '));
    }
  });

  await scenario('the lamp card previews the lamp: a steady swatch, or a blink whose animation period is the commanded blink=, a still pair and a text for reduced motion', async function blink() {
    for (const [language, words] of Object.entries(WORDS)) {
      const steady = await consentPage({page: {lang: language}});
      steady.click('fpTry');
      await steady.clock.advance(100);
      check(attributes(steady, 'data-preview').join() === 'steady' && attributes(steady, 'aria-label').includes(words.steady), language + ' steady: ' + attributes(steady, 'data-preview').join());
      for (const [period, phrase] of [[1000, words.blink], [2000, words.blinkTwo]]) {
        const page = await consentPage({page: {lang: language}, svc: fpSession.service({candidates: [STRONG],
          steps: [SCAN, Object.assign({}, BLINKING('5:1'), {commands: BLINKING('5:1').commands.slice(0, 2).concat(['lamp pins=5:1 white=1 hold=20000 blink=' + period])})]})});
        page.click('fpTry');
        await page.clock.advance(100);
        const rule = html(page);
        check(attributes(page, 'data-preview').join() === 'blink' && attributes(page, 'data-rate').join() === String(period) && rule.includes('animation-duration:' + period + 'ms') &&
              attributes(page, 'aria-label').some(label => label.includes(phrase)) && (rule.match(/fpsw-still/g) || []).length === 2 && rule.includes('fpprev-note') && plain(page).join(' ').includes(phrase),
              language + ' ' + period + ' ms: ' + rule.slice(0, 500));
      }
    }
  });

  await scenario('under reduced motion nothing moves: the stylesheet hides the animated swatch and shows the still pair and the text', async function reducedMotion() {
    const css = fs.readFileSync(path.join(__dirname, 'mksite.py'), 'utf8');
    const media = /@media \(prefers-reduced-motion:reduce\)\{\s*\.fpsw-blink\{animation:none;display:none\}\s*\.fpsw-still\{display:block\}\s*\.fpprev-note\{display:block\}/.test(css);
    check(media && /\.fpsw-still,\.fpprev-note\{display:none\}/.test(css), 'the media rule and the default that it undoes');
  });

  await scenario('mutation: planted slips in the bar order, the blink period, the stripe numbers and the unknown button turn the checks red', async function mutants() {
    for (const language of Object.keys(WORDS)) {
      const real = await barsChecks(language);
      check(real.every(Boolean), language + ': the real page passes: ' + real.join());
    }
    const slips = [['the bars come in the wrong order', "const BAR_COLOURS = ['red', 'green', 'blue', 'white']", "const BAR_COLOURS = ['red', 'blue', 'green', 'white']", 0],
                   ['the alternative text is dropped', "tx(marked ? 'preview.bars.' + (preview.asked === 2 ? 'third' : 'right') + '.alt' : 'preview.bars.alt')", "''", 1],
                   ['the probe’s English shows', "text: translate('ask.draw.bars.' + stage)", "text: 'Four bars were drawn'", 2],
                   ['the generic I don’t know comes back beside the explicit one', "asked: BARS_ASKED[stage]}, withUnknown: true", "asked: BARS_ASKED[stage]}, withUnknown: false", 3]];
    for (const [name, from, to, index] of slips) {
      const results = await barsChecks('en-US', [[from, to]]);
      check(!results[index], 'the mutant stays caught: ' + name + ' ' + results.join());
    }
    const stripes = await open('stripes', {page: {mutate: [['(index + 1) + \'">\' + (index + 1)', '(index + 1) + \'">\' + index']]}});
    check(!html(stripes).includes('>16</span>'), 'the mutant that numbers the stripes from 0 shows no 16');
    const rate = await consentPage({page: {mutate: [["animation-duration:' + preview.rate + 'ms", "animation-duration:1000ms"]]}, svc: fpSession.service({candidates: [STRONG],
      steps: [SCAN, Object.assign({}, BLINKING('5:1'), {commands: BLINKING('5:1').commands.slice(0, 2).concat(['lamp pins=5:1 white=1 hold=20000 blink=2000'])})]})});
    rate.click('fpTry');
    await rate.clock.advance(100);
    check(!html(rate).includes('animation-duration:2000ms'), 'the mutant with a fixed period does not follow blink=2000');
  });
};
