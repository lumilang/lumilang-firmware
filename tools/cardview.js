// @req WEB-108
// What the visible card of the flashing page shows, read off the page harness without a browser: the page's markup, what its script wrote into each
// element, and the page's own hiding rules. tools/page_census.js measures the same in Chromium and `--compare` lists every card where the two differ.

'use strict';

const VOID = new Set(['input', 'br', 'img', 'hr', 'meta', 'link', 'source', 'wbr']);
const TOKEN = new RegExp('<!--[\\s\\S]*?-->|<(/?)([a-zA-Z][\\w-]*)((?:\\s+[\\w:-]+(?:\\s*=\\s*(?:"[^"]*"|\'[^\']*\'|[^\\s>]+))?)*)\\s*/?>|[^<]+|<', 'g');
const ATTRIBUTE = new RegExp('([\\w:-]+)(?:\\s*=\\s*(?:"([^"]*)"|\'([^\']*)\'|([^\\s>]+)))?', 'g');
const ENTITY = {amp: '&', lt: '<', gt: '>', quot: '"', apos: '\'', nbsp: ' '};
const decode = text => text.replace(new RegExp('&(#x?[\\da-fA-F]+|\\w+);', 'g'), (whole, name) => (name[0] === '#'
  ? String.fromCodePoint(name[1] === 'x' ? parseInt(name.slice(2), 16) : +name.slice(1)) : ENTITY[name] || whole));

// Markup to a tree of {tag, attributes, children} and strings; script and style bodies are dropped.
function parse(markup) {
  const root = {tag: '#root', attributes: {}, children: []}, stack = [root];
  for (const match of String(markup).replace(new RegExp('<(script|style)[^>]*>[\\s\\S]*?</\\1>|<!doctype[^>]*>', 'gi'), '').matchAll(TOKEN)) take(match, stack);
  return root;
}
function take([whole, closing, name, attributeText], stack) {
  const top = stack[stack.length - 1], tag = name && name.toLowerCase();
  if (whole.startsWith('<!--')) return;
  if (!name) { top.children.push(decode(whole)); return; }
  if (closing) { const at = stack.map(node => node.tag).lastIndexOf(tag); if (at > 0) stack.length = at; return; }
  const node = {tag, attributes: attributesIn(attributeText || ''), children: []};
  top.children.push(node);
  if (!VOID.has(tag) && !whole.endsWith('/>')) stack.push(node);
}
const attributesIn = text => Object.fromEntries([...text.matchAll(ATTRIBUTE)].map(found => [found[1].toLowerCase(), decode(found[2] ?? found[3] ?? found[4] ?? '')]));

// The node as the page holds it now: the harness element of its id gives its content, `hidden`, data and classes.
function current(node, byId) {
  const element = node.attributes.id !== undefined && byId.get(node.attributes.id);
  if (!element) return Object.assign({}, node, {classes: new Set((node.attributes.class || '').split(' ').filter(Boolean)), data: dataOf(node.attributes),
    hidden: 'hidden' in node.attributes, open: 'open' in node.attributes, style: styleOf(node.attributes.style, {})});
  const children = element._html ? parse(element._html).children : element._text ? [element._text] : node.children;
  const classes = new Set([...(node.attributes.class || '').split(' '), ...(element.className || '').split(' '), ...element.classList._s].filter(Boolean));
  return Object.assign({}, node, {children, classes, data: Object.assign({}, element.dataset), hidden: !!element.hidden, open: element.open !== undefined ? !!element.open : 'open' in node.attributes,
    style: styleOf(node.attributes.style, element.style || {})});
}
// The inline style the markup gives and the script sets, as {property: value}.
const styleOf = (markup, script) => Object.assign(Object.fromEntries((markup || '').split(';').map(rule => rule.split(':').map(part => part.trim())).filter(rule => rule.length === 2)
  .map(([property, value]) => [property.replace(new RegExp('-(\\w)', 'g'), (whole, letter) => letter.toUpperCase()), value])), script);
const dataOf = attributes => Object.fromEntries(Object.entries(attributes).filter(([name]) => name.startsWith('data-'))
  .map(([name, value]) => [name.slice(5).replace(new RegExp('-(\\w)', 'g'), (whole, letter) => letter.toUpperCase()), value]));

const ASKING = ['ask', 'look', 'touch', 'listen', 'offer', 'test'], DETECT_ONLY = ['detectNote', 'detectShare', 'probeWarn', 'detectMore', 'fpChoice', 'detectChannel'];
// The page's hiding rules (its CSS) that decide what a card shows; `path` is the node's ancestors, nearest last.
function hiddenItself(node, path) {
  const parent = path[path.length - 1];
  if (node.hidden || node.data.vh !== undefined || node.style.display === 'none' || node.style.visibility === 'hidden') return true;
  return !!parent && parent.tag === 'details' && !parent.open && node.tag !== 'summary';
}
function hiddenByCard(node, path, page) {
  const id = node.attributes.id;
  if (page.card !== 'detect' && DETECT_ONLY.includes(id)) return true;
  if ((!page.run && id === 'fpBox') || (page.run && id === 'fpCheck') || (id === 'fpCheck' && node.data.state === 'todo')) return true;
  if (page.card === 'detect' && node.classes.has('slot') && node.classes.has('secondary')) return true;
  return id === 'ssDetails' && (!node.open || (page.run && page.card !== 'none'));
}
function hiddenInProgress(node, path, page) {
  const progress = path.find(ancestor => ancestor.classes.has('prog'));
  if (!progress) return false;
  if (node.classes.has('prow') || node.classes.has('msg')) return progress.data.state === 'waiting' || ASKING.includes(page.card) || page.view === 'check';
  return (node.classes.has('pstatus') || node.classes.has('ppct')) && !node.children.length;
}
const hiddenByPage = (node, path, page) => [hiddenItself, hiddenByCard, hiddenInProgress].some(rule => rule(node, path, page));

const UNREAD = ['button', 'select', 'textarea', 'label', 'summary'], UNREAD_CLASSES = ['fpaskgrid', 'fpprev'];
// A button's look by its classes, as the page's CSS draws them: `btn` filled, `btn ghost` outlined, `link` underlined text; a `mini` is a control of the body's content.
const lookOf = classes => (classes.has('link') ? 'link' : classes.has('mini') ? 'control' : classes.has('btn') && !classes.has('ghost') ? 'primary' : 'secondary');

function walk(node, path, page, seen) {
  if (typeof node === 'string') { if (!path.some(parent => UNREAD.includes(parent.tag) || UNREAD_CLASSES.some(name => parent.classes.has(name)))) seen.text.push(node); return; }
  const shown = current(node, page.byId);
  if (hiddenByPage(shown, path, page)) return;
  const own = path.concat(shown), id = shown.attributes.id;
  const counted = !path.some(parent => parent.classes.has('fpaskgrid') || parent.classes.has('chan') || parent.attributes.id === 'boardList');   // answers and the firmware choice are choices, not actions
  if ((shown.tag === 'button' || (shown.tag === 'a' && 'href' in shown.attributes)) && counted) {
    seen.actions.push({id: id || '', text: textOf(shown).slice(0, 60), look: shown.tag === 'a' ? 'anchor' : id === 'cardBack' ? 'back' : lookOf(shown.classes)});
  }
  for (const child of shown.children) walk(child, own, page, seen);
}
const textOf = node => (typeof node === 'string' ? node : node.children.map(textOf).join(' ')).replace(new RegExp('\\s+', 'g'), ' ').trim();
const words = text => text.split(new RegExp('\\s+')).filter(word => new RegExp('[\\p{L}\\p{N}]', 'u').test(word)).length;
const find = (node, id) => (typeof node === 'string' ? null : node.attributes.id === id ? node : node.children.reduce((found, child) => found || find(child, id), null));

// The visible card: its heading, body text and words, and every action with its look; `template` is parse() of the page's markup.
function cardSeen(template, byId) {
  const cards = current(find(template, 'cards'), byId).data, card = cards.card, section = find(template, card === 'select' ? 'picker' : 'side');
  const page = {byId, card, run: cards.run !== undefined, view: current(section, byId).data.view};
  const seen = {text: [], actions: []}, heading = find(template, card === 'select' ? 'pickHead' : 'cardHead');
  const parts = section.children.filter(child => typeof child !== 'string');
  for (const part of parts.filter(child => (child.attributes.class || '').match(new RegExp('card-body|card-actions')))) walk(part, [current(section, byId)], page, seen);
  const body = seen.text.join(' ').replace(new RegExp('\\s+', 'g'), ' ').trim();
  return {card, heading: textOf(current(heading, byId)), body, bodyWords: words(body), actions: seen.actions};
}

// @req WEB-117
// Every text a person can read or hear on the page as it stands, the shell around the cards, tooltips and placeholders included, each once. Closed
// disclosures count, hidden elements do not; a log and a region that names its own language (`lang`) are no text of the page.
const READ_ALOUD = ['placeholder', 'title', 'aria-label', 'alt'], SILENT = ['pre', 'textarea', 'head'];
function pageTexts(template, byId) {
  const texts = new Set();
  const add = text => { const plain = String(text || '').replace(new RegExp('\\s+', 'g'), ' ').trim(); if (new RegExp('\\p{L}{2,}', 'u').test(plain)) texts.add(plain); };
  const visit = node => {
    if (typeof node === 'string') { add(node); return; }
    const shown = current(node, byId), element = byId.get(node.attributes.id);
    if (shown.hidden || shown.style.display === 'none') return;
    for (const name of READ_ALOUD) add((element && ((element.getAttribute && element.getAttribute(name)) || element[name])) || shown.attributes[name]);
    if (!SILENT.includes(shown.tag) && (shown.tag === 'html' || !('lang' in shown.attributes))) shown.children.forEach(visit);
  };
  visit(template);
  return texts;
}

module.exports = {parse, cardSeen, pageTexts, words, decode};
