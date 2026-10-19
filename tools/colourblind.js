// Colour-vision simulation for the install page's colour tiles: Machado et al. 2009 matrices at full severity, in linear RGB.
// @req WEB-88
'use strict';

const CONFUSION_TABLES = {
  protanopia: [[0.152286, 1.052583, -0.204868], [0.114503, 0.786281, 0.099216], [-0.003882, -0.048116, 1.051998]],
  deuteranopia: [[0.367322, 0.860646, -0.227968], [0.280085, 0.672501, 0.047413], [-0.011820, 0.042940, 0.968881]],
  tritanopia: [[1.255528, -0.076749, -0.178779], [-0.078411, 0.930809, 0.147602], [0.004733, 0.691367, 0.303900]],
};
const toLinear = value => { const unit = value / 255; return unit <= 0.04045 ? unit / 12.92 : Math.pow((unit + 0.055) / 1.055, 2.4); };
const toDisplayValue = value => { const clamped = Math.min(1, Math.max(0, value)); return 255 * (clamped <= 0.0031308 ? clamped * 12.92 : 1.055 * Math.pow(clamped, 1 / 2.4) - 0.055); };
const parseHex = hex => { const full = hex.length === 4 ? '#' + [...hex.slice(1)].map(digit => digit + digit).join('') : hex; return [1, 3, 5].map(at => parseInt(full.slice(at, at + 2), 16)); };

// The colour a person with this vision (or 'normal') sees for an sRGB triple.
function simulate(rgb, vision) {
  if (vision === 'normal') return rgb;
  const linear = rgb.map(toLinear), matrix = CONFUSION_TABLES[vision];
  return matrix.map(row => toDisplayValue(row[0] * linear[0] + row[1] * linear[1] + row[2] * linear[2]));
}
function toLab(rgb) {
  const [red, green, blue] = rgb.map(toLinear);
  const point = [0.4124564 * red + 0.3575761 * green + 0.1804375 * blue, 0.2126729 * red + 0.7151522 * green + 0.072175 * blue, 0.0193339 * red + 0.119192 * green + 0.9503041 * blue];
  const [x, y, z] = [point[0] / 0.95047, point[1], point[2] / 1.08883].map(ratio => (ratio > 0.008856 ? Math.cbrt(ratio) : 7.787 * ratio + 16 / 116));
  return [116 * y - 16, 500 * (x - y), 200 * (y - z)];
}
// CIE76 colour difference: about 2 is the smallest a trained eye sees, 20 and more is plainly another colour.
const colourDifference = (first, second) => Math.hypot(...toLab(first).map((value, index) => value - toLab(second)[index]));
// WCAG contrast ratio of a label on its tile.
function contrast(first, second) {
  const luminance = rgb => { const [red, green, blue] = rgb.map(toLinear); return 0.2126 * red + 0.7152 * green + 0.0722 * blue; };
  const [light, dark] = [luminance(first), luminance(second)].sort((first, second) => second - first);
  return (light + 0.05) / (dark + 0.05);
}
const VISIONS = ['normal', 'protanopia', 'deuteranopia', 'tritanopia'];

module.exports = {simulate, colourDifference, contrast, parseHex, VISIONS};

if (require.main === module) {
  if (process.argv.includes('--help') || process.argv.length < 4) {
    console.log('usage: node tools/colourblind.js #rrggbb #rrggbb\n  prints the CIE76 difference of two colours as a person with normal vision, protanopia, deuteranopia and tritanopia sees them');
    process.exit(process.argv.includes('--help') ? 0 : 2);
  }
  const [first, second] = process.argv.slice(2, 4).map(parseHex);
  for (const vision of VISIONS) console.log(vision.padEnd(13), colourDifference(simulate(first, vision), simulate(second, vision)).toFixed(1));
}
