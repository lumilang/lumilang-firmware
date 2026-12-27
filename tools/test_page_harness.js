// @req WEB-111
// The page harness itself: an element it invents is a button a test can press and a person can not (tools/test_page.js runs this).
'use strict';

module.exports = async function harnessScenarios({check, scenario, PARTS, loadSettled, refusal}) {
  await scenario('the harness has only the elements the page has: an absent button, one named in the code alone, one written away and a disabled one take no press (WEB-111)', async function harnessInventsNothing() {
    const page = await loadSettled({probe: {mode: 'silent'}, builds: PARTS});
    for (const id of ['noSuchButton', 'fpDigits', 'justConnect']) check(!page.shows(id) && /the page has no #/.test(refusal(() => page.click(id))), id + ' is not on the page, and a press says so');
    page.$('banner').innerHTML = '<button id="planted">x</button>';
    const planted = page.$('planted');
    let presses = 0;
    planted.onclick = () => { presses++; };
    planted.click(); planted.disabled = true; planted.click();
    check(presses === 1, 'a disabled button takes no press: ' + presses);
    page.$('banner').innerHTML = '';
    check(!page.shows('planted') && page.document.getElementById('planted') === null, 'what the page wrote away is gone');
  });
};
