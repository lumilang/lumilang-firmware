// @req WEB-88
// The answer tiles' colours stay apart for people with red-green or blue-yellow colour blindness, carry text on contrast, and a planted slip turns the check red.

'use strict';
const fs = require('fs');
const path = require('path');
const {simulate, colourDifference, contrast, parseHex, VISIONS} = require('./colourblind');

const PRIMARY = ['blue', 'yellow', 'white', 'black'];
// CIE76 floors: the four first-offered colours plainly apart; any two tiles still told apart, the labels doing the rest; WCAG AA for a label on its tile.
const PRIMARY_FLOOR = 25, ANY_FLOOR = 15, LABEL_CONTRAST = 4.5;

const swatchesOf = css => Object.fromEntries(Array.from(css.matchAll(/\[data-colour=(\w+)\]\{--swatch:(#[0-9a-f]{3,6});--on:(#[0-9a-f]{3,6})\}/g), found => [found[1], {tile: parseHex(found[2]), ink: parseHex(found[3])}]));
// Every way the tiles fail the three promises, as sentences; none for the real page.
function problems(css) {
  const swatches = swatchesOf(css), names = Object.keys(swatches), found = [];
  const apart = (first, second, vision) => colourDifference(simulate(swatches[first].tile, vision), simulate(swatches[second].tile, vision));
  for (const name of PRIMARY.concat('red', 'green', 'cyan', 'magenta', 'grey')) if (!swatches[name]) found.push(name + ' has no swatch');
  if (found.length) return found;
  for (const vision of VISIONS) for (const [index, first] of names.entries()) for (const second of names.slice(index + 1)) {
    const floor = PRIMARY.includes(first) && PRIMARY.includes(second) ? PRIMARY_FLOOR : ANY_FLOOR;
    if (apart(first, second, vision) < floor) found.push(first + '/' + second + ' are ' + apart(first, second, vision).toFixed(0) + ' apart as ' + vision + ' sees them');
  }
  for (const name of names) if (contrast(swatches[name].ink, swatches[name].tile) < LABEL_CONTRAST) found.push('the label on ' + name + ' has contrast ' + contrast(swatches[name].ink, swatches[name].tile).toFixed(1));
  return found;
}

module.exports = async function colourScenarios({check, scenario}) {
  const css = fs.readFileSync(path.join(__dirname, 'mksite.py'), 'utf8');
  await scenario('the nine tile colours stay apart in normal vision, protanopia, deuteranopia and tritanopia, and their labels read on them (WEB-88)', async function tilesApart() {
    const found = problems(css);
    check(Object.keys(swatchesOf(css)).length === 9 && found.length === 0, 'tiles apart and legible: ' + found.join('; '));
  });
  await scenario('mutation: a yellow close to white, a magenta close to blue and a label that does not read are each caught', async function planted() {
    const slips = [['yellow close to white', '--swatch:#f2d600', '--swatch:#f6f2c8'], ['magenta close to blue', '--swatch:#d63fb8', '--swatch:#6a5af0'], ['an unreadable label', '[data-colour=grey]{--swatch:#8a8f98;--on:#0a0a0a}', '[data-colour=grey]{--swatch:#8a8f98;--on:#ffffff}']];
    for (const [name, from, to] of slips) {
      check(css.includes(from) && problems(css.replace(from, to)).length > 0, 'the check turns red for ' + name);
    }
    check(problems(css.replace(/\[data-colour=yellow\][^\n]*\n/, '')).length > 0, 'a tile with no swatch is caught');
  });
};

if (require.main === module) {
  const failures = [];
  require('./colourblind');
  module.exports({check: (ok, why) => { if (!ok) failures.push(why); console.log((ok ? 'ok   ' : 'FAIL ') + why.slice(0, 160)); }, scenario: async (name, run) => { console.log(name); await run(); }}).then(() => process.exit(failures.length ? 1 : 0));
}
