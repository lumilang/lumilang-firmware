#!/usr/bin/env node
// @req WEB-56
// Opens the --debug flashing page in headless Chromium at 400 and 1280 px and fails when the inspector adds a horizontal page scroll or leaves the screen.
// Needs CHROME (a headless Chrome) and NODE_PATH holding puppeteer-core, as the tinylab image sets; CI's logic image has no browser, so this is a lab check.

'use strict';
if (process.argv.includes('--help') || process.argv.includes('-h')) {
  console.log('usage: node tools/inspector_layout.js [--shot DIR]\n  checks the inspector dock (closed, bottom, right) at 400 and 1280 px for horizontal page scroll and overflow; --shot writes a PNG each');
  process.exit(0);
}
const fs = require('fs');
const os = require('os');
const path = require('path');
const {createRequire} = require('module');
const {generatePage} = require('./pageharness');

const screenshotDirectory = process.argv.includes('--shot') ? process.argv[process.argv.indexOf('--shot') + 1] : null;
const LONG = 'x'.repeat(700);

(async () => {
  const puppeteer = createRequire(process.env.NODE_PATH + '/x')('puppeteer-core');
  const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'inspector-layout-')), 'index.html');
  fs.writeFileSync(file, generatePage(undefined, 'index.html', null, {debug: true}));
  const browser = await puppeteer.launch({executablePath: process.env.CHROME, args: ['--no-sandbox', '--headless=new']});
  let failures = 0;
  for (const width of [400, 1280]) {
    const page = await browser.newPage();
    await page.setViewport({width, height: 800});
    await page.setRequestInterception(true);
    page.on('request', request => (request.url().startsWith('file:') ? request.continue() : request.abort()));
    await page.goto('file://' + file, {waitUntil: 'domcontentloaded'});
    await page.waitForSelector('#dbgDock');
    for (const [label, side, open] of [['closed', 'bottom', false], ['bottom', 'bottom', true], ['right', 'right', true]]) {
      await page.evaluate((sideName, openIt, long) => {
        const dock = document.getElementById('dbgDock');
        dock.dataset.side = sideName;
        if ((dock.dataset.open === '1') !== openIt) document.getElementById('dbgToggle').click();
        else if (openIt) document.getElementById('dbgSide').click(), document.getElementById('dbgSide').click();
        dock.dataset.side = sideName;
        for (let count = 0; count < 30; count++) window.dispatchEvent(new ErrorEvent('error', {message: long + count}));
      }, side, open, LONG);
      await new Promise(resolve => setTimeout(resolve, 300));
      const seen = await page.evaluate(() => {
        const box = document.getElementById('dbgDock').getBoundingClientRect();
        return {pageScroll: document.documentElement.scrollWidth - window.innerWidth, left: box.left, right: box.right, width: window.innerWidth,
          rows: document.querySelectorAll('.dbgRow').length, inner: document.getElementById('dbgRows').scrollWidth - document.getElementById('dbgRows').clientWidth, bar: Math.max(...[...document.querySelectorAll('#dbgDock .dbgBar, #dbgDock .dbgHead')].map(node => node.scrollWidth - node.clientWidth))};
      });
      const ok = seen.pageScroll <= 0 && seen.left >= 0 && seen.right <= seen.width + 0.5 && seen.bar <= 0 && seen.inner <= 0 && (!open || seen.rows > 0);
      if (!ok) failures++;
      console.log((ok ? 'ok    ' : 'FAIL  ') + width + ' px ' + label + ' ' + JSON.stringify(seen));
      if (screenshotDirectory) await page.screenshot({path: path.join(screenshotDirectory, 'inspector-' + width + '-' + label + '.png')});
    }
    await page.close();
  }
  await browser.close();
  process.exit(failures ? 1 : 0);
})().catch(error => { console.error(error); process.exit(2); });
