// @req WEB-111
// Runs in the page: everything a person could have read, noted at every frame the page painted. The walk looks four times a
// second and misses what stood for less; a line that was drawn is a line that was said.
//
// Kept per line: when it was first and last there, and for how long in all. Beside the words, what the words alone do not say:
// the tone of a notice, a picture by its own bytes, a field with what is in it, a link with where it goes. And what cannot be read: too small, too pale, past the edge, a bar that contradicts its number.
'use strict';

function watchThePage(watchReadability) {
  const seen = new Map();
  const shown = element => element.checkVisibility({opacityProperty: true, visibilityProperty: true}) && element.getClientRects().length > 0;
  const words = text => text.trim().replace(/\s+/g, ' ');
  const digest = text => { let hash = 2166136261; for (let at = 0; at < text.length; at++) hash = Math.imul(hash ^ text.charCodeAt(at), 16777619); return (hash >>> 0).toString(16).padStart(8, '0'); };
  const drawingOf = element => element.tagName === 'CANVAS' ? element.toDataURL() : element.tagName === 'IMG' ? (element.complete && !element.naturalWidth ? 'broken ' : '') + element.getAttribute('src') : element.outerHTML;
  const nameOf = element => element.id || element.closest('[id]') && element.closest('[id]').id || 'page';
  const TONES = ['good', 'warn', 'bad', 'error'];
  // The words of each block, button and field apart, as they are laid out: a line is what stands together.
  const standsAlone = element => element.tagName === 'BUTTON' || element.tagName === 'A' || getComputedStyle(element).display !== 'inline';
  function blocks() {
    const walker = document.createTreeWalker(document.body, NodeFilter.SHOW_ELEMENT | NodeFilter.SHOW_TEXT), found = [];
    let open = null;
    for (let node; (node = walker.nextNode());) {
      if (node.nodeType === Node.ELEMENT_NODE) { if (node.tagName === 'BR') open = null; continue; }
      const element = node.parentElement;
      if (!node.data.trim() || element.closest('script, style, svg, select, button, a, #flashDetails details, noscript') || !shown(element)) continue;
      let block = element;
      while (!standsAlone(block) && block.parentElement) block = block.parentElement;
      if (open && open.block === block) open.text += node.data; else found.push(open = {block, text: node.data});
    }
    return found.map(one => words(one.text)).filter(Boolean);
  }
  const every = selector => [...document.querySelectorAll(selector)].filter(shown);
  const toneOf = element => TONES.find(tone => element.classList.contains(tone)) || 'plain';
  const valueOf = element => {
    if (['checkbox', 'radio'].includes(element.type)) return element.checked ? 'on' : 'off';
    if (element.id === 'ssLogText') return element.value ? 'the log of this visit' : 'empty';   // thousands of lines; tools/journeys/table.js reads it once, at the end
    return JSON.stringify(element.type === 'password' ? element.value.replace(/./g, '*') : element.value);
  };
  function fieldLines(element) {
    const name = nameOf(element), lines = [`field ${name} [${element.type}]${element.disabled ? ' disabled' : ''}: ${valueOf(element)}`];
    if (element.placeholder) lines.push(`hint ${name}: ${element.placeholder}`);
    if (element.tagName === 'SELECT') lines.push(...[...element.options].map(option => `choice ${name}: ${words(option.text)}`));
    return lines;
  }
  const isChosen = element => ['aria-pressed', 'aria-checked'].some(name => element.getAttribute(name) === 'true') || element.classList.contains('on');
  const buttonLine = element => `button ${element.id}${element.disabled ? ' disabled' : ''}${isChosen(element) ? ' chosen' : ''}: ${words(element.innerText)}${pictured(element)}${painted(element)}`;
  function linesNow() {
    return new Set(['title: ' + document.title, ...blocks(),
      ...every('.notice, .error').filter(element => words(element.innerText)).map(element => `tone ${toneOf(element)}: ${words(element.innerText.split('\n')[0])}`),
      ...every('svg, canvas, img').filter(element => !element.closest('button')).map(element => `picture in ${nameOf(element)}: ${digest(drawingOf(element))}`),
      ...every('.fpsw[data-colour], .fpsw[data-glow]').filter(element => !inItsDarkHalf(element)).map(element => `tile ${element.dataset.colour || 'glow'}${painted(element)}`),
      ...every('a[href]').map(element => `link ${words(element.innerText)} -> ${element.getAttribute('href')}`),
      ...every('input, select, textarea').flatMap(fieldLines),
      ...every('button, a.btn').filter(element => words(element.innerText)).map(buttonLine)]);
  }
  // Every coloured tile by its colour: the words beside it do not say that it is the right one.
  const inItsDarkHalf = element => element.matches('.fpsw-blink') && getComputedStyle(element).backgroundColor === 'rgb(10, 10, 10)';   // a blinking tile is told by its lit colour
  const painted = element => (element.dataset.colour || element.dataset.glow !== undefined ? ` [${getComputedStyle(element).backgroundColor}]` : '');
  const pictured = element => { const drawing = element.querySelector('svg, canvas, img'); return drawing && shown(drawing) ? ` [picture ${digest(drawingOf(drawing))}]` : ''; };
  const {readability, judgeTouchMap, judgeButtons, judgeAskedBar, judgeProgress, unreadable} = watchReadability(shown, words);
  let dirty = true, unjudged = true, last = new Set(), before = performance.now(), looked = 0;
  new MutationObserver(() => { dirty = true; }).observe(document, {subtree: true, childList: true, attributes: true, characterData: true});
  addEventListener('input', () => { dirty = true; }, true);
  const look = now => {
    if (!document.body) return;
    if (dirty) { dirty = false; last = linesNow(); unjudged = true; judgeTouchMap(every('.fpmap i')); judgeAskedBar(every('.fpprev[data-asking] .fpsw')); every('.prog .msg').forEach(judgeProgress); judgeButtons(every('button').filter(element => words(element.innerText))); }
    if (unjudged && now - looked > 400) { looked = now; unjudged = false; readability(); }
    for (const line of last) { const kept = seen.get(line); if (kept) { kept.last = now; kept.ms += now - before; } else seen.set(line, {first: now, last: now, ms: 0}); }
    before = now;
  };
  const frame = now => { try { look(now); } finally { requestAnimationFrame(frame); } };
  window.__ownerLooks = () => { dirty = true; look(performance.now()); for (const line of last) seen.get(line).read = true; };   // a person reads a card before pressing on it, however fast the bench's hand is
  requestAnimationFrame(frame);
  window.__ownerSeen = () => {
    if (document.body) readability();
    const store = kind => Object.fromEntries(Object.keys(kind).map(key => [key, kind.getItem(key)]));
    return {lines: [...seen].map(([line, times]) => ({line, ...times})), now: [...linesNow()], unreadable: [...unreadable], copied: window.__ownerCopied, local: store(localStorage), session: store(sessionStorage), address: location.href};
  };
}

// The text a person has to make out: big enough, and not in the colour of what is behind it.
function watchReadability(shown, words) {
  const channels = colour => (colour.match(/[\d.]+/g) || []).map(Number);
  const brightness = ([red, green, blue]) => { const linear = [red, green, blue].map(part => { const share = part / 255; return share <= 0.03928 ? share / 12.92 : ((share + 0.055) / 1.055) ** 2.4; }); return 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2]; };
  function behind(element) {
    for (let at = element; at; at = at.parentElement) {
      const style = getComputedStyle(at), colour = channels(style.backgroundColor);
      if (style.backgroundImage !== 'none') return null;
      if (colour.length >= 3 && (colour.length === 3 || colour[3] > 0.95)) return colour;
      if (colour.length === 4 && colour[3] > 0.05) return null;   // a mix this check does not compute
    }
    return [255, 255, 255];
  }
  const unreadable = new Set();
  function judgeText(element, said) {
    const style = getComputedStyle(element), under = behind(element), box = element.getBoundingClientRect();
    if (parseFloat(style.fontSize) < 9.5) unreadable.add(`"${said}" is ${style.fontSize} high`);
    if (!under) return;
    const [light, dark] = [brightness(channels(style.color)), brightness(under)].sort((one, other) => other - one);
    if ((light + 0.05) / (dark + 0.05) < 2) unreadable.add(`"${said}" is ${style.color} on rgb(${under.slice(0, 3).join(', ')})`);
    if (box.right < 0 || box.left > innerWidth) unreadable.add(`"${said}" is beside the screen`);
  }
  function judgeBar(bar, percent) {
    if (bar && shown(percent) && percent.textContent && !/^[\d.]+%$/.test(bar.style.width)) unreadable.add('the progress bar has no share of its width');
    if (bar && shown(percent) && percent.textContent && Math.abs(parseFloat(bar.style.width || 0) - parseFloat(percent.textContent)) > 2) unreadable.add('the progress bar does not stand where its number does');
  }
  // Of the four squares of the touch map the one to touch now has to look unlike the ones that wait.
  function judgeTouchMap(squares) {
    const look = square => { const style = getComputedStyle(square); return [style.backgroundColor, style.borderTopStyle, style.borderTopColor, style.outlineStyle].join(' '); };
    const now = squares.find(square => square.dataset.state === 'now'), waiting = squares.find(square => square.dataset.state === 'todo');
    if (now && waiting && look(now) === look(waiting)) unreadable.add('the touch map does not mark the square to touch');
  }
  // A button that takes no press has to look it, and none may lie over the row a card's own buttons stand in.
  function judgeButtons(buttons) {
    const said = element => `"${words(element.innerText).slice(0, 60)}"`, boxOf = element => element.getBoundingClientRect();
    const across = (one, other) => Math.min(one.right, other.right) - Math.max(one.left, other.left) > 3 && Math.min(one.bottom, other.bottom) - Math.max(one.top, other.top) > 3;
    for (const element of buttons) {
      const style = getComputedStyle(element);
      if (element.disabled && +style.opacity > 0.8 && style.cursor !== 'not-allowed') unreadable.add(`${said(element)} takes no press and looks as if it did`);
      if (style.position !== 'fixed') continue;
      for (const under of buttons) if (under !== element && under.closest('.card-actions') && across(boxOf(element), boxOf(under))) unreadable.add(`${said(element)} lies over ${said(under)}`);
    }
  }
  // The question means one bar of the picture: that one is framed and the others stand back.
  function judgeAskedBar(bars) {
    for (const bar of bars) {
      const style = getComputedStyle(bar), framed = style.outlineStyle !== 'none' && parseFloat(style.outlineWidth) > 0;
      if (bar.dataset.asked ? !framed : +style.opacity > 0.6) unreadable.add(`the picture does not show which bar is asked: ${bar.dataset.colour} looks like the others`);
    }
  }
  // The progress line: a part is counted from one to the last, and a failure is not written in the colour of a step that goes well.
  let calmColour = null;
  function judgeProgress(line) {
    const [, part, parts] = /(?:part|Teil) (\d+) (?:of|von) (\d+)/.exec(line.innerText) || [], {color} = getComputedStyle(line);
    if (part && (+part < 1 || +part > +parts)) unreadable.add(`the progress line counts part ${part} of ${parts}`);
    if (!line.closest('.err')) calmColour = color;
    else if (color === calmColour) unreadable.add('a failure is written in the colour of a step that goes well');
  }
  function readability() {
    judgeBar(document.querySelector('#progress .bar i'), document.querySelector('#progPct'));
    if (document.documentElement.scrollWidth > innerWidth + 4) unreadable.add('the page is wider than its window');
    const walker = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT), judged = new Set();
    for (let node; (node = walker.nextNode());) {
      const element = node.parentElement;
      if (!node.data.trim() || judged.has(element) || !shown(element) || element.disabled || element.closest('svg, script, style')) continue;
      judged.add(element);
      judgeText(element, words(node.data).slice(0, 60));
    }
  }
  return {readability, judgeTouchMap, judgeButtons, judgeAskedBar, judgeProgress, unreadable};
}

// Runs in the page: what the page put on the clipboard, and each file it offered to save, by its bytes.
function watchWhatItGives() {
  const copied = [], saved = [], offers = new Map();
  Object.defineProperty(navigator, 'clipboard', {configurable: true, value: {writeText: async text => { copied.push(text); }}});
  const offer = URL.createObjectURL.bind(URL);
  URL.createObjectURL = file => {
    const address = offer(file);
    if (file instanceof Blob) offers.set(address, () => file.arrayBuffer().then(bytes => crypto.subtle.digest('SHA-256', bytes)).then(hash => ({bytes: file.size, sha256: [...new Uint8Array(hash)].map(part => part.toString(16).padStart(2, '0')).join('')})));
    return address;
  };
  const given = link => { const file = link.download && offers.get(link.href); if (file) { offers.delete(link.href); saved.push(file()); } };   // offered is not given: the link has to be pressed
  const press = HTMLAnchorElement.prototype.click;
  HTMLAnchorElement.prototype.click = function click() { given(this); return press.call(this); };
  addEventListener('click', event => { const link = event.target.closest && event.target.closest('a[download]'); if (link) given(link); }, true);
  window.__ownerSaved = () => Promise.all(saved);
  window.__ownerCopied = copied;
}

// Both run in the page before its own scripts, so they travel as their source.
const WATCHING = `(${watchThePage})(${watchReadability});(${watchWhatItGives})();`;
module.exports = {WATCHING};
