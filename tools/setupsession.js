// @req WEB-32
// @req WEB-37
// @req WEB-70
// The setup session as the person sees it, inlined into the install page: what they
// know about the board (a guess, a shop link or pasted title, photos with consent, a QR for the phone) goes into one session
// of the board service, and "My setups" lists the sessions this browser holds, each deletable with the key or the delete-only
// token kept in local storage (`df.identify`), "Get help": a two-week support link to post in the Home Assistant community, with its
// own consent and only the photos ticked, and a support request for a board setup cannot recognise yet, with its state on a later visit.
// The board service is the only place anything is decided or stored.

// The sessions this browser holds (`df.identify`), and which one this tab is working on (`df.current`).
function setupStore(env) {
  const KEY = 'df.identify', CURRENT = 'df.current';
  const read = () => { try { const v = JSON.parse(env.store.getItem(KEY) || '[]'); return Array.isArray(v) ? v : []; } catch (e) { return []; } };
  const mine = id => read().find(entry => entry.id === id) || null;
  function update(id, change) {
    const list = read(), at = list.findIndex(entry => entry.id === id);
    if (at < 0) return;
    if (change === null) list.splice(at, 1); else list[at] = Object.assign({}, list[at], change);
    try { env.store.setItem(KEY, JSON.stringify(list)); } catch (e) { /* the service still has it */ }
  }
  function add(entry, aside) {   // `aside`: held, but not what this tab works on
    try { env.store.setItem(KEY, JSON.stringify(read().concat([entry]))); if (!aside) env.session.setItem(CURRENT, entry.id); } catch (e) { /* the list may be full */ }
  }
  function current() {
    let id = null;
    try { id = env.session.getItem(CURRENT); } catch (e) { return null; }
    const entry = id && mine(id);
    return entry && !entry.del ? entry : null;
  }
  function leave(id) {
    try { if (env.session.getItem(CURRENT) === id) env.session.removeItem(CURRENT); } catch (e) { /* none */ }
  }
  return {read, mine, update, add, current, leave};
}

// A 64 px square of the photo, kept only in this browser for "My setups"; null where the browser cannot draw it.
async function setupThumbnail(file) {
  try {
    const bitmap = await createImageBitmap(file), canvas = document.createElement('canvas');
    canvas.width = canvas.height = 64;
    const side = Math.min(bitmap.width, bitmap.height);
    canvas.getContext('2d').drawImage(bitmap, (bitmap.width - side) / 2, (bitmap.height - side) / 2, side, side, 0, 0, 64, 64);
    return canvas.toDataURL('image/jpeg', 0.6);
  } catch (e) { return null; }
}

// The board service, as this form uses it: the answer, or null (said and counted); a refusal is {rejected: status}.
function setupCalls(env, state, t) {
  async function call(method, path, body, bearer) {
    if (!env.api()) { state.said = t('ss.noapi'); return null; }
    const multipart = body instanceof env.FormData;
    try {
      return await env.within((async () => {
        const response = await env.fetch(env.api() + path, {method, credentials: 'omit', mode: 'cors',
          headers: Object.assign(body && !multipart ? {'content-type': 'application/json'} : {}, bearer ? {authorization: 'Bearer ' + bearer} : {}),
          body: body && !multipart ? JSON.stringify(body) : body});
        if (response.status === 204) return {};
        const answer = await response.json().catch(() => ({}));
        if (response.status === 429) { state.said = t('ss.busy'); return null; }
        return response.ok ? answer : {rejected: response.status, body: answer};
      })(), multipart ? 'upload' : 'service');
    } catch (error) {
      state.failures++;
      state.said = error && error.timedOut ? t('ss.late', {seconds: error.seconds, n: state.failures}) : t('ss.down', {why: (error && error.message) || 'offline', n: state.failures});
      return null;
    }
  }
  // The answer when the service took it; null, with what was said, when it did not.
  async function taken(method, path, body, bearer) {
    const answer = await call(method, path, body, bearer);
    if (answer && answer.rejected) state.said = t('ss.refused', {status: answer.rejected});
    return answer && !answer.rejected ? answer : null;
  }
  return {call, taken};
}

function setupSessionBody(env, first) {
  const body = {client: {kind: 'page', version: env.page}, share: !env.shareOff()};
  if (first && first.claimed_board) body.claimed_board = first.claimed_board;
  if (first && (first.listing || first.url)) body.hints = {};
  if (first && first.listing) body.hints.text = first.listing;
  if (first && first.url) body.hints.url = first.url;
  return body;
}

const RENEW_EARLY_MS = 30000;

function makeSetupSession(env) {
  const t = (key, params) => String((env.strings[env.lang] || {})[key] || env.strings.en[key] || key)
    .replace(new RegExp('\\{(\\w+)\\}', 'g'), (whole, name) => (params && name in params ? params[name] : whole));
  const S = {consent: null, upload: null, failures: 0, said: '', redraw: null, renew: null};   // namecheck: ok this line only drops fields
  const store = setupStore(env), {call, taken} = setupCalls(env, S, t);
  const at = entry => '/v1/setups/' + encodeURIComponent(entry.id);

  async function loadConsent() {
    if (S.consent) return S.consent;
    const answer = await taken('GET', '/v1/setups/consent');
    if (answer && answer.version) S.consent = {version: answer.version, text: answer.text, notice: answer.notice};
    return S.consent;
  }

  async function create(first, aside) {
    const answer = await taken('POST', '/v1/setups', setupSessionBody(env, first));
    if (!answer || !answer.session || !answer.session.id) return null;
    const entry = {id: answer.session.id, key: answer.session.key, token: answer.session.delete_token || null,
      at: new Date(env.now()).toISOString(), guess: (first && first.claimed_board) || null, photos: []};
    store.add(entry, aside);
    return {answer, entry};
  }
  // One session per page view: the first thing the person gives opens it.
  async function open(first) {
    const had = givenTo();
    if (had) return had;
    const {answer, entry} = await create(first) || {};
    if (!entry) return null;
    S.upload = answer.upload || null;
    keepLink();
    if (answer.consent && answer.consent.version) S.consent = {version: answer.consent.version, text: answer.consent.text, notice: answer.consent.notice};
    S.first = answer.evidence || null;
    return entry;
  }

  // The text evidence: a guess, a shop link, a pasted title or specification.
  async function addText(fields) {
    const clean = Object.fromEntries(Object.entries(fields).filter(([, v]) => typeof v === 'string' && v.trim()).map(([k, v]) => [k, v.trim()]));
    if (!Object.keys(clean).length) return null;
    const had = givenTo(), entry = await open(clean);
    if (!entry) return null;
    let answer = S.first || {};
    if (had) {
      answer = await taken('POST', at(entry) + '/evidence', clean, entry.key);
      if (!answer) return null;
      if (clean.claimed_board) store.update(entry.id, {guess: clean.claimed_board});
    }
    return answer;
  }

  // The phone link expires (`upload.expires`): a new one is asked for just before, so the code on screen works; a refusal stops it.
  function keepLink() {
    env.clearTimeout(S.renew);
    const wait = S.upload ? Date.parse(S.upload.expires) - env.now() - RENEW_EARLY_MS : NaN;
    if (!(wait > 0)) return;
    S.renew = env.setTimeout(async () => { if (await newLink() && S.redraw) S.redraw(); }, wait);
  }

  // Photos: only with the consent box ticked, and the upload names the text's version.
  async function addPhotos(files, ticked) {
    const consent = await loadConsent();
    if (!ticked || !consent || !files.length) return null;
    const entry = await open();
    if (!entry) return null;
    const form = new env.FormData();
    form.append('consent', consent.version);
    files.slice(0, 4).forEach(file => form.append('photo', file));
    const answer = await taken('POST', at(entry) + '/evidence', form, entry.key);
    if (!answer) return null;
    const kept = [];
    for (let i = 0; i < (answer.photos || []).length; i++) {
      kept.push({sha256: answer.photos[i].sha256, thumb: files[i] ? await (env.thumb || setupThumbnail)(files[i]) : null});
    }
    store.update(entry.id, {photos: (store.mine(entry.id).photos || []).concat(kept)});
    return answer;
  }

  async function newLink() {
    const entry = store.current();
    const answer = entry && await taken('POST', at(entry) + '/upload', null, entry.key);
    if (!answer || !answer.upload) return null;
    S.upload = answer.upload;
    keepLink();
    return S.upload;
  }

  // Deletion: the key, else the delete-only token. A refusal keeps the entry marked, so it is tried again and never forgotten silently.
  async function remove(id, photo) {
    const entry = store.mine(id);
    if (!entry) return true;
    const path = at(entry) + (photo === undefined ? '' : '/photos' + (photo ? '/' + encodeURIComponent(photo) : ''));
    const answer = await call('DELETE', path, null, entry.key || entry.token);
    if (!answer || (answer.rejected && answer.rejected !== 404)) { store.update(id, {del: true}); return false; }
    if (photo === undefined) { store.update(id, null); store.leave(id); }
    else store.update(id, {photos: photo ? (entry.photos || []).filter(p => p.sha256 !== photo) : []});
    return true;
  }

  // --- the support link (SRV-42): the code lives only here, beside the key; the service keeps its hash ---------------------------
  const supportOf = entry => entry && entry.support && Date.parse(entry.support.expires) > env.now() ? entry.support : null;
  async function helpView(entry) {
    const live = supportOf(entry), answer = await call('GET', at(entry) + '/support' + (live ? '?code=' + encodeURIComponent(live.code) : ''), null, entry.key);
    if (answer && [401, 403, 404, 410].includes(answer.rejected)) gone.add(entry.id);
    if (answer && answer.rejected) S.said = t('ss.refused', {status: answer.rejected});
    return answer && !answer.rejected ? answer : null;
  }
  // Which hardware a session is about, as the page tells boards apart (`hardware`, WEB-115): never by a board's name, and an address is kept
  // nowhere. `bound` outlives a reload, the number does not, so a bound session is then nobody's until a board is known again.
  const about = new Map(), gone = new Set();
  function bind(id, hardware) { about.set(id, hardware); store.update(id, {bound: true}); }
  const notedFor = (entry, hardware) => about.has(entry.id) && env.hardware(about.get(entry.id)) === env.hardware(hardware);
  function isAbout(entry, hardware) {
    if (!entry.bound && !about.has(entry.id)) bind(entry.id, hardware);
    return notedFor(entry, hardware);
  }
  // The tab's own session, where what is on the port is what it is about; the first board it is used with is that one.
  function joinable(hardware) {
    const here = store.current();
    return here && isAbout(here, hardware) ? here : null;
  }
  // The session what the person gives now goes into: the tab's own, unless that is about another board than the one here, about one that has
  // left the port, or from before a reload; then the tab lets it go, so the next detection joins what was given last.
  const isElsewhere = entry => !!entry.bound && (env.boardLeft() || !notedFor(entry));
  function givenTo() {
    const here = store.current();
    if (here && isElsewhere(here)) { store.leave(here.id); return null; }
    return here;
  }
  // The session to help with: the run's own, else what the person gave in this tab, else the one help opened before; never a deleted or a lost one.
  function heldFor(hardware, run) {
    const whole = entry => entry && entry.key && !entry.del && !gone.has(entry.id);
    return [run && store.mine(run.id), joinable(hardware), store.read().find(entry => entry.help && notedFor(entry, hardware) && whole(entry))].find(whole) || null;
  }
  // A new session for one board's help, beside the tab's own.
  async function openHelp(hardware, board) {
    const {entry} = await create(board ? {claimed_board: board} : undefined, true) || {};
    if (!entry) return null;
    store.update(entry.id, {help: true});
    bind(entry.id, hardware);
    return store.mine(entry.id) || entry;
  }
  async function makeHelp(entry, consent, photos) {
    const answer = await taken('POST', at(entry) + '/support', {consent, photos}, entry.key);
    if (!answer || !answer.support) return null;
    store.update(entry.id, {support: answer.support});
    return answer;
  }
  async function helpImages(entry, consent, files) {
    const form = new env.FormData();
    form.append('consent', consent);
    files.slice(0, 4).forEach(file => form.append('photo', file));
    return taken('POST', at(entry) + '/support/images', form, entry.key);
  }
  const helpNote = (entry, note) => taken('POST', at(entry) + '/support/notes', {note}, entry.key);
  async function closeHelp(entry) {
    const answer = await call('DELETE', at(entry) + '/support', null, entry.key);
    if (answer && (!answer.rejected || answer.rejected === 404)) { store.update(entry.id, {support: null}); return true; }
    return false;
  }

  // --- the support request (SRV-70): its state is kept beside the key, so My setups shows it on a later visit -------------------
  async function requestSupport(entry, email) {
    const answer = await call('POST', at(entry) + '/support-request', email ? {email} : {}, entry.key);
    if (answer && answer.request) store.update(entry.id, {request: answer.request});
    return answer;
  }
  async function requestStates() {
    for (const entry of store.read().filter(held => held.request && held.key && !held.del)) {
      const answer = await taken('GET', at(entry) + '/support-request', null, entry.key);
      if (answer && answer.request) store.update(entry.id, {request: answer.request});
    }
  }

  const api = {open, addText, addPhotos, newLink, remove, loadConsent, t, state: S, current: store.current, mine: store.mine, read: store.read, update: store.update,
    supportOf, helpView, joinable, heldFor, isElsewhere, openHelp, isGone: entry => gone.has(entry.id), makeHelp, helpImages, helpNote, closeHelp, requestSupport, requestStates};
  return Object.assign(api, setupForms(env, api));
}

// The forms drawn from it: the evidence form, and "My setups".
function setupForms(env, ss) {
  const $ = env.$, esc = env.esc, S = ss.state, t = ss.t;
  const tx = (key, params) => esc(t(key, params));
  const current = ss.current, newLink = ss.newLink, remove = ss.remove, read = ss.read, addText = ss.addText, addPhotos = ss.addPhotos, loadConsent = ss.loadConsent;
  const helping = setupHelp(env, ss, () => renderMine());

  // --- the evidence form: the fields are drawn once, only the live part (the QR, the photos received, what was said) again ---
  function drawEvidence() {
    const box = $('ssEvidence');
    if (!box) return;
    const consent = S.consent;
    box.innerHTML = '<h3>' + tx('ss.title') + '</h3><p class="hint">' + tx('ss.intro') + '</p>' +
      '<label for="ssGuess">' + tx('ss.guess') + '</label><input id="ssGuess" autocomplete="off" placeholder="' + tx('ss.guess.ph') + '">' +
      '<label for="ssUrl">' + tx('ss.url') + '</label><input id="ssUrl" type="url" autocomplete="off" placeholder="https://">' +
      '<label for="ssListing">' + tx('ss.listing') + '</label><textarea id="ssListing" rows="3" spellcheck="false"></textarea>' +
      '<p><button class="mini" id="ssSend">' + tx('ss.send') + '</button> <span id="ssTextOut" class="hint"></span></p>' +
      '<label for="ssPhotos">' + tx('ss.photos') + '</label><input id="ssPhotos" type="file" accept="image/*" multiple>' +
      (consent ? '<p class="hint" id="ssNotice">' + esc(consent.notice) + '</p>' +
        '<label class="hint"><input type="checkbox" id="ssConsent" style="width:auto"> <span id="ssConsentText">' + esc(consent.text) + '</span></label>' +
        '<p><button class="mini" id="ssUpload" disabled>' + tx('ss.upload') + '</button> <span id="ssPhotoOut" class="hint"></span></p>'
        : '<p class="hint" id="ssNoConsent">' + tx('ss.noconsent') + '</p>') +
      '<div id="ssLive"></div>';
    wireEvidence();
    drawLive();
  }
  function drawLive() {
    const live = $('ssLive');
    if (!live) return;
    S.redraw = drawLive;
    renderMine();   // a session this call opened belongs in the list at once
    const entry = current(), up = S.upload, photos = (entry && entry.photos) || [];
    live.innerHTML = (entry && up && up.url && !ss.isElsewhere(entry) ? '<div id="ssQr"><p class="hint">' + tx('ss.qr') + '</p>' + env.qr(up.url, t('ss.qr.label')) +
        '<p class="hint"><code>' + esc(up.url) + '</code> <button class="mini" id="ssLink">' + tx('ss.newlink') + '</button></p></div>' : '') +
      '<p id="ssSaid" class="hint" role="status">' + esc(S.said) + '</p>' +
      (photos.length ? '<div id="ssReceived"><p class="hint">' + tx('ss.received', {n: photos.length}) + '</p>' +
        photos.map(p => p.thumb ? '<img alt="" width="64" height="64" src="' + esc(p.thumb) + '"> ' : '<code>' + esc(String(p.sha256).slice(0, 8)) + '</code> ').join('') + '</div>' : '');
    if ($('ssLink')) $('ssLink').onclick = async () => { await newLink(); drawLive(); };
  }
  function wireEvidence() {
    const files = () => Array.from($('ssPhotos').files || []);
    $('ssSend').onclick = async () => {
      const answer = await addText({claimed_board: $('ssGuess').value, url: $('ssUrl').value, listing: $('ssListing').value});
      const info = answer && answer.url;
      $('ssTextOut').textContent = !answer ? S.said : info ? t('ss.url.' + info.status, {title: info.title || '', why: info.why || ''}) : t('ss.added');
      drawLive();
    };
    if (!$('ssConsent')) return;
    const sync = () => { $('ssUpload').disabled = !($('ssConsent').checked && files().length); };
    $('ssConsent').onchange = sync;
    $('ssPhotos').onchange = sync;
    $('ssUpload').onclick = async () => {
      if (!$('ssConsent').checked || !files().length) return;
      $('ssUpload').disabled = true;
      const answer = await addPhotos(files(), true);
      if (answer) { $('ssPhotos').value = ''; $('ssPhotos').files = []; $('ssConsent').checked = false; $('ssPhotoOut').textContent = t('ss.uploaded', {n: (answer.photos || []).length}); }
      else sync();
      drawLive();
    };
  }
  async function renderEvidence() {
    await loadConsent();
    drawEvidence();
  }

  // --- My setups ----------------------------------------------------------------------------------------------------
  function renderMine() {
    const box = $('ssMine');
    if (!box) return;
    const list = read();
    box.innerHTML = '<h3>' + tx('ss.mine') + '</h3>' + (list.length ? list.map((entry, index) => mineRowHtml(entry, index, tx, esc, ss.supportOf(entry))).join('') : '<p class="hint">' + tx('ss.none') + '</p>') +
      '<p class="hint" id="ssMineOut"></p>';
    box.querySelectorAll('[data-help]').forEach(button => { button.onclick = () => helping.showHelp(list[Number(button.dataset.help)]); });
    box.querySelectorAll('[data-forget]').forEach(button => {
      const [what, index] = button.dataset.forget.split(':');
      button.onclick = async () => finish(await remove(list[Number(index)].id, what === 'photos' ? '' : undefined), what);
    });
  }
  function finish(done, what) {
    drawLive();
    renderMine();
    if ($('ssMineOut')) $('ssMineOut').textContent = done ? t('ss.deleted.' + what) : t('ss.delfail');
  }
  // Deletions the service did not take are tried again when the page opens.
  async function retryDeletes() {
    for (const entry of read().filter(held => held.del)) await remove(entry.id);
    renderMine();
  }
  const asking = setupRequest(env, ss, () => renderMine());

  return {renderEvidence, renderMine, retryDeletes, checkRequests: asking.checkRequests, askSupport: asking.askSupport, offerHelp: helping.offerHelp, showHelp: helping.showHelp};
}

// The support request (WEB-70): an optional address under one information line, no consent box; its state on a later visit.
function setupRequest(environment, session, renderMine) {
  const $ = environment.$, t = session.t, S = session.state;
  const tx = (key, params) => environment.esc(t(key, params));
  const serial = serialLog(environment, t);
  const saidOf = (answer, email) => {
    const refused = answer && answer.rejected;
    if (answer && answer.request) return t(email ? 'ss.request.sent.email' : 'ss.request.sent');
    if (refused === 400 || refused === 409) return t(refused === 400 ? 'ss.request.bad' : 'ss.request.exists');
    return refused ? t('ss.refused', {status: refused}) : S.said;
  };
  // For the probed session when the flow has one, else this tab's, else a new one.
  function askSupport(probed) {
    const box = $('ssHelp');
    if (!box) return;
    box.hidden = false;
    box.innerHTML = requestFormHtml(tx) + serial.html(tx);
    serial.show();
    $('ssRequestSend').onclick = async () => {
      const email = String($('ssRequestEmail').value || '').trim();
      $('ssRequestSend').disabled = true;
      const entry = (probed && probed.key ? probed : null) || await session.open();
      const answer = entry && await session.requestSupport(entry, email);
      $('ssRequestSaid').textContent = saidOf(answer, email);
      $('ssRequestSend').disabled = !!(answer && answer.request);
      renderMine();
    };
  }
  // Asked once when the page opens.
  async function checkRequests() {
    await session.requestStates();
    renderMine();
  }
  return {askSupport, checkRequests};
}
// The HTML of one My setups row, of the Get help form and of a live support link; pure, so the factories stay short.
function mineRowHtml(entry, index, tx, escapeHtml, live) {
  return '<div class="ssrow"><b>' + escapeHtml((entry.at || '').slice(0, 10)) + '</b> ' + (entry.guess ? escapeHtml(entry.guess) + ' ' : '') +
    (entry.del ? '<span class="badge">' + tx('ss.pending') + '</span> ' : '') +
    (entry.photos || []).map(photo => (photo.thumb ? '<img alt="" width="40" height="40" src="' + escapeHtml(photo.thumb) + '">' : '<code>' + escapeHtml(String(photo.sha256).slice(0, 6)) + '</code>')).join(' ') +
    ' <button class="mini" data-forget="photos:' + index + '"' + ((entry.photos || []).length ? '' : ' disabled') + '>' + tx('ss.delphotos') + '</button>' +
    ' <button class="mini" data-forget="all:' + index + '">' + tx('ss.delall') + '</button>' +
    ' <button class="mini" data-help="' + index + '"' + (entry.del || !entry.key ? ' disabled' : '') + '>' + tx(live ? 'ss.help.manage' : 'ss.help.button') + '</button>' +
    (entry.support && !live ? ' <span class="hint">' + tx('ss.help.expired', {date: String(entry.support.expires).slice(0, 10)}) + '</span>' : '') +
    requestStateHtml(entry.request, tx, escapeHtml) + '</div>';
}
function requestStateHtml(request, tx, escapeHtml) {
  if (!request) return '';
  if (request.supported) return ' <span class="badge" data-request="supported">' + tx('ss.request.supported', {name: request.supported.name}) + '</span> ' +
    '<a href="?board=' + escapeHtml(encodeURIComponent(request.supported.board)) + '">' + tx('ss.request.install') + '</a>';
  const state = request.answered ? 'answered' : 'open';
  return ' <span class="badge" data-request="' + state + '">' + tx('ss.request.' + state) + '</span>';
}
function requestFormHtml(tx) {
  return '<h3>' + tx('ss.request.title') + '</h3><p>' + tx('ss.request.intro') + '</p>' +
    '<label for="ssRequestEmail">' + tx('ss.request.email') + '</label><input id="ssRequestEmail" type="email" autocomplete="email" maxlength="254">' +
    '<p class="hint" id="ssRequestPrivacy">' + tx('ss.request.privacy') + '</p>' +
    '<p><button class="mini" id="ssRequestSend">' + tx('ss.request.send') + '</button> <span class="hint" id="ssRequestSaid" role="status"></span></p>';
}
function helpFormHtml(tx, escapeHtml, photos, consent, said) {
  return '<h3>' + tx('ss.help.title') + '</h3><p>' + tx('ss.help.intro') + '</p>' +
    (photos.length ? '<p class="hint">' + tx('ss.help.photos') + '</p>' + photos.map((photo, index) => '<label class="hint"><input type="checkbox" style="width:auto" data-photo="' + index + '"> ' +
      (photo.thumb ? '<img alt="" width="48" height="48" src="' + escapeHtml(photo.thumb) + '">' : '<code>' + escapeHtml(String(photo.sha256).slice(0, 8)) + '</code>') + '</label>').join('') : '') +
    '<p class="hint" id="ssHelpNotice">' + escapeHtml(consent.notice) + '</p>' +
    '<label class="hint"><input type="checkbox" id="ssHelpConsent" style="width:auto"> <span id="ssHelpConsentText">' + escapeHtml(consent.text) + '</span></label>' +
    '<p><button class="mini" id="ssHelpMake" disabled>' + tx('ss.help.make') + '</button> <span class="hint" id="ssHelpSaid" role="status">' + escapeHtml(said) + '</span></p>';
}
const postText = post => (post ? post.title + '\n\n' + post.body : '');
// A link the service names is followed only when it is https: another scheme could run as this page. @req SEC-30
const secureLink = (url, escapeHtml) => (String(url).startsWith('https://') ? ' href="' + escapeHtml(url) + '"' : '');
function helpLinkHtml(tx, escapeHtml, live, view, said) {
  return '<h3>' + tx('ss.help.title') + '</h3>' +
    '<p>' + tx('ss.help.link') + ' <a id="ssHelpLink"' + secureLink(live.url, escapeHtml) + ' target="_blank" rel="noopener">' + escapeHtml(live.url) + '</a></p>' +
    '<p class="hint">' + tx('ss.help.until', {date: String(live.expires).slice(0, 10)}) + '</p>' +
    '<label for="ssHelpPost">' + tx('ss.help.post') + '</label><textarea id="ssHelpPost" rows="8" readonly spellcheck="false" style="width:100%">' + escapeHtml(postText(view.post)) + '</textarea>' +
    '<p><button class="mini" id="ssHelpCopy">' + tx('ss.help.copy') + '</button> <span class="hint" id="ssHelpCopied" role="status"></span> ' +
    '<a id="ssHelpForum"' + secureLink(view.forum.url, escapeHtml) + ' target="_blank" rel="noopener">' + tx('ss.help.forum', {category: view.forum.name}) + '</a></p>' +
    '<details><summary class="hint">' + tx('ss.help.more') + '</summary>' +
    '<label for="ssHelpImages">' + tx('ss.help.images') + '</label><input id="ssHelpImages" type="file" accept="image/*" multiple>' +
    '<label class="hint"><input type="checkbox" id="ssHelpImageConsent" style="width:auto"> ' + escapeHtml(view.consent.text) + '</label>' +
    '<p><button class="mini" id="ssHelpAddImages">' + tx('ss.help.addimages') + '</button></p>' +
    '<label for="ssHelpNote">' + tx('ss.help.note') + '</label><textarea id="ssHelpNote" rows="3" maxlength="1000" style="width:100%"></textarea>' +
    '<p><button class="mini" id="ssHelpAddNote">' + tx('ss.help.addnote') + '</button></p>' +
    '<p><button class="mini" id="ssHelpClose">' + tx('ss.help.close') + '</button></p></details>' +
    '<p class="hint" id="ssHelpSaid" role="status">' + escapeHtml(said) + '</p>';
}
// The log beside a help request: the exact text, secrets replaced, to copy or save. The post goes to a public forum, so the page
// attaches it to nothing and sends it nowhere; the person does, or does not. @req WEB-37
function serialLogHtml(tx) {
  return '<div id="ssLog"><h4>' + tx('ss.log.title') + '</h4><p class="hint">' + tx('ss.log.note') + '</p>' +
    '<textarea id="ssLogText" rows="10" readonly spellcheck="false" style="width:100%"></textarea>' +
    '<p><button class="mini" id="ssLogCopy">' + tx('ss.log.copy') + '</button> <button class="mini" id="ssLogSave">' + tx('ss.log.save') + '</button> ' +
    '<span class="hint" id="ssLogSaid" role="status"></span></p></div>';
}
function serialLog(environment, t) {
  const log = environment.serialLog, $ = environment.$;
  const held = () => !!(log && log.size());
  function show() {
    if (!held()) return;
    const area = $('ssLogText');
    area.value = log.text(environment.typedSecrets ? environment.typedSecrets() : [], environment.logHead ? environment.logHead() : '');
    $('ssLogCopy').onclick = async () => {
      let done = false;
      try { await environment.clipboard.writeText(area.value); done = true; } catch (refused) { area.focus(); area.select(); }
      $('ssLogSaid').textContent = t(done ? 'ss.log.copied' : 'ss.help.copyhand');
    };
    $('ssLogSave').onclick = () => environment.save('lumilang-serial-log.txt', area.value + '\n');
  }
  return {held, show, html: tx => (held() ? serialLogHtml(tx) : '')};
}
// Get help (WEB-37): offered when setup ends and from My setups; nothing is published before the consent box is ticked.
function setupHelp(environment, session, renderMine) {
  const $ = environment.$, esc = environment.esc, S = session.state, t = session.t;
  const tx = (key, params) => esc(t(key, params));
  const help = {entry: null, view: null, said: ''}, serial = serialLog(environment, t);
  const said = text => '<h3>' + tx('ss.help.title') + '</h3><p class="hint" role="status">' + esc(text) + '</p>';

  async function copyPost() {
    const area = $('ssHelpPost');
    let done = false;
    try { await environment.clipboard.writeText(area.value); done = true; } catch (refused) {
      area.focus(); area.select();
      try { done = !!(environment.copySelection && environment.copySelection()); } catch (unsupported) { done = false; }
    }
    $('ssHelpCopied').textContent = t(done ? 'ss.help.copied' : 'ss.help.copyhand');
  }
  function drawHelp() {
    const box = $('ssHelp'), entry = help.entry, view = help.view;
    if (!box || !entry) return;
    box.hidden = false;
    const live = session.supportOf(session.mine(entry.id) || entry), consent = view && view.consent;
    if (!view) { box.innerHTML = said(S.said || t('ss.help.loading')); return; }
    if (!live) {
      const photos = (entry.photos || []);
      box.innerHTML = helpFormHtml(tx, esc, photos, consent, help.said) + serial.html(tx);
      serial.show();
      $('ssHelpConsent').checked = false;
      $('ssHelpMake').disabled = true;
      $('ssHelpConsent').onchange = () => { $('ssHelpMake').disabled = !$('ssHelpConsent').checked; };
      $('ssHelpMake').onclick = async () => {
        if (!$('ssHelpConsent').checked) return;
        $('ssHelpMake').disabled = true;
        const chosen = Array.from(box.querySelectorAll('[data-photo]')).filter(box => box.checked).map(box => photos[Number(box.dataset.photo)].sha256);
        const made = await session.makeHelp(entry, consent.version, chosen);
        help.said = made ? '' : S.said;
        if (made) help.view = Object.assign({}, view, {post: made.post, forum: made.forum, link: {expires: made.support.expires, images: chosen.length, notes: 0}});
        drawHelp();
        renderMine();
      };
      return;
    }
    box.innerHTML = helpLinkHtml(tx, esc, live, view, help.said) + serial.html(tx);
    serial.show();
    $('ssHelpPost').value = postText(view.post);
    $('ssHelpCopy').onclick = copyPost;
    $('ssHelpAddImages').onclick = async () => {
      const files = Array.from($('ssHelpImages').files || []);
      if (!$('ssHelpImageConsent').checked || !files.length) { help.said = t('ss.help.needconsent'); drawHelp(); return; }
      help.said = (await session.helpImages(entry, consent.version, files)) ? t('ss.help.added') : S.said;
      drawHelp();
    };
    $('ssHelpAddNote').onclick = async () => {
      const note = String($('ssHelpNote').value || '').trim();
      if (!note) return;
      help.said = (await session.helpNote(entry, note)) ? t('ss.help.added') : S.said;
      drawHelp();
    };
    $('ssHelpClose').onclick = async () => {
      help.said = t((await session.closeHelp(entry)) ? 'ss.help.closed' : 'ss.delfail');
      help.view = Object.assign({}, view, {link: null, post: null});
      drawHelp();
      renderMine();
    };
  }
  async function showHelp(entry) {
    help.entry = entry; help.view = null; help.said = '';
    drawHelp();
    help.view = await session.helpView(entry);
    if (!help.view) { help.said = S.said; help.view = null; $('ssHelp').innerHTML = said(S.said); return; }
    drawHelp();
  }
  // When setup ends or a write fails: a button only; pressed, the session held for this board, else one opened then that names it.
  function offerHelp(hardware, board, run) {
    const box = $('ssHelp');
    if (!box) return;
    session.joinable(hardware);   // what the person gave is about this board from now on, pressed or not
    box.hidden = false;
    box.innerHTML = '<h3>' + tx('ss.help.title') + '</h3><p>' + tx('ss.help.offer') + '</p><p><button class="mini" id="ssHelpStart">' + tx('ss.help.button') + '</button></p>' + serial.html(tx);
    serial.show();
    $('ssHelpStart').onclick = async () => {
      $('ssHelpStart').disabled = true;
      let held = session.heldFor(hardware, run);
      while (held) {   // one the service no longer has gives way to the next
        await showHelp(held);
        if (!session.isGone(held)) { renderMine(); return; }
        held = session.heldFor(hardware, run);
      }
      const entry = await session.openHelp(hardware, board);
      if (!entry) { box.innerHTML = said(S.said); return; }
      renderMine();
      showHelp(entry);
    };
  }
  return {offerHelp, showHelp};
}
if (typeof module !== 'undefined') module.exports = {makeSetupSession};
