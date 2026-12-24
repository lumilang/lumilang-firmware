// @req WEB-35
// What the page says while it writes: part n of m, bytes, smoothed speed, time left once steady, the overall percent beside the bar,
// the names of the phases that report nothing, and the same in German (tools/test_page.js runs this).

'use strict';
const {detectPage} = require('./pageharness');

const MEGABYTE = 1048576, KILOBYTE = 1024;

async function written(language) {
  const seen = [], shown = {};
  let page = null;
  const look = label => () => { seen.push(label + ': ' + page.progress()); shown[label] = page.$('progress').querySelector('.bar i').style.width; shown[label + 'Percent'] = page.$('progPct').textContent; };
  const script = fileArray => {
    const total = fileArray.reduce((sum, file) => sum + file.data.length, 0), steps = [];
    const sent = bytes => {   // the library counts compressed bytes of the current part: half the real ones
      let rest = bytes, index = 0;
      while (index < fileArray.length - 1 && rest >= fileArray[index].data.length) rest -= fileArray[index++].data.length;
      return {index, written: rest / 2, total: fileArray[index].data.length / 2};
    };
    let position = 0;
    steps.push({wait: 2000, look: look('erase')});
    const send = (seconds, rate, label) => {
      for (let tick = 1; tick <= seconds * 4; tick++) {
        position = Math.min(total, position + rate / 4);
        steps.push(Object.assign({wait: 250}, sent(position), tick % 4 === 0 ? {look: look(label + tick / 4)} : {}));
      }
    };
    send(4, 512 * KILOBYTE, 'steady');
    steps.push({wait: 2000, look: look('stall2')}, {wait: 4000, look: look('stall6')});
    send(Math.ceil((total - position) / MEGABYTE), 1 * MEGABYTE, 'again');
    steps.push({wait: 2000, look: look('verify')});
    seen.push('total ' + total / MEGABYTE + ' MiB');
    return steps;
  };
  page = await detectPage({probe: {mode: "boot-report"}, lang: language, rom: {chip: 'ESP32-S3', flashId: 0x1740ef, partBytes: 2 * MEGABYTE, script},
    builds: ['probe-esp32.bin', 'probe-esp32s3.bin', {name: 'panel-esp32s3'}, 'panel-ota-esp32s3.bin']});
  await page.install("probe"); await page.clock.advance(30000);
  return {seen, shown};
}

module.exports = async function progressScenarios({check, scenario}) {
  await scenario('the write shows bytes, speed and time left, names erasing and verifying, and shows a stall and its end (WEB-35)', async function progress() {
    const {seen, shown} = await written();
    const text = label => (seen.find(line => line.startsWith(label + ':')) || '');
    check(/Preparing, 2 s/.test(text('erase')), text('erase'));
    check(/MB · … KB\/s$/.test(text('steady1')) && /MB · 512 KB\/s$/.test(text('steady2')), 'speed from 1 s, no time left yet: ' + text('steady2'));
    check(/512 KB\/s · 0:16 left$/.test(text('steady4')), 'time left once steady: ' + text('steady4'));
    check(/307 KB\/s$/.test(text('stall2')), 'a stall drops the time left and the speed: ' + text('stall2'));
    check(!/left/.test(text('again1')) && /1024 KB\/s · \d:\d\d left$/.test(text('again6')), 'it stays hidden until the window is clean, then returns: ' + text('again1') + ' / ' + text('again6'));
    check(/ · 0 KB\/s$/.test(text('stall6')), 'and the speed: ' + text('stall6'));
    check(/Checking the install, 2 s/.test(text('verify')) && shown.verify === '100%', text('verify'));
    check(shown.steady4Percent === '20%' && shown.verifyPercent === '100%', 'the overall percent is large beside the bar: ' + shown.steady4Percent + ' ' + shown.verifyPercent);
    check(parseFloat(shown.steady4) > parseFloat(shown.steady1) && parseFloat(shown.again1) > parseFloat(shown.stall6), 'the bar follows the bytes: ' + JSON.stringify(shown));
  });

  await scenario('the same line in German, with the decimal comma, when the browser speaks German', async function german() {
    const {seen} = await written('de');
    const text = label => (seen.find(line => line.startsWith(label + ':')) || '');
    check(/^erase: Bereite vor, 2 s$/.test(text('erase')), text('erase'));
    check(/^steady4: Installiere Teil 2 von 5 · 2,0 von 10,0 MB · 512 KB\/s · noch 0:16$/.test(text('steady4')), text('steady4'));
    check(/^verify: Prüfe die Installation, 2 s$/.test(text('verify')), text('verify'));
  });
};
