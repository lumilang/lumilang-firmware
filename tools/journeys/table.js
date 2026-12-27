// @req WEB-101
// @req WEB-24
// @req WEB-111
// Every journey a person can take from plugging a board in to having a working panel. Each is the person's own actions;
// what must be true of the state they are left in is not written here but checked by tools/journeys/property.js on
// every state the run passes through, so a new state cannot appear without an action and without the console agreeing.
//
// `tier` is a ceiling, not an order: host where the firmware's console decides, device where the fault is in the cable
// or the ROM loader and no firmware can produce it on demand, qemu where a bootloader, otadata or NVS decides, glass
// where only a real adapter and real glass can.
'use strict';
const {world, openPage, startDetection, pickFromList, takeTheTest, typeTheDigits, useTheOffer, answerPicturesUntil, until, sleep, Fail} = require('./world');
const {judge, contradictions, unreadable, endReached} = require('./property');
const {storyOf} = require('./story');
const {KEPT, REVERTED} = require('./claims');
const {says, textOf} = require('./texts');
const {settingsIn} = require('./settings_image');

// Waits for what the next step depends on; a journey that never got there did not take it.
const reached = async (test, ms, what) => { if (!(await until(test, ms))) throw new Fail(`${what} within ${Math.round(ms / 1000)} s: it did not happen`); };
const boardSaid = (here, pattern) => () => here.board.console.some(line => pattern.test(line));

const JOURNEYS = [];
// Every journey names its end: `page`, the sentences (keys of the page's language files) of which its last screen says one;
// `board`, a line the board must have said; `holds`, anything else that must be true there, as a function that says what is wrong.
// Each runs in English and, as `<id>-in-german`, in German in a window as narrow as a phone.
const THE_PANEL_KEPT_IT = {page: ['confirm.kept'], board: KEPT, skipsWifi: true};
const LANGUAGES = [{suffix: '', language: null, width: null}, {suffix: '-in-german', language: 'de-AT', width: 390}];
const journey = definition => {
  if (!definition.ends || !definition.ends.page || !definition.ends.page.length) throw new Error(`journey ${definition.id} names no end`);
  definition.ends.page.forEach(key => textOf(key, 'en'));   // a sentence that is gone is found when the table loads
  for (const {suffix, language, width} of LANGUAGES) {
    JOURNEYS.push({budgetSeconds: 240, tier: 'host', ...definition, id: definition.id + suffix, title: definition.title + (suffix ? ' (German, narrow)' : ''),
                   story: definition.id, language, width, run: () => walked(definition, language)});
  }
};

// Settings sent as a line are said to be on the board; the ones written with the image are said to be kept.
const lineSent = here => here.board.sentLines.slice(here.board.sentAtWrite || 0).some(line => /^setup .*ctrl=/.test(line));
const untold = here => (!lineSent(here) || wasTold(here, ['page.settings.on', 'page.came.up.nowifi']) ? [] : ['the page never said that the settings are on the board']);

// Runs the person's actions, then judges every state they passed through and the end they reached.
async function walked({world: options = {}, walk: actions, ends}, language) {
  const here = await world(options);
  try {
    await actions(here);
    // The page asks for a Wi-Fi once the settings are on the board; this person skips it, and only then reads how the check ended.
    if (ends.skipsWifi) {
      const skipped = async () => (await here.rig.visible('#wifiSkip')) && (await here.walk.look(), here.rig.clickIfShown('#wifiSkip'));
      await until(async () => (await skipped()) || endReached(ends, here.walk, here.board), 30000);
    }
    await here.walk.settle(() => endReached(ends, here.walk, here.board));
    const story = await storyOf(here, language ? 'de' : 'en');
    const wrong = ends.holds ? await ends.holds(here) : '';
    const verdict = await judge(here.rig, here.board, here.walk, {ends, line: here.line});
    if (wrong) verdict.problems.push(wrong);
    if (here.refusedAt !== undefined) verdict.problems.push(...sharedAnyway(here));
    const [details, log] = await here.rig.page.evaluate(() => [document.querySelector('#flashDetails').textContent, (document.querySelector('#ssLogText') || {}).value]);
    verdict.problems.push(...logFaults(here, log));
    if (here.secret) verdict.problems.push(...leaksOf(here, story, details, log));
    if (ends.skipsWifi) verdict.problems.push(...untold(here));   // beside the property's findings, never instead of them
    return {...verdict, story, timing: here.timing.summary(here.api)};
  } catch (error) {
    if (error instanceof Fail) for (const untrue of [...contradictions(here.walk.states, here.board), ...unreadable(here.walk.states)]) error.message += `\n          and before that ${untrue}`;
    if (error instanceof Fail && here.rig.errors.length) error.message += `\n          the page threw in the browser: ${here.rig.errors[0].slice(0, 200)}`;
    if (error instanceof Fail && here.walk.last) error.message += `\n          the page then read: ${here.walk.last.text.replace(/\s+/g, ' ').slice(0, 500)}`;
    throw error;
  } finally {
    await here.stop();
  }
}

// The person refused to share: no request may say otherwise from then on, the one that carries no mark (/v1/identify) included, and the panel has to have stored the refusal.
const sharedAnyway = here => [
  ...(here.rig.asked.slice(here.refusedAt).some(line => /"share":true|^POST \S+\/v1\/identify(?!\/)/.test(line)) ? ['the page told the service that the person shares, after they refused'] : []),
  ...(here.board.sharing === false ? [] : ['the panel shares its screen reports although the person refused'])];

// The log a person copies for a helper is the whole visit: what the board first said of itself is in it.
function logFaults({board}, log) {
  if (!log) return [];
  const shown = line => log.includes(line.trim()), first = board.console.find(line => line.includes('"t":"hello"') || line.includes('"t":"panel"')), found = [];
  if (first && !shown(first)) found.push(`the log to copy lacks what the board said first: ${first.slice(0, 80)}`);
  return found;
}
// Where a typed password may be: on its way to the board, and nowhere a helper, a server or the next person at this browser finds it.
function leaksOf({rig, secret, walk}, {page}, details, log) {
  const forms = [...new Set([secret, encodeURIComponent(secret), JSON.stringify(secret).slice(1, -1), Buffer.from(secret).toString('base64')])];
  const places = {'the text on the page': walk.states.map(state => state.text), 'what the page showed': page.lines.map(one => one.line), 'the record under Details': [details], 'the log to copy': [log || ''],
                  'the clipboard': page.copied, 'the browser’s storage': [JSON.stringify([page.local, page.session])], 'a request': rig.asked, 'the address': [page.address]};
  return Object.entries(places).filter(([, texts]) => texts.some(text => forms.some(form => text.includes(form)))).map(([place]) => `the typed password is in ${place}`);
}

// What the person was told, as they could read it: a card the page drew and hid in the same step told them nothing.
const wasTold = (here, keys, readableMs = 0) => {
  const {states} = here.walk, from = states.findIndex(state => says(keys, state.text));
  if (from < 0) return false;
  const gone = states.slice(from).find(state => !says(keys, state.text));
  return (gone ? gone.at : Date.now()) - states[from].at >= readableMs;
};
const nothingWritten = here => (here.board.written.length ? `the page wrote ${here.board.written.length} part(s) to a board it had to leave alone` : '');
const passedTheTest = async here => { const ended = await takeTheTest(here); if (ended !== 'passed') throw new Fail(`the test of a working board ended ${ended}`); };
const settingsSent = here => here.board.sentLines.filter(sent => /^setup /.test(sent));
const saidNothingHeard = here => reached(() => wasTold(here, ['page.send.unannounced.head']), 30000, 'the page says it heard nothing from the panel');

// ---- the host tier: what the firmware's own console decides -------------------------------------

journey({
  id: 'probe-first',
  budgetSeconds: 420,   // six pictures, each preceded by a fresh map and a settling hold
  title: 'The probe runs first, then the panel is installed',
  owner: 'presses Detect my board, lets the probe be written, answers the pictures, taps the four marks, installs and skips the Wi-Fi',
  seen: 'the board that passed is installed and the panel comes up with the settings it was given',
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await startDetection(here);
    await useTheOffer(here);
    await reached(boardSaid(here, /"t":"setup","stored":true/), 90000, 'the board stores its settings');
  },
});

// ---- a picked board, tested on the real probe before its panel starts -----------------------------
const MIRRORED_GLASS = {finger: {SIM_TOUCH_WIRING: '0,1,0,320,240'}, panelPerson: ['--touch-mirrored']};

journey({
  id: 'picked-board-tested',
  title: 'A picked board passes its test and is set up without a second one',
  owner: 'picks the board, answers every picture, taps the four marks on a glass whose touch is mirrored',
  seen: 'the page corrects the touch, starts the panel with the corrected settings and never tests the board again',
  world: MIRRORED_GLASS,
  ends: {...THE_PANEL_KEPT_IT, holds: here => (settingsSent(here).some(line => /\btmirror_x=1\b/.test(line)) ? '' : 'the settings carry no touch correction')},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
  },
});

for (const first of [false, true]) journey({
  id: first ? 'tested-board-installed-again-named-early' : 'tested-board-installed-again',
  title: 'A board that passed its test is installed a second time' + (first ? ', and gives its name before its check ends' : ''),
  owner: 'installs a tested board whose touch was corrected, goes back to its card and presses the install button again',
  seen: 'the page starts the panel again with the settings that passed; it never asks for the same pictures twice',
  world: {...MIRRORED_GLASS, faults: {namesItselfFirst: first}},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await reached(boardSaid(here, KEPT), 60000, 'the panel keeps the settings after four taps');
    if (await here.rig.waitFor('#wifiSkip', 15000)) await here.rig.click('#wifiSkip');
    const drawn = () => here.board.sentLines.filter(sent => /^draw /.test(sent)).length, before = drawn(), writes = here.board.written.length;
    await here.rig.click('#cardBack');
    if (!(await here.rig.waitFor(`[data-pick="${here.desk.id}"]`, 15000))) throw new Fail('Back led to no list of boards');
    await here.rig.click(`[data-pick="${here.desk.id}"]`);
    if (!(await here.rig.waitFor('#installGo', 15000))) throw new Fail('the tested board offered no install button');
    await here.rig.click('#installGo');
    if (await here.rig.waitFor('#flashUse', 8000)) await here.rig.click('#flashUse');
    await reached(() => here.board.written.length > writes, 30000, 'the second install writes the board');
    if (await here.rig.waitFor('#sendCfg', 20000)) await here.rig.clickIfShown('#sendCfg');
    const kept = () => here.board.console.slice(here.board.saidAtWrite).some(line => KEPT.test(line)), again = async () => drawn() > before || here.rig.visible('#testTry');
    await until(async () => kept() || again(), 60000);
    if (await again()) throw new Fail('the board that had passed was tested again');
    if (!kept()) throw new Fail('the second install did not end with the panel keeping its settings');
  },
});

const {deskBoard} = require('../owner_flows/desk'), {BOARDS_FIXTURE} = require('../pageharness');
const SECOND = deskBoard({id: 'esp32_s3_box'}), BOTH = [deskBoard({}), SECOND];
const setUpTheFirst = async here => {
  await pickFromList(here, here.desk.id);
  await passedTheTest(here);
  await reached(boardSaid(here, KEPT), 60000, 'the first board keeps its settings');
  if (await here.rig.waitFor('#wifiSkip', 15000)) await here.rig.click('#wifiSkip');
};
const plugInTheSecond = async here => {
  await here.rig.clickIfShown('#cardBack');
  await here.swapBoard('7c:df:a1:00:00:02', SECOND.line);
  if (!(await here.rig.waitFor('#nosettingsPick', 20000))) throw new Fail('the page never asked which board the second one is');
  if (await here.rig.has('#sendCfg')) throw new Fail('the page offered the second board the settings of the first');
};
journey({
  id: 'two-boards-one-after-the-other',
  budgetSeconds: 300,
  title: 'A second board of another model is set up after the first',
  owner: 'sets up one board, unplugs it, plugs in another model that has the panel software and no settings, picks that one from the list and installs it',
  seen: 'the second board is given the settings of its own model and nothing of the first one',
  world: {boards: {cards: BOTH.map(desk => ({...BOARDS_FIXTURE.boards.find(entry => entry.id === desk.id), id: desk.id})),
                   lines: Object.fromEntries(BOTH.map(desk => [desk.id, {setup: desk.line, source: 'verified'}]))}},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await setUpTheFirst(here);
    await plugInTheSecond(here);
    await here.rig.click('#nosettingsPick');
    if (!(await here.rig.waitFor(`[data-pick="${SECOND.id}"]`, 15000))) throw new Fail('Back led to no list of boards');
    await here.rig.click(`[data-pick="${SECOND.id}"]`);
    if (!(await here.rig.waitFor('#installGo', 15000))) throw new Fail('the second board offered no install button');
    await here.rig.click('#installGo');
    if (await here.rig.waitFor('#flashUse', 8000)) await here.rig.click('#flashUse');
    if (await here.rig.waitFor('#testTry', 20000)) { await here.rig.click('#testTry'); await until(async () => !(await here.rig.has('#fpTestPassed')), 10000); }   // the first board's verdict is not this one's
    await passedTheTest(here);
  },
});

journey({
  id: 'a-second-board-is-detected',
  budgetSeconds: 300,
  title: 'The person has the page find out which board the second one is',
  owner: 'sets up one board, unplugs it, plugs in another model that has the panel software and no settings, and presses Detect it',
  seen: 'the page leads to the detection and gives the second board nothing of the first one',
  ends: {page: ['detect.head'], holds: here => (here.board.sentLines.some(line => /^setup /.test(line)) || nothingWritten(here) ? 'the second board was given something before the person agreed to anything' : '')},
  walk: async here => {
    await setUpTheFirst(here);
    await plugInTheSecond(here);
    await here.rig.click('#nosettingsDetect');
  },
});

for (const hangsMs of [0, 32000]) journey({   // longer than the page waits for a check before it asks for a Wi-Fi
  id: hangsMs ? 'the-panel-hangs-and-does-not-stay' : 'the-panel-does-not-stay',
  title: 'The panel software ' + (hangsMs ? 'hangs before its check and ' : '') + 'does not stay on the board',
  owner: 'installs a board that passes its test and goes back to the test software each time the panel is started',
  seen: 'the page starts the panel once more, then says that nothing more is sent and leads to the detection',
  world: {faults: {panelRollsBack: {hangsMs}}},
  ends: {page: ['detect.head'], holds: here => (wasTold(here, ['apply.rolledback.final'], 1500) ? '' : 'the page never said that the board went back to the probe') || (here.board.panelStarts === 2 ? '' : `the panel was started ${here.board.panelStarts} times`)},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    if (!(await here.rig.waitFor('#rolledDetect', 150000))) throw new Fail('the page never offered a way on from a panel that does not stay');
    await sleep(2000);   // the person reads why
    await here.walk.look();
    await here.rig.click('#rolledDetect');
    if (!(await here.rig.waitFor('#fpIdentify', 10000))) throw new Fail('the detection card has nothing to start the detection with');
  },
});

const TOUCH_VERDICTS = [
  {id: 'touch-test-skipped', title: 'The touch test is skipped before the first tap', owner: 'answers every picture, then presses Skip on the touch test',
    seen: 'the page says touch was not tested; it never says the test passed', finger: {}, touch: 'skip', key: 'test.touch.going.skipped'},
  {id: 'touch-test-failed', title: 'The finger lands beside every mark', owner: 'answers every picture, taps where the marks are, and goes on after the page says the taps missed',
    seen: 'the page says the touch did not pass; it never says the test passed', finger: {SIM_TOUCH_OFFSET: '120,90'}, touch: 'tap', key: 'test.touch.going.failed'},
];
// Both routes to the panel: already beside the probe and started at once, or written after the test where the loader read no
// flash size and so could not tell that both fit.
for (const {finger, touch, key, ...verdict} of TOUCH_VERDICTS) {
  for (const twoWrites of [true, false]) {
    journey({
      ...verdict,
      id: verdict.id + (twoWrites ? '' : '-panel-beside'),
      title: verdict.title + (twoWrites ? '' : ', the panel already on the board'),
      world: {finger, faults: {flashSizeUnread: twoWrites}},
      ends: {...THE_PANEL_KEPT_IT, holds: here => (wasTold(here, [key], 1500) ? '' : `the page never showed the person "${textOf(key, 'en')}"`)},
      walk: async here => {
        await pickFromList(here, here.desk.id);
        if (!(await takeTheTest(here, {touch}))) throw new Fail('the touch test reached no verdict');
        await reached(boardSaid(here, /"t":"setup","stored":true|"t":"confirm","state":"kept"/), 60000, 'the board stores its settings, or keeps the ones written with the image');
      },
    });
  }
}

journey({
  id: 'answers-not-known',
  title: 'I do not know, to every picture',
  owner: 'answers "I do not know" to every picture',
  seen: 'the page says it could not judge the board and offers the test again; it never says the settings failed',
  ends: {page: ['test.cannot.unanswered'], board: /"answer":"unknown"/,
         holds: here => (settingsSent(here).length ? 'the page sent settings nobody confirmed' : here.walk.last.actions.some(action => action.id === 'testAgain') ? '' : 'the page did not offer the test again')},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    if (!(await takeTheTest(here, {answer: 'unknown'}))) throw new Fail('a test nobody could answer reached no verdict');
  },
});

journey({
  id: 'pick-from-list',
  title: 'A board picked by hand from the list',
  owner: 'picks the board from the list, installs it, and waits for the page to say what to do next',
  seen: 'the page says what the board actually said and names the next action; it never claims the board was silent',
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
  },
});

journey({
  id: 'announces-normally',
  title: 'A board that is already set up announces itself',
  owner: 'plugs in a board a previous install set up, presses Detect my board and starts the detection',
  seen: 'the page recognises its own panel software, says the saved settings are kept, and writes nothing before it asks',
  world: {alreadySetUp: true},
  ends: {page: ['flash.settings.kept'], board: /"cfg":"stored"/,
         holds: here => nothingWritten(here) || (says(['flash.foreign'], here.walk.last.text) ? 'the page called its own panel software foreign' : '')},
  walk: async here => {
    await openPage(here);
    await here.rig.click('#detectOpen');
    if (await here.rig.waitFor('#fpIdentify', 15000)) await here.rig.click('#fpIdentify');
  },
});

journey({
  id: 'no-configuration',
  title: 'The board answers every poll and has no configuration',
  owner: 'updates a board that holds no settings, and does what the page tells him to do',
  seen: 'the page says the board needs its settings and the way to send them is the action it offers, not small print',
  world: {panelInstalled: true},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await pickFromList(here, here.desk.id, {press: 'updateGo'});
    await reached(boardSaid(here, /"t":"needcfg"/), 60000, 'the board says "t":"needcfg"');
    await reached(boardSaid(here, /"t":"setup","stored":true/), 60000, 'the page sends the settings the board says it lacks');
  },
});

journey({
  id: 'answers-late',
  title: 'The board answers after the page gave up waiting',
  owner: 'installs a board whose first answer comes after the page has already said it heard nothing',
  seen: 'the late answer is taken: the page stops saying the board was silent and offers what the answer allows',
  world: {faults: {panelMute: true}},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await saidNothingHeard(here);
    here.board.faults.panelMute = false;                  // and only then does the board answer
    here.board.toApp('id');
  },
});

journey({
  id: 'silent-after-the-install',
  title: 'The panel never says a word after the install',
  owner: 'installs a tested board, waits, reads that nothing came and presses the button that sends the settings',
  seen: 'the page says it heard nothing; the press sends the settings, and it says plainly that no answer came to them either',
  world: {faults: {panelMute: true}},
  ends: {page: ['page.send.stopped'], holds: here => (settingsSent(here).length ? '' : 'the press on Send sent nothing')},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await saidNothingHeard(here);
    await here.rig.click('#sendCfg');
    if (!(await here.rig.waitFor('#sendAgain', 40000))) throw new Fail('the page never offered to send the settings again');
    const before = settingsSent(here).length;
    await here.rig.click('#sendAgain');
    await reached(() => settingsSent(here).length > before, 5000, 'the settings go out again');
    if (!(await here.rig.waitFor('#sendStop', 5000))) throw new Fail('the page never offered to stop');
    await here.rig.click('#sendStop');
  },
});

journey({
  id: 'talks-but-never-says-where-it-is',
  title: 'The board talks and its answer to the handshake is lost',
  owner: 'starts detection on a board whose lines arrive while every answer to the page\'s handshake is lost',
  seen: 'the page says it is waiting for an answer; it never says the board is silent or tells him to press RESET for that',
  world: {faults: {silentOn: /^!sync/}},
  ends: {page: ['loop.candidate'], board: /"t":"fp"/},
  walk: async here => {
    await startDetection(here);
    const talking = setInterval(() => here.board.toApp('hello'), 2500);   // the probe's own hello, asked for by the bench
    try { await sleep(26000); } finally { clearInterval(talking); }        // past the page's eight handshakes, 16 s
    here.board.faults.silentOn = null;
    await reached(boardSaid(here, /"t":"fp"/), 60000, 'the detection goes on once the handshake is answered');
  },
});

journey({
  id: 'genuinely-silent',
  title: 'The board says nothing at all',
  owner: 'plugs in a board with nothing installed on it and presses Detect my board',
  seen: 'the page finds the chip by its loader, says what installing replaces and asks before it writes; it never claims to have heard the board',
  ends: {page: ['flash.confirm'], holds: here => nothingWritten(here) || (here.board.console.length ? 'the empty board spoke' : '')},
  walk: async here => {
    await openPage(here);
    await here.rig.click('#detectOpen');
    if (await here.rig.waitFor('#fpIdentify', 15000)) await here.rig.click('#fpIdentify');
  },
});

journey({
  id: 'fingerprint-part-late',
  budgetSeconds: 420,   // six pictures, each preceded by a fresh map and a settling hold
  title: 'One part of the fingerprint answers after its wait',
  owner: 'runs the detection on a board whose pins section is slow, answers every picture and taps the marks',
  seen: 'the late part is taken into the record, and a board that passed the whole test can still be installed',
  world: {faults: {silentOn: /^fingerprint pins$/}},
  ends: {page: ['loop.apply'], board: /"t":"touch"[^\n]*"outcome":"passed"/},
  walk: async here => {
    await startDetection(here);
    await sleep(16000);                                   // the page's 15 s pins wait fires (PAGE-SPEC §3)
    here.board.faults.silentOn = null;
    here.board.toApp('fingerprint pins');
    await answerPicturesUntil(here, async () => here.rig.visible('#fpUse') || here.rig.has('#fpNotPassed'));
  },
});

journey({
  id: 'answered-test-installs',
  budgetSeconds: 420,   // six pictures, each preceded by a fresh map and a settling hold
  title: 'A test that was answered leads to the install of the board that passed',
  owner: 'runs the detection, answers every picture and taps every mark of the touch test',
  seen: 'the board that passed is offered for install; another candidate is offered only after this one was ruled out',
  ends: {page: ['loop.apply'], board: /"t":"touch"[^\n]*"outcome":"passed"/},
  walk: async here => {
    await startDetection(here);
    await answerPicturesUntil(here, async () => here.rig.visible('#fpUse'));
    if (!(await until(() => here.rig.visible('#fpUse'), 30000))) throw new Fail('the test passed and the page did not offer to install the board that passed');
  },
});

journey({
  id: 'p4-board-installs',
  title: 'A board on a chip newer than the ESP32-C3 is installed',
  owner: 'picks an ESP32-P4 board from the list, installs it and types the number its glass shows',
  seen: 'it is installed; the page never says the chip is not this board’s while its own loader read exactly that chip',
  world: {chip: 'ESP32-P4', boardId: 'esp32_p4_eye', touch: false},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await typeTheDigits(here);
  },
});

journey({
  id: 'settings-already-stored',
  title: 'An install over settings a previous install stored',
  owner: 'installs again on a board he set up before, and watches what happens to the settings he had',
  seen: 'the page says whether the stored settings are kept or replaced, and the board comes up either way',
  world: {alreadySetUp: true},
  ends: {...THE_PANEL_KEPT_IT, holds: here => (wasTold(here, ['flash.install.hint', 'flash.settings.replaced', 'flash.settings.kept', 'flash.settings.erased']) ? '' : 'the page never said what becomes of the settings the board had')},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
  },
});

journey({
  id: 'reset-mid-run',
  title: 'The board is reset in the middle of the run',
  owner: 'presses RESET while the detection is reading the fingerprint',
  seen: 'the page notices the restart, picks the run up again or says plainly that it has to start over',
  world: {faults: {silentOn: /^fingerprint decay/}},   // the answer the reset cut off
  ends: {page: ['loop.candidate', 'page.reset.again']},
  walk: async here => {
    await startDetection(here);
    await reached(() => here.board.sentLines.some(line => /^fingerprint decay/.test(line)), 60000, 'the page reads the fingerprint');
    await here.board.pressReset();
    here.board.faults.silentOn = null;
    if (!(await here.rig.waitFor('#fpTry', 90000))) throw new Fail('after a reset in the middle of the reading the page went on to nothing');
  },
});

journey({
  id: 'update-keeps-settings',
  title: 'Update rather than install, with the settings kept',
  owner: 'presses Update on a board that is already set up',
  seen: 'the settings survive the update, and the page says the board has them',
  world: {alreadySetUp: true},
  ends: {page: ['stored.head'],
         holds: here => {
           const back = here.board.console.slice(here.board.saidAtWrite).find(line => /"t":"panel"/.test(line)) || '';
           return back.includes(`"cfg":"stored","id":"${here.desk.id}"`) ? '' : 'after the update the board came up without the settings it had';
         }},
  walk: async here => {
    await pickFromList(here, here.desk.id, {press: 'updateGo'});
    await reached(() => here.board.written.length, 30000, 'the update is written');
  },
});

journey({
  id: 'glass-check-reverts',
  title: 'Nobody touches the glass and the panel goes back',
  owner: 'installs a board, then leaves the glass alone until the panel gives up on the check',
  seen: 'the page says the setup went back to what worked and offers the way to try the check again',
  world: {panelPerson: ['--untouched']},
  ends: {page: ['page.kept.not', 'confirm.reverted'], board: REVERTED},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await reached(boardSaid(here, REVERTED), 60000, 'the panel gives up on the untouched check');
  },
});

journey({
  id: 'no-touch-digits',
  budgetSeconds: 420,   // six pictures, each preceded by a fresh map and a settling hold
  title: 'A board without touch is confirmed by the digits on its glass',
  owner: 'installs a board with no touch and types into the page the number the glass shows',
  seen: 'the typed number keeps the setup, and the page never waits for a tap the board cannot take',
  world: {touch: false},
  ends: {...THE_PANEL_KEPT_IT, board: /"t":"confirm","state":"kept","input":"digits"/},
  walk: async here => {
    await startDetection(here);
    await useTheOffer(here);
    await typeTheDigits(here);
  },
});

const imagesAsked = here => here.rig.requests.filter(url => /\/firmware\/[^?]*\.bin/.test(url)).map(url => new URL(url).pathname.split('/firmware/')[1]);
journey({
  id: 'dev-channel',
  budgetSeconds: 420,
  title: 'Development is chosen on the safety card',
  owner: 'chooses Development on the safety card, accepts what it says, and installs',
  seen: 'the dev image is the one written, and no production panel with it',
  ends: {...THE_PANEL_KEPT_IT,
         holds: here => { const panels = imagesAsked(here).filter(name => !/^probe/.test(name)); return !panels.length ? 'no panel image was fetched' : panels.every(name => name.includes('-dev/')) ? '' : 'a production image was written: ' + panels.join(', '); }},
  walk: async here => {
    await startDetection(here, {beforeStart: async () => {
      await here.rig.click('#detectDev');
      if (await here.rig.visible('#detectAgree')) await here.rig.click('#detectAgree');
    }});
    await useTheOffer(here);
  },
});

// ---- what a person does besides the straight way ------------------------------------------------
const NETWORK = {name: 'Home net+5', password: ' p\u00e4 ss%20&=w\u00f6rd#1 '};
const typeTheNetwork = async here => { await here.rig.type('#wifiSsid', NETWORK.name); await here.rig.type('#wifiPass', NETWORK.password); };
// The page asks for the Wi-Fi once the screen test is over, and nowhere before.
const typeAtTheStep = async here => {
  if (!(await here.rig.waitFor('#wifiSend', 60000))) throw new Fail('the page never asked for a Wi-Fi');
  await typeTheNetwork(here);
  await here.rig.click('#wifiSend');
};
const networkArrived = here => {
  const got = here.board.network;
  return !got ? 'the board was never given the Wi-Fi the person typed' : got.name !== NETWORK.name || got.password !== NETWORK.password ? 'the board was given another Wi-Fi than the person typed' : '';
};

journey({
  id: 'wifi-typed-after-the-install',
  title: 'The Wi-Fi is typed when the page asks for it',
  owner: 'installs, reads which networks the panel hears, types one and saves it on the panel',
  seen: 'the networks the panel heard are offered, and the panel is given exactly what was typed',
  world: {echoes: true},
  ends: {page: ['page.stored.restarted'], board: /"t":"setup","stored":true[^\n]*"wifi":"Home/, holds: networkArrived},
  walk: async here => {
    here.secret = NETWORK.password;
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    if (!(await here.rig.waitFor('#wifiSend', 60000))) throw new Fail('the page never asked for a Wi-Fi');
    if (settingsSent(here).some(line => / (ssid|pass)=/.test(line))) throw new Fail('a Wi-Fi went to the board before anybody typed one');
    const offered = () => here.rig.page.evaluate(() => [...document.querySelectorAll('#wifiNets option')].map(option => option.value));
    if (!(await until(async () => (await offered()).join('|') === 'Home net+5|G\u00e4ste & Caf\u00e9', 10000))) throw new Fail(`the page offers the networks "${(await offered()).join('", "')}", not the two the panel heard`);
    await typeTheNetwork(here);
    await here.rig.click('#wifiSend');
  },
});

journey({
  id: 'flash-copied-first',
  title: 'The flash is copied before anything is written',
  owner: 'plugs in a board with software on it, asks for a copy of its flash first and only then lets the page write',
  seen: 'the file the page offers holds every byte the board held, and was taken before the first write',
  ends: {...THE_PANEL_KEPT_IT, holds: async here => {
    const saved = await here.rig.page.evaluate(() => window.__ownerSaved());
    const wanted = require('crypto').createHash('sha256').update(here.flashBefore).digest('hex');
    return saved.length === 1 && saved[0].sha256 === wanted ? '' : `the copy of the flash is not what the board held: ${JSON.stringify(saved)}`;
  }},
  walk: async here => {
    for (const [address, words] of [[0x1000, 'another maker\u2019s loader'], [0x10000, 'its software'], [0xfffff0, 'its last words']]) here.board.flash.write(words, address, 'utf8');
    here.flashBefore = Buffer.from(here.board.flash);
    await pickFromList(here, here.desk.id, {use: false});
    if (!(await here.rig.waitFor('#flashBackup', 20000))) throw new Fail('the page offered no copy of the flash');
    await here.rig.click('#flashBackup');
    if (!(await here.rig.waitFor('#flashBackupLink', 60000))) throw new Fail('the copy of the flash was never offered');
    if (here.board.written.length) throw new Fail('the page wrote on the board before the copy was offered');
    if (!(await here.rig.waitFor('#flashUse', 5000))) throw new Fail('after the copy the page does not go on');
    await here.rig.click('#flashUse');
    await passedTheTest(here);
  },
});

journey({
  id: 'not-this-port',
  title: 'The board in flash mode is not the one the person means',
  owner: 'reads what the loader found, says this is not the board, then presses the way on',
  seen: 'nothing is written, the page says so and offers to choose again',
  ends: {page: ['flash.declined'], holds: nothingWritten},
  walk: async here => {
    await pickFromList(here, here.desk.id, {use: false});
    if (!(await here.rig.waitFor('#flashNot', 20000))) throw new Fail('the page never asked whether this is the board');
    await here.rig.click('#flashNot');
    if (!(await here.rig.waitFor('#declinedAgain', 10000))) throw new Fail('after a no the page offers no other port');
    await here.rig.click('#declinedAgain');
    if (!(await here.rig.waitFor('#flashNot', 20000))) throw new Fail('Choose another port asked nothing about the port chosen next');
    await here.rig.click('#flashNot');
  },
});

journey({
  id: 'picture-looks-wrong',
  title: 'A picture looks wrong',
  owner: 'answers that the first picture looks wrong, and every other one as the glass shows it',
  seen: 'the page says the settings did not pass, offers the test again and another board, and sends no settings',
  ends: {page: ['test.failed'], board: /"answer":"garbled"/, holds: here => (settingsSent(here).length ? 'the page sent settings that had failed their test' : '')},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    if ((await takeTheTest(here, {answer: view => (view.question.id === 'draw.stripes' ? 'garbled' : view.question.seen)})) !== 'failed') throw new Fail('a picture that looked wrong did not fail the test');
  },
});

journey({
  id: 'display-test-skipped',
  title: 'The whole test is skipped',
  owner: 'presses Skip on the test of the picked board',
  seen: 'the panel starts with the board’s own settings, checks its screen itself, and nothing claims a test passed',
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await pickFromList(here, here.desk.id);
    if (!(await here.rig.waitFor('#testSkip', 60000))) throw new Fail('the page offered no way past the test');
    await here.rig.click('#testSkip');
    await reached(boardSaid(here, /"t":"setup","stored":true/), 60000, 'the board stores its settings');
  },
});

journey({
  id: 'stopped-in-the-test',
  title: 'The person stops in the middle of the test',
  owner: 'presses Stop while the first picture is on the glass',
  seen: 'the test ends, no settings are sent, and the page offers a way to go on',
  ends: {page: ['cards.back', 'cards.select'], holds: here => (settingsSent(here).length ? 'the page sent settings after Stop' : '')},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    if (!(await here.rig.waitFor('#testTry', 60000))) throw new Fail('the page never offered its test');
    await here.rig.click('#testTry');
    if (!(await here.rig.waitFor('#fpAnswer0', 30000))) throw new Fail('the test showed no picture');
    await here.rig.click('#cardBack');
  },
});

journey({
  id: 'sees-nothing-on-the-glass',
  title: 'The panel’s screen stays empty after the settings',
  owner: 'says he sees nothing while the panel waits for its taps',
  seen: 'the panel goes back, and the page says so and offers the check again',
  world: {panelPerson: ['--untouched']},
  ends: {page: ['detect.head'], holds: here => (here.board.sentLines.includes('setup restore') ? '' : 'the page never told the panel to go back')},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    if (!(await here.rig.waitFor('#fpNothing', 60000))) throw new Fail('the page offered no way to say that nothing is seen');
    await here.rig.click('#fpNothing');
    await reached(() => wasTold(here, ['page.kept.not', 'confirm.reverted']), 60000, 'the page says the panel did not keep the settings');
    await here.rig.click('#againDetect');
  },
});

journey({
  id: 'went-back-then-tried-again',
  title: 'The untouched check is tried a second time',
  owner: 'leaves the glass alone until the panel goes back, presses Try again and this time touches the glass',
  seen: 'the second try installs and keeps the settings',
  world: {panelPerson: ['--untouched']},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await reached(() => wasTold(here, ['page.kept.not', 'confirm.reverted']), 60000, 'the page says the panel did not keep the settings');
    here.board.options.panelPerson = [];
    await here.rig.click('#againInstall');
    if (await here.rig.waitFor('#flashUse', 10000)) await here.rig.click('#flashUse');
    await passedTheTest(here);
  },
});

journey({
  id: 'silent-and-listened-again',
  title: 'The page listens again for a panel that says nothing at first',
  owner: 'installs a tested board, reads that nothing came, and presses Listen again once the panel talks',
  seen: 'the panel is heard, gets its settings and keeps them',
  world: {faults: {panelMute: true}},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await saidNothingHeard(here);
    here.board.faults.panelMute = false;
    await here.rig.click('#listenAgain');
  },
});

for (const [button, title, ends, sends] of [['storedUse', 'keeps', {page: ['proof.works']}, false], ['storedReplace', 'replaces', THE_PANEL_KEPT_IT, true]]) {
  journey({
    id: `update-then-${title}-the-settings`,
    title: `The person ${title} the settings a board already had`,
    owner: `updates a board that is set up, reads that it has settings and ${title} them`,
    seen: sends ? 'the board gets the picked board’s settings' : 'no settings are sent, no check is announced that never comes, and the number on the glass ends it',
    world: {alreadySetUp: true},
    ends: {...ends, holds: here => ((settingsSent(here).length > 0) === sends ? '' : sends ? 'the press sent no settings' : 'the page sent settings over the ones to keep')},
    walk: async here => {
      if (sends) here.board.keepSettings(SECOND.line);   // it was set up as another board
      await pickFromList(here, here.desk.id, {press: 'updateGo'});
      if (!(await here.rig.waitFor('#' + button, 60000))) throw new Fail('the page never said that the board has settings');
      await here.rig.click('#' + button);
      if (sends) return;
      if (!(await here.rig.waitFor('#fpDigits', 20000))) throw new Fail('the page never asked for the number on the glass');
      const number = here.board.sentLines.map(line => /^proof \S+ (\d+)/.exec(line)).filter(Boolean).pop();
      await here.rig.type('#fpDigits', number ? number[1] : '');   // what the panel draws, as the page told it to
      await here.rig.click('#fpDigitsGo');
    },
  });
}

journey({
  id: 'channel-chosen-and-taken-back',
  title: 'Development is chosen on the board card and taken back',
  owner: 'presses Development, then Production, and installs',
  seen: 'the production image is written',
  ends: THE_PANEL_KEPT_IT,   // the recording names the image written; the other may have been fetched ahead
  walk: async here => {
    const {rig} = here, agreed = () => rig.page.evaluate(() => document.querySelector('#chanAgree').checked);
    await pickFromList(here, here.desk.id, {before: async () => {
      await rig.click('#chanDev'); await rig.click('#chanAgree');
      if (!(await agreed())) throw new Fail('the consent to Development cannot be ticked');
      await rig.click('#chanProd'); await rig.click('#chanDev');
      if (await agreed()) throw new Fail('Development is chosen a second time and its consent is already ticked');
      await rig.click('#chanProd');
    }});
    await passedTheTest(here);
  },
});

journey({
  id: 'candidate-refused-before-its-test',
  budgetSeconds: 420,
  title: 'The person refuses what the detection wants to try',
  owner: 'answers No to the first thing the detection asks to try, and is not sure about a picture',
  seen: 'nothing of the refused board is driven, and the page goes on or says that no board is left',
  ends: {page: ['cards.none', 'notrec.head', 'flash.install.button', 'loop.candidate'], holds: here => (settingsSent(here).length ? 'the page sent settings nobody asked for' : '')},
  walk: async here => {
    await startDetection(here);
    await answerPicturesUntil(here, async () => here.rig.visible('#fpNotThis'));
    if (await here.rig.clickIfShown('#fpUnsure')) await answerPicturesUntil(here, async () => here.rig.visible('#fpNotThis'));   // the page draws its card anew
    await here.rig.click('#fpNotThis');
    if (!(await here.rig.waitFor('#fpRun', 10000))) throw new Fail('the page offers no second run of the probe');
    const reads = () => here.board.sentLines.filter(line => /^fingerprint i2c/.test(line)).length, before = reads();
    await here.rig.click('#fpRun');
    await reached(() => reads() > before, 60000, 'the probe reads the board again');   // the refused board stays refused, so it ends where it was
  },
});

journey({
  id: 'record-deleted',
  title: 'The person has the record of this setup deleted',
  owner: 'starts detection, reads that the readings were sent to the board service, and presses Delete',
  seen: 'the service is asked to delete the record, the page says what became of it, and the detection can start again',
  ends: {page: ['deleted', 'delete.failed'], holds: here => (here.rig.asked.some(line => /^DELETE \S+\/v1\/identify\//.test(line)) ? '' : 'the page never asked the service to delete the record')},
  walk: async here => {
    await startDetection(here);
    if (!(await here.rig.waitFor('#fpDelete', 60000))) throw new Fail('the page offers no way to delete what it sent');
    await reached(() => here.rig.visible('#fpTry'), 60000, 'the page offers the first board to try');
    await here.rig.click('#fpDelete');
  },
});

journey({
  id: 'board-found-by-search',
  title: 'The board is found by typing its name',
  owner: 'types a name no board has, then part of the right one, narrows by size and by touch, and opens the one that is left',
  seen: 'the list holds the boards that match and no other, says when none does, and opens the board that was pressed',
  world: {boards: {cards: BOTH.map(desk => ({...BOARDS_FIXTURE.boards.find(entry => entry.id === desk.id), id: desk.id})),
                   lines: Object.fromEntries(BOTH.map(desk => [desk.id, {setup: desk.line, source: 'verified'}]))}},
  ends: {page: ['flash.install.button'], holds: nothingWritten},
  walk: async here => {
    const {rig} = here, listed = () => rig.page.evaluate(() => [...document.querySelectorAll('[data-pick]')].filter(one => one.checkVisibility()).map(one => one.dataset.pick).sort().join(','));
    const lists = async (wanted, when) => { let last; if (!(await until(async () => (last = await listed()) === wanted, 8000))) throw new Fail(`${when} the list holds "${last}", not "${wanted}"`); };
    await openPage(here);
    await lists(BOTH.map(desk => desk.id).sort().join(','), 'before anything is typed');
    await rig.type('#pickFilter', 'zzz');
    await lists('', 'for a name no board has');
    if (!(await rig.visible('#detectEmpty'))) throw new Fail('an empty list offers no detection');
    await rig.click('#detectEmpty');
    if (!(await rig.waitFor('#fpIdentify', 10000))) throw new Fail('Detect my board on an empty list opened no detection');
    await rig.click('#cardBack');
    const clearTheName = async () => { await rig.page.focus('#pickFilter'); await rig.page.evaluate(() => document.querySelector('#pickFilter').select()); await rig.page.keyboard.press('Backspace'); };
    await clearTheName();
    await rig.typeOn(BOARDS_FIXTURE.boards.find(entry => entry.id === SECOND.id).name.slice(0, 12).toLowerCase());
    await lists(SECOND.id, 'for the second board’s name');
    await clearTheName();
    await lists(BOTH.map(desk => desk.id).sort().join(','), 'after the name is deleted');
    await rig.click('#roundChip');
    await lists('', 'for round boards');
    await rig.click('#roundChip');
    await rig.click('#touchChip');
    await lists(here.desk.id, 'for boards with touch');
    await rig.click('#touchChip');
    if (await rig.page.evaluate(() => !!document.querySelector('#roundChip[aria-pressed=true], #touchChip[aria-pressed=true]'))) throw new Fail('a filter that is off again still looks chosen');
    await rig.choose('#sizeFilter', '3-4');
    await rig.click(`[data-pick="${here.desk.id}"]`);
    if (!(await rig.waitFor('#installGo', 15000))) throw new Fail('the board card offered no Install');
  },
});

// Settles what the page asks nobody about: no identification, nothing shared.
const declineEverything = async here => {
  here.board.turned = ['fp', 'share'];
  await here.rig.click('#advanced > summary');
  await here.rig.click('#fpTipBtn');
  await here.rig.click('#skipIdent');
  await here.rig.click('#shareOff');
  here.refusedAt = here.rig.asked.length;
};
const declined = here => {
  const line = settingsSent(here).filter(sent => /ctrl=/.test(sent)).pop() || '';
  return / fp=skipped\b/.test(line) && / share=0\b/.test(line) ? '' : `the board was not told what the person ticked under More: ${line}`;
};

journey({
  id: 'nothing-shared-nothing-identified',
  title: 'The person ticks both boxes under More',
  owner: 'opens More on the board card, ticks "Skip board identification" and the refusal to share, installs and types a Wi-Fi when asked',
  seen: 'the settings carry both refusals, and nothing about the screen is sent to the service',
  ends: {page: ['page.stored.restarted'], board: KEPT, holds: here => declined(here) || networkArrived(here) || (here.rig.asked.some(line => /^POST \S+\/v1\/(setups|reports)/.test(line)) ? 'the page sent the screen report the person refused' : '')},
  walk: async here => {
    here.secret = NETWORK.password;
    await pickFromList(here, here.desk.id, {before: () => declineEverything(here)});
    await passedTheTest(here);
    await typeAtTheStep(here);
  },
});

journey({
  id: 'nothing-shared-from-the-detection-card',
  budgetSeconds: 420,
  title: 'The person refuses to share before the detection',
  owner: 'opens Detect my board, ticks that nothing is shared, lets the probe be written, answers the pictures and installs',
  seen: 'the page says what the service still gets, everything it sends is marked as not shared, and the settings carry the refusal',
  ends: {...THE_PANEL_KEPT_IT, holds: here => (/ share=0\b/.test(settingsSent(here).pop() || '') ? '' : 'the board was not told that the person refused to share')},
  walk: async here => {
    await startDetection(here, {beforeStart: async () => { await here.rig.click('#detectShareOff'); here.board.turned = ['share']; here.refusedAt = here.rig.asked.length; }});
    await useTheOffer(here);
    await reached(boardSaid(here, /"t":"setup","stored":true/), 90000, 'the board stores its settings');
  },
});

for (const shares of [false, true]) journey({
  id: shares ? 'colours-put-right' : 'colours-put-right-without-sharing',
  budgetSeconds: 420,   // the pictures twice
  title: 'The colours are wrong and the page puts them right' + (shares ? ', for a person who shares' : ''),
  owner: (shares ? '' : 'refuses to share, ') + 'names inverted colours in the test, lets the page ask for another setting, and keeps it when the colours are right',
  seen: 'the settings on the board are the ones put right' + (shares ? ', and the page asks for what the database lacks' : ', and nobody is told that the person shares'),
  world: {listedWith: ' invert=1', service: desk => ({candidates: [{board: desk.id, line: desk.line + ' invert=0', source: 'heuristic', why: 'invert'}]})},   // as lumilang-tools' nextLine words it
  ends: {...THE_PANEL_KEPT_IT, holds: here => (shares ? '' : declined(here)) || (/ invert=0\b/.test(settingsSent(here).pop()) ? '' : 'the setting that put the colours right was not sent to the board')},
  walk: async here => {
    here.line += ' invert=0';
    const answer = here.api.answer;   // a service that opens no session with the line: the page has to open one itself, and say there too that nothing is shared
    here.api.answer = async request => { const reply = await answer(request); if (reply.body && /\/setup$/.test(request.url())) delete reply.body.session; return reply; };
    await pickFromList(here, here.desk.id, shares ? {} : {before: () => declineEverything(here)});
    here.board.turned = [...(here.board.turned || []), 'invert'];   // drawn as listed first; what the settings end on is held above
    const ended = await takeTheTest(here, {answer: view => (view.question.id === 'draw.letter' ? 'ok' : view.question.seen), ms: 120000});
    if (ended !== 'passed') throw new Fail(`the test ended ${ended} after the colours were put right`);
  },
});

// `how` the first `times` answers for a file of the panel's image go wrong.
const downloadsGoWrong = (here, how, times) => {
  const answer = here.rig.intercept.bind(here.rig);
  here.rig.intercept = async request => {
    if (!/panel-esp32s3\/.*\.bin$/.test(request.url()) || times-- <= 0) return answer(request);
    if (how === 'refused') return request.respond({status: 503, body: 'busy'});
    const bytes = Buffer.from(await (await fetch(request.url())).arrayBuffer());
    bytes[bytes.length >> 1] ^= 1;
    return request.respond({status: 200, contentType: 'application/octet-stream', body: bytes});
  };
};
journey({
  id: 'a-file-arrives-damaged',
  title: 'A file of the image arrives damaged',
  owner: 'installs while one byte of a file is changed on its way',
  seen: 'the page says that the file is not the published one and leaves the board alone',
  ends: {page: ['flash.download.hash'], holds: nothingWritten},
  walk: async here => {
    downloadsGoWrong(here, 'damaged', Infinity);
    await pickFromList(here, here.desk.id);
  },
});

journey({
  id: 'the-server-is-busy-for-a-moment',
  title: 'The server refuses a file once',
  owner: 'installs while the server answers the first file with "busy"',
  seen: 'the page asks again by itself and the install goes on',
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    downloadsGoWrong(here, 'refused', 1);
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
  },
});

journey({
  id: 'refused-to-share-on-the-second-install',
  title: 'The boxes under More are ticked for the second install',
  owner: 'installs a board, goes back to its card, ticks both boxes under More, installs again and types a Wi-Fi when asked',
  seen: 'the settings written with the image are the ones that passed, with both refusals',
  ends: {page: ['page.stored.restarted'], board: KEPT, holds: here => networkArrived(here) || (here.rowsWritten ? '' : 'no settings were written with the image')},
  walk: async here => {
    here.secret = NETWORK.password;
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await reached(boardSaid(here, KEPT), 60000, 'the panel keeps the settings after four taps');
    const writes = here.board.written.length;
    await here.rig.click('#cardBack');
    await pickFromList(here, here.desk.id, {opened: true, before: () => declineEverything(here)});
    await reached(() => here.board.written.slice(writes).some(part => settingsIn(part.bytes)), 60000, 'the second install writes settings with the image');
    here.rowsWritten = true;
    await typeAtTheStep(here);
  },
});

journey({
  id: 'write-fails-at-high-speed',
  title: 'The adapter cannot keep up with the fast write',
  owner: 'installs through a cheap USB adapter that loses bytes at high speed',
  seen: 'the page writes again at the slow speed by itself and says so',
  world: {usb: {usbVendorId: 0x10c4, usbProductId: 0xea60}, faults: {fastestWrite: 115200}},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
  },
});

journey({
  id: 'little-memory-in-the-package',
  title: 'No image is made for the memory in the chip',
  owner: 'installs on a board whose chip has 2 MB of memory in its package',
  seen: 'the page says that no image is made for this memory, and leaves the board alone',
  world: {psram: 2},
  ends: {page: ['flash.wrongram'], holds: nothingWritten},
  walk: async here => { await pickFromList(here, here.desk.id); },
});

for (const [id, browser, title] of [['browser-without-a-cable', 'no serial', 'The browser cannot reach a board'], ['firefox-is-turned-away', 'firefox', 'The page is opened in Firefox']]) {
  journey({
    id,
    title,
    owner: 'opens the page in a browser that cannot install and copies its address for another one',
    seen: 'the page says which browser to use and puts its own full address on the clipboard',
    world: {browser},
    ends: {page: ['page.browser.copied'], holds: async here => {
      const {copied, address} = await here.rig.page.evaluate(() => window.__ownerSeen());
      return copied.length === 1 && copied[0] === address ? '' : `the clipboard holds "${copied.join('", "')}", not the address of the page`;
    }},
    walk: async here => {
      await here.rig.open();
      if (!(await here.rig.waitFor('#copyAddress', 15000))) throw new Fail('the page does not say that this browser cannot install');
      await here.rig.click('#copyAddress');
    },
  });
}

journey({
  id: 'phone-is-turned-away',
  title: 'The page is opened on a phone',
  owner: 'opens the page on a phone, whose Chrome may name Web Serial',
  seen: 'the page says phones and tablets are not supported and a computer with Chrome or Edge is needed; it gives no advice to switch browsers and nothing to copy',
  world: {browser: 'phone'},
  ends: {page: ['page.phone.head'], holds: async here => {
    const offered = await here.rig.page.evaluate(() => ({copy: !!document.getElementById('copyAddress'), text: document.getElementById('banner').textContent}));
    return offered.copy || /open this page|öffne diese Seite|This browser|Dieser Browser/.test(offered.text) ? `the phone is offered the address or told to switch browsers: "${offered.text}"` : '';
  }},
  walk: async here => {
    await here.rig.open();
    if (!(await here.rig.page.waitForFunction(() => /Phones and tablets|Handys und Tablets/.test((document.getElementById('banner') || {}).textContent || ''), {timeout: 15000}).then(() => true, () => false))) throw new Fail('the page does not say that phones are not supported');
  },
});

// The panel's own check, on the card that stands while it waits for the taps.
const openMore = async here => {
  if (!(await here.rig.waitFor('#fpNothing', 60000))) throw new Fail('the page shows no card for the panel\u2019s own check');
  await here.rig.click('#fpConfirm details.more > summary');
};
const mirrored = line => settingWord(line, 'mirror_x') === '1' ? '0' : '1';
const settingWord = (line, key) => (new RegExp(`(?:^| )${key}=(\\S+)`).exec(line) || [])[1] || '0';

journey({
  id: 'picture-stands-mirrored',
  title: 'The panel comes up mirrored',
  owner: 'sees the text on the panel mirrored, says so on the card, and then leaves the glass alone',
  seen: 'the panel is sent the same settings with that one mirror turned, and asks again',
  world: {panelPerson: ['--untouched']},
  ends: {page: ['page.kept.not', 'confirm.reverted'], board: REVERTED, holds: here => {
    const [before, after] = settingsSent(here).filter(line => /ctrl=/.test(line)).slice(-2), right = {swap_xy: settingWord(before, 'swap_xy'), mirror_x: mirrored(before), mirror_y: settingWord(before, 'mirror_y')};
    return Object.entries(right).filter(([key, value]) => settingWord(after || '', key) !== value).map(([key, value]) => `after "mirrored" the panel was sent ${key}=${settingWord(after || '', key)}, not ${value}`).join('; ');
  }},
  walk: async here => {
    here.board.turned = ['swap_xy', 'mirror_x', 'mirror_y'];   // the person changes these on purpose
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await openMore(here);
    await here.rig.click('#fpOrient');
    await here.rig.click('#fpOrientBack');
    await openMore(here);
    await here.rig.click('#fpOrient');
    const sent = settingsSent(here).length;
    await here.rig.click('#fpOrient0');
    await reached(() => settingsSent(here).length > sent, 20000, 'the turned settings are sent');
    await reached(boardSaid(here, REVERTED), 90000, 'the panel gives up on the untouched check');
  },
});

journey({
  id: 'touch-is-wrong-the-number-keeps-it',
  title: 'The picture is right and the touch is not',
  owner: 'cannot hit the marks, says so on the card and types the number the glass then shows',
  seen: 'the panel changes to a number, and the typed number keeps the setup',
  world: {panelPerson: ['--untouched']},
  ends: {...THE_PANEL_KEPT_IT, board: /"t":"confirm","state":"kept","input":"digits"/},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await openMore(here);
    await here.rig.click('#fpTouchWrong');
    await typeTheDigits(here);
  },
});

journey({
  id: 'a-wrong-number-first',
  title: 'The number is mistyped once',
  owner: 'types another number than the one on the glass, reads that it is wrong, and types the right one',
  seen: 'the panel refuses the first number, the page says how many tries are left, and the second one keeps the setup',
  world: {touch: false},
  ends: {...THE_PANEL_KEPT_IT, board: /"t":"confirm","state":"kept","input":"digits"/},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await typeTheDigits(here, {wrongFirst: () => reached(() => says(['confirm.wrong'], here.walk.words), 10000, 'the page says that the number was wrong')});
  },
});

const turnedAway = async here => {
  const done = await here.rig.page.evaluate(() => window.__ownerDoneBeside);
  return done.length ? `the page turned to the other board: ${done.slice(0, 4).join(', ')}` : '';
};
journey({
  id: 'another-board-stays-plugged-in',
  title: 'A second board of the same make stays plugged in',
  owner: 'has allowed two boards in this browser before, leaves both plugged in and installs one of them',
  seen: 'only the board the person installs is written to, restarted and given settings',
  ends: {...THE_PANEL_KEPT_IT, holds: turnedAway},
  walk: async here => {
    await pickFromList(here, here.desk.id, {before: () => here.rig.page.evaluate(() => window.__ownerBeside())});
    try { await passedTheTest(here); } catch (error) { const turned = await turnedAway(here); throw turned ? new Fail(turned) : error; }
  },
});

journey({
  id: 'the-first-touch-misses',
  title: 'The first touch of the panel\u2019s own check misses',
  owner: 'touches the middle of the glass once, then every square the panel shows',
  seen: 'the page says that one of three touches missed, and then that the panel kept the setup',
  world: {panelPerson: ['--misses-once']},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
  },
});

journey({
  id: 'the-panel-check-is-skipped',
  title: 'The person skips the panel\u2019s own check',
  owner: 'opens More on the card and presses Skip',
  seen: 'the panel keeps the setup unchecked, and the page does not call it checked',
  world: {panelPerson: ['--untouched']},
  ends: {page: ['confirm.skipped'], board: /"t":"confirm","state":"kept","input":"skipped"/, skipsWifi: true, holds: here => (wasTold(here, ['confirm.kept']) ? 'the page calls a check confirmed that the person skipped' : wasTold(here, ['confirm.skipped', 'proof.skipped']) ? '' : 'the page never said that the setup was kept without a check')},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await openMore(here);
    await here.rig.click('#fpSkip');
  },
});

const SHOP = {maker: 'Elecrow', model: 'CrowPanel 3.5 & more', page: 'https://shop.example/boards?id=35&colour=black'};
journey({
  id: 'board-described-for-the-database',
  budgetSeconds: 420,
  title: 'The person adds the board to the database',
  owner: 'installs a detected board, opens "Help add this board", types maker, model and the shop\u2019s address, agrees and sends',
  seen: 'nothing can be sent before the agreement is ticked, and the service gets exactly what was typed',
  ends: {page: ['contrib.sent'], holds: here => {
    const sent = here.rig.asked.filter(line => /^POST \S+\/contribution /.test(line)), told = /\{"maker[^\n]*\}/.exec(sent[0] || '');
    if (sent.length !== 1 || !told) return `the description went to the service ${sent.length} time(s)`;
    const {maker, model, shop_url: shop, licence} = JSON.parse(told[0]);
    return maker === SHOP.maker && model === SHOP.model && shop === SHOP.page && licence && licence.accepted ? '' : `the service was sent ${told[0]}`;
  }},
  walk: async here => {
    const {rig} = here;
    await startDetection(here);
    await useTheOffer(here);
    if (!(await rig.waitFor('#wifiSkip', 90000))) throw new Fail('the page never asked for a Wi-Fi');
    await rig.click('#wifiSkip');
    await rig.waitFor('#fpHelp > summary', 10000);
    if (!(await rig.page.evaluate(() => document.querySelector('#fpHelp').open))) await rig.click('#fpHelp > summary');
    for (const [field, words] of [['#fpMaker', SHOP.maker], ['#fpModel', SHOP.model], ['#fpShop', SHOP.page]]) await rig.paste(field, words);
    if (await rig.page.evaluate(() => !document.querySelector('#fpContribGo').disabled)) throw new Fail('the description can be sent before the person agreed');
    await rig.click('#fpLicence');
    await rig.click('#fpContribGo');
  },
});

journey({
  id: 'record-not-deleted-at-first',
  title: 'The service does not take the deletion at first',
  owner: 'presses Delete while the service is in trouble, and opens the page again later',
  seen: 'the page says that the record is still there, and deletes it by itself when it is opened again',
  ends: {page: ['resume.head'], holds: here => (here.deletions().length >= 2 ? '' : `the page asked ${here.deletions().length} time(s) for the deletion and then forgot it`)},
  walk: async here => {
    const {rig, api} = here;
    here.deletions = () => rig.asked.filter(line => /^DELETE \S+\/v1\/(identify|setups)\//.test(line));
    await startDetection(here);
    if (!(await rig.waitFor('#fpDelete', 60000))) throw new Fail('the page offers no way to delete what it sent');
    await reached(() => rig.visible('#fpTry'), 60000, 'the page offers the first board to try');
    Object.assign(api, {mode: 'status', only: /^\/v1\/(identify|setups)\/[^/]+$/});
    await rig.click('#fpDelete');
    await reached(() => wasTold(here, ['delete.failed']), 20000, 'the page says that the record was not deleted');
    api.mode = 'ok';
    await rig.open();
    await reached(() => here.deletions().length >= 2, 20000, 'the page asks for the deletion again');
  },
});

const rowsKept = here => here.rig.page.evaluate(() => Object.keys(localStorage).filter(key => /:board:/.test(key)).length);
journey({
  id: 'kept-setup-looked-up-and-forgotten',
  title: 'The list of the boards set up here',
  owner: 'installs a board, opens the list under the page, copies its line, saves the list, and has the board forgotten',
  seen: 'the copied line is the board\u2019s, the saved list can be read back in, and a forgotten board is gone from the browser too',
  ends: {page: ['page.fleet.empty'], holds: async here => ((await rowsKept(here)) ? 'the browser still holds the board the person had forgotten' : '')},
  walk: async here => {
    const {rig} = here, row = kind => `[data-${kind}="${here.board.options.mac}"]`, copied = async () => (await rig.page.evaluate(() => window.__ownerSeen())).copied;
    const asked = [];
    let agrees = false;
    rig.page.on('dialog', dialog => { asked.push(dialog.message()); return agrees ? dialog.accept() : dialog.dismiss(); });
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await reached(boardSaid(here, KEPT), 60000, 'the panel keeps the settings after four taps');
    await rig.open();
    if (await rig.waitFor('#resumeOver', 3000)) await rig.click('#resumeOver');
    await rig.click('#fleetBox > summary');
    await rig.click(row('copy'));
    const [line] = await copied();
    for (const word of here.desk.line.split(' ')) if (!` ${line} `.includes(` ${word} `)) throw new Fail(`the copied line lacks ${word}: ${line}`);
    await rig.click('#cardBack');
    if (!(await rig.visible('#expBtn'))) await rig.click('#fleetBox > summary');
    await rig.click('#expBtn');
    const list = await rig.page.evaluate(() => document.querySelector('#io').value);
    if ((await rig.page.evaluate(() => window.__ownerSaved())).length !== 1) throw new Fail('Export saved no file');
    if (JSON.parse(list).boards.length !== 1) throw new Fail(`the saved list holds ${JSON.parse(list).boards.length} boards`);
    const [mine] = JSON.parse(list).boards, others = {...mine, mac: '7c:df:a1:00:00:02', board_id: 'a-second-board', config: {...mine.config, id: 'a-second-board'}, presetLine: here.desk.line.replace(here.desk.id, 'a-second-board')};
    await rig.page.evaluate(text => { document.querySelector('#io').value = text; }, JSON.stringify({boards: [others]}));   // a list another browser saved
    await rig.click('#impBtn');
    for (const [mac, id] of [[others.mac, 'a-second-board'], [mine.mac, here.desk.id]]) {
      await rig.click(`[data-copy="${mac}"]`);
      const last = (await copied()).pop();
      if (!` ${last} `.includes(` id=${id} `)) throw new Fail(`Copy on ${id} gave another board's line: ${last}`);
      await rig.click('#cardBack');
      if (!(await rig.visible('#expBtn'))) await rig.click('#fleetBox > summary');
    }
    await rig.page.evaluate(() => { window.__ownerClipboard = navigator.clipboard.writeText; navigator.clipboard.writeText = async () => { throw new DOMException('Write permission denied.', 'NotAllowedError'); }; });
    await rig.click(row('copy'));
    await reached(() => wasTold(here, ['page.copy.fallback']), 5000, 'the page says where to copy the line by hand after the browser refused');
    await rig.page.evaluate(() => { navigator.clipboard.writeText = window.__ownerClipboard; });
    await rig.click('#cardBack');
    if (!(await rig.visible('#expBtn'))) await rig.click('#fleetBox > summary');
    if (!(await rig.page.evaluate(id => { const box = document.querySelector('#io'); return box.checkVisibility() && ` ${box.value} `.includes(` id=${id} `); }, here.desk.id))) throw new Fail('the box named for copying by hand does not hold the line');
    await rig.click(row('forget'));
    if (asked.length !== 1 || !(await rig.visible(row('forget')))) throw new Fail(`the board was forgotten though the person was ${asked.length ? 'asked and said no' : 'never asked'}`);
    agrees = true;
    await rig.click(`[data-forget="${others.mac}"]`);
    await rig.page.evaluate(text => { document.querySelector('#io').value = text; }, list);
    await rig.click(row('forget'));
    await reached(async () => !(await rig.visible(row('forget'))), 5000, 'the forgotten board leaves the list');
    await rig.click('#impBtn');
    await reached(() => rig.visible(row('forget')), 5000, 'the saved list brings the board back');
    await rig.click(row('forget'));
  },
});

// Boards the site has an image for, each given a size at an edge of what the menu offers.
const SHELF = Object.entries({dlc35010r: 3, esp32_s3_box: 4, 'waveshare-p4-7b': 5, esp32_p4_eye: 7}).map(([id, inch]) => ({...BOARDS_FIXTURE.boards.find(entry => entry.id === id), inch}));
journey({
  id: 'list-narrowed-by-size-and-chip',
  title: 'The list is narrowed by each size and each chip',
  owner: 'tries every size and every chip the two menus over the list offer',
  seen: 'each time the list holds the boards of that size or chip and no other',
  world: {boards: {cards: SHELF, lines: Object.fromEntries(SHELF.map(board => [board.id, {setup: BOTH[0].line, source: 'verified'}]))}},
  ends: {page: ['detect.open', 'cards.select'], holds: nothingWritten},
  walk: async here => {
    const {rig} = here, offeredBy = menu => rig.page.evaluate(query => [...document.querySelector(query).options].map(option => option.value).filter(Boolean), menu);
    const listed = () => rig.page.evaluate(() => [...document.querySelectorAll('[data-pick]')].filter(one => one.checkVisibility()).map(one => one.dataset.pick).sort().join(','));
    const narrowed = async (menu, choice, fits) => {
      const wanted = SHELF.filter(fits).map(board => board.id).sort().join(',');
      await rig.choose(menu, choice);
      if (!(await until(async () => (await listed()) === wanted, 5000))) throw new Fail(`for ${choice} the list holds "${await listed()}", not "${wanted}"`);
    };
    await openPage(here);
    if (await rig.visible('#pickMoreBox > summary')) await rig.click('#pickMoreBox > summary');
    if (!(await until(async () => (await listed()).split(',').length === SHELF.length, 8000))) throw new Fail(`the list holds "${await listed()}", not every board`);
    const ranges = await offeredBy('#sizeFilter'), chips = await offeredBy('#chipFilter');
    if (ranges.length < 5 || chips.length < 2) throw new Fail(`the menus offer ${ranges.length} sizes and ${chips.length} chips`);
    for (const range of ranges) { const [least, most] = range.split('-').map(Number); await narrowed('#sizeFilter', range, board => board.inch >= least && board.inch < most); }
    await rig.choose('#sizeFilter', '');
    for (const chip of chips) await narrowed('#chipFilter', chip, board => board.chip === chip);
    await rig.choose('#chipFilter', '');
  },
});

journey({
  id: 'record-copied-for-a-helper',
  title: 'The record is copied for someone who helps',
  owner: 'installs, types a Wi-Fi when asked, opens Details and copies them, then copies the complete log under Get help',
  seen: 'the clipboard holds the record that is on the screen, then the log, and neither the typed password',
  ends: {page: ['page.stored.restarted'], holds: async here => {
    const {copied} = await here.rig.page.evaluate(() => window.__ownerSeen()), [shown, log] = await here.rig.page.evaluate(() => [document.querySelector('#flashLog').textContent, document.querySelector('#ssLogText').value]);
    if (copied.length === 2 && (copied[1] !== log || copied[1].includes(here.secret))) return 'Copy under Get help put something else on the clipboard than the log on the screen';
    return copied.length !== 2 ? `Copy put ${copied.length} texts on the clipboard` : copied[0].length < 200 || copied[0].slice(0, 200) !== shown.slice(0, 200) ? 'Copy put something else on the clipboard than the record on the screen' : '';
  }},
  walk: async here => {
    here.secret = NETWORK.password;
    await pickFromList(here, here.desk.id);
    await passedTheTest(here);
    await typeAtTheStep(here);
    await reached(() => wasTold(here, ['page.stored.restarted']), 60000, 'the page says the panel took the Wi-Fi');
    await here.rig.click('#flashDetailsHead');
    await here.rig.click('#flashLogCopy');
    await here.rig.click('#ssLogCopy');
  },
});

journey({
  id: 'service-away-from-the-start',
  title: 'The board service does not answer at first',
  owner: 'opens the page while the service is down, reads why no board is listed, and presses Try again once it is back',
  seen: 'the page says the service did not answer, and installs a listed board as soon as it does',
  world: {serviceAway: true},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    await openPage(here);
    if (!(await here.rig.waitFor('#serviceRetry', 20000))) throw new Fail('the page offers no way to ask the service again');
    here.api.mode = 'ok';
    await here.rig.click('#serviceRetry');
    await pickFromList(here, here.desk.id, {opened: true});
    await passedTheTest(here);
  },
});

journey({
  id: 'not-this-candidate',
  budgetSeconds: 420,
  title: 'The detection’s first idea is the wrong board',
  owner: 'answers the pictures, then says it is not this one and asks for the next',
  seen: 'the page goes on to the next idea or says there is none, and offers the list; it installs nothing',
  ends: {page: ['cards.select'], holds: here => (settingsSent(here).length ? 'the page sent settings for a board the person had refused' : '')},
  walk: async here => {
    await startDetection(here);
    await answerPicturesUntil(here, async () => here.rig.visible('#fpUse'));
    await here.rig.click('#fpNo');
    if (!(await here.rig.waitFor('#fpPicker', 20000))) throw new Fail('the page offers no way to the list of boards');
    await here.rig.click('#fpPicker');
  },
});

// ---- the scripted device: faults no firmware can produce on demand -----------------------------

journey({
  id: 'port-lost-mid-write',
  title: 'The cable comes out while the image is being written',
  tier: 'device',
  owner: 'pulls the cable during the write, then puts it back and presses what the page offers',
  seen: 'the page says the write stopped, offers a retry, and the retry writes the whole image again',
  world: {faults: {unplugAtWrite: 2}},
  ends: THE_PANEL_KEPT_IT,
  walk: async here => {
    here.board.onUnplug = () => here.rig.page.evaluate(() => window.__ownerUnplug && window.__ownerUnplug()).catch(() => {});
    await pickFromList(here, here.desk.id);
    await reached(() => here.board.unplugged, 60000, 'the cable coming out');
    await reached(() => wasTold(here, ['flash.lost', 'flash.lost.writing', 'busy.interrupted']), 20000, 'the page says the cable came out');
    const before = here.board.written.length;
    await here.rig.replug();
    if (!(await here.rig.waitFor('#writeAgain', 20000))) throw new Fail('the page offered no second try');
    await here.rig.click('#writeAgain');
    if (await here.rig.waitFor('#flashUse', 8000)) await here.rig.click('#flashUse');
    await passedTheTest(here);
    const first = here.board.written.slice(0, before).map(part => part.address), again = here.board.written.slice(before).map(part => part.address);
    if (first.some(address => !again.includes(address))) throw new Fail(`the second try left out ${first.filter(address => !again.includes(address)).length} part(s) of the image`);
  },
});

journey({
  id: 'wrong-chip',
  title: 'The chip is not the one the picked board expects',
  tier: 'device',
  owner: 'picks a board from the list and plugs in a different chip',
  seen: 'nothing is written, the page names the chip it found and the one the board needs, and offers another board',
  world: {chip: 'ESP32-C3'},
  ends: {page: ['detect.head'], holds: nothingWritten},
  walk: async here => {
    await pickFromList(here, here.desk.id);
    await reached(() => wasTold(here, ['page.wrong.chip']), 30000, 'the page says that this is another chip');
    await here.rig.click('#wrongDetect');
  },
});

journey({
  id: 'adapter-ignores-reset',
  title: 'An adapter whose reset lines do nothing',
  tier: 'device',
  owner: 'uses a cable whose DTR and RTS reach no reset circuit, and waits for the page to tell him what to do',
  seen: 'the page asks him to press RESET by hand rather than waiting for a restart that cannot come',
  ends: {page: ['flash.declined'], holds: nothingWritten},
  walk: async here => {
    const works = here.board.signals;
    here.board.signals = async () => {};        // the adapter's lines reach nothing
    await pickFromList(here, here.desk.id);
    if (!(await here.rig.waitFor('#noBoot', 60000))) throw new Fail('the page never asked for BOOT and RESET by hand');
    await here.rig.click('#noBoot');
    here.board.signals = works;                 // plugged in again with BOOT held
    await here.rig.click('#bootDone');
    if (!(await here.rig.waitFor('#flashNot', 30000))) throw new Fail('after the board was plugged in again, the button to try again tried nothing');
    await here.rig.click('#flashNot');
  },
});

// ---- named for the tiers below, and not run here ------------------------------------------------

const QEMU_ONLY = [
  {id: 'setup-stored-and-restart', title: 'The setup line is stored in NVS and the board restarts into it',
   why: 'real NVS and a real restart; tools/owner_flows T1 covers the shape of it with the real bootloader'},
  {id: 'slot-choice-after-first-flash', title: 'The bootloader picks the probe out of the combined first flash',
   why: 'otadata and the bootloader, which the host tier models rather than runs'},
  {id: 'probation-after-the-write', title: 'The installed image confirms and leaves probation',
   why: 'OTA probation and rollback, which exist only on a real partition layout'},
];
const GLASS_ONLY = [
  {id: 'adapter-reset-kinds', title: 'Each USB-serial adapter kind resets, or is remembered as one that does not',
   why: 'the reset behaviour of a real adapter; no emulator has one'},
  {id: 'the-actual-write', title: 'The ROM loader takes the image over WebSerial',
   why: 'the ROM serial protocol, the stub upload and the baud change; QEMU does not accept a WebSerial write'},
  {id: 'touch-on-glass', title: 'The four marks are tapped by a finger on real glass',
   why: 'a real digitiser and a real finger'},
];

module.exports = {JOURNEYS, QEMU_ONLY, GLASS_ONLY};
