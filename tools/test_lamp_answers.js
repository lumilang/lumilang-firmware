#!/usr/bin/env node
// @req WEB-90
//
// What each answer of the lamp question means for the service's search (lumilang-tools rail.js lampStep): a flash and a lit screen that
// does not change both go on to the check with nothing driven; a dark frame starts the backlight ladder; a held group that stays lit is not the lamp.

'use strict';
const path = require('path');
const {pathToFileURL} = require('url');

const MAP = {id: 'dark-spi', line: 'id=dark-spi ctrl=ST7789 bus=spi w=240 h=240 dw=0 sig=6,5,-1,7,4,8,-1 shape=rect'};
const FREE_PINS = Object.fromEntries([10, 11, 12].map(gpio => [gpio, {state: 'free', mv: 0, mv_up: 3139}]));

// The search after the probe's lamp records, each [pins, white, answer].
function searchAfter(lampStep, ...records) {
  const lines = records.map(([asked, white, answer]) => ({t: 'lamp', map: white ? MAP.id : undefined, asked, white, answer}));
  const {search} = lampStep({chip: 'ESP32-S3', con: {usj: true}, pins: FREE_PINS, display: [], power_enable: [], touch_bus: null, shortlist: [], map: MAP, lines, tech: null}, {candidates: []});
  return {kind: search.kind, pins: search.test ? search.test.pins : [], white: search.test ? search.test.white : undefined, level: search.test ? search.test.level : undefined};
}

// `rail` is injectable so the mutants below run the same checks against a changed copy.
async function checks({check}, lampStep) {
  const after = (...records) => searchAfter(lampStep, ...records);
  const first = after();
  check(first.kind === 'map_trial' && first.pins.length === 0 && first.white === true, 'the first test draws the map white with nothing held: ' + JSON.stringify(first));
  for (const answer of ['lit', 'steady']) {
    const next = after(['', true, answer]);
    check(next.kind === 'always_on_check' && next.pins.length === 0, answer + ' on the frame goes on to the check with nothing driven: ' + JSON.stringify(next));
  }
  const dark = after(['', true, 'dark']);
  check(dark.kind === 'group_search' && dark.pins.length > 0 && dark.white === true, 'dark on the frame starts the backlight ladder, pins held with the frame: ' + JSON.stringify(dark));
  check(after(['', true, 'lit'], ['', false, 'lit']).kind === 'always_on' && after(['', true, 'steady'], ['', false, 'steady']).kind === 'always_on', 'nothing driven and lit or steady: the lamp is always on');
  check(after(['', true, 'lit'], ['', false, 'dark']).kind === 'map_lamp', 'nothing driven and dark: the lamp is a pin the map drives');
  const held = after(['', true, 'dark'], [dark.pins.map(gpio => gpio + ':1').join(','), true, 'steady']);
  check(held.kind === 'group_search' && dark.level === 1 && held.level === 0, 'a group that stays lit while it blinks is not the lamp: the ladder goes on, held low next, ' + JSON.stringify(held));
}

module.exports = async ({check, scenario}) => {
  const file = path.join(__dirname, '..', 'lumilang-tools', 'packages', 'board-fingerprint', 'rail.js');
  const {lampStep} = await import(pathToFileURL(file).href);
  await scenario('the three answers of the lamp question on the frame test go where the search says (WEB-90)', () => checks({check}, lampStep));
  await scenario('mutation: a lamp search that takes steady for dark, or dark for lit, turns the checks red', async function lampMutants() {
    const retold = (from, to) => (ctx, corpus) => lampStep({...ctx, lines: ctx.lines.map(line => (line.answer === from ? {...line, answer: to} : line))}, corpus);
    for (const [from, to] of [['steady', 'dark'], ['dark', 'lit'], ['steady', 'lit']]) {
      let red = 0;
      await checks({check: ok => { if (!ok) red++; }}, retold(from, to));
      check(red > 0, 'the mutant that reads ' + from + ' as ' + to + ' turns ' + red + ' checks red');
    }
  });
};

if (require.main === module) {
  let fails = 0;
  const check = (ok, what) => { if (!ok) fails++; console.log((ok ? '  ok    ' : '  FAIL  ') + what); };
  const scenario = async (name, run) => { console.log(name); try { await run(); } catch (error) { fails++; console.log('  THREW ' + (error && error.stack || error)); } };
  module.exports({check, scenario}).then(() => { console.log(fails ? fails + ' failed' : 'all passed'); process.exit(fails ? 1 : 0); });
}
