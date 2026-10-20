'use strict';
// @req SRV-113
// Which fields of each service reply the flashing page reads: REPLY_LOG=file makes tools/pageharness.js hand the page a recording
// copy of every reply and append one JSON line per reply (endpoint, bytes, every leaf, every path the page asked for, present or not).
//
//     node tools/replytrack.js --table RETURNED_LOG [--reads LOG...]
//                                                per endpoint: replies, bytes, fields returned (from the first log, a real service) and read (by any log)
//     node tools/replytrack.js --selftest        a field the page reads is `used`, one it does not is `unused`
const fs = require('fs');
const zlib = require('zlib');   // namecheck: ok the module's own name

const SESSION_ID_PATTERN = /[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}/g;
// A path with its ids named by role, so one endpoint's replies add up: /v1/boards/nm-epd-420/setup is /v1/boards/:board/setup.
const endpointOf = (method, path) =>
  method + ' ' + path.replace(SESSION_ID_PATTERN, ':id').replace(/[0-9a-f]{64}/g, ':sha').replace(/^(\/v1\/boards)\/(?!promotable)[^/]+/, '$1/:board');

// A copy of `value` that adds each field path read through it to `reads`; an array's items share one path (`a[].b`).
function recording(value, reads, at = '') {
  if (value === null || typeof value !== 'object') return value;
  return new Proxy(value, {
    get(target, key, receiver) {
      if (typeof key === 'symbol' || (Array.isArray(target) && !/^\d+$/.test(key))) return Reflect.get(target, key, receiver);
      const next = Array.isArray(target) ? at + '[]' : (at ? at + '.' : '') + key;
      reads.add(next);
      return recording(target[key], reads, next);
    },
  });
}

function leaves(value, at = '', out = new Set()) {
  if (Array.isArray(value)) { if (!value.length) out.add(at + '[]'); for (const item of value) leaves(item, at + '[]', out); }
  else if (value && typeof value === 'object') { const keys = Object.keys(value); if (!keys.length) out.add(at || '$'); for (const key of keys) leaves(value[key], (at ? at + '.' : '') + key, out); }
  else out.add(at || '$');
  return [...out];
}

// A leaf is used when the page read exactly it: enumerating an object reads each child through the proxy too.
const usedLeaves = (all, reads) => all.filter(leaf => reads.has(leaf));
const rows = file => fs.readFileSync(file, 'utf8').split('\n').filter(Boolean).map(line => JSON.parse(line));

function entry(method, path, status, body, reads) {
  const text = body === null || body === undefined ? '' : JSON.stringify(body), all = body && typeof body === 'object' ? leaves(body) : [];
  return {endpoint: endpointOf(method, path), status, bytes: Buffer.byteLength(text), gzip: text ? zlib.gzipSync(text).length : 0, fields: all, used: usedLeaves(all, reads), reads: [...reads]};
}

// Fields come from `returned` (replies of a real service); a field counts as read when any log's page asked for it, a test's fake reply included.
function table(returned, readers) {
  const by = new Map(), slot = endpoint => by.get(endpoint) || by.set(endpoint, {endpoint, replies: 0, bytes: 0, gzip: 0, max: 0, fields: new Set(), reads: new Set()}).get(endpoint);
  for (const file of returned) for (const row of rows(file)) {
    const at = slot(row.endpoint);
    at.replies++; at.bytes += row.bytes; at.gzip += row.gzip; at.max = Math.max(at.max, row.bytes);
    row.fields.forEach(field => at.fields.add(field));
  }
  for (const file of [...returned, ...readers]) for (const row of rows(file)) if (by.has(row.endpoint)) row.reads.forEach(read => by.get(row.endpoint).reads.add(read));
  return [...by.values()].sort((left, right) => left.endpoint.localeCompare(right.endpoint)).map(at => ({endpoint: at.endpoint, replies: at.replies,
    mean_bytes: Math.round(at.bytes / at.replies), mean_gzip: Math.round(at.gzip / at.replies), max_bytes: at.max,
    returned: at.fields.size, read: [...at.fields].filter(field => at.reads.has(field)).length, unread: [...at.fields].filter(field => !at.reads.has(field)).sort(),
    reads: [...at.reads].sort()}));
}

// The fields of `sample` that `read` leaves alone, as the table would list them.
function unusedBy(sample, read) {
  const reads = new Set();
  read(recording(sample(), reads));
  return leaves(sample()).filter(field => !reads.has(field)).sort();
}

if (require.main === module) {
  const args = process.argv.slice(2);
  if (args[0] === '--selftest') {
    const unused = unusedBy(() => ({a: 1, b: {c: 2, d: 3}, list: [{x: 1, y: 2}]}), body => void (body.a + body.b.c + body.list.map(item => item.x).length)).join(' ');
    if (unused !== 'b.d list[].y') { console.error('selftest FAIL: unused is "' + unused + '"'); process.exit(1); }
    console.log('selftest ok: unused ' + unused);
  } else if (args[0] === '--table') {
    const split = args.indexOf('--reads'), returned = args.slice(1, split < 0 ? undefined : split);
    for (const row of table(returned, split < 0 ? [] : args.slice(split + 1))) console.log(JSON.stringify(row));
  } else if (args[0] === '--help') { console.log(require('fs').readFileSync(__filename, 'utf8').split('\n').filter(line => line.startsWith('//')).map(line => line.slice(3)).join('\n'));
  } else { console.error('usage: replytrack.js --table RETURNED_LOG... [--reads LOG...] | --selftest | --help'); process.exit(2); }
}

module.exports = {recording, entry, unusedBy};
