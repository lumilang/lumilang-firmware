#!/usr/bin/env node
// @req WEB-16
// @req WEB-32
// @req WEB-37
// @req WEB-38
// @req WEB-70
// What the one install page does with the address that opened it (an old Home Assistant link, a board page's link), the marks of a
// board nobody has run, and the setup session's form, My setups and Get help. Runs in tools/test_page.js.

'use strict';
const {loadPage, fpSession, BOARDS_FIXTURE, API} = require('./pageharness');
const {PanelSim} = require('./panelsim');

// Real turns for the fetches' promises, then the virtual clock past the search's pause.
const settle = async loaded => { for (let turn = 0; turn < 3; turn++) { await new Promise(resolve => setImmediate(resolve)); await loaded.clock.advance(300); } };
async function opened(options = {}) {
  const loaded = loadPage(Object.assign({makeSim: clock => new PanelSim(clock, {})}, options));
  await loaded.ready;
  await settle(loaded);   // the board list arrives from the service
  return loaded;
}

const PHOTO = () => new File([Buffer.from([0xff, 0xd8, 0xff, 0xe0])], 'board.jpg', {type: 'image/jpeg'});
const setupRequests = P => P.requests.filter(r => r.url.includes('/v1/setups') || r.method === 'DELETE');
const evidenceRequests = P => setupRequests(P).filter(r => r.method === 'POST' && !r.url.endsWith('/candidates'));
const supportRequests = loaded => loaded.requests.filter(request => request.url.includes('/support'));
async function openForm(extra = {}) {
  const loaded = await opened(Object.assign({service: fpSession.service()}, extra));
  loaded.$('ssDetails').open = true;
  loaded.$('ssDetails').ontoggle();
  await settle(loaded);
  return loaded;
}

// An install link as a released Home Assistant integration (0.3.0) makes one: base64url JSON with a broker login and a claim.
const LINK_SECRETS = ['minted-by-ha-3', 'q8Jd0-4a_Xw2mLp7VbN3sQ', 'dfp_0123456789abcdef'];
const LINK = '#t=' + Buffer.from(JSON.stringify({v: 1, exp: 4102444800, id: LINK_SECRETS[2], name: 'Kitchen panel', board: 'dlc35010r', design: 'Kitchen',
  claim: LINK_SECRETS[1], mqtt: {uri: 'mqtt://192.0.2.10:1883', id: LINK_SECRETS[2], pass: LINK_SECRETS[0], cn: null}})).toString('base64url');
const DROPS_FRAGMENT = 'const dropFragment = () => { if (';
// Everything the page wrote, kept, sent or can put in a report.
const everything = loaded => JSON.stringify([[...loaded.store.values()], [...loaded.session.values()], loaded.consoleLines, loaded.sim.sent, loaded.document.body.innerHTML,
  loaded.requests.concat(loaded.boardRequests).map(request => [request.url || request, request.headers, String(request.body)]), loaded.copied(), loaded.$('flashLog').textContent]);
const carried = loaded => LINK_SECRETS.concat(LINK.slice(3)).filter(secret => (everything(loaded) + loaded.location.hash).includes(secret));

async function addressScenarios({check, scenario}) {
  await scenario('an install link of a released Home Assistant opens the same page, its login dropped unread from the address (WEB-16)', async function oldLink() {
    const loaded = await opened({hash: LINK, search: '?from=ha', service: fpSession.service()});
    check(loaded.location.hash === '' && loaded.win.url === '/cvsfl/index.html?from=ha', 'the fragment is gone, the rest of the address stays: ' + loaded.win.url);
    check(loaded.$('cards').dataset.card === 'select' && loaded.$('boardList').querySelectorAll('[data-pick]').length > 0, 'the board list is on screen');
    check(/Home Assistant adds the panel by its code/.test(loaded.$('pickNeeds').textContent), 'with how the panel joins: ' + loaded.$('pickNeeds').textContent);
    loaded.$('boardList').querySelectorAll('[data-pick]')[0].click();
    await loaded.install('new');
    await settle(loaded);
    check(loaded.writes.length > 0, 'and a board installs from it');
    check(!carried(loaded).length, 'nothing of the link is kept, sent or logged: ' + carried(loaded));
    loaded.location.hash = LINK;
    loaded.win.fire('hashchange');
    check(loaded.location.hash === '', 'a link pasted into the open page is dropped as well');
    const kept = await opened({hash: LINK, mutate: [[DROPS_FRAGMENT, DROPS_FRAGMENT + 'false && ']]});
    check(carried(kept).length > 0, 'mutation: a page that keeps the fragment is caught');
  });
  await scenario('the Detect link\u2019s own fragment still opens detection (WEB-35)', async function detectLink() {
    const loaded = await opened({hash: '#identify'});
    check(loaded.$('cards').dataset.card === 'detect' && loaded.location.hash === '#identify', loaded.$('cards').dataset.card);
    const mixed = await opened({hash: '#identify&' + LINK.slice(1), service: fpSession.service()});
    check(mixed.location.hash === '' && !carried(mixed).length, 'a login behind that fragment is dropped with it: ' + mixed.location.hash);
  });
  await scenario('?board= opens that board\u2019s card, an unknown id leaves the list, and neither installs by itself (WEB-38)', async function linkedBoard() {
    const loaded = await opened({search: '?board=dlc35010r'});
    check(loaded.$('cards').dataset.card === 'board' && loaded.$('cardHead').textContent.includes('CrowPanel ESP32 Terminal 3.5'), 'its card: ' + loaded.$('cardHead').innerHTML);
    check(!loaded.writes.length, 'nothing is written');
    const unknown = await opened({search: '?board=no-such-board'});
    check(unknown.$('cards').dataset.card === 'select', 'an unknown board: the list');
    const slow = async mutate => {
      const page = loadPage({makeSim: clock => new PanelSim(clock, {}), search: '?board=dlc35010r', mutate, boards: {state: {delay: 5000}}});
      await page.ready;
      await page.clock.advance(100);
      page.$('detectOpen').click();
      await page.clock.advance(6000);
      await settle(page);
      return page.$('cards').dataset.card;
    };
    const opens = await slow();
    check(opens === 'detect', 'what the person opened meanwhile stays: ' + opens);
    check(await slow([["linkedBoard && !S.shown && S.view === 'plan' && cards.shown === 'select'", 'linkedBoard']]) === 'board', 'mutation: without the look the linked card covers it');
  });
}

const WITH_CLASS = {builds: ['probe-esp32.bin', 'probe-esp32s3.bin', 'panel-esp32s3.bin', 'panel-ota-esp32s3.bin', {name: 'panel-esp32s3-4mb'}]};
const WITH_EXPERIMENTAL = {builds: WITH_CLASS.builds.concat([{name: 'panel-esp32s3-exp'}, {name: 'panel-esp32s3-4mb-exp'}])};
const UNTRIED_WORDS = {en: /Experimental: not yet run on a real board by us/, de: /von uns noch auf keiner echten Platine ausprobiert/};
async function boardMarkScenarios({check, scenario}) {
  await scenario('a board whose driver we have not run says so on its card, in English and German (HW-274)', async function untriedDriver() {
    const pick = BOARDS_FIXTURE.boards.find(card => card.id === 'dlc35010r');
    for (const lang of ['en', 'de']) {
      const facts = {drivers: ['SSD1677'], comparedWith: 3, lookFor: {en: 'the seam', de: 'die Naht'}, unlikely: {en: 'It will hardly work.', de: 'Das klappt kaum.'}};
      const loaded = await opened({lang, search: '?board=' + pick.id, mutate: [['(D.untried || {})[b.id]', '(' + JSON.stringify({[pick.id]: facts}) + ')[b.id]']]});
      const notice = loaded.$('boardNote').innerHTML, more = loaded.$('boardMore').textContent;
      check(UNTRIED_WORDS[lang].test(notice) && notice.includes('3') && notice.includes(facts.unlikely[lang]), lang + ': the callout: ' + notice);
      check(more.includes('SSD1677') && more.includes(facts.lookFor[lang]), lang + ': the driver and what to look for: ' + more);
    }
    const built = await opened(WITH_EXPERIMENTAL), untried = built.win.FLEET.untried;
    check(Object.values(untried).some(entry => entry.drivers.includes('SSD1677')) && Object.keys(untried).every(id => built.win.FLEET.installable.includes(id)),
          'the page as built names the SSD1677 boards, each with an image: ' + Object.keys(untried));
    const plain = await opened({search: '?board=' + pick.id});
    check(!UNTRIED_WORDS.en.test(plain.$('boardNote').innerHTML), 'a board with a proven driver says nothing');
  });
  await scenario('a board offered an image built for less flash than it has, or for a flash nobody stated, says so (HW-54)', async function smallerImage() {
    const loaded = await opened(WITH_CLASS), notes = loaded.win.FLEET.flashNote || {}, id = Object.keys(notes).find(board => BOARDS_FIXTURE.boards.some(card => card.id === board && card.status === 'ready'));
    check(!!id, 'the page carries a note for a board it offers: ' + Object.keys(notes).length);
    const noted = await opened(Object.assign({search: '?board=' + id}, WITH_CLASS));
    check(noted.$('boardMore').textContent.includes(notes[id]), id + ': ' + noted.$('boardMore').textContent);
  });
}

async function sessionScenarios({check, scenario}) {
  await scenario('the session form: nothing is sent until asked, the consent text is the API\'s, photos go only when it is ticked and name its version (WEB-32)', async function photoConsent() {
    const loaded = await opened({service: fpSession.service()});
    check(setupRequests(loaded).length === 0, 'closed, the form asks nothing');
    loaded.$('ssDetails').open = true;
    loaded.$('ssDetails').ontoggle();
    await settle(loaded);
    const form = loaded.$('ssEvidence').innerHTML;
    check(form.includes('I confirm the photo shows only the board.') && form.includes('Photos are kept and used to identify boards.') &&
          form.includes('id="ssConsent"') && !/ssConsent"[^>]*checked/.test(form), 'the API\'s consent text and notice, box unticked: ' + form.slice(form.indexOf('ssNotice') - 20, form.indexOf('ssNotice') + 300));
    check(setupRequests(loaded).map(r => r.method + ' ' + r.url.slice(API.length)).join() === 'GET /v1/setups/consent', 'only the consent text was fetched');
    loaded.$('ssPhotos').files = [PHOTO()];
    loaded.$('ssPhotos').onchange();
    check(loaded.$('ssUpload').disabled === true, 'a photo chosen, the box unticked: upload stays off');
    loaded.$('ssUpload').onclick();
    await settle(loaded);
    check(!setupRequests(loaded).some(r => r.method === 'POST'), 'and a forced click sends nothing');
    loaded.$('ssConsent').checked = true;
    loaded.$('ssConsent').onchange();
    check(loaded.$('ssUpload').disabled === false, 'ticked, upload turns on');
    loaded.$('ssUpload').onclick();
    await settle(loaded);
    const posts = setupRequests(loaded).filter(r => r.method === 'POST');
    check(posts.map(r => r.url.slice(API.length)).join() === '/v1/setups,/v1/setups/t1/evidence', 'a session opens, then the photos join it: ' + posts.map(r => r.url));
    const upload = posts[1] || {};
    check(upload.body instanceof FormData && upload.body.get('consent') === 'photo-consent-1' && upload.body.getAll('photo').length === 1 &&
          upload.headers.authorization === 'Bearer k-t1', 'multipart with the consent version and the session key');
    check((upload.headers || {})['content-type'] === undefined && posts.every(r => r.credentials === 'omit'), 'no cookies, and the browser sets the multipart type');
    check(loaded.$('ssMine').innerHTML.includes('1 photo') === false && loaded.$('ssMine').innerHTML.includes('data-forget="all:0"'), 'the session just opened is in My setups without a reload: ' + loaded.$('ssMine').innerHTML.slice(0, 160));
    const shown = loaded.$('ssLive').innerHTML;
    check(shown.includes('<svg') && shown.includes('https://api.test/u/u1') && shown.includes('1 photo(s) in this setup'), 'the phone QR and the received photo: ' + shown.slice(-300));
    const kept = JSON.parse(loaded.store.get('df.identify'));
    check(kept.length === 1 && kept[0].id === 't1' && kept[0].key === 'k-t1' && kept[0].token === 'd-t1' && kept[0].photos.length === 1,
          'id, key and the delete-only token are kept for My setups: ' + JSON.stringify(kept).slice(0, 160));
    loaded.$('ssLink').onclick();
    await settle(loaded);
    check(loaded.$('ssLive').innerHTML.includes('/u/u2'), 'a new link renews the QR');
  });
  await scenario('the session form: a guess, a shop link and a pasted title open the session with them, and a blocked shop page asks for the title (WEB-32)', async function wordsOpenSession() {
    const loaded = await openForm({service: fpSession.service({urlStatus: 'blocked'})});
    loaded.$('ssGuess').value = 'Guition ESP32-4848S040';
    loaded.$('ssUrl').value = 'https://shop.example/item/1';
    loaded.$('ssListing').value = '  4.0 inch IPS 480x480  ';
    loaded.$('ssSend').onclick();
    await settle(loaded);
    const open = evidenceRequests(loaded);
    const body = JSON.parse((open[0] || {body: '{}'}).body);
    check(open.length === 1 && JSON.stringify(body.hints) === '{"text":"4.0 inch IPS 480x480","url":"https://shop.example/item/1"}' && body.claimed_board === 'Guition ESP32-4848S040' &&
          body.client.kind === 'page' && body.share === true, 'one request opens the session with all three: ' + (open[0] || {}).body);
    loaded.$('ssUrl').value = 'https://shop.example/item/2';
    loaded.$('ssSend').onclick();
    await settle(loaded);
    const more = evidenceRequests(loaded).slice(1);
    check(more.length === 1 && more[0].url === API + '/v1/setups/t1/evidence' && JSON.parse(more[0].body).url === 'https://shop.example/item/2', 'later ones are evidence of the same session');
    const blocked = await openForm({service: fpSession.service({urlStatus: 'blocked'})});
    blocked.$('ssUrl').value = 'https://shop.example/x';
    blocked.$('ssSend').onclick();
    await settle(blocked);
    blocked.$('ssUrl').value = 'https://shop.example/y';
    blocked.$('ssSend').onclick();
    await settle(blocked);
    check(blocked.$('ssTextOut').textContent.includes('paste its title'), 'blocked: ' + blocked.$('ssTextOut').textContent);
    const ticked = await openForm({service: fpSession.service({refuseSetups: 429})});
    ticked.$('ssGuess').value = 'x';
    ticked.$('ssSend').onclick();
    await settle(ticked);
    check(/busy/.test(ticked.$('ssSaid').textContent + ticked.$('ssTextOut').textContent) && !ticked.store.get('df.identify'), 'a busy service is said and nothing is kept');
    const shut = await openForm({service: null});
    shut.$('ssGuess').value = 'x';
    shut.$('ssSend').onclick();
    await settle(shut);
    check(/did not answer/.test(shut.$('ssSaid').textContent + shut.$('ssTextOut').textContent), 'no service: said, not silent');
  });
  await scenario('the phone link is renewed by itself shortly before it expires, and a refusal stops the renewing (WEB-32)', async function phoneLinkRenewed() {
    const loaded = await openForm({service: fpSession.service({expires: '2026-01-01T00:05:00Z'})});
    loaded.$('ssGuess').value = 'x';
    loaded.$('ssSend').onclick();
    await settle(loaded);
    const links = () => setupRequests(loaded).filter(request => request.url.endsWith('/upload')).length;
    check(links() === 0 && loaded.$('ssLive').innerHTML.includes('/u/u1'), 'a fresh link is left alone');
    await loaded.clock.advance(60000);
    check(links() === 0, 'and not renewed a minute in');
    await loaded.clock.advance(240000);
    await settle(loaded);
    check(links() === 1 && loaded.$('ssLive').innerHTML.includes('/u/u2'), 'renewed before it ran out, the code on screen is the new one: ' + links());
    await loaded.clock.advance(3600000);
    check(links() === 1, 'the new link is good for a long time: no renewing again');
  });
}

async function heldSetupScenarios({check, scenario}) {
  await scenario('My setups lists what this browser holds and deletes photos or everything by key, else by the delete-only token, and keeps what was not confirmed (WEB-32)', async function mySetupsDeleted() {
    const seed = {'df.identify': [{id: 'a1', key: 'k-a1', token: 'd-a1', at: '2026-10-13T10:00:00Z', guess: 'M5Dial', photos: [{sha256: 'aa'.repeat(32), thumb: null}]},
                                   {id: 'b2', token: 'd-b2', at: '2026-10-12T10:00:00Z', photos: []}]};
    const loaded = await opened({service: fpSession.service(), seedStore: seed});
    check(loaded.$('ssMine').innerHTML.includes('M5Dial') && loaded.$('ssMine').innerHTML.includes('2026-10-12') && loaded.$('ssMine').innerHTML.includes('Delete everything'), 'both listed');
    loaded.$('ssMine').querySelectorAll('[data-forget]')[0].onclick();
    await settle(loaded);
    let del = loaded.requests.filter(r => r.method === 'DELETE');
    check(del.length === 1 && del[0].url === API + '/v1/setups/a1/photos' && del[0].headers.authorization === 'Bearer k-a1', 'photos: by the session key: ' + del.map(r => r.url));
    check(JSON.parse(loaded.store.get('df.identify'))[0].photos.length === 0, 'and gone from the list');
    loaded.$('ssMine').querySelectorAll('[data-forget]')[3].onclick();
    await settle(loaded);
    del = loaded.requests.filter(r => r.method === 'DELETE');
    check(del[1].url === API + '/v1/setups/b2' && del[1].headers.authorization === 'Bearer d-b2', 'everything: with only the delete token, that is what is used');
    check(JSON.parse(loaded.store.get('df.identify')).map(e => e.id).join() === 'a1', 'the deleted setup leaves the list');
    const failing = await opened({service: fpSession.service({deleteFails: true}), seedStore: seed});
    failing.$('ssMine').querySelectorAll('[data-forget]')[1].onclick();
    await settle(failing);
    check(JSON.parse(failing.store.get('df.identify')).length === 2 && JSON.parse(failing.store.get('df.identify'))[0].del === true &&
          /did not confirm/.test(failing.$('ssMineOut').textContent), 'a deletion the service did not take is said and kept to retry');
    const again = await opened({env: {DF_SETUP_API: API}, service: fpSession.service(), seedStore: {'df.identify': JSON.parse(failing.store.get('df.identify'))}});
    await settle(again);
    const retried = again.requests.filter(r => r.method === 'DELETE').map(r => r.url.slice(API.length) + ' ' + r.headers.authorization);
    check(retried.join() === '/v1/setups/a1 Bearer k-a1' && JSON.parse(again.store.get('df.identify')).length === 1, 'and tried again once when the page opens: ' + retried);
    check(!again.$('ssMine').innerHTML.includes('M5Dial'), 'then it leaves the list on screen');
    const tokenOnly = await opened({service: fpSession.service(), seedStore: {'df.identify': [Object.assign({del: true}, seed['df.identify'][1])]}});
    check(tokenOnly.requests.some(r => r.method === 'DELETE' && r.url === API + '/v1/setups/b2' && r.headers.authorization === 'Bearer d-b2') &&
          JSON.parse(tokenOnly.store.get('df.identify') || '[]').length === 0, 'a setup held by its delete-only token is retried with that token');
    const both = await opened({env: {DF_SETUP_API: API}, service: fpSession.service(), seedStore: {'df.identify': [Object.assign({}, seed['df.identify'][0], {del: true, unshared: true}), {id: 'u1', key: 'k-u1', at: '2026-10-13T10:00:00Z', unshared: true}]}});
    const once = both.requests.filter(request => request.method === 'DELETE').map(request => request.url.split('/').pop()).sort().join();
    check(once === 'a1,u1', 'a record that is both owed a delete and unshared is deleted once, beside another unshared one: ' + once);
  });
  await scenario('Get help from My setups: consent first, only ticked photos, the post copied with the forum linked, then notes and closing (WEB-37)', async function helpFromMySetups() {
    const photos = [{sha256: 'aa'.repeat(32), thumb: null}, {sha256: 'bb'.repeat(32), thumb: null}];
    const seed = {'df.identify': [{id: 'a1', key: 'k-a1', token: 'd-a1', at: '2026-10-13T10:00:00Z', guess: 'M5Dial', photos},
                                   {id: 'b2', token: 'd-b2', at: '2026-10-12T10:00:00Z', photos: []}]};
    const loaded = await opened({service: fpSession.service(), seedStore: seed});
    const buttons = loaded.$('ssMine').querySelectorAll('[data-help]');
    check(buttons.length === 2 && /data-help="1" disabled/.test(loaded.$('ssMine').innerHTML), 'a setup held only by its delete token cannot publish');
    buttons[0].onclick();
    await settle(loaded);
    const view = supportRequests(loaded)[0] || {};
    check(view.method === 'GET' && view.url === API + '/v1/setups/a1/support' && view.headers.authorization === 'Bearer k-a1', 'the link\'s state, by the session key');
    check(!loaded.$('ssHelpConsent').checked && loaded.$('ssHelpMake').disabled && loaded.$('ssHelp').querySelectorAll('[data-photo]').length === 2 &&
          [...loaded.$('ssHelp').querySelectorAll('[data-photo]')].every(box => !box.checked), 'consent and both photos start unticked');
    loaded.$('ssHelpMake').onclick();
    await settle(loaded);
    check(!supportRequests(loaded).some(request => request.method === 'POST'), 'a forced click without the consent publishes nothing');
    loaded.$('ssHelp').querySelectorAll('[data-photo]')[1].checked = true;
    loaded.$('ssHelpConsent').checked = true;
    loaded.$('ssHelpConsent').onchange();
    loaded.$('ssHelpMake').onclick();
    await settle(loaded);
    const made = supportRequests(loaded).find(request => request.method === 'POST');
    check(made && JSON.stringify(JSON.parse(made.body)) === JSON.stringify({consent: 'support-consent-1', photos: ['bb'.repeat(32)]}) && made.headers.authorization === 'Bearer k-a1',
          'the consent version and only the ticked photo: ' + (made && made.body));
    check(JSON.parse(loaded.store.get('df.identify'))[0].support.code === 'c1', 'the code is kept beside the key');
    const help = loaded.$('ssHelp').innerHTML;
    check(help.includes('id="ssHelpLink" href="https://api.test/s/c1"') && loaded.$('ssHelpPost').value.startsWith('LumiLang setup: Guition') &&
          help.includes('id="ssHelpForum" href="https://community.home-assistant.io/c/third-party/15"'), 'the link, the ready post and the forum category');
    loaded.$('ssHelpCopy').onclick();
    await settle(loaded);
    check(loaded.copied().length === 1 && loaded.copied()[0] === loaded.$('ssHelpPost').value && /Copied/.test(loaded.$('ssHelpCopied').textContent), 'one click copies the whole post');
    loaded.$('ssHelpNote').value = 'The backlight flickers.';
    loaded.$('ssHelpAddNote').onclick();
    await settle(loaded);
    const note = supportRequests(loaded).find(request => request.url.endsWith('/support/notes'));
    check(note && JSON.parse(note.body).note === 'The backlight flickers.', 'a note goes to the support page');
    loaded.$('ssHelpAddImages').onclick();
    await settle(loaded);
    check(!supportRequests(loaded).some(request => request.url.endsWith('/support/images')), 'no image without one chosen and the box ticked');
    loaded.$('ssHelpClose').onclick();
    await settle(loaded);
    check(supportRequests(loaded).some(request => request.method === 'DELETE' && request.url === API + '/v1/setups/a1/support') && !JSON.parse(loaded.store.get('df.identify'))[0].support,
          'closing deletes it at the service and forgets the code');
  });
  await scenario('an expired support link reads as expired in My setups and offers a new one (WEB-37)', async function expiredSupportLink() {
    const seed = {'df.identify': [{id: 'a1', key: 'k-a1', at: '2025-12-01T10:00:00Z', photos: [], support: {code: 'old', url: 'https://api.test/s/old', expires: '2025-12-15T00:00:00Z'}}]};
    const loaded = await opened({service: fpSession.service(), seedStore: seed});
    check(/support link expired 2025-12-15/.test(loaded.$('ssMine').innerHTML) && /data-help="0">Get help</.test(loaded.$('ssMine').innerHTML), loaded.$('ssMine').innerHTML.slice(0, 300));
  });
  await scenario('My setups asks each support request\'s state when the page opens: recorded, answered, or now supported with a link to set it up; deleting forgets it (WEB-70)', async function requestStates() {
    const request = over => Object.assign({created: '2026-10-16T10:00:00Z', answered: null, email: true, supported: null}, over);
    const held = id => ({id, key: 'k-' + id, token: 'd-' + id, at: '2026-10-16T10:00:00Z', photos: [], request: request()});
    const seed = {'df.identify': [held('a1'), held('b2'), held('c3'), {id: 'd4', key: 'k-d4', at: '2026-10-16T10:00:00Z', photos: []}]};
    const requests = {a1: request(), b2: request({answered: '2026-10-20T09:00:00Z', email: false}), c3: request({supported: {board: 'dlc35010r', name: 'DLC35010R', how: 'catalogue'}})};
    const loaded = await opened({service: fpSession.service({requests}), seedStore: seed});
    await settle(loaded);
    const asks = loaded.requests.filter(sentRequest => sentRequest.url.endsWith('/support-request'));
    check(asks.length === 3 && asks.every(sentRequest => sentRequest.method === 'GET' && sentRequest.headers.authorization === 'Bearer k-' + sentRequest.url.split('/')[5]),
          'one keyed read per held request, none for a setup without one: ' + asks.map(sentRequest => sentRequest.url));
    const mine = loaded.$('ssMine').innerHTML;
    check(mine.includes('data-request="open"') && mine.includes('data-request="answered"') && mine.includes('now supported: DLC35010R') && mine.includes('href="?board=dlc35010r"'),
          'the three states: ' + mine);
    [...loaded.$('ssMine').querySelectorAll('[data-forget]')].find(button => button.dataset.forget === 'all:2').onclick();
    await settle(loaded);
    check(loaded.requests.some(sentRequest => sentRequest.method === 'DELETE' && sentRequest.url === API + '/v1/setups/c3') && !JSON.parse(loaded.store.get('df.identify')).some(entry => entry.id === 'c3'),
          'deleting the setup forgets the request and its address with it');
  });
}

module.exports = async function sessionAndAddressScenarios(tools) {
  await addressScenarios(tools);
  await boardMarkScenarios(tools);
  await sessionScenarios(tools);
  await heldSetupScenarios(tools);
};
