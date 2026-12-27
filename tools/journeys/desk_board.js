// @req WEB-101
// The board on the desk at the host tier: the same flash, reset circuit and ROM loader as tools/owner_flows/board.js,
// but what boots from the flash is the firmware built as a Linux process - `tools/journeys/panelserve` for the panel
// (panel/main/panel_setup.c unchanged) and probe/test/host's `backtest` for the probe.
//
// There is no bootloader here. Which app runs is read from the partition table and the app descriptors the page wrote,
// which is modelling a bootloader, and that is the one thing this tier does that tools/owner_flows/board.js refuses to
// do with QEMU available. It is stated rather than hidden: the slot choice, otadata and probation are judged at the
// QEMU tier, which boots the written image for real.
'use strict';
const fs = require('fs');
const path = require('path');
const {Board, LineProcess, partitionOffset} = require('../owner_flows/board');
const {settingsIn, rowsIn} = require('./settings_image');

const DATA_TYPE = 1, NVS = 2, APP_TYPE = 0, OTA_0 = 0x10, OTA_1 = 0x11, FACTORY = 0x00;
const DESCRIPTOR_MAGIC = 0xabcd5432;
const TRIAL = /^setuprvt\./;   // the rows that put settings on trial until the check on the glass

// The `project_name` of the app image at `offset`, or null when there is no valid image there.
function projectNameAt(flash, offset) {
  if (offset === null || offset + 0x80 > flash.length) return null;
  if (flash.readUInt8(offset) !== 0xe9) return null;
  if (flash.readUInt32LE(offset + 0x20) !== DESCRIPTOR_MAGIC) return null;
  const name = flash.subarray(offset + 0x20 + 48, offset + 0x20 + 48 + 32).toString('latin1').replace(/[\0\xff].*$/s, '');
  return name || null;   // an erased or nameless descriptor is no app to boot
}

class DeskBoard extends Board {
  // options: panelBinary (tools/journeys/panelserve), probeBinary + probeProfile, storedLine (a board set up before)
  constructor(options) {
    super({...options, qemu: false});
    if (options.storedLine) this.keepSettings(options.storedLine);
    this.appRun = null;        // the project_name of whatever is running
    this.panel = null;
  }

  // Which app the real bootloader would start: ota_1 when otadata names it, else the first slot holding an image.
  chosenApp() {
    const slots = [[OTA_0, partitionOffset(this.flash, APP_TYPE, OTA_0)], [OTA_1, partitionOffset(this.flash, APP_TYPE, OTA_1)],
                   [FACTORY, partitionOffset(this.flash, APP_TYPE, FACTORY)]];
    const named = slots.map(([subtype, offset]) => ({subtype, offset, project: projectNameAt(this.flash, offset)})).filter(slot => slot.project);
    if (!named.length) return null;
    const wanted = this.otaWants();
    return named.find(slot => slot.subtype === wanted) || named[0];
  }

  // otadata's two 32-byte entries: the higher sequence wins, and its parity picks the slot. Blank otadata means slot 0.
  otaWants() {
    const at = partitionOffset(this.flash, 1, 0);
    if (at === null) return OTA_0;
    const sequences = [0, 1].map(half => this.flash.readUInt32LE(at + half * 0x1000));
    const best = Math.max(...sequences.map(sequence => (sequence === 0xffffffff ? 0 : sequence)));
    return best === 0 ? OTA_0 : (best - 1) % 2 === 0 ? OTA_0 : OTA_1;
  }

  async boot() {
    await this.halt();
    this.boots++;
    this.mode = 'app';
    this.route = 'silent';
    const chosen = this.chosenApp();
    if (!chosen) return;                            // nothing installable on the flash: a silent chip
    this.appRun = chosen.project;
    if (/probe/i.test(chosen.project)) { this.startProbe(); this.probeUp = true; return; }
    this.startPanel();
  }

  // The settings the panel finds when it starts live in the board's NVS and nowhere else: an erase loses them, a page that
  // writes NVS replaces them, and a setup line is kept only once the panel's check on the glass was.
  settingsAt() { return partitionOffset(this.flash, DATA_TYPE, NVS); }
  keepSettings(line) {
    const at = this.settingsAt();
    if (at === null) return;
    const network = this.networkKept();
    this.flash.fill(0xff, at, at + 0x6000);
    if (network) this.flash.write('network=' + network + '\0', at + 0x3000, 'utf8');
    this.flash.write(line.replace(/^setup /, '').replace(/(^| )(len|mac)=\S+/g, '').trim() + '\0', at, 'latin1');
  }
  settingsKept() {
    const at = this.settingsAt(), kept = at === null ? null : /id=[\w-]+ ctrl=[ -~]+/.exec(this.flash.toString('latin1', at, at + 0x6000));
    return kept ? 'setup ' + kept[0].trim() : null;
  }
  // The settings the page wrote with the image, as a file the panel's own reader is given row by row; null when it wrote none.
  // Once the check on the glass was kept, they are on trial no longer.
  settingsWritten() {
    const at = this.settingsAt(), rows = at === null ? null : rowsIn(this.flash.subarray(at, at + 0x6000));
    if (!rows) return null;
    const file = path.join(this.work, 'settings.txt'), left = rows.filter(row => row.space !== 'wifi' && !(this.trialKept === this.written.length && TRIAL.test(`${row.space}.${row.key}`)));
    fs.writeFileSync(file, left.map(({space, key, type, value}) => `${space} ${key} ${type} ${value}\n`).join(''));
    return file;
  }
  // The network the panel stored, beside its settings and gone with them.
  networkKept() {
    const at = this.settingsAt();
    if (at === null) return '';
    const rows = settingsIn(this.flash.subarray(at, at + 0x6000));   // an image the page wrote
    if (rows) {
      const value = key => JSON.parse((rows.find(row => row.startsWith(`wifi.${key}=`)) || '="').split('=').slice(1).join('=') || '""');
      const name = rows.some(row => row.startsWith('wifi.ssid=')) ? value('ssid') : '';
      if (name) this.network = {name, password: rows.some(row => row.startsWith('wifi.pass=')) ? value('pass') : ''};
      return name;
    }
    const kept = /network=([^\0]*)\0/.exec(this.flash.toString('utf8', at + 0x3000, at + 0x3100));
    return kept ? kept[1] : '';
  }
  look(line) {
    if (/^@@SHARE /.test(line)) { this.sharing = line === '@@SHARE 1'; return; }
    const stored = /^@@WIFI ([^\t]*)\t(.*)$/.exec(Buffer.from(line, 'latin1').toString('utf8'));
    if (!stored) { super.look(line); return; }
    this.network = {name: stored[1], password: stored[2]};
    const at = this.settingsAt();
    if (at !== null) this.flash.write('network=' + stored[1] + '\0', at + 0x3000, 'utf8');
  }
  // The panel's own console, from panel/main's sources.
  startPanel() {
    this.glassAsks = false; this.heldName = null;
    this.route = 'panel';
    const image = this.settingsWritten();
    const args = [...(image ? ['--written', image] : []), '--chip', this.chip, ...(this.options.mac ? ['--mac', this.options.mac] : []), ...(this.settingsKept() ? ['--stored', this.settingsKept()] : []), ...(this.networkKept() ? ['--network', this.networkKept()] : []), ...(this.options.panelPerson || [])];
    this.panel = new LineProcess(this.options.panelBinary, args, {}, line => this.panelSaid(line), line => this.look(line));
  }

  panelSaid(line) {
    const setup = this.sentLines.filter(sent => /^setup .*ctrl=/.test(sent)).pop();
    const kept = /"t":"confirm","state":"kept"/.test(line);
    if (kept) this.trialKept = this.written.length;
    if (setup && kept && this.sentSinceWritten(setup)) this.keepSettings(setup);   // a check that kept what was there already changes nothing
    const {panelMute, panelRollsBack: rolls} = this.faults, hangsMs = rolls && this.panelStarts ? rolls.hangsMs : 0;   // the second start hangs before its check
    if (!panelMute && !(hangsMs && /"t":"confirm"/.test(line)) && !this.heldBack(line)) this.show(line);
    if (rolls && /"t":"setup","stored":true/.test(line)) { if (hangsMs) setTimeout(() => this.panel && this.rollBack(), hangsMs); else this.rollBack(); }
  }
  // The page asks a panel for its name on a clock of its own, so whether the answer comes before or after the check on the glass
  // is chance, and the page says something else for each. Here it comes after, or, with `namesItselfFirst`, as the check begins.
  heldBack(line) {
    const [, state] = /"t":"confirm","state":"(asking|kept|reverted)"/.exec(line) || [], first = this.faults.namesItselfFirst;
    if (state) this.glassAsks = state === 'asking';
    if (state === 'asking' && first) setImmediate(() => this.panel && this.panel.send('id'));
    if (state && !this.glassAsks && this.heldName) { const name = this.heldName; this.heldName = null; setImmediate(() => this.show(name)); }
    if (!this.glassAsks || first || !/^\{"t":"panel"/.test(line)) return false;
    this.heldName = line;
    return true;
  }
  // The restart after the settings fails and the bootloader starts the other slot again: the probe's.
  async rollBack() {
    this.panelStarts = (this.panelStarts || 0) + 1;
    const panel = this.panel; this.panel = null; await panel.stop();
    this.markOtaSlot(OTA_0 + 1);
    await this.boot();
    this.show('{"t":"board","chip":"' + this.chip + '","rev":0,"cores":2}');   // emit_board() of probe_main.c at every start: that file needs a chip, so the host's probe lacks the line
  }

  // Whether a line went out after the last write: settings written with an image outlive the lines sent before it.
  sentSinceWritten(line) { return this.sentLines.lastIndexOf(line) >= (this.sentAtWrite || 0); }
  romWrite(address, data, erase) { this.sentAtWrite = this.sentLines.length; return super.romWrite(address, data, erase); }
  toApp(line) {
    if (this.options.echoes && this.route === 'panel') this.show(line);   // a console that repeats what is typed
    if (this.route === 'panel') { this.panel.send(line); return; }
    if (this.route === 'probe' && /^boot panel\b/.test(line)) { this.handOverToPanel(); return; }
    super.toApp(line);
  }

  // `boot panel` on this tier: the probe sets otadata to the panel's slot (ota_0, the probe's own being ota_1) and restarts.
  async handOverToPanel() {
    if (this.probe) { const probe = this.probe; this.probe = null; await probe.stop(); }
    this.markOtaSlot(OTA_0);
    await this.boot();
  }

  // What the probe's `boot panel` writes: otadata naming the panel's slot.
  markOtaSlot(subtype) {
    const at = partitionOffset(this.flash, 1, 0);
    if (at === null) return;
    const sequence = subtype === OTA_0 ? 1 : 2;
    for (const half of [0, 1]) this.flash.writeUInt32LE(half === 0 ? sequence : 0xffffffff, at + half * 0x1000);
  }

  async halt() {
    if (this.panel) { const panel = this.panel; this.panel = null; await panel.stop(); }
    await super.halt();
  }

  // A restart after a setup line is the panel process's own: panelserve re-runs its boot with the store it kept, which
  // is what NVS does on a board. Nothing here has to put the line back.
}

module.exports = {DeskBoard, projectNameAt};
