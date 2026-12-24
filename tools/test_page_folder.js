// @req WEB-2
// The harness removes the folder it generates a page in when the generation fails too (tools/test_page.js runs this).

'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const {generatePage} = require('./pageharness');   // namecheck: ok the harness's own export

module.exports = async function folderScenarios({check, scenario, refusal}) {
  await scenario('a page that cannot be generated leaves no folder behind', async function cleansUpAfterFailure() {
    const before = process.env.TMPDIR, folder = fs.mkdtempSync(path.join(os.tmpdir(), 'test-page-'));
    process.env.TMPDIR = folder;
    try {
      check(refusal(() => generatePage(undefined, 'no-such-page.html')).includes('no-such-page.html'), 'a page mksite.py does not write was read');
      const left = fs.readdirSync(folder).filter(name => name.startsWith('pageharness-'));
      check(left.length === 0, 'left behind: ' + left);
    } finally {
      if (before === undefined) delete process.env.TMPDIR; else process.env.TMPDIR = before;
      fs.rmSync(folder, {recursive: true, force: true});
    }
  });
};
