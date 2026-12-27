// @req WEB-111
// The page's own sentences, read from the language files it is built from, so a claim is known in both languages and a
// reworded sentence cannot drift away from its check. A key the files no longer have throws when the suite loads.
'use strict';
const under = (name, texts) => Object.fromEntries(Object.entries(texts).map(([key, text]) => [name + key, text]));
const LANGUAGES = {en: {...under('session.', require('../i18n/session.en.json')), ...require('../i18n/fingerprint.en.json')},
                   de: {...under('session.', require('../i18n/session.de.json')), ...require('../i18n/fingerprint.de.json')}};

function textOf(key, language) {
  const text = LANGUAGES[language][key];
  if (typeof text !== 'string') throw new Error(`the page's ${language} texts have no "${key}": the sentence a check judges is gone`);
  return text.replace(/<[^>]*>/g, '');
}

const NUMBERS = new Set(['seconds', 'left', 'minutes', 'mb', 'parts', 'n']);   // placeholders the page only ever fills with a number
const escaped = text => text.replace(/[.*+?^${}()|[\]\\]/g, '\\$&').replace(/\s+/g, '\\s+');
// `{name}` stands for whatever the page put there, captured by that name.
function sourceOf(key, language) {
  const parts = textOf(key, language).trim().split(/\{(\w+)\}/), seen = new Set();
  return parts.map((part, index) => {
    if (index % 2 === 0) return escaped(part);
    if (seen.has(part)) return '[^\\n]{0,160}?';
    seen.add(part);
    if (NUMBERS.has(part)) return `(?<${part}>\\d[\\d.,:]*)`;
    return `(?<${part}>[^\\n]{0,160}?)`;
  }).join('');
}

// The first of `keys` found in `said`, in either language: {key, language, index, words, values}, or null.
function find(keys, said) {
  for (const key of keys) {
    for (const language of Object.keys(LANGUAGES)) {
      const hit = new RegExp(sourceOf(key, language), 'i').exec(said);
      if (hit) return {key, language, index: hit.index, words: hit[0], values: {...hit.groups}};
    }
  }
  return null;
}
const says = (keys, said) => !!find(keys, said);
// What a person is waiting to read, for a message about a journey that never showed it.
const quoted = keys => keys.map(key => `"${textOf(key, 'en').slice(0, 90)}"`).join(' or ');
for (const [language, texts] of Object.entries(LANGUAGES)) {
  if (Object.keys(texts).length < 100) throw new Error(`the page's ${language} texts are ${Object.keys(texts).length} entries, so they were not read`);
}

module.exports = {find, says, quoted, textOf, sourceOf, LANGUAGES};
