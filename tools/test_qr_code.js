// @req WEB-32
// The page's QR encoder against matrices made by the npm `qrcode` package (1.5.4) for the same text and mask.
'use strict';
const fs = require('fs');
const path = require('path');
const {qrMatrix, qrSvg} = require('./qr-code');

module.exports = async function qrScenarios(t) {
  const expected = JSON.parse(fs.readFileSync(path.join(__dirname, 'testdata', 'qr-expected.json'), 'utf8'));
  await t.scenario('the QR encoder draws the same modules as the reference encoder, for each size', async function qr1() {
    for (const [text, want] of Object.entries(expected)) {
      const got = qrMatrix(text, want.mask).map(row => row.map(dark => (dark ? '1' : '0')).join(''));
      t.check(got.join('\n') === want.rows.join('\n'), 'version ' + want.version + ' mask ' + want.mask + ' (' + text.length + ' bytes)');
    }
    const first = Object.keys(expected)[0], flipped = qrMatrix(first, expected[first].mask);
    flipped[10][10] = !flipped[10][10];
    t.check(flipped.map(row => row.map(dark => (dark ? '1' : '0')).join('')).join('\n') !== expected[first].rows.join('\n'), 'the comparison can fail');
  });
  await t.scenario('a text too long for version 10 is refused, and the picture holds one path', async function qr2() {
    let refused = false;
    try { qrMatrix('x'.repeat(300)); } catch (e) { refused = true; }
    t.check(refused, 'refused');
    t.check((qrSvg('https://a.test/u/abc', 'phone upload').match(/<path/g) || []).length === 1 && qrSvg('a', 'x"<').indexOf('"<') < 0, 'one path, label cleaned');
  });
};
