#!/usr/bin/env node
// @req WEB-35
// @req WEB-69
// Every card of the flashing page as a person sees it: the card states a page test reached (CARD_LOG, tools/pageharness.js) replayed into the
// real page in headless Chromium, with the words shown and each action by its look (primary, secondary, link). A lab tool: CI's image has no browser.

'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const {createRequire} = require('module');
const {generatePage, API} = require('./pageharness');
const {parse, cardSeen} = require('./cardview');

const USAGE = 'usage: CARD_LOG=cards.jsonl node tools/test_page.js; node tools/page_census.js cards.jsonl [--shot DIR] [--json FILE] [--compare]\n' +
  '  replays every logged card state into the generated page in headless Chromium at 400 and 1280 px, counts the visible words and actions\n' +
  '  (primary, secondary or link by their computed style) and prints one row per distinct card, most words first; --shot writes a PNG per card\n' +
  '  and width, --json the rows, --compare every state where tools/cardview.js (the harness reading CI uses) differs from the browser. CARD_LANGUAGE=de-DE with CARD_LOG logs every page in German. Needs CHROME and NODE_PATH with puppeteer-core.';

// In the page: put one logged state over the pristine markup.
function replay(state, pristine) {
  document.body.innerHTML = pristine;
  for (const [id, entry] of state) {
    const element = document.getElementById(id);
    if (element && entry.html !== undefined) element.innerHTML = entry.html;
    else if (element && entry.text !== undefined) element.textContent = entry.text;
  }
  for (const [id, entry] of state) {
    const element = document.getElementById(id);
    if (!element) continue;
    element.hidden = entry.hidden;
    if ('disabled' in element) element.disabled = entry.disabled;
    for (const key of Object.keys(element.dataset)) delete element.dataset[key];
    Object.assign(element.dataset, entry.dataset);
    element.classList.add(...entry.classes);
    Object.assign(element.style, entry.style || {});
  }
}

// In the page: the visible card's heading, summary, body words and every action with its look.
function measure() {
  const card = [...document.querySelectorAll('.screen-card')].find(node => node.getClientRects().length);
  const shown = node => node.getClientRects().length > 0 && getComputedStyle(node).visibility !== 'hidden' && !node.closest('details:not([open]) > :not(summary)');
  const words = text => text.split(new RegExp('\\s+')).filter(word => new RegExp('[\\p{L}\\p{N}]', 'u').test(word)).length;
  const alpha = colour => { const parts = colour.match(new RegExp('[\\d.]+', 'g')) || []; return parts.length > 3 ? +parts[3] : parts.length ? 1 : 0; };
  const look = button => {
    const style = getComputedStyle(button), filled = alpha(style.backgroundColor) > 0.2, bordered = parseFloat(style.borderTopWidth) > 0 && alpha(style.borderTopColor) > 0;
    if (button.classList.contains('mini')) return 'control';
    if (style.textDecorationLine.includes('underline') || (!filled && !bordered)) return 'link';
    return filled ? 'primary' : 'secondary';
  };
  const textOf = root => {
    const walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT), parts = [];
    for (let node = walker.nextNode(); node; node = walker.nextNode()) {
      const parent = node.parentElement;
      if (parent.closest('button, select, textarea, label, summary, script, style, .fpaskgrid, .fpprev') || !shown(parent)) continue;
      parts.push(node.textContent);
    }
    return parts.join(' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
  };
  const heading = card.querySelector('.card-head h2'), summary = card.querySelector('.card-summary');
  const controls = [...card.querySelectorAll('.card-body button, .card-actions button, .card-body a[href]')].filter(shown).filter(node => !node.closest('.fpaskgrid, #boardList, .chan'));
  const body = textOf(card.querySelector('.card-body'));
  return {card: document.getElementById('cards').dataset.card, heading: heading.textContent.trim(), summary: summary ? summary.textContent.trim() : '', body,
    bodyWords: words(body), headingWords: words(heading.textContent), answers: card.querySelectorAll('.fpaskgrid button').length,
    actions: controls.map(node => ({id: node.id, text: node.textContent.trim().slice(0, 60), look: node.tagName === 'A' ? 'anchor' : node.id === 'cardBack' ? 'back' : look(node)}))};
}

// A logged state as the harness elements cardview.js reads.
const elementsOf = state => new Map(state.map(([id, entry]) => [id, {_html: entry.html || '', _text: entry.text || '', hidden: entry.hidden, dataset: entry.dataset,
  className: '', classList: {_s: new Set(entry.classes)}, style: entry.style || {}}]));

async function census(logFile, shotDirectory) {
  const puppeteer = createRequire(process.env.NODE_PATH + '/x')('puppeteer-core');
  const source = generatePage(undefined, 'index.html', null, {DF_SETUP_API: API}).replace(new RegExp('<script[^>]*>[\\s\\S]*?</script>', 'g'), '');
  const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'page-census-')), 'index.html');
  fs.writeFileSync(file, source);
  const states = fs.readFileSync(logFile, 'utf8').split('\n').filter(Boolean).map(line => JSON.parse(line));
  const browser = await puppeteer.launch({executablePath: process.env.CHROME, args: ['--no-sandbox', '--headless=new']});
  const cards = new Map(), page = await browser.newPage(), template = parse(source), differences = [];
  const open = async width => {
    await page.setViewport({width, height: width === 400 ? 800 : 900});
    await page.emulateMediaFeatures([{name: 'prefers-color-scheme', value: 'light'}, {name: 'prefers-reduced-motion', value: 'reduce'}]);
    await page.goto('file://' + file, {waitUntil: 'load'});
    return page.evaluate(() => document.body.innerHTML);
  };
  const pristine = await open(1280);
  for (const logged of states) {
    await page.evaluate(replay, logged.state, pristine);
    const seen = await page.evaluate(measure), modelled = cardSeen(template, elementsOf(logged.state));
    const said = card => card.bodyWords + ' words, ' + card.actions.map(action => (action.id || action.text) + ':' + action.look).join(' ');
    if (said(seen) !== said(modelled)) differences.push(logged.language + ' ' + seen.card + ' "' + seen.heading + '"\n    browser ' + said(seen) + '\n    harness ' + said(modelled));
    const identity = [logged.language, seen.card, seen.heading, seen.actions.map(action => action.id || action.text).sort().join(',')].join('|'), known = cards.get(identity);
    if (!known || seen.bodyWords > known.bodyWords) cards.set(identity, Object.assign(seen, {language: logged.language, state: logged.state}));
  }
  const ranked = [...cards.values()].sort((one, other) => one.language.localeCompare(other.language) || other.bodyWords - one.bodyWords || other.actions.length - one.actions.length);
  ranked.forEach((card, index) => { card.name = card.language + '-' + String(index + 1).padStart(3, '0') + '-' + card.card; });
  if (shotDirectory) {
    fs.mkdirSync(shotDirectory, {recursive: true});
    for (const width of [1280, 400]) {
      const markup = await open(width);
      for (const card of ranked) {
        await page.evaluate(replay, card.state, markup);
        await page.screenshot({path: path.join(shotDirectory, card.name + '-' + width + '.png')});
      }
    }
  }
  await browser.close();
  return {rows: ranked.map(card => { delete card.state; return card; }), differences};
}

if (require.main === module) {
  const argument = flag => (process.argv.includes(flag) ? process.argv[process.argv.indexOf(flag) + 1] : null);
  if (process.argv.includes('--help') || process.argv.includes('-h') || process.argv.length < 3) { console.log(USAGE); process.exit(process.argv.length < 3 ? 2 : 0); }
  census(process.argv[2], argument('--shot')).then(({rows, differences}) => {
    if (argument('--json')) fs.writeFileSync(argument('--json'), JSON.stringify(rows, null, 1));
    if (process.argv.includes('--compare')) {
      for (const difference of differences) console.log('DIFFERS ' + difference);
      console.log(differences.length + ' logged states where the harness model and the browser differ');
    }
    for (const row of rows) {
      const looks = ['primary', 'secondary', 'link'].map(kind => row.actions.filter(action => action.look === kind).length).join('/');
      console.log(row.name.padEnd(18) + String(row.bodyWords).padStart(4) + ' words  ' + looks.padEnd(6) + ' ' + row.heading.slice(0, 50).padEnd(50) + ' ' +
        row.actions.filter(action => action.look !== 'back').map(action => action.look[0] + ':' + action.text.slice(0, 24)).join(' | '));
    }
  }).catch(error => { console.error(error); process.exit(2); });
}

module.exports = {replay, measure};
