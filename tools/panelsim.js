// @req WEB-16
//
// The panel application's serial door (panel/main/panel_setup.c) as the owner
// install page meets it: an announce at boot and on `id`; `keep` over mqtt-link's
// keys; `setup`, `wifi` and `restart` restart it; then Wi-Fi's and mqtt-link's
// own console lines.
//
//   cfg      'fallback' (fresh) or 'stored'
//   wifi     a network kept from before
//   broker   the panel id kept on the broker from before, or ''
//   refuse   the broker refuses the credentials, in esp-mqtt's own words
//   joins    false: the network never answers
//   id       the board id it announces once its description is stored
//   aps      [{ap, rssi, open}] what `wifi scan` hears (ap as the door escapes it)
//   wpass    the one Wi-Fi password that joins; any other is "wrong password"

'use strict';

class PanelSim {
  constructor(clock, opts = {}) {
    this.clock = clock;
    this.mac = opts.mac || 'C0:4E:30:00:8B:00';
    this.chip = opts.chip || 'ESP32-S3';
    this.cfg = opts.cfg || 'fallback';
    this.wifi = !!opts.wifi;
    // mqtt-link's keep, as keep get/set/secret/erase leave it; a secret reads back refused.
    this.keep = opts.broker ? {uri: 'mqtt://10.0.0.9', id: opts.broker} : {};
    this.secrets = new Set();
    this.refuse = opts.refuse || null;
    this.joins = opts.joins !== false;
    this.boardId = opts.id || 'dlc35010r';
    this.aps = opts.aps || [{ap: 'Home%20Net', rssi: -48, open: false}, {ap: 'Cellar', rssi: -79, open: false},
                            {ap: 'Caf%C3%A9', rssi: -63, open: true}];
    this.wpass = opts.wpass;
    this.kept = {};
    this.sink = null;
    this.sent = [];
    this.timers = [];
    this.boot();
  }
  attach(sink) { this.sink = sink; }
  detach() { this.sink = null; }
  raw(line) { if (this.sink) this.sink(line); }
  say(obj) { this.raw(JSON.stringify(obj)); }
  later(ms, fn) { this.timers.push(this.clock.setTimeout(fn, ms)); }
  reset() { this.boot(); }
  announce() {
    this.say({t: 'panel', mac: this.mac, chip: this.chip, version: '0.1.0+testpage',
              cfg: this.cfg, id: this.boardId, panel: '480x320', wifi: this.wifi});
  }
  boot() {
    for (const t of this.timers) this.clock.clear(t);
    this.timers = [];
    this.later(1500, () => {
      this.raw('I (312) app_init: App version:      0.1.0+testpage');
      this.announce();
      if (this.cfg !== 'stored') this.say({t: 'needcfg', mac: this.mac, wait_s: 30});
      if (this.wifi && this.joins) {
        const wrong = this.wpass !== undefined && this.kept.wpass !== undefined && this.kept.wpass !== this.wpass;
        this.later(3000, () => (wrong
          ? this.say({t: 'wifi', joined: false, ssid: this.kept.ssid, why: 'wrong password'})
          : this.joined()));
      }
    });
  }
  joined() {
    this.raw('\x1b[0;32mI (4100) wifi: joined ' + (this.kept.ssid || 'Home') + ' as 192.168.1.50\x1b[0m');
    const id = this.keep.uri && this.keep.id;
    if (!id) return;
    this.later(1000, () => this.raw(this.refuse
      ? 'W (5200) mqtt_client: Connection refused, ' + this.refuse
      : '@@MQTT {"up":true,"id":"' + id + '","dn":"disp/' + id +
        '/dn/ctrl","up_topic":"disp/' + id + '/up/ctrl"}'));
  }
  keepLine(how, plugin, key, value) {
    const said = {t: 'keep', plugin, key};
    if (how === 'get') {
      if (this.secrets.has(key)) said.err = 'ESP_ERR_NOT_ALLOWED';
      else if (key in this.keep) said.value = this.keep[key];
      else said.err = 'ESP_ERR_NOT_FOUND';
    } else {
      delete this.keep[key];
      this.secrets.delete(key);
      if (how !== 'erase') this.keep[key] = value;
      if (how === 'secret') this.secrets.add(key);
      said.ok = true;
    }
    this.say(said);
  }
  line(text) {
    this.sent.push(text);
    const words = text.split(' ');
    const handler = {
      id: () => this.announce(),
      restart: () => { this.say({t: 'note', msg: 'restarting'}); this.later(100, () => this.boot()); },
      setup: () => {
        this.cfg = 'stored';
        this.say({t: 'setup', stored: true, id: 'dlc35010r', mac: this.mac, panel: '480x320'});
        this.later(250, () => this.boot());
      },
      keep: () => this.keepLine(words[1], words[2], words[3], words.slice(4).join(' ')),
      wifi: () => {
        if (words[1] === 'scan') {
          for (const a of this.aps) this.say(Object.assign({t: 'wifi'}, a));
          this.later(10, () => this.say({t: 'wifi', scan: this.aps.length}));
          return;
        }
        Object.assign(this.kept, {ssid: decodeURIComponent(words[1]), wpass: words.slice(2).join(' ')});
        this.wifi = true;
        this.say({t: 'wifi', stored: true, ssid: this.kept.ssid});
        this.later(300, () => this.boot());
      },
    }[words[0]];
    if (handler) handler();
    else this.say({t: 'err', msg: 'unknown command', cmd: words[0]});
  }
}

module.exports = {PanelSim};
