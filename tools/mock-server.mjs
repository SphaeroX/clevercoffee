// Testserver für die Oberfläche: liefert web/ aus und bildet HTTP-API und WebSocket der Firmware nach.
//
//   node tools/mock-server.mjs [--port 8080] [--host 127.0.0.1] [--speed 1] [--state heating] [--nows]
//
// Zustände setzen, an / oder /mock angehängt (kombinierbar):
//   state=unconfigured|standby|heating|soaking|ready|brewing|flushing|steam|cooldown|backflush|autotune|fault
//   fault=sensor|overtemp|noheat|heattimeout|heaterstuck   scale=off|searching|connecting|connected
//   phase=preinfusion|pause|extraction|done    tuneError=1..5
//   brew=on|off (Brühschalter, beim Taster ist on ein Druck)   steam=on|off (Dampfschalter)   temp=90   speed=10
//   sensor=fail|ok (temp und raw sind null)    storage=fail|ok (Flash nimmt nichts an)
//   ota=fail|ok   stall=5 (so viele Sekunden blockiert ein Upload alle anderen Antworten)
//   ws=off|on   net=off|on (alle API-Antworten bleiben aus)   reset=1
import http from 'node:http';
import { createHash } from 'node:crypto';
import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';

const args = process.argv.slice(2);
const arg = (name, fallback) => {
  const i = args.indexOf('--' + name);
  return i < 0 ? fallback : args[i + 1];
};
const WEB = new URL('../web/', import.meta.url);
const PORT = Number(arg('port', 8080));
const HOST = arg('host', '127.0.0.1');
const DT = 0.2;
const RECOMMENDED = [[95, 93, 90], [92, 90, 87], [94, 92, 89]];

const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));
const round = (v, n = 1) => Number(v.toFixed(n));

function defaultSettings() {
  const sw = { enabled: true, toggle: true, normallyClosed: false };
  return {
    hw: {
      confirmed: true, sensor: 0, heaterActiveHigh: true, pumpActiveHigh: true, valveActiveHigh: true,
      brew: { ...sw }, steam: { ...sw }, power: { ...sw, enabled: false },
    },
    beans: [
      { name: 'Hausmischung', species: 2, roast: 1, temp: 0, preinfuse: 0, pause: 0, target: 28, targetWeight: 36, dose: 18, goal: 0, grind: 12 },
      { name: 'Äthiopien Yirgacheffe', species: 0, roast: 0, temp: 0, preinfuse: 3, pause: 5, target: 30, targetWeight: 40, dose: 18, goal: 0, grind: 9.5 },
      { name: '<b>Napoli</b> & Söhne', species: 1, roast: 2, temp: 89, preinfuse: 0, pause: 0, target: 25, targetWeight: 0, dose: 18, goal: 25, grind: 0 },
    ],
    activeBean: 0,
    pid: { kp: 6, ti: 280, td: 20 },
    plant: { valid: false, gain: 0.0045, delay: 8, loss: 0.0005, ambient: 22 },
    sensorOffset: 0, steamTemp: 120, brewBoost: 45, coast: 30, overheat: true, readyBand: 0.5,
    lamp: 2, powerOn: 0, standbyEnabled: true, standbyMin: 35,
    scale: { enabled: true, autoTare: true, timer: true, lag: 1.2, learnLag: true, name: 'BOOKOO_SC 123456', address: 'c4:be:84:00:11:22' },
    grinder: { step: 0.5, finerIsLower: true, slope: 0, trust: 0, since: 0 },
    backflush: { cycles: 5, fill: 5, flush: 10 }, hostname: 'silvia',
  };
}

let settings = defaultSettings();
let auth = { enabled: false, username: 'silvia', password: '' };
let lastSeq = 7;   // zählt weiter, auch wenn die Liste gelöscht wird
let shots = Array.from({ length: 7 }, (_, i) => {
  const start = 92.6 + (i * 7 % 5) / 5;
  return {
    seq: 7 - i, time: i === 6 ? 0 : Math.floor(Date.now() / 1000) - i * 26000 - 900,
    seconds: round(26 + (i * 3.7) % 6), startC: round(start), minC: round(start - 2 - (i * 1.3) % 2.4), setC: 93,
    grams: i === 4 ? 0 : round(35 + (i * 1.9) % 3), bean: settings.beans[i % 3].name,
    extract: round(21 + (i * 3.7) % 6), goal: i === 6 ? 0 : 28, target: settings.beans[i % 3].targetWeight, dose: 18, grind: settings.beans[i % 3].grind,
  };
});

const sim = {
  state: 'standby', fault: 'none', phase: 'idle', temp: 24, group: 23, power: 0, i: 0, on: false,
  shot: 0, shotWeight: 0, flow: 0, cup: 0, tare: 0, grams: 0, drip: 0, idleS: 0, stateS: 0, phaseS: 0, startC: 0, minC: 0,
  scale: 'off', scaleS: 0, tuneCycle: 0, tuneError: 0, tuneHeat: true, backflushCycle: 0,
  brewSwitch: false, speed: Number(arg('speed', 1)), ws: !args.includes('--nows'), net: true, ota: 'ok', stall: 0, blocked: null, storageOk: true,
  sensorOk: true, stuck: false, held: false, // held: Bezug zu Ende, der rastende Schalter steht noch auf ein
   frozen: false, bootAt: Date.now(), delayed: [], prevTemp: 24, rate: 0,
};
const history = { temp: [], set: [], power: [] };

// Wie die Konfigurationsrevision der Firmware: steigt mit jeder Änderung, egal woher.
let rev = 1;
let seen = JSON.stringify(settings);
function revision() {
  const now = JSON.stringify(settings);
  if (now !== seen) { seen = now; rev++; }
  return rev;
}

const bean = () => settings.beans[settings.activeBean];
const effective = (b) => b.temp || RECOMMENDED[b.species][b.roast];
const goalOf = (b) => b.goal || Math.round(clamp([30, 28, 26][b.roast] * (b.targetWeight ? b.targetWeight / b.dose : 2) / 2, 20, 40));
/** Stark vereinfacht: nur der letzte Bezug zählt. Die echte Empfehlung rechnet components/core/grind.cpp. */
function advise(b) {
  const s = shots.find((x) => x.seq > settings.grinder.since && x.bean === b.name && x.grams && x.extract && (x.grind > 0) === (b.grind > 0));
  if (!s) return { hint: 'none', seconds: 0, grind: 0, shots: 0 };
  const moved = b.grind - s.grind;
  const seconds = s.extract * Math.exp(-0.06 * moved / settings.grinder.step);
  if (moved) return { hint: 'check', seconds: round(seconds), grind: 0, shots: 0 };
  const missing = Math.log(goalOf(b) / seconds);
  if (Math.abs(missing) < 0.1) return { hint: 'fits', seconds: round(seconds), grind: b.grind, shots: 1 };
  const steps = Math.round(missing / 0.06);
  return { hint: missing > 0 ? 'finer' : 'coarser', seconds: round(seconds), grind: b.grind ? round(b.grind - steps * settings.grinder.step, 2) : 0, shots: 1 };
}
// Vereinfacht: überheizen, bis der Gruppe noch 8 K fehlen (die Firmware rechnet das voraus).
const groupRest = () => effective(bean()) - 0.17 * (effective(bean()) - 22);
const charging = () => settings.overheat && ['heating', 'soaking'].includes(sim.state) && sim.group < groupRest() - 8;
const setpoint = () => sim.state === 'steam' ? settings.steamTemp : sim.on ? charging() ? 115 : effective(bean()) : 0;
const tooHot = () => sim.temp > effective(bean()) + 8;
const busy = () => ['brewing', 'flushing', 'backflush', 'autotune'].includes(sim.state);

function enter(state) {
  sim.state = state;
  sim.stateS = 0;
  sim.idleS = 0;
}

function resume() {
  const set = effective(bean());
  enter(sim.temp > set + 3 ? 'cooldown' : sim.temp < set - 3 ? 'heating' : sim.group < groupRest() - 2 ? 'soaking' : 'ready');
}

function powerOff() {
  sim.on = false;
  sim.phase = 'idle';
  enter('standby');
}

function startShot() {
  if (sim.scale === 'connected' && settings.scale.autoTare) sim.tare = sim.grams;
  Object.assign(sim, { shot: 0, shotWeight: 0, flow: 0, cup: sim.grams, drip: 0, phaseS: 0, startC: sim.temp, minC: sim.temp });
  sim.phase = bean().preinfuse > 0 ? 'preinfusion' : 'extraction';
  enter('brewing');
}

function endShot() {
  sim.phase = 'idle';
  sim.held = settings.hw.brew.toggle && sim.brewSwitch;
  sim.drip = 1.2 * sim.flow;
  resume();
  if (sim.shot < 5) return;
  shots.unshift({
    seq: ++lastSeq, time: Math.floor(Date.now() / 1000), seconds: round(sim.shot),
    startC: round(sim.startC), minC: round(sim.minC), setC: effective(bean()),
    grams: sim.scale === 'connected' ? round(sim.shotWeight + sim.drip) : 0, bean: bean().name,
    extract: round(Math.max(0, sim.shot - (bean().preinfuse ? bean().preinfuse + bean().pause : 0))), goal: goalOf(bean()), target: bean().targetWeight, dose: bean().dose, grind: bean().grind,
  });
  shots = shots.slice(0, 30);
  if (sim.scale === 'connected' && settings.scale.learnLag) settings.scale.lag = round(settings.scale.lag + 0.35 * (1.2 - settings.scale.lag), 2);
}

function setBrewSwitch(on) {
  if (!settings.hw.brew.toggle) {
    if (!on) return;
    on = !(['brewing', 'flushing'].includes(sim.state) || (sim.state === 'backflush' && sim.backflushCycle > 0));
  } else if (on === sim.brewSwitch) return;
  sim.brewSwitch = on && settings.hw.brew.toggle;
  if (!on) sim.held = false;
  sim.idleS = 0;
  if (on && sim.state === 'standby') { sim.on = true; resume(); }
  if (on && ['heating', 'soaking', 'ready'].includes(sim.state)) startShot();
  else if (on && (sim.state === 'cooldown' || (['heating', 'soaking', 'ready'].includes(sim.state) && tooHot()))) enter('flushing');
  else if (on && sim.state === 'backflush' && sim.backflushCycle === 0) { sim.backflushCycle = 1; sim.phaseS = 0; }
  else if (!on && sim.state === 'brewing') endShot();
  else if (!on && sim.state === 'flushing') resume();
  else if (!on && sim.state === 'backflush' && sim.backflushCycle > 0) resume();
}

function command(cmd) {
  const s = sim.state;
  const no = (error) => ({ status: 409, error });
  switch (cmd) {
    case 'on':
      if (s === 'unconfigured') return no('Zuerst die Hardware bestätigen.');
      if (s === 'fault') return no('Zuerst den Fehler quittieren.');
      if (!sim.on) { sim.on = true; resume(); }
      return null;
    case 'off': if (s !== 'fault' && s !== 'unconfigured') powerOff(); return null;
    case 'steam_on':
      if (!sim.on || busy()) return no('Dampf geht nur, wenn die Maschine an ist und gerade nichts läuft.');
      enter('steam');
      return null;
    case 'steam_off': if (s === 'steam') resume(); return null;
    case 'backflush_start':
      if (!['heating', 'soaking', 'ready'].includes(s)) return no('Rückspülen geht nur, wenn die Maschine an ist und gerade nichts läuft.');
      if (sim.brewSwitch) return no('Zuerst den Brühschalter ausschalten.');
      if (tooHot()) return no('Der Boiler ist zum Durchwärmen gerade zu heiß, bitte warten, bis er abgekühlt ist.');
      sim.backflushCycle = 0;
      enter('backflush');
      return null;
    case 'backflush_stop': if (s === 'backflush') resume(); return null;
    case 'autotune_start':
      if (!['soaking', 'ready'].includes(s) || groupRest() - sim.group > 5) return no('Autotune geht erst, wenn die Maschine durchgewärmt ist und der Boiler auf Brühtemperatur steht.');
      Object.assign(sim, { tuneCycle: 0, tuneError: 0, tuneHeat: true });
      enter('autotune');
      return null;
    case 'autotune_stop': if (s === 'autotune') { sim.tuneError = 5; resume(); } return null;
    case 'clear_fault':
      if (s !== 'fault') return null;
      if (sim.fault === 'overtemp' && sim.temp > 130) return no('Der Boiler ist noch zu heiß. Bitte abkühlen lassen.');
      if (sim.fault === 'heaterstuck' && (sim.stuck || sim.temp > 130)) return no('Der Boiler ist noch heiß oder wird heißer. Bitte den Netzstecker ziehen.');
      sim.fault = 'none';
      powerOff();
      return null;
    case 'clear_shots': shots = []; return null;
    case 'tare':
      if (sim.scale !== 'connected') return no('Die Waage ist nicht verbunden.');
      sim.tare = sim.grams;
      return null;
    case 'scale_forget':
      Object.assign(settings.scale, { name: '', address: '' });
      sim.scale = settings.scale.enabled && sim.on ? 'searching' : 'off';
      sim.scaleS = 0;
      return null;
    case 'restart':
      if (busy()) return no('Während eines laufenden Vorgangs ist kein Neustart möglich.');
      restart();
      return null;
    default: return { status: 400, error: 'Unbekannter Befehl.' };
  }
}

function restart() {
  setTimeout(() => {
    sim.net = false;
    for (const s of sockets) s.destroy();
    powerOff();
    sim.tuneError = 0;
    rev = 1;
    if (!settings.hw.confirmed) enter('unconfigured');
    setTimeout(() => { sim.net = true; sim.bootAt = Date.now() - 2000; }, 4000);
  }, 700);
}

function stepScale() {
  const wanted = settings.scale.enabled && sim.on;
  if (sim.frozen) return;
  sim.scaleS += DT;
  if (!wanted) { sim.scale = 'off'; sim.scaleS = 0; }
  else if (sim.scale === 'off') { sim.scale = 'searching'; sim.scaleS = 0; }
  else if (sim.scale === 'searching' && sim.scaleS > 4) { sim.scale = 'connecting'; sim.scaleS = 0; }
  else if (sim.scale === 'connecting' && sim.scaleS > 2) {
    sim.scale = 'connected';
    Object.assign(settings.scale, { name: 'BOOKOO_SC 123456', address: 'c4:be:84:00:11:22' });
  }
}

function step() {
  stepScale();
  if (sim.frozen) return;
  sim.stateS += DT;
  sim.phaseS += DT;
  const set = setpoint();
  const heatOk = !['standby', 'fault', 'unconfigured'].includes(sim.state);
  const e = set - sim.temp;
  let u = 0;
  if (heatOk) {
    const ff = settings.plant.loss * (set - settings.plant.ambient) / settings.plant.gain;
    if (sim.state === 'autotune') {
      if (sim.tuneHeat && sim.temp > set + 0.4) { sim.tuneHeat = false; sim.tuneCycle++; }
      if (!sim.tuneHeat && sim.temp < set - 0.4) sim.tuneHeat = true;
      u = sim.tuneHeat ? 40 : 0;
      if (sim.tuneCycle > 3) {
        settings.pid = { kp: 9.4, ti: 61, td: 8.2 };
        settings.plant = { valid: true, gain: 0.0047, delay: 7.2, loss: 0.0006, ambient: 22 };
        resume();
      }
    } else if (sim.temp + sim.rate * settings.coast < set - 2) u = 100;
    else {
      sim.i = clamp(sim.i + settings.pid.kp * e * DT / (settings.pid.ti || 1e9), -20, 40);
      u = ff + settings.pid.kp * e + sim.i + (sim.state === 'brewing' ? settings.brewBoost : 0);
    }
  }
  sim.power = clamp(u, 0, 100);
  sim.delayed.push(sim.power);
  const delayed = sim.delayed.length > settings.plant.delay / DT ? sim.delayed.shift() : 0;
  const pumping = ['brewing', 'flushing'].includes(sim.state) && sim.phase !== 'pause';
  sim.temp += DT * (0.0045 * (sim.stuck && sim.temp < 140 ? 100 : delayed) - 0.0005 * (sim.temp - 22) - (pumping ? 0.0021 * (sim.temp - 22) : 0));
  sim.rate += (((sim.temp - sim.prevTemp) / DT) - sim.rate) * 0.1;
  sim.prevTemp = sim.temp;
  sim.group += DT * (sim.temp - 0.17 * (sim.temp - 22) - sim.group) / 600;

  if (sim.state === 'heating' && sim.temp > set - 0.8) enter('soaking');
  if (sim.state === 'soaking' && sim.group > groupRest() - 2 && sim.temp < set + 0.8) enter('ready');
  if (sim.state === 'cooldown' && sim.temp < effective(bean()) + 1) resume();

  if (sim.state === 'brewing') {
    const b = bean();
    sim.shot += DT;
    sim.minC = Math.min(sim.minC, sim.temp);
    if (sim.phase === 'preinfusion' && sim.phaseS > b.preinfuse) { sim.phase = b.pause > 0 ? 'pause' : 'extraction'; sim.phaseS = 0; }
    if (sim.phase === 'pause' && sim.phaseS > b.pause) { sim.phase = 'extraction'; sim.phaseS = 0; }
    const flow = sim.phase === 'extraction' && sim.phaseS > 5 ? 1.9 : 0;
    sim.flow += (flow - sim.flow) * 0.15;
    sim.grams += sim.flow * DT;
    sim.shotWeight = sim.grams - sim.cup;
    const byWeight = b.targetWeight > 0 && sim.scale === 'connected';
    if ((byWeight ? sim.shotWeight + sim.flow * settings.scale.lag >= b.targetWeight : b.target > 0 && sim.phase === 'extraction' && sim.phaseS >= b.target) || sim.shot >= 120) endShot();
  } else if (sim.drip > 0) {
    const g = Math.min(sim.drip, 0.8 * DT);
    sim.drip -= g;
    sim.grams += g;
    sim.shotWeight += g;
    sim.flow *= 0.9;
  } else {
    sim.flow *= 0.9;
    if (sim.state === 'ready' && sim.stateS > 20) sim.grams = 0;
  }

  if (sim.state === 'backflush' && sim.backflushCycle > 0 && sim.phaseS > settings.backflush.fill + settings.backflush.flush) {
    sim.phaseS = 0;
    if (++sim.backflushCycle > settings.backflush.cycles) resume();
  }
  sim.idleS += DT;
  if (sim.on && !busy() && settings.standbyEnabled && sim.idleS > settings.standbyMin * 60) powerOff();
}

let acc = 0;
let histT = 0;
let histPower = [];
setInterval(() => {
  acc += sim.speed;
  while (acc >= 1) {
    acc -= 1;
    step();
    histT += DT;
    histPower.push(sim.power);
    if (histT >= 2 - 1e-6) {
      histT = 0;
      pushHistory(histPower.reduce((a, b) => a + b, 0) / histPower.length);
      histPower = [];
    }
  }
}, DT * 1000);

function pushHistory(power) {
  history.temp.push(round(sim.temp + (Math.random() - 0.5) * 0.1));
  history.set.push(round(setpoint()));
  history.power.push(round(power));
  for (const k in history) if (history[k].length > 900) history[k].shift();
}

function prefill() {
  sim.on = true;
  enter('heating');
  settings.scale.enabled = false;
  for (let i = 0; i < 640; i++) {
    for (let k = 0; k < 10; k++) step();
    pushHistory(sim.power);
  }
  settings.scale.enabled = true;
}

const TEMPS = {
  unconfigured: [22, 22], standby: [48, 40], heating: [61.4, 41], soaking: [93.2, 71], ready: [93, 80], brewing: [91.8, 88],
  flushing: [101, 90], steam: [112, 92], cooldown: [109, 93], backflush: [92.6, 87], autotune: [93.4, 87], fault: [71, 60],
};

function jump(state) {
  [sim.temp, sim.group] = TEMPS[state];
  Object.assign(sim, { prevTemp: sim.temp, rate: 0, i: 0, delayed: [], phase: 'idle', brewSwitch: false, held: false, stuck: false, sensorOk: true, fault: 'none', tuneError: 0, frozen: false });
  sim.on = !['standby', 'unconfigured', 'fault'].includes(state);
  if (sim.on && settings.scale.enabled) sim.scale = 'connected';
  settings.hw.confirmed = state !== 'unconfigured';
  enter(state);
  if (state === 'brewing') { startShot(); sim.brewSwitch = settings.hw.brew.toggle; }
  if (state === 'flushing') sim.brewSwitch = settings.hw.brew.toggle;
  if (state === 'fault') sim.fault = 'sensor';
  if (state === 'autotune') Object.assign(sim, { tuneCycle: 2, tuneHeat: true });
  if (state === 'backflush') sim.backflushCycle = 0;
}

function applyMock(q) {
  if (q.has('reset')) { settings = defaultSettings(); auth.enabled = false; Object.assign(sim, { storageOk: true, ota: 'ok', stall: 0 }); }
  if (TEMPS[q.get('state')]) jump(q.get('state'));
  if (q.has('fault')) { jump('fault'); sim.fault = q.get('fault'); if (sim.fault === 'overtemp') sim.temp = 147; sim.stuck = sim.fault === 'heaterstuck'; }
  if (q.has('temp')) { sim.temp = Number(q.get('temp')); sim.prevTemp = sim.temp; }
  if (q.has('scale')) { sim.scale = q.get('scale'); sim.frozen = sim.scale !== 'connected' && sim.state !== 'brewing'; }
  if (q.get('phase') === 'done') { jump('ready'); sim.brewSwitch = sim.held = settings.hw.brew.toggle; }
  else if (q.has('phase')) { if (sim.state !== 'brewing') jump('brewing'); sim.phase = q.get('phase'); sim.phaseS = 0; }
  if (q.has('tuneError')) sim.tuneError = Number(q.get('tuneError'));
  if (q.has('speed')) sim.speed = Number(q.get('speed'));
  if (q.has('ws')) { sim.ws = q.get('ws') === 'on'; if (!sim.ws) for (const s of sockets) s.destroy(); }
  if (q.has('net')) { sim.net = q.get('net') === 'on'; if (!sim.net) for (const s of sockets) s.destroy(); }
  if (q.has('ota')) sim.ota = q.get('ota');
  if (q.has('stall')) sim.stall = Number(q.get('stall'));
  if (q.has('storage')) sim.storageOk = q.get('storage') !== 'fail';
  if (q.has('sensor')) sim.sensorOk = q.get('sensor') !== 'fail';
  if (q.has('brew')) setBrewSwitch(q.get('brew') === 'on');
  if (q.has('steam')) command(q.get('steam') === 'on' ? 'steam_on' : 'steam_off');
}

function stateJson() {
  const set = setpoint();
  const brewSet = effective(bean());
  const invalid = sim.fault === 'sensor' || !sim.sensorOk;
  const eta = sim.state === 'heating' ? Math.max(5, Math.round((set - sim.temp) / 0.4 + 90))
    : sim.state === 'soaking' ? Math.max(5, Math.round((groupRest() - 2 - sim.group) * 25))
    : sim.state === 'steam' && sim.temp < set - 4 ? Math.round((set - sim.temp) / 0.4) : -1;
  return {
    state: sim.state, fault: sim.fault,
    phase: sim.held && ['heating', 'soaking', 'ready', 'cooldown'].includes(sim.state) ? 'done' : sim.phase,
    temp: invalid ? null : round(sim.temp), raw: invalid ? null : round(sim.temp + settings.sensorOffset), set: round(set), brewSet: round(brewSet),
    group: round(sim.group), power: round(sim.power), p: round(settings.pid.kp * (set ? set - sim.temp : 0)), i: round(sim.i), d: 0, ff: sim.on ? 7.9 : 0,
    on: sim.on, ready: sim.state === 'ready' || (sim.state === 'steam' && sim.temp > set - 5), eta,
    shot: round(sim.shot), scale: sim.scale, weight: sim.scale === 'connected' ? round(sim.grams - sim.tare) : 0,
    shotWeight: sim.scale === 'connected' ? round(sim.shotWeight) : 0, flow: sim.scale === 'connected' ? round(sim.flow) : 0,
    standby: sim.on && settings.standbyEnabled && !busy() ? Math.max(0, Math.round(settings.standbyMin * 60 - sim.idleS)) : -1,
    tuneCycle: sim.tuneCycle, tuneCycles: sim.state === 'autotune' ? 3 : 0, tuneError: sim.tuneError,
    backflushCycle: sim.backflushCycle, bean: bean().name, shotSeq: lastSeq,
    rev: revision(), storageOk: sim.storageOk,
  };
}

const settingsJson = () => ({
  ...settings,
  beans: settings.beans.map((b) => ({ ...b, effectiveTemp: effective(b), effectiveGoal: goalOf(b) })),
  grinder: { ...settings.grinder, effect: 0.06 },
  limits: { brewTemp: [80, 105], steamTemp: [110, 135] },
});

const RANGES = {
  'pid.kp': [0.5, 60], 'pid.ti': [5, 1000], 'pid.td': [0, 60], sensorOffset: [0, 20], steamTemp: [110, 135], brewBoost: [0, 100],
  coast: [2, 40], readyBand: [0.2, 2], lamp: [0, 2], powerOn: [0, 2], standbyMin: [1, 240], 'scale.lag': [0, 4], 'grinder.step': [0.01, 10],
  'backflush.cycles': [1, 20], 'backflush.fill': [2, 15], 'backflush.flush': [3, 30], 'hw.sensor': [0, 1],
};

// Prüft gegen eine Kopie; ein Fehler ändert nichts.
function merge(target, patch, path = '') {
  if (patch === null || typeof patch !== 'object' || Array.isArray(patch)) throw new Error('Ungültige Anfrage.');
  for (const [key, value] of Object.entries(patch)) {
    const full = path + key;
    if (['scale.drip', 'grinder.effect', 'warmupBoost', 'groupTau'].includes(full)) continue;
    if (!(key in target)) throw new Error(`Unbekannte Einstellung „${full}“.`);
    if (['scale.name', 'scale.address', 'limits'].includes(full)) continue;
    if (full === 'beans') { target.beans = value.map(checkBean); continue; }
    const old = target[key];
    if (typeof old === 'object') { merge(old, value, full + '.'); continue; }
    if (typeof old !== typeof value || (typeof value === 'number' && !Number.isFinite(value))) throw new Error(`„${full}“ hat einen ungültigen Wert.`);
    const range = RANGES[full];
    if (range && !(full === 'pid.ti' && value === 0) && (value < range[0] || value > range[1])) throw new Error(`„${full}“ muss zwischen ${range[0]} und ${range[1]} liegen.`);
    if (full === 'hostname' && !/^[a-z0-9]([a-z0-9-]{0,30}[a-z0-9])?$/.test(value)) throw new Error('Der Name darf nur Kleinbuchstaben, Ziffern und Bindestriche enthalten.');
    target[key] = value;
  }
}

function checkBean(b) {
  const name = String(b.name ?? '').trim();
  if (!name || Buffer.byteLength(name) > 31) throw new Error('Der Name der Bohne fehlt oder ist zu lang.');
  const num = (key, lo, hi) => {
    const v = b[key] ?? 0;
    if (!Number.isFinite(v) || (v !== 0 && (v < lo || v > hi))) throw new Error(`Bohne „${name}“: „${key}“ muss zwischen ${lo} und ${hi} liegen.`);
    return v;
  };
  return {
    name, species: num('species', 0, 2), roast: num('roast', 0, 2), temp: num('temp', 80, 105), preinfuse: num('preinfuse', 0.5, 30),
    pause: num('pause', 0.5, 30), target: num('target', 1, 120), targetWeight: num('targetWeight', 5, 200),
    dose: b.dose ? num('dose', 5, 30) : 18, goal: num('goal', 10, 90), grind: num('grind', 0.01, 500),
  };
}

function postSettings(body) {
  const copy = structuredClone(settings);
  merge(copy, body);
  if (!copy.beans.length || copy.beans.length > 8) throw new Error('Es müssen 1 bis 8 Bohnen angelegt sein.');
  if (!Number.isInteger(copy.activeBean) || copy.activeBean < 0 || copy.activeBean >= copy.beans.length) throw new Error('Die gewählte Bohne gibt es nicht.');
  // Neue Hardware-Angaben gelten nur zusammen mit dem Neustart: beides oder nichts.
  const restarting = JSON.stringify(copy.hw) !== JSON.stringify(settings.hw);
  if (restarting && busy()) throw Object.assign(new Error('Während eines laufenden Vorgangs lässt sich die Hardware nicht ändern. Es wurde nichts gespeichert.'), { status: 409 });
  if (restarting && !sim.storageOk) {
    if (sim.on) powerOff();
    throw Object.assign(new Error('Die Einstellungen konnten nicht gespeichert werden. Es gilt weiter der alte Stand, die Maschine ist jetzt aus.'), { status: 500 });
  }
  settings = copy;
  sim.idleS = 0;
  return restarting;
}

const readBody = async (req, max = 65536) => {
  const parts = [];
  let size = 0;
  for await (const chunk of req) {
    size += chunk.length;
    if (size > max) throw Object.assign(new Error('Die Anfrage ist zu groß.'), { status: 413 });
    parts.push(chunk);
  }
  return Buffer.concat(parts);
};

function authorized(req) {
  if (!auth.enabled) return true;
  return req.headers.authorization === 'Basic ' + Buffer.from(`${auth.username}:${auth.password}`).toString('base64');
}

// Wie scripts/build_web.py: eine Seite mit eingebettetem CSS und JS, dazu die CSP der Firmware.
async function page() {
  const [html, css, js] = await Promise.all(['index.html', 'app.css', 'app.js'].map((f) => readFile(new URL(f, WEB), 'utf8')));
  return html.replace('<link rel="stylesheet" href="app.css">', () => `<style>${css}</style>`).replace('<script src="app.js"></script>', () => `<script>${js}</script>`);
}
const CSP = "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src 'self' data: blob:; "
  + "connect-src 'self' ws:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'";

async function handle(req, res) {
  const url = new URL(req.url, 'http://mock');
  const path = url.pathname;
  const send = (data, status = 200) => {
    res.writeHead(status, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' });
    res.end(JSON.stringify(data));
  };
  if (path === '/' || path === '/mock') applyMock(url.searchParams);
  if (path === '/mock') return send({ ...stateJson(), brewSwitch: sim.brewSwitch, speed: sim.speed });
  if (!sim.net && path.startsWith('/api')) return res.destroy();
  if (path !== '/mock') await sim.blocked;
  if (!authorized(req)) {
    res.writeHead(401, { 'WWW-Authenticate': 'Basic realm="Silvia", charset="UTF-8"', 'Content-Type': 'application/json' });
    return res.end('{"error":"Anmeldung nötig."}');
  }
  if (path === '/' && req.method === 'GET') {
    res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store', 'Content-Security-Policy': CSP });
    return res.end(await page());
  }
  if (req.method === 'GET') {
    switch (path) {
      case '/api/state': return send(stateJson());
      case '/api/settings': return send(settingsJson());
      case '/api/history': return send({ dt: 2, ...history });
      case '/api/shots': return send({ shots, advice: settings.beans.map(advise) });
      case '/api/info': return send({
        version: '1.0.0', idf: 'v6.1', uptimeS: Math.floor((Date.now() - sim.bootAt) / 1000), heapFree: 142336, ip: '192.168.1.57', ssid: 'Heimnetz',
        rssi: -61, hostname: settings.hostname, reset: 'Eingeschaltet', ap: sim.state === 'unconfigured', authEnabled: auth.enabled,
        scale: 'Bookoo, Signal -72 dBm, Pakete 1234, zuletzt 030b', importNotes: ['PID-Werte übernommen: Kp 62 wurde zu 6,2 %/K, Tn 52 s, Tv 11,5 s.', 'MQTT war eingeschaltet und wird nicht mehr unterstützt.', 'Die Heizpause zu Beginn des Bezugs entfällt. Stattdessen heizt die Maschine beim Bezug vor.'],
      });
      case '/api/wifi/scan':
        await new Promise((r) => setTimeout(r, 1500));
        return send({ networks: [{ ssid: 'Heimnetz', rssi: -58, secure: true }, { ssid: 'Nachbar <script>', rssi: -79, secure: true }, { ssid: 'Gast', rssi: -84, secure: false }] });
    }
    return send({ error: 'Nicht gefunden.' }, 404);
  }
  if (req.method !== 'POST') return send({ error: 'Methode nicht erlaubt.' }, 405);
  if (req.headers['x-silvia'] !== '1') return send({ error: 'Header X-Silvia fehlt.' }, 403);
  if (path === '/api/ota') {
    if (!['standby', 'unconfigured'].includes(sim.state)) { req.resume(); return send({ error: 'Ein Update geht nur im Standby.' }, 409); }
    const body = await readBody(req, 4 << 20);
    if (sim.stall) {
      sim.blocked = new Promise((r) => setTimeout(r, sim.stall * 1000));
      await sim.blocked;
      sim.blocked = null;
    }
    if (sim.ota === 'fail' || body[0] !== 0xe9) return send({ error: 'Die Datei ist keine gültige Firmware. Es wurde nichts geändert.' }, 400);
    send({ ok: true });
    return restart();
  }
  const body = JSON.parse((await readBody(req)).toString() || '{}');
  switch (path) {
    case '/api/shots': {
      const s = shots.find((x) => x.seq === body.seq);
      if (!s) return send({ error: 'Diesen Bezug gibt es nicht mehr' }, 409);
      if (body.delete) {
        shots = shots.filter((x) => x !== s);
        return send({ shots, advice: settings.beans.map(advise) });
      }
      const b = settings.beans.find((x) => x.name === s.bean);
      if (body.grind && b && b.grind === s.grind && shots.find((x) => x.bean === s.bean) === s) b.grind = body.grind;
      s.grind = body.grind;
      return send({ shots, advice: settings.beans.map(advise) });
    }
    case '/api/cmd': {
      const err = command(body.cmd);
      return err ? send({ error: err.error }, err.status) : send({ ok: true });
    }
    case '/api/settings':
      if (postSettings(body)) {
        send({ ...settingsJson(), restarting: true });
        return restart();
      }
      return send(settingsJson());
    case '/api/wifi':
      if (busy()) return send({ error: 'Während eines laufenden Vorgangs nicht möglich.' }, 409);
      if (!body.ssid) return send({ error: 'Der Netzwerkname fehlt.' }, 400);
      send({ ok: true });
      return restart();
    case '/api/auth':
      if (body.enabled && (!body.username || String(body.password).length < 8)) return send({ error: 'Benutzername und ein Passwort mit mindestens 8 Zeichen sind nötig.' }, 400);
      auth = { enabled: !!body.enabled, username: body.username, password: body.password };
      return send({ ok: true });
  }
  return send({ error: 'Nicht gefunden.' }, 404);
}

const server = http.createServer((req, res) => {
  handle(req, res).catch((e) => {
    if (res.headersSent) return res.destroy();
    res.writeHead(e.status ?? 400, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({ error: e instanceof SyntaxError ? 'Die Anfrage ist kein gültiges JSON.' : e.message }));
  });
});

const sockets = new Set();
server.on('upgrade', (req, socket) => {
  if (new URL(req.url, 'http://mock').pathname !== '/ws' || !sim.ws || !sim.net || !authorized(req)) return socket.destroy();
  const accept = createHash('sha1').update(req.headers['sec-websocket-key'] + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
  socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
  sockets.add(socket);
  socket.on('data', (d) => { if ((d[0] & 15) === 8) socket.end(); });
  socket.on('close', () => sockets.delete(socket));
  socket.on('error', () => socket.destroy());
});

setInterval(() => {
  if (sim.blocked) return;
  const data = Buffer.from(JSON.stringify(stateJson()));
  const head = data.length < 126 ? Buffer.from([0x81, data.length]) : Buffer.from([0x81, 126, data.length >> 8, data.length & 255]);
  for (const s of sockets) s.write(Buffer.concat([head, data]));
}, 500);

prefill();
sim.scale = 'connected';
if (arg('state')) jump(arg('state'));
server.listen(PORT, HOST, () => console.log(`Mock: http://localhost:${PORT}/  (${fileURLToPath(WEB)})`));
