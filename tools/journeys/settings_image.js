// @req WEB-101
// The rows of an NVS image (ESP-IDF v2: 4 KB pages, 32-byte entries) as namespace.key=value, read back from its bytes.
'use strict';

const TYPES = {0x01: 'u8', 0x04: 'u32', 0x14: 'i32', 0x21: 'str'};
// {space, key, type, value} for each row, or null when the bytes are no such image.
function rowsIn(bytes) {
  if (bytes.length % 4096 || bytes.length < 3 * 4096 || bytes[8] !== 0xfe) return null;
  const spaces = new Map(), rows = [];
  for (let page = 0; page < bytes.length; page += 4096) {
    if (bytes.readUInt32LE(page) === 0xffffffff) continue;
    for (let entry = 0; entry < 126;) {
      const at = page + 64 + entry * 32, state = (bytes[page + 32 + (entry >> 2)] >> ((entry & 3) * 2)) & 3;
      if (state !== 2) { entry++; continue; }
      const key = bytes.subarray(at + 8, at + 24).toString('latin1').replace(/\0.*$/s, ''), type = bytes[at + 1], span = bytes[at + 2] || 1;
      const value = type === 0x21 ? bytes.subarray(at + 32, at + 32 + bytes.readUInt16LE(at + 24) - 1).toString('utf8') : type === 0x14 ? bytes.readInt32LE(at + 24) : type === 0x01 ? bytes[at + 24] : bytes.readUInt32LE(at + 24);
      if (bytes[at] === 0) spaces.set(value, key); else rows.push({space: spaces.get(bytes[at]), key, type: TYPES[type] || `type ${type}`, value});
      entry += span;
    }
  }
  return rows;
}

function settingsIn(bytes) {
  const rows = rowsIn(bytes);
  return rows && rows.map(({space, key, type, value}) => `${space}.${key}=${type === 'str' ? JSON.stringify(value) : value}`);
}

module.exports = {settingsIn, rowsIn};
