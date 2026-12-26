// Answers a probe question on the page harness by the answer's value: the buttons are in the page's order, not the probe's, and the bars question is three cards.
// @req WEB-88
'use strict';

// The choices that make each answer of draw.bars: stripes seen, the third bar's colour, the right bar's colour.
const BARS_PATH = {rgbw: ['yes', 'blue', 'white'], bgrw: ['yes', 'red', 'white'], inverted: ['yes', 'yellow', 'black'], inverted_bgr: ['yes', 'cyan', 'black'],
                   garbled: ['garbled'], dark: ['dark'], unknown: ['unknown']};

function clickValue(page, value) {
  const found = new RegExp('id="(fpAnswer\\d+)" data-value="' + value + '"').exec(page.step());
  if (!found) throw new Error('no answer button for ' + value + ' in ' + page.step().slice(0, 300));
  page.click(found[1]);
}
const choices = (questionId, value) => (questionId === 'draw.bars' ? BARS_PATH[value] : [value]);
function answerValue(page, questionId, value) { for (const choice of choices(questionId, value)) clickValue(page, choice); }

// The person presses Send, where the page offers it: nothing goes to a board without that press (WEB-115).
const offersSend = page => page.$('sendBox').innerHTML.includes('id="sendCfg"');
function pressSend(page) { if (offersSend(page)) page.click('sendCfg'); }

module.exports = {BARS_PATH, clickValue, answerValue, offersSend, pressSend};
