// @req SRV-113
// The recorder that says which reply fields the page reads: a read field is used, one the page leaves alone is listed, and a page that
// enumerates an object reads every field of it. Without REPLY_LOG the page's reply is the service's own, untouched.
'use strict';
const {unusedBy, entry} = require('./replytrack');

module.exports = async ({check, scenario}) => {
  await scenario('the reply recorder (SRV-113)', async () => {
    const sample = () => ({ok: true, step: {kind: 'scan', commands: ['i2cscan 1 2'], why: 'x'}, hints: {pairs: [{sda: 1, scl: 2}]}});
    check(unusedBy(sample, reply => reply.step.kind + reply.step.commands.length).join() === 'hints.pairs[].scl,hints.pairs[].sda,ok,step.commands[],step.why',
      'what the page reads is used, the rest listed');
    check(unusedBy(sample, reply => JSON.stringify(reply)).length === 0, 'a page that stringifies the reply reads all of it');
    check(unusedBy(sample, reply => ({...reply.step})).join() === 'hints.pairs[].scl,hints.pairs[].sda,ok,step.commands[]', 'a spread reads each field of an object, not what lies deeper');
    const row = entry('POST', '/v1/setups/0fee97dd-0000-4000-8000-000000000000/candidates', 200, sample(), new Set(['step', 'step.kind']));
    check(row.endpoint === 'POST /v1/setups/:id/candidates' && row.used.join() === 'step.kind' && row.bytes === JSON.stringify(sample()).length, 'an endpoint names its ids by role');
  });
};
