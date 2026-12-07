'use strict';
const NAMES = ['Weekdays', 'Weekend'];
const DAYS = ['Mon-Fri', 'Sat-Sun'];
const KINDS = ['weekday', 'weekend'];
const EVERY = ['Every weekday (Mon-Fri)', 'Every weekend day (Sat-Sun)'];
const OFF_ALL = ['Turn off all weekdays', 'Turn off the weekend'];
const DAYL = ['Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'];
const MON = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];
const NO_REPLY = 'ClockHub is not responding. Try again.';
const ICO = {
  alarm: '<circle cx="12" cy="13" r="7"/><path d="M12 10v3l2 2M5 3L2 6M19 3l3 3"/>',
  blind: '<path d="M3 4h18M5 4v11h14V4M5 8h14M5 12h14M12 15v5"/>',
  drop: '<path d="M12 3s6 6.5 6 11a6 6 0 0 1-12 0c0-4.5 6-11 6-11z"/>',
  bulb: '<path d="M9 18h6M10 21h4M12 3a6 6 0 0 0-3.5 10.9c.6.5 1 1.1 1 1.9V16h5v-.2c0-.8.4-1.4 1-1.9A6 6 0 0 0 12 3z"/>',
  gear: '<circle cx="12" cy="12" r="3"/><path d="M12 2v3M12 19v3M2 12h3M19 12h3M5 5l2 2M17 17l2 2M5 19l2-2M17 7l2-2"/>',
  moon: '<path d="M20 14.5A8 8 0 1 1 9.5 4a6.5 6.5 0 0 0 10.5 10.5z"/>',
  down: '<path d="M12 4v11M7 10l5 5 5-5M5 20h14"/>',
  wifi: '<path d="M2 9a15 15 0 0 1 20 0M5 12.5a10 10 0 0 1 14 0M8.5 16a5 5 0 0 1 7 0"/><circle cx="12" cy="19.5" r="1"/>'
};
const LOCK_SVG = '<svg aria-hidden="true" width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><rect x="5" y="11" width="14" height="9" rx="2"/><path d="M8 11V8a4 4 0 0 1 8 0v3"/></svg>';
const WIFI_SVG = '<svg aria-hidden="true" width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round">' + ICO.wifi + '</svg>';
const CHEV = '<svg class="chev" aria-hidden="true" width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.5" stroke-linecap="round"><path d="M9 6l6 6-6 6"/></svg>';
const DEPS = { pen: 'dur', len: 'lead', ben: 'blead', oslen: 'oslead', osben: 'osblead' };

let st = ST;
let stAt = Date.now();
let queue = Promise.resolve();
let pendingCalls = 0;
let pollTimer = null;
let failCount = 0;
let wakeEdited = false;
let dueRefresh = false;
const pend = new Set();

const $ = (id) => document.getElementById(id);
const p2 = (n) => (n < 10 ? '0' : '') + n;
const hm = (sec) => { sec = ((sec % 86400) + 86400) % 86400; return p2(Math.floor(sec / 3600)) + ':' + p2(Math.floor(sec % 3600 / 60)); };
const nowEp = () => st.now + Math.floor((Date.now() - stAt) / 1000);

function el(tag, cls, text) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text != null) e.textContent = text;
  return e;
}

function toast(msg) {
  const t = $('toast');
  t.textContent = msg;
  t.classList.add('on');
  clearTimeout(toast.timer);
  toast.timer = setTimeout(() => t.classList.remove('on'), 2600);
}

function sec(id, title, color, icon, body) {
  return '<div class="sect" id="' + id + '"><button type="button" class="sec" aria-expanded="false" data-tg="' + id + '">'
    + '<span class="ico" style="background:' + color + '"><svg aria-hidden="true" width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="#fff" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">' + ICO[icon] + '</svg></span>'
    + '<span class="t">' + title + '</span><span class="sum" id="sum-' + id + '"></span>' + CHEV + '</button><div class="body">' + body + '</div></div>';
}

function swRow(id, label) {
  return '<div class="fr"><label for="' + id + '">' + label + '</label><input type="checkbox" class="sw" role="switch" id="' + id + '"></div>';
}

function numRow(id, label, min, dependent) {
  return '<div class="fr' + (dependent ? ' dep' : '') + '" id="r-' + id + '"><label for="' + id + '">' + label + '</label>'
    + '<input class="num" type="number" inputmode="numeric" id="' + id + '" min="' + min + '"></div>';
}

function schedRow(w) {
  return '<div class="sched" id="r' + w + '"><button type="button" class="sbtn" id="r' + w + '-edit">'
    + '<span class="stime" id="r' + w + '-t"></span><span class="sname">' + NAMES[w] + ', ' + DAYS[w] + '</span>'
    + '<span class="snote" id="r' + w + '-n" hidden></span></button>'
    + '<input type="checkbox" class="sw" role="switch" id="r' + w + '-sw" aria-label="' + NAMES[w] + ' alarm"></div>';
}

function build() {
  let motor = '';
  for (let i = 0; i < 6; i++) {
    motor += '<div class="prow"><label for="p' + i + '">' + (70 + i * 5) + '%</label><input type="range" id="p' + i + '" min="0" max="100"><output id="pv' + i + '"></output></div>';
  }
  $('app').innerHTML =
    '<header><h1>ClockHub</h1><p class="date" id="date"></p></header>'
    + '<div class="banner offline" id="offb" role="status" hidden>' + WIFI_SVG + '<div><b>ClockHub is not responding</b><br><span class="muted">Showing the last known state. Retrying...</span></div></div>'
    + '<div class="banner" id="lockb" role="status" hidden>' + LOCK_SVG + '<div><b id="lockt"></b><br><span class="muted">Alarms and settings are locked until it has rung.</span></div></div>'
    + '<section class="hero" aria-label="Next alarm"><div class="cap">NEXT ALARM</div>'
    + '<div id="h-yes"><div class="day" id="h-day"></div><div class="big" id="h-time"></div>'
    + '<div class="muted"><span id="cd"></span>, <span id="h-name"></span></div><div class="chips" id="h-chips"></div>'
    + '<div class="note" id="h-ch" hidden><span id="h-cht"></span><button type="button" class="link" id="h-restore">Restore</button></div></div>'
    + '<div id="h-no" hidden><div style="font-size:28px;font-weight:300;margin:10px 0 4px">No alarm set</div><div class="muted">Turn on Weekdays or Weekend below.</div></div>'
    + '<div id="h-skips"></div>'
    + '<div class="btns" id="h-btns"><button type="button" class="btn" id="h-change">Change</button><button type="button" class="btn" id="h-skip">Skip</button></div></section>'
    + '<h2 class="glabel">SCHEDULE</h2><div class="card rows">' + schedRow(0) + schedRow(1) + '</div>'
    + '<p class="foot">Tap a time to change it. Light, blind and pump follow every alarm.</p>'
    + '<div class="card" style="margin-top:22px">' + sec('s-oneshot', 'One-shot alarm', 'var(--accent)', 'alarm',
      '<div id="os-armed" hidden><div class="oscd"><span class="muted" id="os-at"></span><b id="oscd"></b><span class="muted" style="font-size:14px" id="os-acts"></span></div>'
      + '<button type="button" class="btn dng" id="os-cancel">Cancel one-shot</button></div>'
      + '<div id="os-form"><p class="hint">Rings once, then turns itself off.</p><div class="rows">'
      + '<div class="fr"><span>Ring in</span><span style="display:flex;align-items:center;gap:6px">'
      + '<input class="num" type="number" inputmode="numeric" id="osH" min="0" max="23" value="0" aria-label="Hours"> h '
      + '<input class="num" type="number" inputmode="numeric" id="osM" min="0" max="59" value="25" aria-label="Minutes"> min</span></div>'
      + swRow('ospen', 'Pump') + swRow('oslen', 'Light') + numRow('oslead', 'Light, minutes before', 0, true)
      + swRow('osben', 'Blind') + numRow('osblead', 'Blind, minutes before', 0, true)
      + '</div><button type="button" class="btn pri" id="osb" style="margin-top:10px">Arm one-shot</button></div>') + '</div>'
    + '<h2 class="glabel">DEVICES</h2><div class="card rows">'
    + sec('s-blind', 'Blind', '#0a7ea4', 'blind',
      '<div class="fr" style="min-height:32px"><span class="muted" id="bl-state"></span><b id="bl-pos"></b></div>'
      + '<div class="bar" aria-hidden="true"><i id="bl-bar"></i></div>'
      + '<div class="g3"><button type="button" class="btn" id="bl-open">Open</button><button type="button" class="btn" id="bl-stop">Stop</button><button type="button" class="btn" id="bl-close">Close</button></div>'
      + '<p class="hint" id="bl-lockn" hidden>Stop and Close are locked for 30 minutes around the alarm.</p>'
      + '<button type="button" class="link" style="padding-left:0;margin-top:6px" id="bl-cal">Position is wrong?</button>'
      + '<div id="calib" hidden><p class="hint" style="margin-top:0">Fixes the stored position. The motor does not move.</p><div class="g2">'
      + '<button type="button" class="btn" style="font-size:15px" id="bl-mc">Mark as closed</button><button type="button" class="btn" style="font-size:15px" id="bl-mo">Mark as open</button></div></div>')
    + sec('s-pump', 'Pump', '#0a7ea4', 'drop', '<button type="button" class="btn" id="pm-btn"></button>')
    + '</div><h2 class="glabel">SETTINGS</h2><div class="card rows">'
    + sec('s-actions', 'Wake-up actions', 'var(--accent)', 'bulb',
      '<div class="rows">' + swRow('pen', 'Pump') + numRow('dur', 'Runs for (seconds)', 1, true)
      + swRow('len', 'Light') + numRow('lead', 'Turns on, minutes before', 0, true)
      + swRow('ben', 'Blind') + numRow('blead', 'Opens, minutes before', 0, true) + '</div>')
    + sec('s-motor', 'Blind motor', '#636366', 'gear',
      '<div class="rows">' + numRow('bopen', 'Full open (seconds)', 1) + numRow('bclose', 'Full close (seconds)', 1) + '</div>'
      + '<p style="font-size:15px;font-weight:600;margin:14px 0 2px">Slowdown near the end</p>'
      + '<p class="hint" style="margin-top:0">Motor power in the last 30% of travel. The first 70% always runs at full power. At 0% the motor stops.</p>' + motor)
    + sec('s-sleep', 'Sleep cycles', '#5e5ce6', 'moon',
      '<div class="rows">' + numRow('sld', 'Time to fall asleep (min)', 0)
      + '<div class="fr"><label for="wk">Wake up at</label><input class="tin" type="time" id="wk"></div></div>'
      + '<p class="hint">Go to bed at</p><div class="g2" id="bed"></div>'
      + '<p class="hint" style="margin-top:16px">If you go to sleep now, wake up at</p><div class="g2" id="wake"></div>')
    + sec('s-firmware', 'Firmware', '#636366', 'down',
      '<div class="rows"><div class="fr"><span>Installed</span><span class="muted" id="fw-cur"></span></div>'
      + '<div class="fr" id="fw-av-r"><span>Available</span><b style="color:var(--green)" id="fw-av"></b></div>'
      + '<div class="fr" id="fw-last-r"><span>Last check</span><span class="muted" id="fw-last"></span></div></div>'
      + '<div class="errbox" id="fw-err" hidden></div><button type="button" class="btn" id="fw-dismiss" hidden>Dismiss</button>'
      + '<button type="button" class="btn pri" style="margin-top:8px" id="fw-apply" hidden>Update now</button>'
      + '<p class="hint" style="color:var(--accent)" id="fw-note" hidden></p>'
      + '<button type="button" class="btn" style="margin-top:8px;font-size:16px" id="fw-check">Check for updates</button>')
    + '</div><p class="foot">Changes are saved as you make them.</p>';
}

function call(path, timeout) {
  pendingCalls++;
  const run = () => {
    const ctl = new AbortController();
    const timer = setTimeout(() => ctl.abort(), timeout || 10000);
    return fetch(path + (path.indexOf('?') < 0 ? '?' : '&') + P, { cache: 'no-store', signal: ctl.signal })
      .then((r) => {
        if (r.status === 401) { location.href = '/'; throw new Error('auth'); }
        if (!r.ok) throw new Error('http');
        return r.json();
      })
      .then((j) => {
        failCount = 0;
        $('offb').hidden = true;
        if (j.state) { st = j.state; stAt = Date.now(); }
        return j;
      })
      .finally(() => clearTimeout(timer));
  };
  const p = queue.then(run, run);
  queue = p.catch(() => {});
  return p.finally(() => { pendingCalls--; });
}

function setBusy(btn, on) {
  if (!btn) return;
  btn.classList.toggle('busy', on);
  btn.disabled = on;
  if (btn.closest('#sh')) document.querySelectorAll('#sh button').forEach((b) => { if (b !== btn) b.disabled = on; });
}

function act(path, btn, timeout) {
  if (btn && btn.classList.contains('busy')) return;
  setBusy(btn, true);
  call(path, timeout)
    .then((j) => toast(j.msg || (j.ok ? 'Done' : 'Not done')), () => toast(NO_REPLY))
    .finally(() => { setBusy(btn, false); render(); });
}

function sheetErr(msg) {
  const e = $('sherr');
  if (!e) return;
  e.textContent = msg || '';
  e.hidden = !msg;
}

function sheetCall(path) {
  return (btn) => {
    setBusy(btn, true);
    sheetErr('');
    call(path)
      .then((j) => { if (j.ok) { closeSheet(); toast(j.msg); } else sheetErr(j.msg); }, () => sheetErr(NO_REPLY))
      .finally(() => { setBusy(btn, false); render(); });
  };
}

function closeSheet() {
  $('ov').classList.remove('on');
}

function sheet(title, msg, choices, cancel, extra) {
  const sh = $('sh');
  sh.textContent = '';
  sh.appendChild(el('div', 'grab'));
  sh.appendChild(el('div', 'sht', title));
  if (msg) sh.appendChild(el('p', 'shm', msg));
  if (extra) sh.appendChild(extra);
  const err = el('p', 'terr');
  err.id = 'sherr';
  err.setAttribute('role', 'alert');
  err.hidden = true;
  sh.appendChild(err);
  choices.forEach((c) => {
    const b = el('button', 'ch ' + (c.k || ''));
    b.type = 'button';
    b.appendChild(el('b', null, c.l));
    if (c.s) b.appendChild(el('span', null, c.s));
    b.addEventListener('click', () => { if (!b.disabled) c.f(b); });
    sh.appendChild(b);
  });
  const x = el('button', 'ch cancel', cancel || 'Cancel');
  x.type = 'button';
  x.addEventListener('click', closeSheet);
  sh.appendChild(x);
  $('ov').classList.add('on');
}

function ask(title, msg, label, path, danger, cancel) {
  sheet(title, msg, [{ l: label, k: danger ? 'dng' : 'pri', f: sheetCall(path) }], cancel);
}

function editTime(w, hero) {
  if (st.lock) return;
  const s = st.sched[w];
  const box = el('div');
  const lb = el('label', 'hint', 'ALARM TIME');
  lb.htmlFor = 'tp';
  lb.style.display = 'block';
  const inp = el('input', 'tpick');
  inp.type = 'time';
  inp.id = 'tp';
  inp.value = s.cur;
  box.appendChild(lb);
  box.appendChild(inp);
  box.appendChild(el('p', 'hint', 'APPLY TO'));
  const val = () => { const p = inp.value.split(':'); return p.length < 2 ? null : [parseInt(p[0], 10), parseInt(p[1], 10)]; };
  const all = (b) => { const v = val(); if (v) sheetCall('/api/alarm?op=set&w=' + w + '&s=all&h=' + v[0] + '&m=' + v[1])(b); };
  const next = (b) => {
    const v = val();
    if (!v) return;
    if (s.nd * 86400 + v[0] * 3600 + v[1] * 60 <= nowEp()) { sheetErr(p2(v[0]) + ':' + p2(v[1]) + ' has already passed. Pick a later time.'); return; }
    sheetCall('/api/alarm?op=set&w=' + w + '&s=next&h=' + v[0] + '&m=' + v[1])(b);
  };
  const choices = [];
  let msg;
  const single = s.on && s.nx && !s.sk;
  if (!s.on) {
    msg = 'Off, ' + DAYS[w];
    choices.push({ l: 'Save and turn on', s: EVERY[w], k: 'pri', f: all });
  } else {
    msg = 'Usually ' + s.t + ', ' + DAYS[w];
    const allChoice = { l: EVERY[w], s: 'Changes the repeating schedule' + (s.ch ? ' and drops the one-time change' : ''), k: hero && single ? '' : 'pri', f: all };
    if (single) {
      const nextChoice = { l: 'Only ' + s.nx, s: 'Back to ' + s.t + ' after that', k: hero ? 'pri' : '', f: next };
      if (hero) choices.push(nextChoice, allChoice); else choices.push(allChoice, nextChoice);
    } else {
      choices.push(allChoice);
      if (s.sk) msg += '. ' + s.nx + ' is skipped: undo the skip to change a single day.';
    }
  }
  sheet(NAMES[w] + ' alarm', msg, choices, 'Cancel', box);
}

function turnOff(w) {
  if (st.lock) return;
  const s = st.sched[w];
  const choices = [];
  let msg = '';
  if (s.nx && !s.sk) {
    choices.push({ l: 'Skip only ' + s.nx, s: s.ag ? 'Rings again ' + s.ag + ' at ' + s.t : '', k: 'pri', f: sheetCall('/api/alarm?op=skip&w=' + w) });
  } else if (s.sk) {
    msg = s.nx + ' is already skipped. Only one day per alarm can be skipped at a time.';
  }
  choices.push({ l: OFF_ALL[w], s: 'Stays off until you turn it back on', k: 'dng', f: sheetCall('/api/alarm?op=off&w=' + w) });
  sheet('Turn off the ' + KINDS[w] + ' alarm?', msg, choices, 'Keep it on');
}

function schedSwitch(w, cb) {
  if (!cb.checked) { cb.checked = true; turnOff(w); return; }
  pend.add(cb.id);
  cb.disabled = true;
  call('/api/alarm?op=on&w=' + w)
    .then((j) => toast(j.msg), () => toast(NO_REPLY))
    .finally(() => { pend.delete(cb.id); render(); });
}

function showDep(id) {
  const d = $('r-' + DEPS[id]);
  if (d) d.hidden = !$(id).checked;
}

function saveSetting(input, value) {
  pend.add(input.id);
  call('/api/set?f=' + input.id + '&v=' + value)
    .then((j) => toast(j.ok ? 'Saved' : j.msg), () => toast('Not saved: ClockHub is not responding'))
    .finally(() => { pend.delete(input.id); render(); });
}

function saveSwitch(input) {
  showDep(input.id);
  saveSetting(input, input.checked ? 1 : 0);
}

function saveNum(input) {
  const v = parseInt(input.value, 10);
  if (isNaN(v)) { toast('Enter a number'); render(); return; }
  saveSetting(input, v);
}

function osTotal() {
  return (parseInt($('osH').value, 10) || 0) * 60 + (parseInt($('osM').value, 10) || 0);
}

function osLabel() {
  const t = osTotal();
  const b = $('osb');
  if (!b.classList.contains('busy')) b.textContent = t > 0 ? 'Arm for ' + hm(nowEp() + t * 60) : 'Arm one-shot';
}

function arm(btn) {
  const h = parseInt($('osH').value, 10) || 0;
  const m = parseInt($('osM').value, 10) || 0;
  if (h < 0 || h > 23 || m < 0 || m > 59) { toast('Use 0-23 hours and 0-59 minutes'); return; }
  if (osTotal() <= 0) { toast('Set a delay first'); return; }
  if (!$('ospen').checked && !$('oslen').checked && !$('osben').checked) { toast('Turn on at least one action'); return; }
  const q = '&h=' + (parseInt($('osH').value, 10) || 0) + '&m=' + (parseInt($('osM').value, 10) || 0)
    + '&pen=' + ($('ospen').checked ? 1 : 0) + '&len=' + ($('oslen').checked ? 1 : 0) + '&lead=' + (parseInt($('oslead').value, 10) || 0)
    + '&ben=' + ($('osben').checked ? 1 : 0) + '&blead=' + (parseInt($('osblead').value, 10) || 0);
  act('/api/oneshot?op=arm' + q, btn);
}

function readOpen() {
  try { return JSON.parse(localStorage.getItem('open') || '{}'); } catch (e) { return {}; }
}

function toggleSection(id) {
  const e = $(id);
  const open = e.classList.toggle('open');
  e.querySelector('.sec').setAttribute('aria-expanded', open ? 'true' : 'false');
  const saved = readOpen();
  saved[id] = open;
  try { localStorage.setItem('open', JSON.stringify(saved)); } catch (x) { return; }
}

function setVal(id, value, prop) {
  const e = $(id);
  if (e === document.activeElement || pend.has(id)) return;
  e[prop || 'value'] = value;
}

function lockable(id, locked) {
  const e = $(id);
  if (!e.classList.contains('busy') && !pend.has(id)) e.disabled = locked;
}

function summary(id, text, cls, color) {
  const e = $('sum-' + id);
  e.textContent = text;
  e.className = cls || 'sum';
  e.style.color = color || '';
}

function fill(id, rows) {
  const g = $(id);
  g.textContent = '';
  rows.forEach((r) => {
    const d = el('div', 'tile');
    d.appendChild(el('b', null, r[0]));
    d.appendChild(el('span', null, r[1]));
    g.appendChild(d);
  });
}

function bedTime(wakeMin, hours, latency) {
  return hm((wakeMin - hours * 60 - latency) * 60);
}

function sleepCalc() {
  const latency = parseInt($('sld').value, 10) || 0;
  const p = $('wk').value.split(':');
  const wakeMin = p.length < 2 ? 0 : parseInt(p[0], 10) * 60 + parseInt(p[1], 10);
  const opts = [10.5, 9, 7.5, 6];
  const now = nowEp();
  fill('bed', opts.map((h) => [bedTime(wakeMin, h, latency), h + ' h, ' + Math.round(h / 1.5) + ' cycles']));
  fill('wake', opts.map((h) => [hm(now + (h * 60 + latency) * 60), h + ' h, ' + Math.round(h / 1.5) + ' cycles']));
}

function render() {
  const s = st;
  const locked = s.lock;
  const n = s.next;

  $('lockb').hidden = !locked;
  $('lockt').textContent = s.lockMsg;

  $('h-yes').hidden = !n;
  $('h-no').hidden = !!n;
  $('h-btns').hidden = !n;
  if (n) {
    $('h-day').textContent = n.day;
    $('h-time').textContent = n.t;
    $('h-time').classList.toggle('changed', n.ch);
    $('h-name').textContent = NAMES[n.w];
    const chips = $('h-chips');
    chips.textContent = '';
    n.chips.forEach((c) => { const e = el('span', 'chip', c[0] + ' '); e.appendChild(el('b', null, c[1])); chips.appendChild(e); });
    $('h-ch').hidden = !n.ch;
    $('h-cht').textContent = 'This time only. Usually ' + n.usual + '.';
  }
  lockable('h-change', locked);
  lockable('h-skip', locked);
  lockable('h-restore', locked);

  const skips = $('h-skips');
  skips.textContent = '';
  [0, 1].forEach((w) => {
    const r = s.sched[w];
    if (!r.on || !r.sk) return;
    const d = el('div', 'note');
    d.appendChild(el('span', null, r.nx + ' skipped (' + KINDS[w] + ')'));
    const b = el('button', 'link', 'Undo');
    b.type = 'button';
    b.disabled = locked;
    b.addEventListener('click', () => act('/api/alarm?op=restore&w=' + w, b));
    d.appendChild(b);
    skips.appendChild(d);
  });

  [0, 1].forEach((w) => {
    const r = s.sched[w];
    $('r' + w).classList.toggle('off', !r.on);
    $('r' + w + '-t').textContent = r.t;
    $('r' + w + '-edit').setAttribute('aria-label', 'Change ' + NAMES[w] + ' alarm, ' + r.t);
    const note = $('r' + w + '-n');
    note.hidden = !r.note;
    note.textContent = r.note;
    lockable('r' + w + '-edit', locked);
    setVal('r' + w + '-sw', r.on, 'checked');
    lockable('r' + w + '-sw', locked);
  });

  const os = s.os;
  summary('s-oneshot', os.armed ? 'At ' + hm(os.ep) : 'Off');
  $('os-armed').hidden = !os.armed;
  $('os-form').hidden = os.armed;
  $('os-at').textContent = 'Rings at ' + hm(os.ep);
  const acts = [];
  if (os.pen) acts.push('Pump');
  if (os.len) acts.push('Light ' + os.lead + ' min before');
  if (os.ben) acts.push('Blind ' + os.blead + ' min before');
  $('os-acts').textContent = acts.join(', ');
  ['osH', 'osM', 'ospen', 'oslen', 'oslead', 'osben', 'osblead', 'osb'].forEach((id) => lockable(id, locked));
  osLabel();

  const b = s.blind;
  const state = b.dir === 1 ? 'Opening' : (b.dir === -1 ? 'Closing' : 'Stopped');
  const pos = b.pos < 0 ? 'Position unknown' : b.pos + '% open';
  summary('s-blind', b.dir ? state : pos);
  $('bl-state').textContent = state;
  $('bl-pos').textContent = pos;
  $('bl-bar').style.width = Math.max(0, b.pos) + '%';
  ['bl-stop', 'bl-close', 'bl-mc', 'bl-mo'].forEach((id) => lockable(id, b.lock));
  $('bl-lockn').hidden = !b.lock;

  const pm = s.pump;
  summary('s-pump', pm.manual ? 'Manual on' : (pm.on ? 'Running' : 'Idle'), 'sum', pm.manual ? 'var(--red)' : '');
  const pb = $('pm-btn');
  if (!pb.classList.contains('busy')) {
    pb.textContent = pm.manual ? 'Stop pump' : 'Start pump';
    pb.className = pm.manual ? 'btn stop' : 'btn';
  }

  const a = s.act;
  setVal('pen', a.pen, 'checked');
  setVal('len', a.len, 'checked');
  setVal('ben', a.ben, 'checked');
  setVal('dur', a.dur);
  setVal('lead', a.lead);
  setVal('blead', a.blead);
  ['pen', 'len', 'ben'].forEach((id) => { if (!pend.has(id)) showDep(id); });
  ['pen', 'len', 'ben', 'dur', 'lead', 'blead'].forEach((id) => lockable(id, locked));
  const enabled = [a.pen ? 'Pump' : '', a.len ? 'Light' : '', a.ben ? 'Blind' : ''].filter(Boolean);
  summary('s-actions', enabled.length ? enabled.join(', ') : 'None');

  const m = s.motor;
  setVal('bopen', m.bopen);
  setVal('bclose', m.bclose);
  m.p.forEach((v, i) => { setVal('p' + i, v); if (!pend.has('p' + i) && $('p' + i) !== document.activeElement) $('pv' + i).textContent = v + '%'; });
  ['bopen', 'bclose', 'p0', 'p1', 'p2', 'p3', 'p4', 'p5'].forEach((id) => lockable(id, locked));
  summary('s-motor', m.bopen + ' s / ' + m.bclose + ' s');

  setVal('sld', s.sld);
  if (!wakeEdited) setVal('wk', n ? n.t : s.sched[0].t);
  sleepCalc();
  const wp = $('wk').value.split(':');
  summary('s-sleep', 'Bed ' + bedTime(wp.length < 2 ? 0 : parseInt(wp[0], 10) * 60 + parseInt(wp[1], 10), 7.5, parseInt($('sld').value, 10) || 0));

  const fw = s.fw;
  if (fw.err) summary('s-firmware', 'Error', 'badge');
  else if (fw.upd) summary('s-firmware', 'Update', 'badge');
  else summary('s-firmware', 'Up to date');
  $('fw-cur').textContent = fw.cur;
  $('fw-av-r').hidden = !fw.upd || !!fw.err;
  $('fw-av').textContent = fw.latest;
  $('fw-last-r').hidden = !fw.last;
  $('fw-last').textContent = fw.last;
  $('fw-err').hidden = !fw.err;
  $('fw-err').textContent = fw.err;
  $('fw-dismiss').hidden = !fw.err;
  $('fw-apply').hidden = !fw.upd || !!fw.err;
  lockable('fw-apply', fw.applyLock);
  $('fw-note').hidden = !fw.note;
  $('fw-note').textContent = fw.note;
  tick();
}

function tick() {
  const now = nowEp();
  const d = new Date(now * 1000);
  $('date').textContent = DAYL[d.getUTCDay()] + ' ' + d.getUTCDate() + ' ' + MON[d.getUTCMonth()] + ', ' + hm(now);
  if (st.next) {
    const left = Math.max(0, Math.ceil((st.next.ep - now) / 60));
    const h = Math.floor(left / 60);
    $('cd').textContent = st.next.ep <= now ? 'Ringing now' : 'Rings in ' + (h > 0 ? h + ' h ' + (left % 60) + ' min' : left + ' min');
    if (st.next.ep <= now && !dueRefresh) { dueRefresh = true; setTimeout(() => { dueRefresh = false; poll(); }, 5000); }
  }
  if (st.os.armed) {
    const r = Math.max(0, st.os.ep - now);
    $('oscd').textContent = Math.floor(r / 3600) + ':' + p2(Math.floor(r % 3600 / 60)) + ':' + p2(r % 60);
  }
}

function schedulePoll() {
  clearTimeout(pollTimer);
  pollTimer = setTimeout(poll, st.blind.dir ? 2000 : 15000);
}

function poll() {
  if (document.hidden || pendingCalls > 0) { schedulePoll(); return; }
  call('/api/state', 8000)
    .then(() => render(), () => { failCount++; if (failCount >= 2) $('offb').hidden = false; })
    .finally(schedulePoll);
}

function wire() {
  document.querySelectorAll('[data-tg]').forEach((b) => b.addEventListener('click', () => toggleSection(b.getAttribute('data-tg'))));
  $('h-change').addEventListener('click', () => editTime(st.next.w, true));
  $('h-skip').addEventListener('click', () => turnOff(st.next.w));
  $('h-restore').addEventListener('click', (e) => act('/api/alarm?op=restore&w=' + st.next.w, e.currentTarget));
  [0, 1].forEach((w) => {
    $('r' + w + '-edit').addEventListener('click', () => editTime(w, false));
    $('r' + w + '-sw').addEventListener('change', (e) => schedSwitch(w, e.currentTarget));
  });
  $('os-cancel').addEventListener('click', () => ask('Cancel the one-shot alarm?', 'It will not ring at ' + hm(st.os.ep) + '.', 'Cancel one-shot', '/api/oneshot?op=cancel', true, 'Keep it'));
  $('osb').addEventListener('click', (e) => arm(e.currentTarget));
  ['osH', 'osM'].forEach((id) => $(id).addEventListener('input', osLabel));
  ['oslen', 'osben'].forEach((id) => $(id).addEventListener('change', () => showDep(id)));
  $('bl-open').addEventListener('click', (e) => act('/api/blind?op=open', e.currentTarget));
  $('bl-stop').addEventListener('click', (e) => act('/api/blind?op=stop', e.currentTarget));
  $('bl-close').addEventListener('click', (e) => act('/api/blind?op=close', e.currentTarget));
  $('bl-cal').addEventListener('click', () => { $('calib').hidden = !$('calib').hidden; });
  $('bl-mc').addEventListener('click', () => ask('Mark the blind as closed?', 'The motor does not move. Use this only if the stored position is wrong.', 'Mark as closed', '/api/blind?op=pos&pos=0'));
  $('bl-mo').addEventListener('click', () => ask('Mark the blind as open?', 'The motor does not move. Use this only if the stored position is wrong.', 'Mark as open', '/api/blind?op=pos&pos=100'));
  $('pm-btn').addEventListener('click', (e) => {
    if (st.pump.manual) act('/api/pump?op=stop', e.currentTarget);
    else ask('Start the pump?', 'It keeps running until you stop it.', 'Start pump', '/api/pump?op=start');
  });
  ['pen', 'len', 'ben'].forEach((id) => $(id).addEventListener('change', (e) => saveSwitch(e.currentTarget)));
  ['dur', 'lead', 'blead', 'bopen', 'bclose', 'sld'].forEach((id) => $(id).addEventListener('change', (e) => saveNum(e.currentTarget)));
  for (let i = 0; i < 6; i++) {
    $('p' + i).addEventListener('input', (e) => { $('pv' + i).textContent = e.currentTarget.value + '%'; });
    $('p' + i).addEventListener('change', (e) => saveNum(e.currentTarget));
  }
  $('sld').addEventListener('input', sleepCalc);
  $('wk').addEventListener('change', () => { wakeEdited = true; render(); });
  $('fw-check').addEventListener('click', (e) => act('/api/ota?op=check', e.currentTarget, 25000));
  $('fw-dismiss').addEventListener('click', (e) => act('/api/ota?op=dismiss', e.currentTarget));
  $('fw-apply').addEventListener('click', () => sheet('Update firmware now?', 'The device reboots and may be unreachable for a few minutes. The page returns to the dashboard automatically.',
    [{ l: 'Update now', k: 'pri', f: (b) => { setBusy(b, true); location.href = '/OTA_APPLY?' + P; } }]));
  $('ov').addEventListener('click', (e) => { if (e.target === e.currentTarget && !document.querySelector('#sh .busy')) closeSheet(); });
  document.addEventListener('visibilitychange', () => { if (!document.hidden) { clearTimeout(pollTimer); poll(); } });
}

function init() {
  build();
  const os = st.os;
  $('ospen').checked = os.pen;
  $('oslen').checked = os.len;
  $('osben').checked = os.ben;
  $('oslead').value = os.lead;
  $('osblead').value = os.blead;
  showDep('oslen');
  showDep('osben');
  const saved = readOpen();
  Object.keys(saved).forEach((id) => {
    const e = $(id);
    if (e && saved[id]) { e.classList.add('open'); e.querySelector('.sec').setAttribute('aria-expanded', 'true'); }
  });
  wire();
  render();
  setInterval(tick, 1000);
  schedulePoll();
}

init();
