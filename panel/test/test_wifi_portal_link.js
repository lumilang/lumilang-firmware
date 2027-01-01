// @req PROV-1. The setup page's own script turns a pasted install link into the server line panel_wifi.c reads, and leaves a typed line alone.
//     node test_wifi_portal_link.js ./test_wifi_portal
const assert = require('assert');
const childProcess = require('child_process');

const page = childProcess.execFileSync(process.argv[2], ['page'], { encoding: 'utf8' });
const script = /onsubmit="([^"]+)"/.exec(page)[1];
const submitted = (typed, answered = null) => {
  const server = { value: typed };
  new Function('server', 'prompt', script)(server, () => answered);
  return server.value;
};
const link = (token) => 'https://example.invalid/install/#t=' + Buffer.from(JSON.stringify(token)).toString('base64url');

const password = 'a-b_c/d+e@f:g#h%i';
const token = { v: 1, name: 'K\u00fcche \u00ff\u00fe?>', claim: 'Zm9v-_', mqtt: { uri: 'mqtt://192.168.1.10:1883', id: 'dfp_0123456789abcdef', pass: password, cn: null } };
const line = submitted(link(token));
assert.strictEqual(line, `mqtt://dfp_0123456789abcdef:${encodeURIComponent(password)}@192.168.1.10:1883#Zm9v-_`);
assert.strictEqual(submitted(link({ ...token, claim: undefined })), line.replace(/#.*/, '#'));
const unnamed = link({ ...token, mqtt: { ...token.mqtt, pass: null } });   // a broker whose login the owner made: the page asks
assert.strictEqual(submitted(unnamed, password), line);
for (const typed of ['', 'mqtt://a:b@10.0.0.2', 'ws://a:b@host:8123/api/x', 'https://example.invalid/#t=%%%']) {
  assert.strictEqual(submitted(typed), typed);
}
console.log('wifi portal link: ok');
