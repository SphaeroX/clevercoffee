'use strict';
(() => {
const $ = (id) => document.getElementById(id);
const SPECIES = ['Arabica', 'Robusta', 'Mischung'];
const ROAST = ['hell', 'mittel', 'dunkel'];
// Wie recommendedTemp() im Regelkern; nach dem Speichern gilt effectiveTemp der Maschine.
const RECOMMENDED = [[95, 93, 90], [92, 90, 87], [94, 92, 89]];
// Wie goalTime() im Regelkern; nach dem Speichern gilt effectiveGoal der Maschine.
const GOAL_AT_DOUBLE = [30, 28, 26];
const goalOf = (b) => b.goal || Math.round(Math.min(40, Math.max(20, GOAL_AT_DOUBLE[b.roast] * (b.targetWeight ? b.targetWeight / b.dose : 2) / 2)));
const BUSY = ['brewing', 'flushing', 'backflush', 'autotune'];
const STALE_MS = 3000;

let state = null;
let settings = null;
let info = null;
let shots = [];
let advice = [];   // eine Mahlgrad-Empfehlung je Bohne
let stale = true;
let live = null;

// ---------- Hilfen ----------

/** Hält Zahl und Einheit zusammen. */
const nb = (s) => s.replace(/(\d) (?=(?:g|s|K|h|min|dBm|KB|°C|%|bar)(?![\wäöü]))/g, '$1\u00a0');

/** Baut Elemente; Text landet immer als Textknoten im Dokument. */
function h(tag, attrs, ...children) {
  const el = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs || {})) {
    if (v == null || v === false) continue;
    if (k.startsWith('on')) el.addEventListener(k.slice(2), v);
    else if (k in el && typeof v !== 'string') el[k] = v;
    else el.setAttribute(k, v === true ? '' : v);
  }
  el.append(...children.flat(Infinity).filter((c) => c != null && c !== false).map((c) => typeof c === 'string' ? nb(c) : c));
  return el;
}
const text = (el, v) => { v = nb(v); if (el.textContent !== v) el.textContent = v; };
const show = (el, on) => { el.hidden = !on; };
const num = (v, d = 1) => Number.isFinite(v) ? v.toLocaleString('de-DE', { minimumFractionDigits: d, maximumFractionDigits: d }) : '–';
const short = (v) => Number.isFinite(v) ? v.toLocaleString('de-DE', { maximumFractionDigits: 4, useGrouping: false }) : '';
const parse = (s) => /^\s*-?\d+([.,]\d+)?\s*$/.test(s) ? Number(s.replace(',', '.')) : NaN;
const minutes = (s) => s < 50 ? 'weniger als 1 min' : `etwa ${Math.round(s / 60)} min`;
const same = (a, b) => typeof a === 'number' && typeof b === 'number' ? Math.abs(a - b) < 1e-3 : a === b;

async function api(path, body, timeout = 8000) {
  let res;
  try {
    res = await fetch(path, {
      method: body === undefined ? 'GET' : 'POST',
      headers: body === undefined ? {} : { 'X-Silvia': '1', 'Content-Type': 'application/json' },
      body: body === undefined ? undefined : JSON.stringify(body),
      signal: AbortSignal.timeout(timeout),
      cache: 'no-store',
    });
  } catch {
    throw Object.assign(new Error('Die Maschine antwortet nicht.'), { offline: true });
  }
  const data = await res.json().catch(() => ({}));
  if (!res.ok) throw new Error(data.error || (res.status === 401 ? 'Anmeldung nötig. Bitte die Seite neu laden.' : `Fehler ${res.status}`));
  return data;
}

/** Führt eine Aktion aus; der Knopf ist solange gesperrt, Fehler erscheinen in msg. */
async function act(btn, msg, fn) {
  if (btn.getAttribute('aria-busy') === 'true') return;
  btn.setAttribute('aria-busy', 'true');
  msg.classList.remove('ok');
  text(msg, '');
  try {
    const done = await fn();
    if (typeof done === 'string') { msg.classList.add('ok'); text(msg, done); }
  } catch (e) {
    text(msg, e.message);
  } finally {
    btn.removeAttribute('aria-busy');
  }
}

/** Sendet einen Befehl und wartet, bis der gemeldete Zustand dazu passt. */
async function command(cmd, until) {
  await api('/api/cmd', { cmd });
  if (!until) return;
  const end = Date.now() + 4000;
  while (!(state && until(state))) {
    if (Date.now() > end) throw new Error('Die Maschine hat den Befehl angenommen, meldet aber keine Änderung.');
    await new Promise((r) => setTimeout(r, 100));
  }
}

function ask({ title, body, ok, danger, confirm }) {
  const dlg = $('dlg');
  return new Promise((resolve) => {
    const yes = h('button', { class: 'btn ' + (danger ? 'danger' : 'primary'), value: 'ok', disabled: !!confirm }, ok);
    dlg.replaceChildren(h('form', { method: 'dialog' },
      h('h2', { id: 'dlgT' }, title),
      ...[body].flat().map((t) => typeof t === 'string' ? h('p', null, t) : t),
      confirm && h('label', { class: 'check' }, h('input', { type: 'checkbox', onchange: (e) => { yes.disabled = !e.target.checked; } }), h('span', null, confirm)),
      h('div', { class: 'actions' }, h('button', { class: 'btn', value: '', autofocus: true }, 'Abbrechen'), yes)));
    dlg.returnValue = '';
    dlg.onclose = () => resolve(dlg.returnValue === 'ok');
    dlg.showModal();
  });
}

// ---------- Verbindung ----------

let lastMsg = 0;
let since = Date.now();
let ws = null;
let backoff = 1000;
let pollWait = 1000;
let announce = null;
let version = null;

function connect() {
  ws = new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + '/ws');
  const own = ws;
  ws.onmessage = (e) => { backoff = 1000; receive(JSON.parse(e.data)); };
  ws.onclose = () => {
    if (ws !== own) return;
    ws = null;
    setTimeout(connect, backoff * (0.8 + Math.random() * 0.4));
    backoff = Math.min(backoff * 2, 15000);
  };
}

// Ersatzweg, solange über den WebSocket nichts kommt.
async function poll() {
  if (Date.now() - lastMsg > 1200 && !document.hidden) {
    try {
      receive(await api('/api/state', undefined, 4000));
      pollWait = 1000;
    } catch {
      pollWait = Math.min(pollWait * 1.5, 8000);
    }
  }
  setTimeout(poll, pollWait);
}

function receive(s) {
  lastMsg = Date.now();
  const before = state;
  state = s;
  if (stale) {
    stale = false;
    tuneBefore = null;
    document.body.classList.remove('stale');
    refreshAll();
  } else if (s.rev !== settingsRev) loadSettings();
  if (before && before.shotSeq !== s.shotSeq) loadShots();
  chart.push(s);
  paint();
}

/** Nach jeder Verbindung. Baut die Seite nicht neu auf: Eingaben und Meldungen bleiben stehen, live() zieht die Texte nach. */
async function refreshAll() {
  chart.load();
  loadShots();
  loadSettings();
  try {
    info = await api('/api/info');
    if (version && version !== info.version && !draft.size && !invalid.size && !(beanEdit && beanEdit.dirty)) location.reload();
    version = info.version;
  } catch { return; }
  paint();
}

/** Lädt die Einstellungen, höchstens eine Anfrage zugleich. Ändert sich rev währenddessen, lädt receive() noch einmal. */
let settingsRev = null;
let loading = null;
function loadSettings() {
  return loading ??= (async () => {
    const rev = state && state.rev;
    try {
      const next = await api('/api/settings');
      settingsRev = rev;
      if (JSON.stringify(next) !== JSON.stringify(settings)) applySettings(next);
    } catch {
      settingsRev = null;
      await new Promise((r) => setTimeout(r, 2000));
    } finally { loading = null; }
  })();
}
async function loadShots() {
  try { ({ shots, advice = [] } = await api('/api/shots')); } catch { return; }
  paintLast();
  paintGrind();
  chart.draw();
  if (route[0] === 'bezuege' || (route[0] === 'bohnen' && !route[1])) renderPage();
}

function applySettings(s) {
  const old = settings;
  settings = s;
  for (const [path, v] of draft) if (same(v, read(settings, path))) draft.delete(path);
  const differs = (key) => !old || JSON.stringify(old[key]) !== JSON.stringify(s[key]);
  const beans = differs('beans') || differs('activeBean');
  if (beans) paintBeans();
  if (old && (beans || differs('grinder'))) loadShots();   // die Empfehlung haengt an Bohne und Mühle
  paintGrind();
  paintSavebar();
  // Ein Entwurf auf altem Stand könnte ein falsches Heizungssignal zurückschreiben, deshalb verfällt er.
  const hw = hwEdit && old && differs('hw');
  if (hw) {
    hwEdit = null;
    hwNote = 'Die Angaben wurden inzwischen an anderer Stelle geändert. Unten steht der neue Stand.';
  }
  if (!old || (beans && route[0] === 'bohnen' && !route[1]) || (hw && route[1] === 'hardware')) renderPage();
  else for (const f of bound) f();
  paint();
}

function watchdog() {
  const age = Date.now() - (lastMsg || since);
  if (age > STALE_MS && !stale) {
    stale = true;
    document.body.classList.add('stale');
    paint();
  }
  const el = $('offline');
  const off = !!announce || (stale && age > STALE_MS);
  show(el, off);
  el.classList.toggle('calm', !!announce);
  if (off) {
    text($('offText'), announce || (lastMsg ? 'Keine Verbindung, die Werte sind veraltet.' : 'Die Maschine ist nicht erreichbar. Neuer Versuch läuft.'));
    text($('offAge'), announce || !lastMsg ? '' : ` Seit ${age < 90000 ? `${Math.round(age / 1000)} s` : `${Math.round(age / 60000)} min`}.`);
  }
  const link = $('link');
  link.classList.toggle('live', !stale);
  text(link, stale ? 'getrennt' : 'verbunden');
}

/** Kündigt an, dass die Maschine während fn nicht antwortet; der Webserver bedient nur eine Anfrage zugleich. */
async function during(message, fn) {
  announce = message;
  watchdog();
  try { return await fn(); } finally { announce = null; watchdog(); }
}

/** Führt fn aus und wartet dann, bis die Laufzeit der Maschine zurückspringt; danach läuft after(true). Nach limit ms ohne Neustart läuft after(false). Liefert fn false, startet nichts neu. */
async function restartWith(message, fn, after, limit = Infinity) {
  const before = await api('/api/info');
  const at = Date.now();
  if (await fn() === false) return;
  during(message, async () => {
    let restarted = false;
    while (!restarted && Date.now() - at < limit) {
      await new Promise((r) => setTimeout(r, 1000));
      const now = await api('/api/info', undefined, 3000).catch(() => null);
      if (now && now.uptimeS < before.uptimeS + (Date.now() - at) / 1000 - 2) restarted = true;
    }
    refreshAll();
    if (after) await after(restarted);
  });
}

// ---------- Startseite ----------

const FAULTS = {
  sensor: ['Der Temperatursensor liefert keine Werte', 'Ohne Temperatur kann die Maschine nicht sicher heizen.', ['Stecker und Kabel des Sensors am Boiler prüfen', 'Prüfen, ob in den Einstellungen unter Hardware der richtige Sensortyp gewählt ist']],
  overtemp: ['Der Boiler war zu heiß', 'Der Sensor hat mehr als 145 °C gemessen. Die Maschine hat die Heizung abgeschaltet, kann aber nicht prüfen, ob das Relais wirklich getrennt hat.', ['Leuchtet die Heizlampe noch oder steigt die Temperatur weiter, sofort den Netzstecker ziehen: Dann ist das Heizrelais defekt', 'Sonst abkühlen lassen, der Fehler lässt sich erst danach quittieren']],
  heaterstuck: ['Sofort den Netzstecker ziehen', 'Das Heizrelais klemmt: Der Boiler wird heißer, obwohl die Heizung aus sein soll. Die Maschine kann sie nicht abschalten.', ['Jetzt den Netzstecker ziehen, der Schalter an der Maschine reicht nicht', 'Erst wieder einstecken, wenn das Heizrelais ersetzt ist']],
  noheat: ['Die Heizung wirkt nicht', 'Trotz voller Leistung ist die Temperatur nicht gestiegen.', ['Ist Wasser im Tank und der Boiler gefüllt?', 'Sitzt der Sensor fest auf dem Boiler?', 'Hat das Sicherheitsthermostat ausgelöst?', 'Lief gerade minutenlang Heißwasser? Dann ist nichts defekt: Fehler quittieren und wieder einschalten']],
  heattimeout: ['Zu lange mit voller Leistung geheizt', 'Nach 15 Minuten Volllast hat die Maschine zur Sicherheit abgeschaltet.', ['Sitzt der Sensor fest auf dem Boiler?', 'Lief längere Zeit Heißwasser?']],
};

function sentence(s) {
  const eta = s.eta > 0 ? `, noch ${minutes(s.eta)}` : '';
  if (s.phase === 'done' && ['heating', 'soaking', 'ready', 'cooldown'].includes(s.state)) return 'Fertig, Brühschalter ausschalten';
  switch (s.state) {
    case 'unconfigured': return 'Einrichtung nötig';
    case 'standby': return 'Ausgeschaltet';
    case 'heating': return 'Heizt auf' + eta;
    case 'soaking': return 'Brühgruppe wärmt durch' + eta;
    case 'ready': return 'Bereit zum Brühen';
    case 'brewing': return { preinfusion: 'Präinfusion', pause: 'Pause, der Kaffee quillt' }[s.phase] || 'Bezug läuft';
    case 'flushing': return 'Wasser läuft durch';
    case 'steam': return s.ready ? 'Dampf bereit' : 'Heizt für Dampf auf' + eta;
    case 'cooldown': return 'Zu heiß zum Brühen, kühlt ab';
    case 'backflush': return s.backflushCycle ? `Rückspülen, Durchgang ${s.backflushCycle}` : 'Rückspülen wartet auf den Brühschalter';
    case 'autotune': return s.tuneCycle ? `Autotune misst, Schwingung ${s.tuneCycle} von ${s.tuneCycles}` : 'Autotune beginnt';
    case 'fault': return FAULTS[s.fault] ? FAULTS[s.fault][0] : 'Fehler';
  }
  return s.state;
}

const activeBean = () => settings && settings.beans[settings.activeBean];

function stopRule(b) {
  const bits = [];
  if (b.targetWeight) bits.push(`stoppt bei ${short(b.targetWeight)} g`);
  if (b.target) bits.push(b.targetWeight ? `ohne Waage nach ${short(b.target)} s` : `stoppt nach ${short(b.target)} s`);
  return bits.join(', ') || 'stoppt mit dem Brühschalter';
}

function paint() {
  const s = state;
  if (!s) return;
  const off = stale;
  const brewing = s.state === 'brewing';
  const b = activeBean();
  document.body.classList.toggle('brewing', brewing);
  text($('sentence'), sentence(s));
  const hasTemp = s.fault !== 'sensor' && Number.isFinite(s.temp);
  document.title = off ? 'Silvia, getrennt' : brewing ? `${num(s.shot, 0)} s Silvia` : s.state === 'fault' ? 'Silvia, Fehler' : hasTemp ? `${num(s.temp, 0)} °C Silvia` : 'Silvia';
  paintNotice(s);
  paintAlarm(s);

  // Füllstand: 82 % der Höhe entsprechen dem Ziel.
  const vessel = $('vessel');
  const big = $('big');
  let level;
  let goal = '';
  if (brewing) {
    const byWeight = b && b.targetWeight > 0 && s.scale === 'connected';
    const waited = b ? b.preinfuse + (b.preinfuse ? b.pause : 0) : 0;
    level = byWeight ? s.shotWeight / b.targetWeight : b && b.target ? (s.shot - waited) / b.target : 0;
    goal = byWeight ? `Ziel ${num(b.targetWeight, b.targetWeight % 1 ? 1 : 0)} g in ${short(b.effectiveGoal)} s${waited ? ' Extraktion' : ''}` : b && b.target ? `Ziel ${short(b.target)} s Extraktion` : '';
    text(big, num(s.shot));
    text($('bigUnit'), 's');
    text($('second'), s.scale === 'connected' ? `${num(s.shotWeight)} g, ${num(s.flow)} g/s` : 'ohne Waage');
    text($('footL'), `Boiler ${num(s.temp)} °C`);
    text($('footR'), `Heizung ${num(s.power, 0)} %`);
  } else {
    const over = ['heating', 'soaking'].includes(s.state) && s.set > s.brewSet + 1;
    const target = s.set > 0 && !over ? s.set : s.brewSet;
    level = hasTemp ? (s.temp - 20) / (target - 20) : 0;
    goal = `Ziel ${num(target)} °C${over ? `, vorher bis ${num(s.set, 0)} °C` : ''}`;
    text(big, hasTemp ? num(s.temp) : '–');
    text($('bigUnit'), '°C');
    text($('footL'), `Heizung ${num(s.power, 0)} %`);
    text($('footR'), `Brühgruppe ${num(s.group, 0)} °C, geschätzt`);
  }
  show($('second'), brewing);
  show($('mark'), !!goal);
  text($('markText'), goal);
  $('fill').style.transform = `scaleY(${Math.max(0, Math.min(1, level * 0.82)).toFixed(3)})`;
  vessel.dataset.mode = brewing ? 'brew' : s.state === 'steam' || s.state === 'cooldown' ? 'steam' : s.ready ? 'ready' : s.on ? 'heat' : 'off';

  const locked = off || s.state === 'fault' || s.state === 'unconfigured';
  rocker($('bOn'), s.on, locked, s.on ? 'Ein' : 'Aus');
  rocker($('bSteam'), s.state === 'steam', locked || !s.on || BUSY.includes(s.state), s.state === 'steam' ? 'Ein' : 'Aus');
  text($('standby'), s.standby >= 0 && s.on ? `Schaltet sich in ${minutes(s.standby).replace('etwa ', '')} ab.` : '');

  $('bean').disabled = off || !settings || BUSY.includes(s.state);
  if (b) {
    text($('beanInfo'), `${SPECIES[b.species]}, Röstung ${ROAST[b.roast]}, ${num(b.effectiveTemp)} °C, ${stopRule(b)}`);
    const warn = b.targetWeight > 0 && s.scale !== 'connected' && s.on;
    show($('beanWarn'), warn);
    if (warn) text($('beanWarn'), `Waage nicht verbunden. Der Bezug stoppt ${b.target ? `nach ${short(b.target)} s` : 'nicht von selbst'}.`);
  }

  const link = scaleText(s);
  text($('weight'), link || `${num(s.weight)} g`);
  $('weight').classList.toggle('num', !link);
  $('tare').disabled = off || !!link;
  paintIndex();
  if (live) live(s);
}

function scaleText(s) {
  if (settings && !settings.scale.enabled) return 'ausgeschaltet';
  return { off: s.on ? 'nicht verbunden' : 'sucht, sobald die Maschine an ist', searching: 'wird gesucht', connecting: 'verbindet' }[s.scale] || '';
}

function rocker(btn, on, locked, label) {
  btn.setAttribute('aria-checked', on);
  btn.disabled = locked;
  text(btn.querySelector('em'), btn.getAttribute('aria-busy') ? 'schaltet …' : label);
}

/** Warnung über jeder Seite. Den Relaisfehler zeigt die Startseite selbst. */
function paintAlarm(s) {
  const t = s.fault === 'heaterstuck' && route[0] !== 'start' ? `${FAULTS.heaterstuck[0]}! ${FAULTS.heaterstuck[1]}`
    : s.storageOk === false ? 'Der Speicher der Maschine nimmt nichts mehr an. Änderungen gelten nur, bis sie neu startet oder der Strom weg ist.' : '';
  show($('alarm'), !!t);
  text($('alarm'), t);
}

let noticeKey = '';
// Zum Durchwärmen ist der Boiler heißer als zum Brühen, dann spült der Brühschalter nur.
const tooHot = (s) => ['heating', 'soaking'].includes(s.state) && s.temp > s.brewSet + 8;

function paintNotice(s) {
  const key = s.state === 'fault' || s.state === 'unconfigured' ? s.state + s.fault : s.state === 'cooldown' ? 'cooldown' + s.phase : tooHot(s) ? 'toohot' : '';
  const box = $('notice');
  show(box, !!key);
  if (key === noticeKey) return;
  noticeKey = key;
  box.className = 'notice' + (s.state === 'fault' ? '' : ' info');
  if (s.state === 'unconfigured') {
    box.replaceChildren(h('p', null, 'Die Maschine heizt erst, wenn die Verdrahtung bestätigt ist. Alle Ausgänge sind bis dahin abgeschaltet.'),
      h('a', { class: 'btn primary', href: '#einstellungen/hardware' }, 'Hardware einrichten'));
  } else if (s.state === 'fault') {
    const [, why, checks] = FAULTS[s.fault] || ['', 'Unbekannter Fehler.', []];
    const msg = h('p', { class: 'msg', role: 'status' });
    const btn = h('button', { class: 'btn', onclick: () => act(btn, msg, () => command('clear_fault', (x) => x.state !== 'fault')) }, 'Fehler quittieren');
    box.replaceChildren(h('p', null, why), h('ul', null, checks.map((c) => h('li', null, c))), h('div', { class: 'actions' }, btn), msg,
      h('p', { class: 'quiet' }, s.fault === 'heaterstuck' ? 'Quittieren löscht nur die Meldung, das Relais bleibt defekt.' : 'Danach bleibt die Maschine aus, bis du sie wieder einschaltest.'));
  } else if (key === 'toohot') {
    box.replaceChildren(h('p', null, 'Der Boiler ist zum Durchwärmen heißer als zum Brühen. Solange spült der Brühschalter nur, ein Bezug startet noch nicht.'));
  } else if (key) {
    box.replaceChildren(h('p', null, (s.phase === 'done' ? 'Schalte den Brühschalter aus und dann kurz wieder ein' : 'Schalte kurz den Brühschalter ein') + ': Durchlaufendes Wasser kühlt den Boiler schneller auf Brühtemperatur.'));
  }
}

function paintBeans() {
  const sel = $('bean');
  sel.replaceChildren(...settings.beans.map((b, i) => h('option', { value: String(i) }, b.name)));
  sel.value = String(settings.activeBean);
}

function shotTime(t) {
  if (!t) return 'Uhrzeit unbekannt';
  const d = new Date(t * 1000);
  const clock = d.toLocaleTimeString('de-DE', { hour: '2-digit', minute: '2-digit' });
  const days = Math.round((new Date().setHours(0, 0, 0, 0) - new Date(d).setHours(0, 0, 0, 0)) / 864e5);
  return `${days === 0 ? 'Heute' : days === 1 ? 'Gestern' : d.toLocaleDateString('de-DE', { day: '2-digit', month: '2-digit', year: 'numeric' })}, ${clock}`;
}

/** Die Zielzeit gilt ohne Präinfusion und Pause. Gab es welche, muss das dabeistehen. */
const extractOnly = (s) => s.extract > 0 && s.seconds - s.extract > 0.15;

/** Ziel und Ergebnis nebeneinander, bei älteren Bezügen ohne Vorgaben leer. */
function shotGoal(s) {
  if (!s.goal) return '';
  const flow = s.grams && s.extract ? ` Im Schnitt ${num(s.grams / s.extract)} g/s.` : '';
  return `${extractOnly(s) ? `Davon ${num(s.extract)} s Extraktion. ` : ''}Ziel ${s.target ? `${short(s.target)} g in ` : ''}${short(s.goal)} s.${flow}${s.grind ? ` Mahlgrad ${short(s.grind)}.` : ''}`;
}

/** Was die Mühle als Nächstes braucht, als ein Satz. */
function grindText(b, a) {
  const goal = short(b.effectiveGoal);
  const now = a.seconds ? num(a.seconds, 0) : '';
  switch (a.hint) {
    case 'fits': return `Passt: etwa ${now} s, Ziel ${goal} s.`;
    case 'check': return `Seit dem letzten Bezug verstellt. Erwartet werden etwa ${now} s, Ziel ${goal} s. Der nächste Bezug zeigt, ob es passt.`;
    case 'finer':
    case 'coarser': {
      if (!a.seconds) return 'Beim letzten Bezug kam auf der Waage nichts an. Stand die Tasse darauf, mahl deutlich gröber.';
      const finer = a.hint === 'finer';
      const what = `Läuft zu ${finer ? 'schnell' : 'langsam'}: etwa ${now} s statt ${goal} s. `;
      if (a.grind) return what + `Stell die Mühle ${finer ? 'feiner' : 'gröber'}, von ${short(b.grind)} auf ${short(a.grind)}.`;
      return what + (b.grind ? `Mahl ${finer ? 'feiner' : 'gröber'}, weiter als deine Skala reicht.` : `Mahl etwas ${finer ? 'feiner' : 'gröber'}. Trag den Mahlgrad ein, dann steht hier auch, wie weit.`);
    }
  }
  return `Nach dem nächsten Bezug mit Waage steht hier, ob der Mahlgrad passt. Ziel ${goal} s.`;
}

function paintGrind() {
  const b = activeBean();
  const a = b && advice[settings.activeBean];
  show($('grind'), !!a);
  if (!a) return;
  text($('grindNow'), b.grind ? short(b.grind) : 'nicht eingetragen');
  $('grindNow').classList.toggle('num', !!b.grind);
  text($('grindText'), grindText(b, a));
  const move = a.grind > 0 && !same(a.grind, b.grind);
  show($('grindUse'), move);
  text($('grindUse'), move ? `Auf ${short(a.grind)} gestellt` : '');
  $('grindUse').onclick = () => act($('grindUse'), $('grindMsg'), () => changeBeans((n) => { n.beans[findBean(n.beans, b)].grind = a.grind; }));
  // Mahlgrad erst nach dem Bezug eingetragen: Der Bezug lässt sich mit einem Klick nachziehen.
  const last = shots.find((s) => s.bean === b.name);
  const late = last && last.goal && last.grams && b.grind > 0 && !same(last.grind, b.grind) && last.seq > settings.grinder.since;
  show($('grindWas'), !!late);
  text($('grindWas'), late ? `Stand beim letzten Bezug schon auf ${short(b.grind)}` : '');
  $('grindWas').onclick = () => act($('grindWas'), $('grindMsg'), () => correctShot(last, b.grind));
  text($('grindEdit'), b.grind ? 'Ändern' : 'Eintragen');
  $('grindEdit').href = '#bohnen/' + settings.activeBean;
}

/** Trägt nach, auf welchem Mahlgrad die Mühle bei einem Bezug stand. Die Maschine wertet ihn dann neu aus. */
async function correctShot(s, grind) {
  ({ shots, advice = [] } = await api('/api/shots', { seq: s.seq, grind }));
  await loadSettings(); // die Bohne kann mitgezogen sein
  paintLast();
  paintGrind();
}

async function askShotGrind(s, btn, msg) {
  let grind = s.grind || settings.beans.find((b) => b.name === s.bean)?.grind || 0;
  const field = numField({ label: 'Mahlgrad bei diesem Bezug', min: 0.01, max: 500, zero: true, by: settings.grinder.step, get: () => grind, set: (v) => { grind = v; }, help: '0 heißt: nicht bekannt.' });
  // Enter soll übernehmen; ohne das nähme der Browser den ersten Knopf, also „Abbrechen“.
  field.addEventListener('keydown', (e) => {
    if (e.key !== 'Enter' || e.target.tagName !== 'INPUT') return;
    e.preventDefault();
    $('dlg').querySelector('.primary').click();
  });
  if (!await ask({ title: 'Wo stand die Mühle?', body: [`${s.bean}, ${shotTime(s.time)}, ${num(s.seconds)} s.`, field, 'Die Empfehlung wird danach neu berechnet.'], ok: 'Übernehmen' })) return;
  act(btn, msg, async () => {
    if (Number.isNaN(grind)) throw new Error('Der Mahlgrad muss zwischen 0,01 und 500 liegen.');
    await correctShot(s, grind);
    shotNote = 'Mahlgrad berichtigt.';
    setTimeout(() => { shotNote = ''; }, 5000);
    if (route[0] === 'bezuege') renderPage();
  });
}

async function askDeleteShot(s, btn, msg) {
  if (!await ask({ title: 'Bezug löschen?', body: [`${s.bean}, ${shotTime(s.time)}, ${num(s.seconds)} s${s.grams ? `, ${num(s.grams)} g` : ''}.`, 'Er lässt sich nicht wiederherstellen und zählt nicht mehr für die Empfehlung zum Mahlgrad.'], ok: 'Löschen', danger: true })) return;
  act(btn, msg, async () => {
    ({ shots, advice = [] } = await api('/api/shots', { seq: s.seq, delete: true }));
    paintLast();
    paintGrind();
    chart.draw();
    shotNote = 'Bezug gelöscht.';
    setTimeout(() => { shotNote = ''; }, 5000);
    if (route[0] === 'bezuege') renderPage();
  });
}
let shotNote = ''; // überlebt den Neuaufbau der Liste

function paintLast() {
  const s = shots[0];
  show($('last'), !!s);
  if (s) $('last').replaceChildren(h('b', null, 'Letzter Bezug '), `${num(s.seconds)} s${extractOnly(s) ? `, davon ${num(s.extract)} s Extraktion` : ''}${s.grams ? `, ${num(s.grams)} g` : ''}${s.goal ? ` (Ziel ${s.target ? `${short(s.target)} g in ` : ''}${short(s.goal)} s)` : ''}, ${shotTime(s.time).replace(/^[HG]/, (c) => c.toLowerCase())}`);
}

$('bOn').onclick = () => {
  const on = !state.on;
  act($('bOn'), $('powerMsg'), () => command(on ? 'on' : 'off', (s) => s.on === on)).then(paint);
  paint();
};
$('bSteam').onclick = () => {
  const on = state.state !== 'steam';
  act($('bSteam'), $('powerMsg'), () => command(on ? 'steam_on' : 'steam_off', (s) => (s.state === 'steam') === on)).then(paint);
  paint();
};
$('tare').onclick = () => act($('tare'), $('scaleMsg'), () => command('tare'));
$('bean').onchange = (e) => act(e.target, $('beanMsg'), async () => {
  try { await useBean(settings.beans[e.target.value]); } catch (err) { paintBeans(); throw err; }
});

// ---------- Diagramm ----------

const chart = (() => {
  const cv = $('chart');
  const cx = cv.getContext('2d');
  let data = { temp: [], set: [], power: [] };
  let dt = 2;
  let span = 900;
  let next = 0;
  let acc = [];
  let hover = null;

  async function load() {
    try {
      const r = await api('/api/history');
      dt = r.dt || 2;
      data = { temp: r.temp, set: r.set, power: r.power };
      next = Date.now() + dt * 1000;
      acc = [];
    } catch { return; }
    draw();
  }

  function push(s) {
    if (!next) return;
    acc.push(s.power);
    const now = Date.now();
    if (now < next) return;
    if (now - next > dt * 3000) { next = 0; load(); return; }
    next += dt * 1000;
    data.temp.push(s.temp);
    data.set.push(s.set);
    data.power.push(acc.reduce((a, b) => a + b, 0) / acc.length);
    acc = [];
    for (const k in data) if (data[k].length > 900) data[k].shift();
    draw();
  }

  const css = (name) => getComputedStyle(document.documentElement).getPropertyValue(name).trim();

  function draw() {
    const w = cv.clientWidth;
    if (!w) return;
    const H = cv.clientHeight;
    const ratio = window.devicePixelRatio || 1;
    if (cv.width !== Math.round(w * ratio) || cv.height !== Math.round(H * ratio)) { cv.width = Math.round(w * ratio); cv.height = Math.round(H * ratio); }
    cx.setTransform(ratio, 0, 0, ratio, 0, 0);
    cx.clearRect(0, 0, w, H);
    const count = Math.round(span / dt);
    const n = data.temp.length;
    const from = Math.max(0, n - count);
    const L = 38, R = w - 8, T1 = 10, B1 = Math.round(H * 0.62), T2 = B1 + 34, B2 = H - 24;
    const X = (i) => R - (n - 1 - i) / (count - 1) * (R - L);
    const vals = [];
    for (let i = from; i < n; i++) { if (data.temp[i] > 0) vals.push(data.temp[i]); if (data.set[i] > 0) vals.push(data.set[i]); }
    let lo = vals.length ? Math.min(...vals) : 20;
    let hi = vals.length ? Math.max(...vals) : 100;
    if (hi - lo < 4) { const m = (hi + lo) / 2; lo = m - 2; hi = m + 2; }
    const tick = [1, 2, 5, 10, 20, 50].find((t) => (hi - lo) / t <= 5) || 50;
    lo = Math.floor(lo / tick) * tick;
    hi = Math.ceil(hi / tick) * tick;
    const Y1 = (v) => B1 - (v - lo) / (hi - lo) * (B1 - T1);
    const Y2 = (v) => B2 - v / 100 * (B2 - T2);

    const ink = css('--ink'), soft = css('--soft'), line = css('--line');
    cx.font = '12px system-ui, sans-serif';
    cx.lineWidth = 1;
    cx.textBaseline = 'middle';
    const grid = (y, label) => {
      cx.strokeStyle = line;
      cx.beginPath(); cx.moveTo(L, Math.round(y) + 0.5); cx.lineTo(R, Math.round(y) + 0.5); cx.stroke();
      cx.fillStyle = soft; cx.textAlign = 'right'; cx.fillText(label, L - 6, y);
    };
    for (let v = lo; v <= hi + 1e-6; v += tick) grid(Y1(v), String(v));
    grid(Y2(0), '0'); grid(Y2(100), '100');
    cx.textAlign = 'left'; cx.fillStyle = soft;
    cx.fillText('Heizung in %', L, T2 - 13);
    const step = span / 60 / (span === 300 ? 5 : 3);
    for (let m = 0; m <= span / 60; m += step) {
      const x = R - m * 60 / span * (R - L);
      cx.textAlign = m === 0 ? 'right' : m === span / 60 ? 'left' : 'center';
      cx.fillText(m ? `−${m} min` : 'jetzt', x, H - 9);
    }

    const now = Date.now() / 1000;
    for (const s of shots) {
      const age = now - s.time + s.seconds; // time ist das Ende des Bezugs
      if (!s.time || age < 0 || age > span) continue;
      const x = R - age / span * (R - L);
      cx.fillStyle = line;
      cx.fillRect(x, T1, Math.max(2, s.seconds / span * (R - L)), B1 - T1);
      cx.fillStyle = soft; cx.textAlign = x > R - 50 ? 'right' : 'left';
      cx.fillText('Bezug', x, T1 + 6);
    }

    const path = (arr, Y, stepwise, ok) => {
      cx.beginPath();
      let pen = false;
      for (let i = from; i < n; i++) {
        const v = arr[i];
        if (!ok(v)) { pen = false; continue; }
        if (!pen) cx.moveTo(X(i), Y(v));
        else { if (stepwise) cx.lineTo(X(i), Y(arr[i - 1])); cx.lineTo(X(i), Y(v)); }
        pen = true;
      }
    };
    cx.lineJoin = 'round';
    if (n - from > 1) {
      const power = css('--c-power');
      path(data.power, Y2, true, Number.isFinite);
      cx.strokeStyle = power; cx.lineWidth = 1.5; cx.stroke();
      cx.lineTo(X(n - 1), B2); cx.lineTo(X(from), B2); cx.closePath();
      cx.globalAlpha = 0.2; cx.fillStyle = power; cx.fill(); cx.globalAlpha = 1;
      path(data.set, Y1, true, (v) => v > 0);
      cx.setLineDash([5, 4]); cx.strokeStyle = soft; cx.lineWidth = 1.5; cx.stroke(); cx.setLineDash([]);
      path(data.temp, Y1, false, (v) => v > 0);
      cx.strokeStyle = css('--c-temp'); cx.lineWidth = 2; cx.stroke();
    }

    let at = n - 1;
    if (hover !== null && n) {
      at = Math.max(from, Math.min(n - 1, n - 1 - hover));
      const x = X(at);
      cx.strokeStyle = ink; cx.lineWidth = 1;
      cx.beginPath(); cx.moveTo(x, T1); cx.lineTo(x, B1); cx.moveTo(x, T2); cx.lineTo(x, B2); cx.stroke();
      for (const [v, y, c] of [[data.temp[at], Y1, '--c-temp'], [data.power[at], Y2, '--c-power']]) {
        if (!Number.isFinite(v)) continue;
        cx.beginPath(); cx.arc(x, y(v), 5, 0, 7);
        cx.fillStyle = css(c); cx.fill(); cx.strokeStyle = css('--ground'); cx.lineWidth = 2; cx.stroke();
      }
    }
    readout(at, n);
  }

  function readout(i, n) {
    const ago = (n - 1 - i) * dt;
    const when = hover === null || !ago ? 'jetzt' : `vor ${Math.floor(ago / 60)}:${String(ago % 60).padStart(2, '0')} min`;
    const rows = [['Zeit', when], ['Boiler', num(data.temp[i]) + ' °C'], ['Ziel', data.set[i] > 0 ? num(data.set[i]) + ' °C' : 'aus'], ['Heizung', num(data.power[i], 0) + ' %']];
    $('readout').replaceChildren(...rows.map(([k, v], j) => h('div', { class: 'k' + j }, h('dt', null, k), h('dd', null, v))));
    cv.setAttribute('aria-label', `Verlauf der letzten ${span / 60} Minuten. ${rows.map((r) => r.join(' ')).join(', ')}. Pfeiltasten wählen den Zeitpunkt.`);
  }

  const pick = (e) => {
    const r = cv.getBoundingClientRect();
    hover = Math.max(0, Math.round((r.width - 8 - (e.clientX - r.left)) / (r.width - 46) * (span / dt - 1)));
    draw();
  };
  cv.addEventListener('pointermove', pick);
  cv.addEventListener('pointerdown', pick);
  cv.addEventListener('pointerleave', () => { hover = null; draw(); });
  cv.addEventListener('blur', () => { hover = null; draw(); });
  cv.addEventListener('keydown', (e) => {
    const d = { ArrowLeft: 5, ArrowRight: -5 }[e.key];
    if (e.key === 'Escape') hover = null;
    else if (d) hover = Math.max(0, Math.min(Math.round(span / dt) - 1, (hover || 0) + d));
    else return;
    e.preventDefault();
    draw();
  });

  for (const m of [5, 15, 30]) {
    const btn = h('button', { 'aria-pressed': String(m * 60 === span), onclick: () => {
      span = m * 60;
      for (const o of $('range').children) o.setAttribute('aria-pressed', o === btn);
      table();
      draw();
    } }, `${m} min`);
    $('range').append(btn);
  }

  function table() {
    if (!$('table').open) return;
    const n = data.temp.length;
    const rows = [];
    for (let m = 0; m <= span / 60; m++) {
      const i = n - 1 - Math.round(m * 60 / dt);
      if (i < 0) break;
      rows.push(h('tr', null, h('td', null, m ? `vor ${m} min` : 'jetzt'), h('td', null, num(data.temp[i])), h('td', null, data.set[i] > 0 ? num(data.set[i]) : 'aus'), h('td', null, num(data.power[i], 0))));
    }
    $('table').lastElementChild.replaceChildren(h('table', null,
      h('thead', null, h('tr', null, ['Zeit', 'Boiler °C', 'Ziel °C', 'Heizung %'].map((t) => h('th', { scope: 'col' }, t)))), h('tbody', null, rows)));
  }
  $('table').addEventListener('toggle', table);
  new ResizeObserver(draw).observe(cv);
  matchMedia('(prefers-color-scheme: dark)').addEventListener('change', draw);
  return { load, push, draw };
})();

// ---------- Eingabefelder ----------

let uid = 0;
const step = (v, d, min, max) => Math.min(max, Math.max(min, Math.round((v + d) * 1e4) / 1e4));

/** Zahlenfeld mit Komma-Eingabe und Schrittknöpfen. zero: 0 ist zusätzlich erlaubt. set(NaN) meldet eine ungültige Eingabe. */
function numField({ label, unit = '', help, min, max, by = 1, zero, get, set }) {
  const id = 'f' + ++uid;
  const err = h('p', { class: 'msg', id: id + 'e' });
  const input = h('input', { id, type: 'text', inputmode: 'decimal', autocomplete: 'off', 'aria-describedby': `${id}h ${id}e` });
  const change = (v) => {
    const ok = (v >= min && v <= max) || (zero && v === 0);
    input.setAttribute('aria-invalid', !ok);
    text(err, ok ? '' : `Bitte ${zero ? '0 oder ' : ''}${short(min)} bis ${short(max)}${unit ? ' ' + unit : ''} eingeben.`);
    set(ok ? v : NaN);
  };
  input.addEventListener('input', () => change(parse(input.value)));
  const nudge = (d) => () => {
    const v = parse(input.value);
    const from = Number.isFinite(v) ? v : get();
    const next = zero && d < 0 && from <= min ? 0 : step(from, d, min, max);
    input.value = short(next);
    change(next);
  };
  const el = h('div', { class: 'field' },
    h('label', { for: id }, label),
    h('div', { class: 'num' },
      h('button', { type: 'button', 'aria-label': label + ' verringern', onclick: nudge(-by) }, '−'),
      h('span', { 'data-unit': unit }, input),
      h('button', { type: 'button', 'aria-label': label + ' erhöhen', onclick: nudge(by) }, '+')),
    err, help && h('p', { class: 'quiet', id: id + 'h' }, help));
  const refresh = () => {
    if (document.activeElement === input || input.getAttribute('aria-invalid') === 'true') return;
    input.value = short(get());
  };
  refresh();
  el.reset = () => { input.setAttribute('aria-invalid', 'false'); text(err, ''); input.value = short(get()); };
  el.refresh = refresh;
  return el;
}

function toggleField({ label, help, get, set }) {
  const btn = h('button', { type: 'button', class: 'toggle', role: 'switch', onclick: () => { set(!get()); refresh(); } }, h('span', null, label), h('i', { 'aria-hidden': 'true' }));
  const refresh = () => btn.setAttribute('aria-checked', get());
  refresh();
  const el = h('div', { class: 'field' }, btn, help && h('p', { class: 'quiet' }, help));
  el.refresh = el.reset = refresh;
  return el;
}

function choiceField({ label, help, options, stack, get, set }) {
  const name = 'r' + ++uid;
  const inputs = options.map(([v]) => h('input', { type: 'radio', name, onchange: () => set(v) }));
  const refresh = () => inputs.forEach((i, k) => { i.checked = options[k][0] === get(); });
  refresh();
  const el = h('fieldset', { class: 'field' }, h('legend', null, label), h('div', { class: 'seg' + (stack ? ' stack' : '') }, options.map(([, t], i) => h('label', null, inputs[i], h('span', null, t)))), help && h('p', { class: 'quiet' }, help));
  el.refresh = el.reset = refresh;
  return el;
}

function textField({ label, help, type = 'text', get, set, max, autocomplete = 'off' }) {
  const id = 'f' + ++uid;
  const input = h('input', { id, type, maxlength: max && String(max), autocomplete, autocapitalize: 'off', spellcheck: 'false', oninput: () => set(input.value) });
  input.value = get();
  const el = h('div', { class: 'field' }, h('label', { for: id }, label), input, help && h('p', { class: 'quiet' }, help));
  el.input = input;
  el.reset = () => { input.value = get(); };
  el.refresh = () => { if (document.activeElement !== input) input.value = get(); };
  return el;
}

// ---------- Entwurf der Einstellungen ----------

const draft = new Map();
const invalid = new Set();
let bound = [];

const read = (obj, path) => path.split('.').reduce((o, k) => o?.[k], obj);
const value = (path) => draft.has(path) ? draft.get(path) : read(settings, path);

function bind(make, path, opts) {
  const el = make({
    ...opts,
    get: () => value(path),
    set: (v) => {
      if (Number.isNaN(v)) invalid.add(path);
      else {
        invalid.delete(path);
        if (same(v, read(settings, path))) draft.delete(path); else draft.set(path, v);
      }
      mark();
      text(saveNote, '');
      paintSavebar();
    },
  });
  const mark = () => el.classList.toggle('changed', draft.has(path) || invalid.has(path));
  mark();
  bound.push(Object.assign(() => { el.refresh(); mark(); }, { reset: () => { el.reset(); mark(); } }));
  return el;
}
const N = (path, opts) => bind(numField, path, opts);
const B = (path, opts) => bind(toggleField, path, opts);
const C = (path, opts) => bind(choiceField, path, opts);

const saveNote = $('saveText');
let saveTimer = 0;

function paintSavebar(message, bad) {
  clearTimeout(saveTimer);
  const n = new Set([...draft.keys(), ...invalid]).size;
  const open = n > 0 || !!message;
  show($('savebar'), open);
  document.body.classList.toggle('saving', open);
  show($('save'), n > 0);
  show($('discard'), n > 0);
  $('save').disabled = invalid.size > 0;
  saveNote.classList.toggle('bad', !!bad || invalid.size > 0);
  text(saveNote, message || (invalid.size ? 'Bitte die markierte Eingabe korrigieren.' : `${n} ${n === 1 ? 'Änderung' : 'Änderungen'} nicht gespeichert`));
  if (message && !bad) saveTimer = setTimeout(() => paintSavebar(), 5000);
}

$('discard').onclick = () => {
  draft.clear();
  invalid.clear();
  for (const f of bound) f.reset();
  paintSavebar();
};

$('save').onclick = async () => {
  const btn = $('save');
  const body = {};
  const sent = [...draft];
  for (const [path, v] of sent) {
    const keys = path.split('.');
    const last = keys.pop();
    keys.reduce((o, k) => (o[k] ??= {}), body)[last] = v;
  }
  btn.disabled = true;
  try {
    const next = await api('/api/settings', body);
    for (const [path, v] of sent) if (same(draft.get(path), v)) draft.delete(path);
    applySettings(next);
    const cut = sent.filter(([path, v]) => !same(read(next, path), v)).length;
    if (state && state.storageOk === false) paintSavebar('Übernommen, aber nicht dauerhaft gespeichert');
    else paintSavebar(cut ? 'Gespeichert. Die Maschine hat einen Wert auf den zulässigen Bereich begrenzt.' : 'Gespeichert');
  } catch (e) {
    paintSavebar('Nicht gespeichert. ' + e.message, true);
  } finally {
    btn.disabled = invalid.size > 0;
  }
};

window.addEventListener('beforeunload', (e) => { if (draft.size || invalid.size || (beanEdit && beanEdit.dirty)) e.preventDefault(); });

// ---------- Bohnen ----------

let beanEdit = null;
const cleanBean = ({ name, species, roast, temp, preinfuse, pause, target, targetWeight, dose = 18, goal = 0, grind = 0 }) => ({ name, species, roast, temp, preinfuse, pause, target, targetWeight, dose, goal, grind });
const plainBeans = (list) => list.map(cleanBean);

/** Sucht die Bohne am Inhalt: Ein zweites offenes Fenster kann die Liste inzwischen verschoben haben. */
function findBean(list, bean) {
  const want = JSON.stringify(cleanBean(bean));
  const i = list.findIndex((b) => JSON.stringify(cleanBean(b)) === want);
  if (i < 0) throw new Error('Diese Bohne wurde inzwischen an anderer Stelle geändert oder gelöscht. Es wurde nichts geändert.');
  return i;
}

/** Ändert die Liste auf dem aktuellen Stand der Maschine. */
async function changeBeans(edit) {
  const now = await api('/api/settings');
  const next = { beans: plainBeans(now.beans), activeBean: now.activeBean };
  edit(next);
  applySettings(await api('/api/settings', next));
}

async function useBean(bean) {
  const now = await api('/api/settings');
  applySettings(await api('/api/settings', { activeBean: findBean(now.beans, bean) }));
}

const beanNote = h('p', { class: 'msg', role: 'status' }); // überlebt den Neuaufbau der Liste

function beanList() {
  const msg = beanNote;
  const full = settings.beans.length >= 8;
  return h('div', { class: 'page' },
    h('h1', null, 'Bohnen'),
    h('ul', { class: 'beans' }, settings.beans.map((b, i) => {
      const active = i === settings.activeBean;
      const use = h('button', { class: 'btn', onclick: () => act(use, msg, () => useBean(b)) }, 'Verwenden');
      return h('li', { class: active && 'active' },
        h('h2', null, b.name), h('span', { class: 'temp' }, num(b.effectiveTemp) + ' °C'),
        h('p', { class: 'quiet' }, `${SPECIES[b.species]}, Röstung ${ROAST[b.roast]}${b.preinfuse ? `, Präinfusion ${short(b.preinfuse)} s` : ''}, ${stopRule(b)}`),
        h('p', { class: 'quiet' }, `${b.grind ? `Mahlgrad ${short(b.grind)}` : 'Mahlgrad nicht eingetragen'}. ${advice[i] ? grindText(b, advice[i]) : ''}`),
        h('div', { class: 'actions' }, active ? h('strong', null, 'Wird verwendet') : use, h('a', { class: 'btn', href: '#bohnen/' + i }, 'Bearbeiten')));
    })),
    msg,
    full ? h('p', { class: 'quiet' }, 'Es sind höchstens 8 Bohnen möglich. Lösche eine, um eine neue anzulegen.') : h('div', { class: 'actions' }, h('a', { class: 'btn primary', href: '#bohnen/neu' }, 'Bohne hinzufügen')));
}

function beanForm(sub) {
  const index = sub === 'neu' ? -1 : Number(sub);
  const old = settings.beans[index];
  if (index >= 0 && !old) { location.replace('#bohnen'); return h('div'); }
  if (!beanEdit || beanEdit.sub !== sub) {
    beanEdit = { sub, dirty: false, bad: new Set(), old: old && cleanBean(old), bean: old ? cleanBean(old) : { name: '', species: 0, roast: 1, temp: 0, preinfuse: 0, pause: 0, target: 0, targetWeight: 36, dose: 18, goal: 0, grind: 0 } };
  }
  const edit = beanEdit;
  const b = edit.bean;
  const msg = h('p', { class: 'msg', role: 'status' });
  const [lo, hi] = settings.limits.brewTemp;
  const touch = (key) => (v) => {
    if (Number.isNaN(v)) edit.bad.add(key); else { edit.bad.delete(key); b[key] = v; }
    edit.dirty = true;
    text(state$, 'Noch nicht gespeichert');
    hints();
  };
  const field = (make, key, o) => make({ ...o, get: () => b[key], set: touch(key) });
  // Schalter plus Zahl: 0 bedeutet "aus".
  const optional = (key, start, sw, o) => {
    const number = field(numField, key, o);
    const box = h('div', null, number);
    show(box, b[key] > 0);
    const toggle = toggleField({ ...sw, get: () => b[key] > 0, set: (on) => {
      touch(key)(on ? start() : 0);
      number.reset();
      show(box, on);
    } });
    return h('div', { class: 'opt' }, toggle, box);
  };
  const tempHint = h('p', { class: 'quiet' });
  const weightHint = h('p', { class: 'warn' });
  const timeHint = h('p', { class: 'quiet' });
  const goalHint = h('p', { class: 'quiet' });
  const pauseField = field(numField, 'pause', { label: 'Pause danach', unit: 's', min: 0.5, max: 30, zero: true, by: 1, help: 'Die Pumpe steht, der Kaffee quillt.' });
  const hints = () => {
    const rec = RECOMMENDED[b.species][b.roast];
    text(tempHint, `Empfehlung für ${SPECIES[b.species]}, Röstung ${ROAST[b.roast]}: ${rec} °C.${b.temp ? '' : ' Sie wird verwendet.'}`);
    show(pauseField, b.preinfuse > 0);
    if (!b.preinfuse && edit.bad.delete('pause')) { b.pause = 0; pauseField.reset(); }
    const noScale = b.targetWeight > 0 && !(state && state.scale === 'connected');
    show(weightHint, noScale);
    text(weightHint, `Die Waage ist gerade nicht verbunden. Ohne Waage stoppt der Bezug ${b.target ? `nach ${short(b.target)} s` : 'nicht von selbst'}.`);
    show(timeHint, b.targetWeight > 0 && b.target > 0);
    const goal = goalOf(b);
    const grams = b.targetWeight || 2 * b.dose;
    text(goalHint, `${b.goal ? 'Ohne eigenen Wert' : 'Berechnet'}: ${goalOf({ ...b, goal: 0 })} s für ${short(grams)} g aus ${short(b.dose)} g Pulver. ${b.goal ? `Mit ${short(goal)} s sind` : 'Das sind'} im Schnitt ${num(grams / goal)} g/s.`);
  };
  text(timeHint, 'Das Gewicht hat Vorrang. Die Zeit gilt nur, wenn die Waage fehlt.');
  const state$ = h('p', { class: 'warn' }, edit.dirty ? 'Noch nicht gespeichert' : '');
  const save = h('button', { class: 'btn primary', onclick: () => act(save, msg, async () => {
    b.name = b.name.trim();
    if (!b.name) throw new Error('Bitte einen Namen eingeben.');
    if (new TextEncoder().encode(b.name).length > 31) throw new Error('Der Name ist zu lang.');
    if (edit.bad.size) throw new Error('Bitte die markierte Eingabe korrigieren.');
    if (!b.preinfuse) b.pause = 0;
    await changeBeans((n) => { 
      if (!edit.old) n.beans.push(b); else n.beans[findBean(n.beans, edit.old)] = b;
    });
    beanEdit = null;
    location.hash = '#bohnen';
  }) }, 'Bohne speichern');
  const del = old && settings.beans.length > 1 && h('button', { class: 'btn danger', onclick: async () => {
    if (!await ask({ title: `„${old.name}“ löschen?`, body: 'Die Einstellungen dieser Bohne gehen verloren. Bisherige Bezüge bleiben in der Liste.', ok: 'Löschen', danger: true })) return;
    act(del, msg, async () => {
      await changeBeans((n) => {
        const at = findBean(n.beans, edit.old);
        n.beans.splice(at, 1);
        n.activeBean = n.activeBean > at ? n.activeBean - 1 : n.activeBean === at ? 0 : n.activeBean;
      });
      beanEdit = null;
      location.hash = '#bohnen';
    });
  } }, 'Bohne löschen');
  hints();
  return h('div', { class: 'page' },
    h('a', { class: 'back', href: '#bohnen' }, 'Zurück zu den Bohnen'),
    h('h1', null, old ? old.name : 'Neue Bohne'),
    h('div', { class: 'fields' },
      field(textField, 'name', { label: 'Name', max: 31 }),
      field(choiceField, 'species', { label: 'Sorte', options: SPECIES.map((t, i) => [i, t]) }),
      field(choiceField, 'roast', { label: 'Röstung', options: ROAST.map((t, i) => [i, t]) }),
      h('div', null, optional('temp', () => RECOMMENDED[b.species][b.roast], { label: 'Eigene Brühtemperatur' }, { label: 'Brühtemperatur', unit: '°C', min: lo, max: hi, by: 0.5 }), tempHint),
      field(numField, 'dose', { label: 'Pulvermenge', unit: 'g', min: 5, max: 30, by: 0.5 }),
      h('div', null, optional('targetWeight', () => 36, { label: 'Nach Gewicht stoppen' }, { label: 'Gewicht in der Tasse', unit: 'g', min: 5, max: 200, by: 1, help: 'Üblich ist das Doppelte der Pulvermenge, zum Beispiel 36 g aus 18 g.' }), weightHint),
      h('div', null, optional('goal', () => goalOf(b), { label: 'Eigene Zielzeit', help: 'Danach richtet sich die Empfehlung zum Mahlgrad. Sie stoppt den Bezug nicht.' }, { label: 'Zielzeit', unit: 's', min: 10, max: 90, by: 1, help: 'Ab dem Start der Pumpe, ohne Präinfusion und Pause.' }), goalHint),
      field(numField, 'grind', { label: 'Mahlgrad', min: 0.01, max: 500, zero: true, by: settings.grinder.step, help: 'Die Zahl, auf der deine Mühle für diese Bohne steht. 0 heißt: nicht eingetragen.' }),
      h('div', null, optional('target', () => goalOf(b), { label: 'Nach Zeit stoppen' }, { label: 'Dauer der Extraktion', unit: 's', min: 1, max: 120, by: 1, help: 'Präinfusion und Pause zählen nicht mit.' }), timeHint),
      optional('preinfuse', () => 3, { label: 'Präinfusion', help: 'Kurzes Anfeuchten vor dem eigentlichen Bezug.' }, { label: 'Pumpe an für', unit: 's', min: 0.5, max: 30, by: 0.5 }),
      pauseField),
    state$, msg,
    h('div', { class: 'actions' }, save, h('a', { class: 'btn', href: '#bohnen' }, 'Abbrechen')),
    del && h('div', { class: 'actions' }, del));
}

// ---------- Bezüge ----------

function shotList() {
  const msg = h('p', { class: 'msg ok', role: 'status' }, shotNote);
  const grindButton = (s) => {
    const btn = h('button', { class: 'btn', onclick: () => askShotGrind(s, btn, msg) }, s.grind ? 'Mahlgrad ändern' : 'Mahlgrad eintragen');
    return btn;
  };
  const deleteButton = (s) => {
    const btn = h('button', { class: 'btn danger', 'aria-label': `Bezug löschen: ${s.bean}, ${shotTime(s.time)}`, onclick: () => askDeleteShot(s, btn, msg) }, 'Löschen');
    return btn;
  };
  const clear = h('button', { class: 'btn danger', onclick: async () => {
    if (await ask({ title: 'Alle Bezüge löschen?', body: 'Die Liste lässt sich nicht wiederherstellen. Die Empfehlung zum Mahlgrad beginnt neu, das Gelernte über die Mühle bleibt.', ok: 'Löschen', danger: true })) act(clear, msg, async () => { await command('clear_shots'); await loadShots(); });
  } }, 'Liste löschen');
  return h('div', { class: 'page' },
    h('h1', null, 'Bezüge'),
    shots.length ? h('ul', { class: 'shots' }, shots.map((s) => h('li', null,
      h('span', { class: 'name' }, s.bean), h('span', { class: 't' }, num(s.seconds) + ' s'), h('span', { class: 't' }, s.grams ? num(s.grams) + ' g' : '–'),
      h('span', { class: 'quiet' }, `${shotTime(s.time)}. Start bei ${num(s.startC)} °C, tiefster Wert ${num(s.minC)} °C (${num(s.startC - s.minC)} K Einbruch)${s.grams ? '' : ', ohne Waage'}. ${shotGoal(s)}`), h('div', { class: 'actions' }, s.goal > 0 && grindButton(s), deleteButton(s))))) :
      h('p', null, 'Noch kein Bezug aufgezeichnet. Bezüge erscheinen hier von selbst, kurze Leerbezüge nicht.'),
    msg, shots.length > 0 && h('div', { class: 'actions' }, clear));
}

// ---------- Einstellungen ----------

// Codes aus core/autotune.h
const TUNE = {
  1: 'Der Versuch hat zu lange gedauert. Prüfe, ob die Heizung arbeitet und der Boiler gefüllt ist.',
  2: 'Die Temperatur hat sich unerwartet verändert, vermutlich durch Wasserentnahme. Starte neu und beziehe solange kein Wasser.',
  3: 'Die Messungen passen nicht zusammen. Wärme die Maschine wie beschrieben ganz durch und starte Autotune dann noch einmal.',
  4: 'Das Ergebnis ist nicht plausibel. Prüfe, ob der Sensor fest am Boiler sitzt.',
  5: 'Autotune wurde abgebrochen.',
};
let tuneBefore = null;

const POWER = ['Aus bleiben', 'Immer heizen', 'Letzter Zustand'];
const LAMP = ['Aus', 'Einmal', 'Dauerhaft'];
const pidText = (p) => `Kp ${short(p.kp)} %/K, Ti ${short(p.ti)} s, Td ${short(p.td)} s`;

function tunePage() {
  const msg = h('p', { class: 'msg', role: 'status' });
  const info$ = h('p', null);
  const bar = h('progress', { max: 1 });
  const start = h('button', { class: 'btn', onclick: async () => {
    if (!await ask({ title: 'Autotune starten?', body: ['Die Maschine lässt die Temperatur einige Male um den Sollwert schwingen. Das dauert etwa 15 Minuten.', 'Die Silvia E schaltet sich nach 30 Minuten selbst ab. Starte deshalb nur, wenn du die Maschine gerade erst aus- und wieder eingeschaltet hast.', 'Der Boiler muss gefüllt sein. Beziehe in dieser Zeit keinen Kaffee und kein Wasser.'], ok: 'Starten' })) return;
    act(start, msg, async () => { const before = { ...settings.pid }; await command('autotune_start', (s) => s.state === 'autotune'); tuneBefore = before; });
  } }, 'Autotune starten');
  const stop = h('button', { class: 'btn', onclick: () => act(stop, msg, () => command('autotune_stop', (s) => s.state !== 'autotune')) }, 'Abbrechen');
  const parts = h('p', { class: 'quiet' });
  live = (s) => {
    const on = s.state === 'autotune';
    show(start, !on); show(stop, on); show(bar, on);
    const allowed = s.state === 'soaking' || s.state === 'ready';
    start.disabled = stale || !allowed || draft.size > 0;
    stop.disabled = stale;
    if (on) { bar.value = s.tuneCycles ? s.tuneCycle / s.tuneCycles : 0; text(info$, s.tuneCycle ? `Misst gerade: Schwingung ${s.tuneCycle} von ${s.tuneCycles}, ${num(s.temp)} °C.` : `Der erste Durchgang läuft, ${num(s.temp)} °C.`); }
    else if (s.tuneError) text(info$, `${TUNE[s.tuneError] || `Autotune ist fehlgeschlagen (Code ${s.tuneError}).`} Die bisherigen Werte gelten weiter.`);
    else if (tuneBefore) text(info$, `Autotune fertig. Vorher: ${pidText(tuneBefore)}. Jetzt: ${pidText(settings.pid)}.`);
    else if (!allowed) text(info$, s.on ? 'Autotune geht, sobald die Maschine durchgewärmt ist und nichts anderes läuft.' : 'Zum Starten die Maschine einschalten.');
    else if (draft.size) text(info$, 'Zuerst die Änderungen speichern oder verwerfen.');
    else text(info$, settings.plant.valid ? 'Passende Werte sind schon eingestellt, sie wurden an dieser Maschine gemessen. Autotune ist nur nach einem Umbau nötig, etwa bei einem anderen Sensor.' : 'Noch nicht gemessen.');
    text(parts, `Heizleistung gerade ${num(s.power, 0)} %: P ${num(s.p)}, I ${num(s.i)}, D ${num(s.d)}, Vorsteuerung ${num(s.ff)}.`);
  };
  return [
    h('p', null, 'Der Regler hält den Boiler auf Temperatur. Autotune misst deine Maschine aus und findet passende Werte.'),
    h('div', { class: 'field' }, h('h2', null, 'Autotune'),
      h('p', null, 'Die Silvia E schaltet sich 30 Minuten nach dem Einschalten selbst ab, Autotune braucht etwa 15 Minuten. So passt es:'),
      h('ol', { class: 'bullets' },
        h('li', null, 'Einschalten und warten, bis „Bereit“ angezeigt wird. Das dauert nach einem Kaltstart rund 21 Minuten. Danach nicht länger als 5 Minuten warten, sonst schaltet die Maschine sich vorher ab.'),
        h('li', null, 'Die Maschine am Schalter aus- und nach 10 Sekunden wieder einschalten.'),
        h('li', null, 'Hier das Heizen einschalten und Autotune sofort starten. Danach kein Wasser beziehen.')),
      info$, bar, h('div', { class: 'actions' }, start, stop), msg),
    h('div', { class: 'fields' },
      N('pid.kp', { label: 'Verstärkung Kp', unit: '%/K', min: 0.5, max: 60, by: 0.1, help: 'Wie stark die Heizung auf jedes Grad Abweichung reagiert. Schwingt die Temperatur, kleiner stellen.' }),
      N('pid.ti', { label: 'Nachstellzeit Ti', unit: 's', min: 5, max: 1000, zero: true, by: 1, help: 'Wie schnell eine bleibende Abweichung ausgeglichen wird. Kleiner ist schneller. 0 schaltet den Anteil ab.' }),
      N('pid.td', { label: 'Vorhaltezeit Td', unit: 's', min: 0, max: 60, by: 0.5, help: 'Bremst, wenn sich die Temperatur schnell ändert. Zu groß macht die Heizung unruhig.' }),
      N('brewBoost', { label: 'Zusatzleistung beim Bezug', unit: '%', min: 0, max: 100, by: 5, help: 'Heizt sofort mit, sobald kaltes Wasser in den Boiler läuft. Bricht die Temperatur im Bezug stark ein, höher stellen.' }),
      N('sensorOffset', { label: 'Korrektur des Sensors', unit: 'K', min: 0, max: 20, by: 0.5, help: 'Wird vom Messwert abgezogen, weil der Sensor außen am Boiler sitzt. Gilt nicht im Dampfbetrieb.' })),
    parts,
  ];
}

function flushPage() {
  const msg = h('p', { class: 'msg', role: 'status' });
  const steps = [h('span'), h('span'), h('span'), h('span')];
  const start = h('button', { class: 'btn primary', onclick: () => act(start, msg, () => command('backflush_start', (s) => s.state === 'backflush')) }, 'Programm starten');
  const stop = h('button', { class: 'btn', onclick: () => act(stop, msg, () => command('backflush_stop', (s) => s.state !== 'backflush')) }, 'Abbrechen');
  const items = steps.map((s) => h('li', null, h('p', null, s)));
  let was = null;
  text(steps[0], 'Blindsieb mit etwas Reiniger in den Siebträger legen und einspannen.');
  text(steps[1], 'Hier das Programm starten.');
  text(steps[3], 'Siebträger abnehmen und ausspülen. Danach das Programm einmal ohne Reiniger wiederholen.');
  live = (s) => {
    const on = s.state === 'backflush';
    if (on) was = s.backflushCycle ? 'run' : was === 'run' ? 'run' : 'wait';
    const now = on ? 2 : was === 'run' ? 3 : 0;
    if (!on && was === 'wait') was = null;
    items.forEach((li, i) => { li.classList.toggle('now', i === now || (now === 0 && i === 1)); if (i === now) li.setAttribute('aria-current', 'step'); else li.removeAttribute('aria-current'); });
    // Ein Taster darf nach dem Programm nicht noch einmal gedrückt werden, das wäre ein Bezug gegen das Blindsieb.
    const latching = settings.hw.brew.toggle;
    text(steps[2], on && s.backflushCycle ? `Durchgang ${s.backflushCycle} von ${settings.backflush.cycles} läuft. ${latching ? 'Der Brühschalter bleibt an.' : 'Den Brühtaster nicht drücken, das bricht ab.'}`
      : latching ? 'Brühschalter an der Maschine einschalten. Die Pumpe startet erst dann. Nach dem letzten Durchgang wieder ausschalten.'
        : 'Brühtaster an der Maschine einmal kurz drücken. Die Pumpe startet erst dann. Das Programm endet von selbst, danach nicht mehr drücken.');
    show(start, !on); show(stop, on);
    start.disabled = stale || draft.size > 0 || !['heating', 'soaking', 'ready'].includes(s.state);
    stop.disabled = stale;
    const hint = on ? '' : !s.on ? 'Zum Starten die Maschine einschalten.' : draft.size ? 'Zuerst die Änderungen speichern oder verwerfen.' : '';
    text(offNote, hint);
    show(offNote, !!hint);
  };
  const offNote = h('p', { class: 'quiet' });
  return [
    h('p', null, 'Rückspülen reinigt Ventil und Brühgruppe. Mit Reiniger etwa einmal pro Woche, ohne Reiniger gern täglich.'),
    h('ol', { class: 'steps' }, items),
    h('div', { class: 'actions' }, start, stop), offNote, msg,
    h('div', { class: 'fields' },
      N('backflush.cycles', { label: 'Durchgänge', min: 1, max: 20, by: 1 }),
      N('backflush.fill', { label: 'Druck aufbauen', unit: 's', min: 2, max: 15, by: 1, help: 'Pumpe an, Ventil offen zur Gruppe.' }),
      N('backflush.flush', { label: 'Druck ablassen', unit: 's', min: 3, max: 30, by: 1, help: 'Pumpe aus, das Ventil spült in die Schale.' })),
  ];
}

function scalePage() {
  const msg = h('p', { class: 'msg', role: 'status' });
  const status = h('p', null);
  const tare = h('button', { class: 'btn', onclick: () => act(tare, msg, () => command('tare')) }, 'Tara');
  const forget = h('button', { class: 'btn danger', onclick: async () => {
    if (!await ask({ title: 'Waage vergessen?', body: 'Die Maschine verbindet sich danach mit der ersten passenden Waage, die sie findet.', ok: 'Vergessen', danger: true })) return;
    act(forget, msg, async () => { await command('scale_forget'); await loadSettings(); return 'Die Waage ist vergessen.'; });
  } }, 'Waage vergessen');
  live = (s) => {
    const link = scaleText(s);
    const { name, address } = settings.scale;
    text(status, link ? `${link[0].toUpperCase()}${link.slice(1)}.${address ? ` Gemerkt ist ${name || address}.` : ''}` : `Verbunden mit ${name || address || 'der Waage'}, zeigt ${num(s.weight)} g.`);
    tare.disabled = stale || !!link;
    show(forget, !!address);
    forget.disabled = stale;
  };
  return [
    h('p', null, 'Unterstützt werden Bookoo, Acaia, Decent, WeighMyBru und Felicita. Schalte die Waage ein und lege sie in die Nähe der Maschine, der Rest geht von selbst.'),
    status, h('div', { class: 'actions' }, tare, forget), msg,
    h('div', { class: 'fields' },
      B('scale.enabled', { label: 'Waage verwenden' }),
      B('scale.autoTare', { label: 'Beim Bezug automatisch tarieren' }),
      B('scale.timer', { label: 'Timer der Waage mitlaufen lassen' }),
      N('scale.lag', { label: 'Nachtropfzeit', unit: 's', min: 0, max: 4, by: 0.1, help: 'Um diese Zeit stoppt die Pumpe früher, damit das Gewicht am Ende passt. Darin stecken das Nachtropfen und die Verzögerung der Waage. Ist zu viel in der Tasse, höher stellen.' }),
      B('scale.learnLag', { label: 'Nachtropfzeit selbst nachlernen', help: 'Die Maschine passt den Wert nach jedem Bezug an. Lass die Tasse dafür stehen, bis nichts mehr tropft.' })),
    h('p', { class: 'quiet' }, 'Das Zielgewicht stellst du bei der jeweiligen Bohne ein.'),
  ];
}

function grinderPage() {
  const msg = h('p', { class: 'msg', role: 'status' });
  const learned = h('p', null);
  const reset = h('button', { class: 'btn', onclick: async () => {
    if (!await ask({ title: 'Mühle neu lernen?', body: 'Sinnvoll nach einem Wechsel der Mühle oder der Mahlscheiben. Bisherige Bezüge zählen dann nicht mehr für die Empfehlung. Trag danach bei deinen Bohnen den neuen Mahlgrad ein.', ok: 'Neu lernen' })) return;
    act(reset, msg, async () => { applySettings(await api('/api/settings', { grinder: { slope: 0, trust: 0, since: state.shotSeq } })); return 'Die Maschine lernt die Mühle ab jetzt neu.'; });
  } }, 'Mühle neu lernen');
  live = () => {
    const { effect, trust } = settings.grinder;
    text(learned, `Ein Schritt feiner macht den Bezug etwa ${num(effect * 100, 0)} % langsamer. ${trust > 0 ? 'Das ist aus deinen Bezügen gelernt.' : 'Das ist noch eine Annahme. Sobald du den Mahlgrad verstellst und danach einen Kaffee beziehst, lernt die Maschine den echten Wert.'}`);
    reset.disabled = stale;
  };
  return [
    h('p', null, 'Trag bei jeder Bohne den Mahlgrad ein. Nach jedem Bezug mit Waage vergleicht die Maschine die Zeit mit der Zielzeit und sagt dir, ob und wie weit du die Mühle verstellen solltest.'),
    learned, h('div', { class: 'actions' }, reset), msg,
    h('div', { class: 'fields' },
      N('grinder.step', { label: 'Kleinster Schritt', min: 0.01, max: 10, by: 0.1, help: 'Die kleinste Verstellung auf deiner Skala, zum Beispiel 1 bei einer Mühle mit Rasten oder 0,1 bei einer stufenlosen.' }),
      C('grinder.finerIsLower', { label: 'Feiner mahlen heißt', options: [[true, 'kleinere Zahl'], [false, 'größere Zahl']], help: 'Änderst du das, lernt die Maschine die Mühle neu.' })),
    h('p', { class: 'quiet' }, 'Verglichen werden nur Bezüge mit gleicher Bohne und gleicher Pulvermenge. Die Mühle hält etwas altes Mahlgut zurück, deshalb nach dem Verstellen erst etwa 3 g durchmahlen und wegwerfen.'),
  ];
}

let hwEdit = null;
let hwNote = '';
function hardwarePage() {
  const first = !settings.hw.confirmed;
  if (!hwEdit) {
    hwEdit = structuredClone(settings.hw);
    if (first) hwEdit.heaterActiveHigh = hwEdit.pumpActiveHigh = hwEdit.valveActiveHigh = null;
  }
  const hw = hwEdit;
  const msg = h('p', { class: 'msg', role: 'status' });
  const dirty = h('p', { class: 'warn' });
  const changed = () => JSON.stringify(hw) !== JSON.stringify(settings.hw);
  const mark = () => {
    text(dirty, first ? '' : changed() ? 'Noch nicht übernommen' : '');
    save.disabled = !first && !changed();
  };
  const field = (make, path, o) => {
    const keys = path.split('.');
    const last = keys.pop();
    const target = keys.reduce((obj, k) => obj[k], hw);
    return make({ ...o, get: () => target[last], set: (v) => { target[last] = v; mark(); } });
  };
  const level = [[true, 'Signal hoch (High)'], [false, 'Signal niedrig (Low)']];
  const sw = (key, label) => {
    const more = h('div', null,
      field(choiceField, key + '.toggle', { label: label + ': Bauart', options: [[true, 'Schalter, rastet ein'], [false, 'Taster']] }),
      field(choiceField, key + '.normallyClosed', { label: label + ': Kontakt', options: [[false, 'Schließer'], [true, 'Öffner']] }));
    show(more, hw[key].enabled);
    const onoff = field(toggleField, key + '.enabled', { label: label + ' angeschlossen' });
    onoff.addEventListener('click', () => show(more, hw[key].enabled));
    return h('div', null, onoff, more);
  };
  const save = h('button', { class: 'btn danger', onclick: async () => {
    if ([hw.heaterActiveHigh, hw.pumpActiveHigh, hw.valveActiveHigh].includes(null)) { text(msg, 'Bitte bei Heizung, Pumpe und Ventil angeben, welches Signal einschaltet.'); return; }
    const high = (v) => v ? 'Signal hoch' : 'Signal niedrig';
    if (!await ask({
      title: 'Hardware übernehmen?', danger: true, ok: 'Übernehmen und neu starten',
      body: [h('dl', { class: 'facts' }, [['Heizung', hw.heaterActiveHigh], ['Pumpe', hw.pumpActiveHigh], ['Ventil', hw.valveActiveHigh]].flatMap(([k, v]) => [h('dt', null, k), h('dd', null, 'ein bei ' + high(v))])),
        'Ist die Angabe zur Heizung falsch, heizt die Maschine ab dem Neustart dauerhaft, auch wenn sie ausgeschaltet ist. Bleib dabei und halte den Netzstecker griffbereit.'],
      confirm: 'Ich habe die Angaben an der Platine geprüft und bleibe an der Maschine.',
    })) return;
    const sent = { ...hw, confirmed: true };
    let lost = false;
    hwNote = '';
    act(save, msg, async () => {
      await restartWith('Die Maschine startet neu. Die Heizlampe muss jetzt aus bleiben. Leuchtet sie, sofort den Netzstecker ziehen.', async () => {
        // Die Maschine speichert und startet in einem Zug neu, oder sie lehnt beides ab.
        const answer = await api('/api/settings', { hw: sent }).catch((e) => {
          if (!e.offline) throw e;
        });
        if (!answer) return lost = true; // vielleicht gespeichert: auf den Neustart warten und dann nachsehen
        const { restarting, ...next } = answer;
        hwEdit = null;
        applySettings(next);
        if (route[1] === 'hardware') renderPage();
        return !!restarting;
      }, async (restarted) => {
        if (lost) await loadSettings();
        const applied = JSON.stringify(settings.hw) === JSON.stringify(sent);
        // Erst nach dem Neustart gilt das neue Signal, vorher wäre die Lampe in jedem Fall dunkel.
        hwCheck = restarted && applied;
        hwNote = hwCheck ? '' : applied || stale ? 'Keine Antwort. Vielleicht gelten die Angaben trotzdem. Prüfe die Heizlampe: Leuchtet sie, sofort den Netzstecker ziehen.' : 'Die Angaben sind nicht angekommen. Bitte noch einmal versuchen.';
        if (route[1] === 'hardware') { renderPage(); scrollTo(0, 0); } else location.hash = '#einstellungen/hardware';
      }, 40000);
    });
  } }, first ? 'Hardware bestätigen' : 'Hardware übernehmen');
  mark();
  const check = hwCheck && h('div', { class: 'danger-box', role: 'alert' }, h('h2', null, 'Jetzt die Heizlampe prüfen'),
    h('p', null, 'Nach dem Neustart ist die Maschine aus. Die originale Heizlampe hängt direkt an der Heizung und muss dunkel sein. Leuchtet sie, sofort den Netzstecker ziehen: Dann ist das Signal der Heizung falsch eingestellt.'),
    h('div', { class: 'actions' }, h('button', { class: 'btn', onclick: () => { hwCheck = false; renderPage(); } }, 'Die Lampe ist aus')));
  const noTemp = h('p', { class: 'warn' }, 'Der Temperatursensor liefert gerade keine Werte. Prüfe Sensortyp, Stecker und Kabel.');
  live = (s) => show(noTemp, !stale && !Number.isFinite(s.temp));
  return [
    check, hwNote && h('p', { class: 'warn', role: 'status' }, hwNote),
    first && h('p', null, 'Die Maschine hat keine sicheren Angaben zur Verdrahtung gefunden. Bis du sie bestätigst, bleiben Heizung, Pumpe und Ventil abgeschaltet.'),
    h('div', { class: 'danger-box' }, h('h2', null, 'Falsche Angaben sind gefährlich'),
      h('p', null, 'Ein falsches Signal für die Heizung bedeutet, dass sie dauerhaft läuft. Ändere hier nur etwas, wenn du an der Verkabelung gearbeitet hast. Welches Signal gilt, steht am Relais oder in deiner alten CleverCoffee-Einstellung („High Trigger“ ist hoch, „Low Trigger“ ist niedrig).')),
    h('div', { class: 'fields' },
      field(choiceField, 'heaterActiveHigh', { label: 'Heizung schaltet ein bei', options: level }),
      field(choiceField, 'pumpActiveHigh', { label: 'Pumpe schaltet ein bei', options: level }),
      field(choiceField, 'valveActiveHigh', { label: 'Ventil schaltet ein bei', options: level }),
      field(choiceField, 'sensor', { label: 'Temperatursensor', options: [[0, 'TSIC 306'], [1, 'DS18B20']] }), noTemp,
      sw('brew', 'Brühschalter'), sw('steam', 'Dampfschalter'), sw('power', 'Netzschalter')),
    h('p', { class: 'quiet' }, 'Den Heißwasserschalter kennt die Firmware nicht. Er ist original verdrahtet und funktioniert unabhängig.'),
    dirty, msg, h('div', { class: 'actions' }, save),
  ];
}
let hwCheck = false;

function wifiPage() {
  const msg = h('p', { class: 'msg', role: 'status' });
  const list = h('div', { class: 'nets' });
  const form = { ssid: '', password: '' };
  let found = [];
  const status = h('p', null);
  live = () => text(status, !info ? 'Lade …' : info.ap ? 'Die Maschine spannt gerade ihr eigenes Einrichtungsnetz auf.' : `Verbunden mit ${info.ssid} (${info.rssi} dBm), Adresse ${info.ip}.`);
  const ssid = textField({ label: 'Netzwerkname', max: 32, get: () => form.ssid, set: (v) => { form.ssid = v; } });
  const pass = textField({ label: 'WLAN-Passwort', type: 'password', max: 64, get: () => form.password, set: (v) => { form.password = v; } });
  const scan = h('button', { class: 'btn', onclick: () => act(scan, msg, async () => {
    text(scan, 'Sucht …');
    try {
      const { networks } = await during('Sucht nach Netzwerken …', () => api('/api/wifi/scan', undefined, 20000));
      found = networks;
      list.replaceChildren(...networks.map((n) => h('button', { onclick: () => { form.ssid = n.ssid; ssid.reset(); pass.input.focus(); } },
        h('span', null, n.ssid), h('span', { class: 'quiet' }, `${n.rssi > -60 ? 'starkes' : n.rssi > -75 ? 'mittleres' : 'schwaches'} Signal${n.secure ? '' : ', offen'}`))));
      if (!networks.length) list.replaceChildren(h('p', null, 'Kein Netzwerk gefunden.'));
    } finally { text(scan, 'Netzwerke suchen'); }
  }) }, 'Netzwerke suchen');
  const fallback = 'Klappt es nicht, öffnet die Maschine nach etwa 3 Minuten das Netz „Silvia-Setup“ (Passwort „CleverCoffee“). Verbinde dich damit und öffne http://192.168.4.1.';
  const join = h('button', { class: 'btn primary', onclick: async () => {
    form.ssid = form.ssid.trim();
    if (!form.ssid) { text(msg, 'Bitte ein Netzwerk wählen oder eingeben.'); return; }
    if (!form.password && found.some((n) => n.ssid === form.ssid && n.secure)) { text(msg, 'Dieses Netzwerk braucht ein Passwort.'); pass.input.focus(); return; }
    if (form.password && form.password.length < 8) { text(msg, 'Ein WLAN-Passwort hat mindestens 8 Zeichen.'); return; }
    if (!await ask({ title: `Mit „${form.ssid}“ verbinden?`, body: [`Die Maschine startet neu. Danach erreichst du sie in diesem Netzwerk unter http://${settings.hostname}.local.`, fallback], ok: 'Verbinden' })) return;
    act(join, msg, () => restartWith(`Die Maschine wechselt in das WLAN „${form.ssid}“. Verbinde auch dieses Gerät damit und öffne http://${settings.hostname}.local. ${fallback}`, () => api('/api/wifi', form)));
  } }, 'Verbinden');
  return [
    status, h('div', { class: 'actions' }, scan), list,
    h('div', { class: 'fields' }, ssid, pass), msg, h('div', { class: 'actions' }, join),
    h('div', { class: 'fields' }, bind(textField, 'hostname', { label: 'Name im Netzwerk', max: 32, help: 'Kleinbuchstaben, Ziffern und Bindestriche. Die Adresse ist dieser Name mit .local am Ende. Gilt nach einem Neustart.' })),
  ];
}

function authPage() {
  const msg = h('p', { class: 'msg', role: 'status' });
  const form = { username: 'silvia', password: '' };
  const user = textField({ label: 'Benutzername', max: 32, autocomplete: 'username', get: () => form.username, set: (v) => { form.username = v; } });
  const pass = textField({ label: 'Neues Passwort', type: 'password', max: 64, autocomplete: 'new-password', help: 'Mindestens 8 Zeichen.', get: () => form.password, set: (v) => { form.password = v; } });
  const on = h('button', { class: 'btn primary', onclick: () => {
    if (!form.username.trim() || form.password.length < 8) { text(msg, 'Bitte einen Benutzernamen und ein Passwort mit mindestens 8 Zeichen eingeben.'); return; }
    act(on, msg, async () => { await api('/api/auth', { enabled: true, ...form }); location.reload(); });
  } });
  const off = h('button', { class: 'btn danger', onclick: async () => {
    if (!await ask({ title: 'Passwortschutz ausschalten?', body: 'Jeder im WLAN kann die Maschine dann bedienen und Einstellungen ändern.', ok: 'Ausschalten', danger: true })) return;
    act(off, msg, async () => { await api('/api/auth', { enabled: false, username: form.username, password: '' }); info.authEnabled = false; paint(); });
  } }, 'Ausschalten');
  const status = h('p', null);
  live = () => {
    const active = !!info && info.authEnabled;
    text(status, !info ? 'Lade …' : active ? 'Der Passwortschutz ist eingeschaltet.' : 'Ohne Passwort kann jeder in deinem WLAN die Maschine bedienen.');
    text(on, active ? 'Passwort ändern' : 'Passwortschutz einschalten');
    show(off, active);
  };
  return [
    status,
    h('p', null, 'Findet die Maschine ihr WLAN etwa 3 Minuten lang nicht, öffnet sie das Einrichtungsnetz „Silvia-Setup“. Dessen Passwort „CleverCoffee“ ist öffentlich bekannt. Nur der Passwortschutz hier verhindert, dass dann jeder in Funkreichweite die Maschine bedienen und umstellen kann.'),
    h('div', { class: 'fields' }, user, pass), msg, h('div', { class: 'actions' }, on, off),
    h('p', { class: 'quiet' }, 'Die Übertragung im WLAN ist nicht verschlüsselt. Nimm kein Passwort, das du auch woanders benutzt.'),
  ];
}

function otaPage() {
  const msg = h('p', { class: 'msg', role: 'status' });
  const bar = h('progress', { max: 100, hidden: true });
  const file = h('input', { type: 'file', accept: '.bin', class: 'plain', 'aria-label': 'Firmware-Datei' });
  const note = h('p', { class: 'warn' });
  const off = h('button', { class: 'btn', onclick: () => act(off, msg, () => command('off', (s) => s.state === 'standby')) }, 'Maschine ausschalten');
  const installed = h('p', null);
  let running = false;
  const go = h('button', { class: 'btn primary', onclick: async () => {
    const f = file.files[0];
    if (!f) { text(msg, 'Bitte zuerst die Datei firmware.bin auswählen.'); return; }
    if (new Uint8Array(await f.slice(0, 1).arrayBuffer())[0] !== 0xe9) { text(msg, 'Das ist keine Firmware-Datei für den ESP32.'); return; }
    if (!await ask({ title: 'Firmware installieren?', body: `„${f.name}“ wird übertragen. Danach startet die Maschine neu. Schalte sie währenddessen nicht ab.`, ok: 'Installieren' })) return;
    act(go, msg, async () => {
      running = true;
      show(bar, true);
      paint();
      try {
        await restartWith('Das Update ist übertragen. Die Maschine startet neu, die Seite lädt sich danach selbst neu.',
          () => during('Das Update wird übertragen. Bitte die Maschine nicht ausschalten.', () => upload(f, (p) => { bar.value = p; })), () => location.reload());
        return 'Übertragen. Die Maschine startet neu.';
      } finally { running = false; show(bar, false); paint(); }
    });
  } }, 'Update installieren');
  live = (s) => {
    const idle = s.state === 'standby' || s.state === 'unconfigured';
    text(installed, `Installiert ist Version ${info ? info.version : '…'}. Einstellungen und Bezüge bleiben beim Update erhalten.`);
    text(note, idle ? '' : 'Ein Update geht nur bei ausgeschalteter Maschine.');
    show(off, !idle && s.on);
    off.disabled = stale;
    file.disabled = running;
    go.disabled = stale || !idle || running;
  };
  return [
    installed, note, h('div', { class: 'actions' }, off), file, bar, msg, h('div', { class: 'actions' }, go),
  ];
}

function upload(file, progress) {
  return new Promise((resolve, reject) => {
    const x = new XMLHttpRequest();
    x.open('POST', '/api/ota');
    x.setRequestHeader('X-Silvia', '1');
    x.setRequestHeader('Content-Type', 'application/octet-stream');
    x.upload.onprogress = (e) => progress(e.loaded / e.total * 100);
    x.onerror = () => reject(new Error('Die Übertragung ist abgebrochen. Die bisherige Firmware bleibt aktiv.'));
    x.onload = () => {
      if (x.status < 300) return resolve();
      let error;
      try { error = JSON.parse(x.responseText).error; } catch { error = ''; }
      reject(new Error(error || `Fehler ${x.status}`));
    };
    x.send(file);
  });
}

function backupPage() {
  const msg = h('p', { class: 'msg', role: 'status' });
  const save = h('button', { class: 'btn primary', onclick: () => act(save, msg, async () => {
    const { limits, ...data } = await api('/api/settings');
    const a = h('a', { href: URL.createObjectURL(new Blob([JSON.stringify(data, null, 2)], { type: 'application/json' })), download: `silvia-einstellungen-${new Date().toLocaleDateString('sv')}.json` });
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 10000);
  }) }, 'Sicherung herunterladen');
  const file = h('input', { type: 'file', accept: '.json,application/json', class: 'plain', 'aria-label': 'Sicherungsdatei' });
  const load = h('button', { class: 'btn', onclick: async () => {
    text(msg, '');
    msg.classList.remove('ok');
    const f = file.files[0];
    if (!f) { text(msg, 'Bitte zuerst eine Sicherungsdatei auswählen.'); return; }
    let data;
    try { data = JSON.parse(await f.text()); } catch { data = null; }
    if (data && data.hardware) { text(msg, 'Das ist eine Datei der alten CleverCoffee-Firmware. Sie passt nicht zu dieser Version.'); return; }
    if (!data || !Array.isArray(data.beans) || !data.pid) { text(msg, 'Das ist keine Sicherung dieser Maschine.'); return; }
    const { limits, hw, ...rest } = data;
    rest.beans = plainBeans(rest.beans);
    if (rest.scale) { const { name, address, drip, ...scale } = rest.scale; rest.scale = scale; }
    if (rest.grinder) { const { since, ...grinder } = rest.grinder; rest.grinder = grinder; } // zählt Bezüge dieser einen Maschine
    if (!await ask({ title: 'Einstellungen ersetzen?', body: [`Die Sicherung enthält ${rest.beans.length === 1 ? '1 Bohne' : rest.beans.length + ' Bohnen'}: ${rest.beans.map((b) => b.name).join(', ')}.`, 'Alle jetzigen Einstellungen und Bohnen werden ersetzt. Die Angaben zur Verdrahtung bleiben, wie sie sind.'], ok: 'Ersetzen', danger: true })) return;
    act(load, msg, async () => { applySettings(await api('/api/settings', rest)); draft.clear(); invalid.clear(); paintSavebar(); return 'Einstellungen wiederhergestellt.'; });
  } }, 'Wiederherstellen');
  return [
    h('p', null, 'Die Sicherung enthält alle Einstellungen und Bohnen, aber keine Passwörter und keine Bezüge.'),
    h('div', { class: 'actions' }, save),
    h('h2', null, 'Wiederherstellen'), file, h('div', { class: 'actions' }, load), msg,
  ];
}

function systemPage() {
  const msg = h('p', { class: 'msg', role: 'status' });
  const restart = h('button', { class: 'btn', onclick: async () => {
    if (await ask({ title: 'Maschine neu starten?', body: 'Heizung, Pumpe und Ventil gehen dabei aus.', ok: 'Neu starten' })) act(restart, msg, () => restartWith('Die Maschine startet neu.', () => command('restart')));
  } }, 'Neu starten');
  const box = h('div', { class: 'page' }, h('p', null, 'Lade …'));
  let shown = null;
  live = () => { if (info && info !== shown) { shown = info; box.replaceChildren(...systemFacts()); } };
  return [box, msg, h('div', { class: 'actions' }, restart)];
}

function systemFacts() {
  const up = info.uptimeS;
  const facts = [['Version', info.version], ['ESP-IDF', info.idf], ['Läuft seit', up > 86400 ? `${Math.floor(up / 86400)} Tagen` : up > 3600 ? `${Math.floor(up / 3600)} h ${Math.floor(up % 3600 / 60)} min` : `${Math.floor(up / 60)} min`],
    ['Letzter Start', info.reset], ['Freier Speicher', `${num(info.heapFree / 1024, 0)} KB`], ['Adresse', info.ip], ['Name', `${info.hostname}.local`], ['Waage', info.scale]];
  return [
    h('dl', { class: 'facts' }, facts.flatMap(([k, v]) => [h('dt', null, k), h('dd', null, String(v))])),
    info.importNotes.length > 0 && h('div', null, h('h2', null, 'Aus der alten Firmware übernommen'), h('ul', { class: 'bullets' }, info.importNotes.map((n) => h('li', null, n)))),
  ].filter(Boolean);
}

const PAGES = {
  regelung: ['Regelung', () => settings.plant.valid ? 'ausgemessen' : `Kp ${short(settings.pid.kp)}`, tunePage],
  aufheizen: ['Aufheizen', () => settings.overheat ? 'schnell' : 'ohne Überheizen', () => [
    h('p', null, 'Der Boiler ist in wenigen Minuten heiß, die schwere Brühgruppe braucht länger. „Bereit“ erscheint erst, wenn beide so weit sind.'),
    h('div', { class: 'fields' },
      B('overheat', { label: 'Schnell aufheizen', help: 'Heizt den Boiler vorübergehend bis 115 °C, damit die Brühgruppe schneller warm wird, und schaltet rechtzeitig wieder ab. Solange der Boiler zu heiß ist, spült der Brühschalter nur. Ausgeschaltet heizt die Maschine direkt auf Brühtemperatur. Kaffee geht dann schon nach wenigen Minuten, aber mit kühler Gruppe. „Bereit“ kommt nach einem Kaltstart erst nach rund 35 statt 21 Minuten, also nicht mehr vor der Abschaltung der Silvia E nach 30 Minuten.' }),
      N('readyBand', { label: 'Toleranz für „Bereit“', unit: 'K', min: 0.2, max: 2, by: 0.1, help: 'So weit darf die Temperatur nach oben und unten vom Ziel abweichen, damit „Bereit“ erscheint und die Lampe blinkt. Bei 0,5 und einem Ziel von 94 °C also von 93,5 bis 94,5 °C.' }),
      N('coast', { label: 'Heizung früher abschalten', unit: 's', min: 2, max: 40, by: 1, help: 'So lange steigt die Temperatur nach dem Abschalten noch weiter. Die Maschine lernt den Wert bei jedem Kaltstart selbst.' }))]],
  dampf: ['Dampf', () => `${short(settings.steamTemp)} °C`, () => [h('div', { class: 'fields' },
    N('steamTemp', { label: 'Dampftemperatur', unit: '°C', min: settings.limits.steamTemp[0], max: settings.limits.steamTemp[1], by: 1, help: 'Höher gibt mehr und trockeneren Dampf. Das eingebaute Dampfthermostat begrenzt unabhängig davon bei etwa 140 °C.' }))]],
  lampe: ['Lampensignal', () => LAMP[settings.lamp], () => [
    h('p', null, 'Die originale Heizlampe hängt direkt an der Heizung. Sie leuchtet, solange geheizt wird. Damit du ohne Display siehst, wann die Brühtemperatur erreicht ist, kann die Maschine die Lampe kurz blinken lassen.'),
    h('div', { class: 'fields' }, C('lamp', { label: 'Wenn die Maschine bereit ist', stack: true, options: [[0, 'Kein Signal, die Lampe zeigt nur das Heizen'], [1, 'Einmal blinken, sobald die Temperatur erreicht ist'], [2, 'Regelmäßig blinken, solange sie bereit ist']] })),
    h('p', { class: 'quiet' }, 'Lange an heißt: heizt. Kurzes Blinken heißt: bereit. Das Blinken nutzt nur die Leistung, die zum Warmhalten ohnehin nötig ist.')]],
  muehle: ['Mühle', () => settings.grinder.trust > 0 ? 'gelernt' : '', grinderPage],
  waage: ['Waage', () => settings.scale.enabled ? settings.scale.name || 'noch keine gefunden' : 'aus', scalePage],
  schalten: ['Ein- und Ausschalten', () => settings.standbyEnabled ? `aus nach ${short(settings.standbyMin)} min` : 'bleibt an', () => [h('div', { class: 'fields' },
    B('standbyEnabled', { label: 'Automatisch ausschalten' }),
    N('standbyMin', { label: 'Ausschalten nach', unit: 'min', min: 1, max: 240, by: 5, help: 'Gezählt ab der letzten Bedienung.' }),
    C('powerOn', { label: 'Wenn der Strom wiederkommt', stack: true, options: POWER.map((t, i) => [i, t]), help: '„Immer heizen“ passt, wenn du die Maschine über eine Zeitschaltuhr einschaltest. Nach einem Absturz bleibt sie immer aus.' }))]],
  spuelen: ['Rückspülen', () => `${settings.backflush.cycles} Durchgänge`, flushPage],
  hardware: ['Hardware', () => settings.hw.confirmed ? '' : 'nicht bestätigt', hardwarePage],
  wlan: ['WLAN', () => info ? info.ap ? 'Einrichtungsnetz' : info.ssid : '', wifiPage],
  passwort: ['Passwortschutz', () => info ? info.authEnabled ? 'ein' : 'aus' : '', authPage],
  update: ['Firmware-Update', () => info ? info.version : '', otaPage],
  sicherung: ['Sicherung', () => '', backupPage],
  system: ['System', () => '', systemPage],
};
const GROUPS = [['Brühen', ['regelung', 'aufheizen', 'dampf', 'lampe', 'waage', 'muehle']], ['Betrieb und Pflege', ['schalten', 'spuelen']], ['Gerät', ['hardware', 'wlan', 'passwort', 'update', 'sicherung', 'system']]];

function settingsView(sub) {
  const key = PAGES[sub] ? sub : 'regelung';
  const [title, , build] = PAGES[key];
  return h('div', { class: 'settings', 'data-sub': PAGES[sub] ? sub : null },
    h('div', { class: 'index' }, h('h1', null, 'Einstellungen'), GROUPS.map(([name, keys]) => [h('h2', null, name), h('ul', null, keys.map((k) =>
      h('li', null, h('a', { href: '#einstellungen/' + k, 'aria-current': k === key ? 'true' : null }, h('span', null, PAGES[k][0]), h('span', { 'data-info': k })))))])),
    h('div', { class: 'page' }, h('a', { class: 'back', href: '#einstellungen' }, 'Zurück zu den Einstellungen'), h('h1', null, title), build()));
}

function paintIndex() {
  for (const el of document.querySelectorAll('[data-info]')) text(el, PAGES[el.dataset.info][1]());
}

// ---------- Seitenwechsel ----------

let route = ['start'];
let current = '#start';

function renderPage() {
  live = null;
  bound = [];
  show($('v-start'), route[0] === 'start');
  show($('v-page'), route[0] !== 'start');
  if (route[0] === 'start') { chart.draw(); return; }
  let el;
  if (!settings) el = h('p', null, 'Lade Einstellungen …');
  else if (route[0] === 'bohnen') el = route[1] ? beanForm(route[1]) : beanList();
  else if (route[0] === 'bezuege') el = shotList();
  else el = settingsView(route[1]);
  $('v-page').replaceChildren(el);
  paintIndex();
  paint();
}

async function navigate() {
  const hash = location.hash || '#start';
  if (hash === current) return;
  if (hash === '#inhalt') { history.replaceState(null, '', current); $('inhalt').focus(); return; }
  if (beanEdit && beanEdit.dirty && !hash.startsWith('#bohnen/' + beanEdit.sub)) {
    history.replaceState(null, '', current);
    if (!await ask({ title: 'Änderungen an der Bohne verwerfen?', body: 'Sie wurden noch nicht gespeichert.', ok: 'Verwerfen', danger: true })) return;
    beanEdit = null;
    location.hash = hash;
    return;
  }
  beanEdit = null;
  hwEdit = null;
  if (current === '#einstellungen/hardware') hwNote = '';
  invalid.clear();
  text(beanNote, '');
  paintSavebar();
  go(hash);
  scrollTo(0, 0);
  $('inhalt').focus({ preventScroll: true });
}

function go(hash) {
  current = hash;
  route = hash.slice(1).split('/');
  if (!['start', 'bohnen', 'bezuege', 'einstellungen'].includes(route[0])) route = ['start'];
  for (const a of document.querySelectorAll('nav a')) {
    if (a.getAttribute('href') === '#' + route[0]) a.setAttribute('aria-current', 'page'); else a.removeAttribute('aria-current');
  }
  renderPage();
}

addEventListener('hashchange', navigate);
document.addEventListener('visibilitychange', () => {
  if (document.hidden) return;
  backoff = 1000;
  chart.load();
});

go(location.hash || '#start');
connect();
poll();
setInterval(watchdog, 500);
watchdog();
})();
