// @req WEB-32
// A QR code for a short URL: byte mode, error correction M, versions 1 to 10 (up to 213 bytes). Inlined into the pages
// that show a session's phone-upload link; `qrMatrix(text)` returns rows of booleans, `qrSvg(text)` the picture.

// [error correction codewords per block, [blocks, data codewords per block] per group] for level M, from version 1
const QR_SPEC = [null, [10, [1, 16]], [16, [1, 28]], [26, [1, 44]], [18, [2, 32]], [24, [2, 43]], [16, [4, 27]], [18, [4, 31]],
  [22, [2, 38], [2, 39]], [22, [3, 36], [2, 37]], [26, [4, 43], [1, 44]]];
const QR_ALIGN = [null, [], [6, 18], [6, 22], [6, 26], [6, 30], [6, 34], [6, 22, 38], [6, 24, 42], [6, 26, 46], [6, 28, 50]];
const QR_MASKS = [(x, y) => (x + y) % 2 === 0, (x, y) => y % 2 === 0, (x, y) => x % 3 === 0, (x, y) => (x + y) % 3 === 0,
  (x, y) => ((y >> 1) + Math.floor(x / 3)) % 2 === 0, (x, y) => ((x * y) % 2) + ((x * y) % 3) === 0,
  (x, y) => (((x * y) % 2) + ((x * y) % 3)) % 2 === 0, (x, y) => (((x + y) % 2) + ((x * y) % 3)) % 2 === 0];

const qrCapacity = version => QR_SPEC[version].slice(1).reduce((sum, [blocks, size]) => sum + blocks * size, 0);

// The data codewords: mode 0100, the length, the bytes, the terminator, then the padding bytes.
function qrWords(data, version) {
  const bits = [];
  const put = (value, count) => { for (let i = count - 1; i >= 0; i--) bits.push((value >>> i) & 1); };
  put(4, 4);
  put(data.length, version < 10 ? 8 : 16);
  data.forEach(byte => put(byte, 8));
  const total = qrCapacity(version) * 8;
  put(0, Math.min(4, total - bits.length));
  while (bits.length % 8) bits.push(0);
  for (let pad = 0xec; bits.length < total; pad ^= 0xec ^ 0x11) put(pad, 8);
  const words = [];
  for (let i = 0; i < bits.length; i += 8) words.push(parseInt(bits.slice(i, i + 8).join(''), 2));
  return words;
}

// Reed-Solomon over GF(256), polynomial 0x11d: the check codewords of one block.
function qrChecks(block, count) {
  const exp = [], log = [];
  for (let i = 0, x = 1; i < 255; i++) { exp[i] = x; log[x] = i; x <<= 1; if (x & 256) x ^= 0x11d; }
  const mul = (a, b) => (a && b ? exp[(log[a] + log[b]) % 255] : 0);
  let gen = [1];
  for (let i = 0; i < count; i++) {
    const next = new Array(gen.length + 1).fill(0);
    gen.forEach((g, j) => { next[j] ^= g; next[j + 1] ^= mul(g, exp[i]); });
    gen = next;
  }
  const rest = block.concat(new Array(count).fill(0));
  for (let i = 0; i < block.length; i++) {
    const lead = rest[i];
    if (lead) gen.forEach((g, j) => { rest[i + j] ^= mul(g, lead); });
  }
  return rest.slice(block.length);
}

// The data and check codewords of every block, interleaved, as bits.
function qrPayload(words, version) {
  const blocks = [];
  let at = 0;
  for (const [count, length] of QR_SPEC[version].slice(1)) {
    for (let i = 0; i < count; i++) { blocks.push(words.slice(at, at + length)); at += length; }
  }
  const checks = blocks.map(block => qrChecks(block, QR_SPEC[version][0]));
  const stream = [];
  for (let i = 0; i < Math.max(...blocks.map(block => block.length)); i++) blocks.forEach(block => { if (i < block.length) stream.push(block[i]); });
  for (let i = 0; i < QR_SPEC[version][0]; i++) checks.forEach(check => stream.push(check[i]));
  const bits = [];
  stream.forEach(word => { for (let i = 7; i >= 0; i--) bits.push((word >>> i) & 1); });
  return bits;
}

// The finders, alignment patterns and timing lines of an empty frame.
function qrPatterns(grid, size, version) {
  const set = (x, y, dark) => { if (x >= 0 && y >= 0 && x < size && y < size) grid[y][x] = dark; };
  const ring = (cx, cy, radius, test) => {
    for (let dy = -radius; dy <= radius; dy++) for (let dx = -radius; dx <= radius; dx++) set(cx + dx, cy + dy, test(Math.max(Math.abs(dx), Math.abs(dy))));
  };
  [[3, 3], [size - 4, 3], [3, size - 4]].forEach(([cx, cy]) => ring(cx, cy, 4, d => d !== 4 && d !== 2));
  for (const cy of QR_ALIGN[version]) for (const cx of QR_ALIGN[version]) if (grid[cy][cx] === null) ring(cx, cy, 2, d => d !== 1);
  for (let i = 8; i < size - 8; i++) { set(i, 6, i % 2 === 0); set(6, i, i % 2 === 0); }
  set(8, size - 8, true);
}

// Where bit i of the format information sits in its two copies.
function qrFormatSpot(i, size, second) {
  if (second) return 8 > i ? [size - 1 - i, 8] : [8, size - 15 + i];
  if (6 > i) return [8, i];
  if (8 > i) return [8, i + 1];
  return i === 8 ? [7, 8] : [14 - i, 8];
}

// The two copies of the 15 format bits' cells, blank until a mask is chosen.
function qrFormatCells(grid, size) {
  const cells = [];
  for (let i = 0; i < 15; i++) {
    const first = qrFormatSpot(i, size, false), second = qrFormatSpot(i, size, true);
    cells.push([first, second]);
    grid[first[1]][first[0]] = false;
    grid[second[1]][second[0]] = false;
  }
  return cells;
}

// From version 7, the version information beside two finders.
function qrVersionInfo(grid, size, version) {
  let rem = version;
  for (let i = 0; i < 12; i++) rem = (rem << 1) ^ ((rem >>> 11) * 0x1f25);
  const info = (version << 12) | rem;
  for (let i = 0; i < 18; i++) {
    const dark = ((info >>> i) & 1) === 1, a = size - 11 + (i % 3), b = Math.floor(i / 3);
    grid[b][a] = dark;
    grid[a][b] = dark;
  }
}

function qrFrame(version) {
  const size = 17 + 4 * version, grid = Array.from({length: size}, () => new Array(size).fill(null));
  qrPatterns(grid, size, version);
  const formatCells = qrFormatCells(grid, size);
  if (version >= 7) qrVersionInfo(grid, size, version);
  return {grid, size, formatCells, reserved: grid.map(row => row.map(cell => cell !== null))};
}

// The data bits in the zigzag of two-column strips, from the bottom right.
function qrPlace(frame, payload) {
  const {grid, size, reserved} = frame;
  let n = 0, upward = true;
  for (let x = size - 1; x > 0; x -= 2) {
    if (x === 6) x--;
    for (let step = 0; step < size; step++) {
      const y = upward ? size - 1 - step : step;
      for (const col of [x, x - 1]) if (!reserved[y][col]) { grid[y][col] = payload[n] === 1; n++; }
    }
    upward = !upward;
  }
}

// The frame with one mask applied and its format information (level M is 00) written.
function qrMasked(frame, mask) {
  const {grid, reserved, formatCells} = frame;
  const out = grid.map((row, y) => row.map((dark, x) => (reserved[y][x] ? dark : dark !== QR_MASKS[mask](x, y))));
  let rem = mask;
  for (let i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >>> 9) * 0x537);
  const format = ((mask << 10) | rem) ^ 0x5412;
  formatCells.forEach(([a, b], i) => {
    const dark = ((format >>> i) & 1) === 1;
    out[a[1]][a[0]] = dark; out[b[1]][b[0]] = dark;
  });
  return out;
}

// The standard's four penalty rules; the mask with the lowest wins.
function qrPenalty(m) {
  const size = m.length;
  let score = 0;
  const line = cells => {
    let run = 1;
    for (let i = 1; i < cells.length; i++) {
      if (cells[i] === cells[i - 1]) { run++; if (run === 5) score += 3; else if (run > 5) score++; } else run = 1;
    }
    const text = cells.map(c => (c ? 1 : 0)).join('');
    for (const pattern of ['10111010000', '00001011101']) {
      for (let at = text.indexOf(pattern); at >= 0; at = text.indexOf(pattern, at + 1)) score += 40;
    }
  };
  m.forEach(line);
  for (let x = 0; x < size; x++) line(m.map(row => row[x]));
  for (let y = 0; y < size - 1; y++) for (let x = 0; x < size - 1; x++) {
    if (m[y][x] === m[y][x + 1] && m[y][x] === m[y + 1][x] && m[y][x] === m[y + 1][x + 1]) score += 3;
  }
  const dark = m.reduce((sum, row) => sum + row.filter(Boolean).length, 0);
  return score + Math.floor(Math.abs(dark * 20 - size * size * 10) / (size * size)) * 10;
}

function qrMatrix(text, forcedMask) {
  const data = Array.from(new TextEncoder().encode(String(text)));
  let version = 1;
  while (version <= 10 && data.length + (version < 10 ? 2 : 3) > qrCapacity(version)) version++;
  if (version > 10) throw new Error('qr: text too long');
  const frame = qrFrame(version);
  qrPlace(frame, qrPayload(qrWords(data, version), version));
  if (forcedMask !== undefined) return qrMasked(frame, forcedMask);
  const candidates = QR_MASKS.map((_, mask) => qrMasked(frame, mask));
  const scores = candidates.map(qrPenalty);
  return candidates[scores.indexOf(Math.min(...scores))];
}

function qrSvg(text, label) {
  const m = qrMatrix(text), edge = m.length + 8;
  let path = '';
  m.forEach((row, y) => row.forEach((dark, x) => { if (dark) path += 'M' + (x + 4) + ' ' + (y + 4) + 'h1v1h-1z'; }));
  return '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ' + edge + ' ' + edge + '" width="168" height="168" role="img" aria-label="' +
    String(label || 'QR code').replace(new RegExp('[&<>"]', 'g'), '') + '" shape-rendering="crispEdges"><rect width="100%" height="100%" fill="#fff"/><path d="' + path + '" fill="#000"/></svg>';
}
if (typeof module !== 'undefined') module.exports = {qrMatrix, qrSvg};
