// ============================================================================
// app.js - the AirDraw web app (runs in the browser, served by the glove)
//
// The glove sends a JSON frame 50 times a second over a WebSocket (see net.cpp
// for what's in it). This script keeps the newest frame and, once per screen
// refresh (requestAnimationFrame), it:
//   1. moves the cursor (Air mouse or Direct mode)
//   2. decides if the pen is down from the squeeze value (with hysteresis)
//   3. draws or erases a line from the last cursor spot to the new one
//   4. draws the cursor ring, the color wheel, and updates the readouts
//
// The drawing uses three stacked canvases: bg (uploaded picture), draw (your
// ink) and overlay (cursor ring and wheel, cleared every frame). Keeping them
// separate is why the eraser can't erase the picture.
//
// Air mouse: sweep your hand to move the cursor. Squeeze = pen down, relax = pen up.
// ============================================================================

// ---------- Settings ----------
// Squeeze levels are a fraction of your calibrated relaxed-to-fist range. The "Squeeze sensitivity"
// slider sets them: higher sensitivity = a lighter squeeze starts drawing.
let PEN_DOWN = 0.23;       // squeeze above this starts a stroke
let PEN_UP = 0.10;         // squeeze below this ends it (the gap stops flicker)
const UNDO_LIMIT = 10;      // each snapshot is ~4 MB, keep phones happy

// ---------- Elements ----------
const $ = id => document.getElementById(id);
const drawCv = $('draw'), overCv = $('overlay');
const dctx = drawCv.getContext('2d'), octx = overCv.getContext('2d');
const bgCv = $('bg'), bctx = bgCv.getContext('2d');
let bgImage = null;   // uploaded picture (a canvas already fitted to the board), or null
const W = drawCv.width, H = drawCv.height;

// ---------- Control modes ----------
// Each mode remembers its own sensitivity and invert settings (saved in this browser).
const MODES = {
  air:    { gain: 45, invX: false, invY: false, boost: 50, note: 'Move your hand side to side and up and down. Press "Set directions" once so right is right and up is up.' },
  direct: { gain: 30, invX: false, invY: false, note: 'Your hand angle is the cursor position. Press Calibrate neutral first.' },
};
let mode = 'air';
// Load the saved movement settings (sensitivity, flips, speed boost) from this browser
function loadSettings() {
  try {
    const saved = JSON.parse(localStorage.getItem('airdraw') || '{}');
    if (saved.modes) for (const k in MODES) {
      if (k === 'air' && saved.v !== 2) continue;   // air mouse was rebuilt: drop its old gain/inverts
      Object.assign(MODES[k], saved.modes[k] || {});
    }
    if (saved.mode in MODES) mode = saved.mode;
  } catch {}
}
// Save the movement settings so they're still there after a refresh
function saveSettings() {
  try {
    const modes = {};
    for (const k in MODES) modes[k] = { gain: MODES[k].gain, invX: MODES[k].invX, invY: MODES[k].invY, boost: MODES[k].boost };
    localStorage.setItem('airdraw', JSON.stringify({ v: 2, mode, modes }));
  } catch {}
}
// Put the current mode's settings into the sliders and checkboxes
function showMode() {
  const m = MODES[mode];
  $('mode').value = mode;
  $('gain').value = m.gain; $('gainVal').textContent = m.gain;
  $('invX').checked = m.invX; $('invY').checked = m.invY;
  $('boost').value = m.boost ?? 50; $('boostVal').textContent = $('boost').value; $('boostRow').classList.toggle('hidden', mode !== 'air');
  $('modeNote').textContent = m.note;
}
$('mode').onchange = () => { mode = $('mode').value; showMode(); saveSettings(); };
$('gain').oninput = () => { MODES[mode].gain = +$('gain').value; $('gainVal').textContent = $('gain').value; saveSettings(); };
$('invX').onchange = () => { MODES[mode].invX = $('invX').checked; saveSettings(); };
$('invY').onchange = () => { MODES[mode].invY = $('invY').checked; saveSettings(); };
$('boost').oninput = () => { MODES[mode].boost = +$('boost').value; $('boostVal').textContent = $('boost').value; saveSettings(); };
loadSettings();
showMode();

// ---------- State ----------
let ws = null;
let sensor = { p: 0, r: 0, f: 0, raw: 0, e: 0, emg_ok: true, cal: 0, yr: 0, pr: 0 };
let source = 'emg';             // 'emg' or 'kbd'
let kbdHeld = false;
let cursor = { x: W / 2, y: H / 2 };
let penDown = false, last = null;
let atWall = false;
let sourceManual = false;
let lastYa = null, lastPa = null, pendYaw = 0, pendPitch = 0;   // air mouse sweep (degrees) not yet applied
let wizard = null;
let wheel = null;         // color wheel: open while the glove button is held
let penLock = false;      // after a button press, no ink until the squeeze is released
let prevB = 0, strokeAt = 0, undoPushed = false;   // 'Set directions' state   // true once the user clicks MyoWare/Keyboard
let msgCount = 0, msgRate = 0, lastMsgAt = 0, latencyMs = null;
let pingId = 0, pingSent = {};
const undoStack = [];

// ---------- WebSocket ----------
// Open the WebSocket to the glove and handle every message it sends.
// If the connection drops (glove restarted, WiFi blip) it tries again every second.
function connect() {
  ws = new WebSocket(`ws://${location.host || '192.168.4.1'}/ws`);
  ws.onopen = () => { setConn(true); lastC = null; };
  ws.onclose = () => { setConn(false); setTimeout(connect, 1000); };
  ws.onerror = () => ws.close();
  ws.onmessage = ev => {
    let m;
    try { m = JSON.parse(ev.data); } catch { return; }
    if ('learned' in m) { onLearned(m.learned); return; }
    if ('pong' in m) {   // latency = half the round trip
      const t0 = pingSent[m.pong];
      if (t0) { const one = (performance.now() - t0) / 2; latencyMs = latencyMs == null ? one : latencyMs * 0.7 + one * 0.3; delete pingSent[m.pong]; }
      return;
    }
    // Air mouse: the board sends running totals of how far the hand has turned (ya, pa, in degrees).
    // Adding up the differences means no movement is lost, even if a WiFi packet arrives late.
    if (lastYa != null && 'ya' in m) {
      const dYa = m.ya - lastYa, dPa = m.pa - lastPa;
      if (Math.abs(dYa) < 90 && Math.abs(dPa) < 90) { pendYaw += dYa; pendPitch += dPa; }   // skip jumps after a board reset
    }
    lastYa = m.ya; lastPa = m.pa;
    sensor = m;   // only the newest sample is kept; the draw loop reads it once per frame
    followBoardColor(m.c);
    msgCount++; lastMsgAt = performance.now();
    // Auto pick the squeeze source from emg_ok, until the user picks one by hand (then never override it)
    if (!sourceManual) {
      if (!sensor.emg_ok && source === 'emg') { setSource('kbd'); $('srcNote').classList.remove('hidden'); }
      else if (sensor.emg_ok && source === 'kbd') { setSource('emg'); }
    }
  };
}
// Latency: once a second we send {cmd:'ping', id} and the glove echoes {pong: id}
// straight back. The time for the round trip divided by 2 is the one way delay,
// smoothed a bit, and that's the "Latency" number in Live data.
setInterval(() => {   // 1 Hz: measure latency and message rate
  pingSent[++pingId] = performance.now();
  send({ cmd: 'ping', id: pingId });
  msgRate = msgCount; msgCount = 0;
}, 1000);
// Send a command to the glove (only if connected)
function send(obj) { if (ws && ws.readyState === 1) ws.send(JSON.stringify(obj)); }
// Update the connected / disconnected chips
function setConn(ok) {
  const el = $('conn');
  el.textContent = ok ? 'connected' : 'disconnected';
  el.className = 'chip ' + (ok ? 'good' : 'bad');
  $('fsConn').textContent = ok ? 'connected' : 'offline'; $('fsConn').className = el.className;
}

// ---------- Squeeze source ----------
// Squeeze source: MyoWare (real sensor) or Keyboard (hold Space, for testing without pads)
function setSource(s) {
  source = s;
  document.querySelector(`input[name=src][value=${s}]`).checked = true;
  $('kbdControls').classList.toggle('hidden', s !== 'kbd');
  if (s === 'emg') $('srcNote').classList.add('hidden');
}
document.querySelectorAll('input[name=src]').forEach(r => r.addEventListener('change', () => { sourceManual = true; setSource(r.value); }));

addEventListener('keydown', e => { if (e.code === 'Space') { kbdHeld = true; e.preventDefault(); } });
addEventListener('keyup', e => { if (e.code === 'Space') kbdHeld = false; });
const drawBtn = $('btnDraw');
const hold = on => e => { kbdHeld = on; drawBtn.classList.toggle('held', on); e.preventDefault(); };
drawBtn.addEventListener('pointerdown', hold(true));
['pointerup', 'pointercancel', 'pointerleave'].forEach(t => drawBtn.addEventListener(t, hold(false)));

// Squeeze value 0..1 from whichever source is picked
function currentSqueeze() {
  return source === 'emg' ? sensor.f : (kbdHeld ? 1 : 0);   // keyboard: held = full squeeze
}

// Sensitivity 1..10 -> pen-down level 50%..10% of the range, pen-up a bit under half of that
function setSens(v) {
  PEN_DOWN = 0.50 - (v - 1) * 0.045;
  PEN_UP = PEN_DOWN * 0.45;
  $('sens').value = v; $('sensVal').textContent = v;
  document.querySelector('.mark.down').style.left = (PEN_DOWN * 100) + '%';
  document.querySelector('.mark.up').style.left = (PEN_UP * 100) + '%';
  try { localStorage.setItem('airdraw-sens', v); } catch {}
}
$('sens').oninput = () => setSens(+$('sens').value);
setSens(+(localStorage.getItem('airdraw-sens') || 7));

// ---------- Buttons ----------
$('btnNeutral').onclick = () => send({ cmd: 'calibrate_neutral' });
$('btnFlex').onclick = () => send({ cmd: 'calibrate_flex' });
// Clear: with a picture on the board, ask whether to keep it.
$('btnClear').onclick = () => {
  if (!bgImage) { pushUndo(); dctx.clearRect(0, 0, W, H); return; }
  $('clearMenu').classList.toggle('hidden');
};
$('clearInk').onclick = () => { $('clearMenu').classList.add('hidden'); pushUndo(); dctx.clearRect(0, 0, W, H); };
$('clearAll').onclick = () => { $('clearMenu').classList.add('hidden'); pushUndo(); dctx.clearRect(0, 0, W, H); setBg(null); };
addEventListener('pointerdown', e => { if (!e.target.closest('.clear-wrap')) $('clearMenu').classList.add('hidden'); });
$('btnUndo').onclick = () => {
  const u = undoStack.pop();
  if (!u) return;
  dctx.putImageData(u.ink, 0, 0);
  if (u.bg !== bgImage) setBg(u.bg);
};
$('btnSave').onclick = () => {
  const out = document.createElement('canvas');
  out.width = W; out.height = H;
  const c = out.getContext('2d');
  c.fillStyle = '#ffffff'; c.fillRect(0, 0, W, H);
  c.drawImage(bgCv, 0, 0);
  c.drawImage(drawCv, 0, 0);
  const a = document.createElement('a');
  a.download = `airdraw-${Date.now()}.png`;
  a.href = out.toDataURL('image/png');
  a.click();
};
// Save a snapshot of the ink (and the picture) before a change, for Undo
function pushUndo() {
  undoStack.push({ ink: dctx.getImageData(0, 0, W, H), bg: bgImage });
  if (undoStack.length > UNDO_LIMIT) undoStack.shift();
}

// ---------- Pictures on the board ----------
// Everything happens in the browser, nothing is sent to the glove. The picture sits on its own
// layer under the ink, so drawing and the eraser never damage it.
// Show a picture on the background layer (null = plain white)
function setBg(img) {
  bgImage = img;
  bctx.fillStyle = '#fff'; bctx.fillRect(0, 0, W, H);
  if (img) bctx.drawImage(img, 0, 0);
}
// Open an image file, shrink it to fit the board, and put it on the background layer
function loadPicture(file) {
  if (!file || !file.type.startsWith('image/')) { toast('That file isn\'t a picture', '#e03131'); return; }
  const url = URL.createObjectURL(file);
  const im = new Image();
  im.onload = () => {
    // Fit inside the board (big photos get shrunk right here, which also keeps memory low)
    const iw = im.naturalWidth || W, ih = im.naturalHeight || H;
    const sc = Math.min(W / iw, H / ih);
    const w = iw * sc, h = ih * sc;
    const fit = document.createElement('canvas');
    fit.width = W; fit.height = H;
    const fc = fit.getContext('2d');
    fc.imageSmoothingQuality = 'high';
    fc.drawImage(im, (W - w) / 2, (H - h) / 2, w, h);
    URL.revokeObjectURL(url);
    pushUndo();
    setBg(fit);
    toast('Picture added', '#2f9e44');
  };
  im.onerror = () => { URL.revokeObjectURL(url); toast('Couldn\'t open that picture', '#e03131'); };
  im.src = url;
}
$('btnUpload').onclick = () => $('fileIn').click();
$('fileIn').onchange = () => { loadPicture($('fileIn').files[0]); $('fileIn').value = ''; };
// Drag and drop anywhere on the page
let dragDepth = 0;
addEventListener('dragenter', e => { if (e.dataTransfer.types.includes('Files')) { dragDepth++; $('dropHint').classList.remove('hidden'); } });
addEventListener('dragleave', () => { if (--dragDepth <= 0) { dragDepth = 0; $('dropHint').classList.add('hidden'); } });
addEventListener('dragover', e => e.preventDefault());
addEventListener('drop', e => { e.preventDefault(); dragDepth = 0; $('dropHint').classList.add('hidden'); loadPicture(e.dataTransfer.files[0]); });
// Paste (Cmd/Ctrl+V a copied picture)
addEventListener('paste', e => {
  const item = [...(e.clipboardData?.items || [])].find(i => i.type.startsWith('image/'));
  if (item) { e.preventDefault(); loadPicture(item.getAsFile()); }
});
setBg(null);

// ---------- Full screen ----------
// Uses the browser's real full screen when it can. iPhones don't allow that for pages,
// so there it just fills the window instead. The board keeps its shape (3:2), so the
// drawing, the edges and the wall buzz stay exactly the same.
const board = $('board');
function isFs() { return document.fullscreenElement === board || document.webkitFullscreenElement === board || board.classList.contains('fs'); }
function enterFs() {
  const req = board.requestFullscreen || board.webkitRequestFullscreen;
  if (req) Promise.resolve(req.call(board)).catch(() => board.classList.add('fs'));
  else board.classList.add('fs');
}
function exitFs() {
  if (board.classList.contains('fs')) board.classList.remove('fs');
  else if (document.fullscreenElement) document.exitFullscreen();
  else if (document.webkitFullscreenElement) document.webkitExitFullscreen();
}
function toggleFs() { isFs() ? exitFs() : enterFs(); }
$('btnFs').onclick = toggleFs;
$('btnExitFs').onclick = exitFs;
addEventListener('keydown', e => {
  if (e.target.closest('input, select, textarea')) return;
  if (e.key === 'f' || e.key === 'F') { if (!e.metaKey && !e.ctrlKey) toggleFs(); }
  else if (e.key === 'Escape' && board.classList.contains('fs')) exitFs();
});

// ---------- Set directions (air mouse) ----------
// The glove learns which way "right" and "up" are from one move each and saves it on the board
// (so every phone and laptop gets it). This works however the board sits on the glove.
const LEARN_MS = 2500;   // time allowed for each move
// Set directions: step 1 asks for a move to the right, step 2 for a move up.
// For each one the glove adds up how the sensor turned (in its own frame) and saves
// that as the axis, then replies {learned: degrees}. Under 8 degrees = didn't count.
function startWizard() {
  if (mode !== 'air') { mode = 'air'; showMode(); syncModeSeg(); }
  wizard = { step: 'x' };
  send({ cmd: 'learn', axis: 'x' });
  showWizard('Move your hand to the RIGHT (one smooth move) and stop there.');
  wizard.timer = setTimeout(() => send({ cmd: 'learn', axis: 'stop' }), LEARN_MS);
}
// The glove finished learning one move: go to the next step, or finish
function onLearned(deg) {
  if (!wizard) return;
  if (deg < 8) {
    wizard = null;
    showWizard("Didn't feel a move. Press Set directions and try a bigger move.", 3500);
    return;
  }
  if (wizard.step === 'x') {
    wizard.step = 'y';
    showWizard('Got it. Now move your hand UP (one smooth move) and stop there.');
    wizard.timer = setTimeout(() => {   // short pause so the first move has finished
      send({ cmd: 'learn', axis: 'y' });
      wizard.timer = setTimeout(() => send({ cmd: 'learn', axis: 'stop' }), LEARN_MS);
    }, 700);
  } else {
    wizard = null;
    MODES.air.invX = false; MODES.air.invY = false;   // the learned axes already point the right way
    showMode(); saveSettings();
    showWizard('Directions saved. Right is right and up is up.', 2500);
  }
}
// Message bar at the top of the board
function showWizard(text, hideAfter) {
  const el = $('wizard');
  el.textContent = text; el.classList.remove('hidden');
  clearTimeout(showWizard.t);
  if (hideAfter) showWizard.t = setTimeout(() => el.classList.add('hidden'), hideAfter);
}
$('btnDirs').onclick = startWizard;

// ---------- Colors and look ----------
// Drawing palette. Same order as the board (double tap = next color, COLOR_TONES in main.cpp).
const PALETTE = [
  ['Ink', '#1b1f3b'], ['Red', '#e03131'], ['Orange', '#f76707'], ['Yellow', '#f2b705'],
  ['Green', '#2f9e44'], ['Teal', '#0c8599'], ['Blue', '#1c7ed6'], ['Purple', '#7048e8'],
];
const look = { color: PALETTE[0][1], colorName: 'Ink', width: 6 };
let currentColor = look.color, lastC = null;
try { const s = JSON.parse(localStorage.getItem('airdraw-look') || '{}'); for (const k in look) if (k in s) look[k] = s[k]; } catch {}
function saveLook() { try { localStorage.setItem('airdraw-look', JSON.stringify(look)); } catch {} }

// Build a row of round color buttons
function swatchRow(el, list, onPick) {
  el.innerHTML = '';
  list.forEach(([name, hex], i) => {
    const b = document.createElement('button');
    b.className = 'sw'; b.style.background = hex; b.title = name; b.dataset.hex = hex;
    b.onclick = () => onPick(i, hex, name);
    el.appendChild(b);
  });
}
function markActive(el, hex) { el.querySelectorAll('.sw').forEach(b => b.classList.toggle('active', b.dataset.hex === hex)); }

// Change the drawing color everywhere on the page (and remember it)
function setColor(hex, name, fromBoard) {
  currentColor = hex; look.color = hex; look.colorName = name; saveLook();
  $('color').value = hex;
  $('nowSwatch').style.background = hex;
  $('nowName').textContent = name;
  $('fsSwatch').style.background = hex; $('fsName').textContent = name;
  $('widthDot').style.setProperty('--dot', hex);
  markActive($('swatches'), hex);
  if (fromBoard) toast(name, hex);
}
// Small popup at the bottom of the board, like "Red" when you switch colors
function toast(text, hex) {
  const el = $('toast');
  el.innerHTML = '';
  const dotEl = document.createElement('i'); dotEl.style.background = hex;
  el.append(dotEl, document.createTextNode(text));
  el.classList.remove('hidden');
  el.style.animation = 'none'; el.offsetHeight; el.style.animation = '';
  clearTimeout(toast.t); toast.t = setTimeout(() => el.classList.add('hidden'), 1200);
}
// The board says which palette color the glove picked; follow it when it changes.
function followBoardColor(c) {
  if (c == null) return;
  if (lastC === null) {                     // first message after (re)connecting
    const i = PALETTE.findIndex(p => p[1] === look.color);
    if (i >= 0 && i !== c) send({ cmd: 'color', i });   // board starts on the color saved here
    lastC = i >= 0 ? i : c;                 // a saved custom color stays until the glove changes it
    return;
  }
  if (c === lastC) return;
  lastC = c;
  const [name, hex] = PALETTE[c % PALETTE.length];
  setColor(hex, name, true);
}
swatchRow($('swatches'), PALETTE, (i, hex, name) => { setColor(hex, name); lastC = i; send({ cmd: 'color', i }); });
$('color').oninput = () => { setColor($('color').value, 'Custom'); };

$('width').value = look.width;
function showWidth() { look.width = +$('width').value; saveLook(); $('widthDot').style.setProperty('--w', look.width + 'px'); }
$('width').addEventListener('input', showWidth);

// Movement mode buttons drive the (hidden) select, so the existing mode logic stays the same.
document.querySelectorAll('#modeSeg button').forEach(b => b.onclick = () => { $('mode').value = b.dataset.mode; $('mode').onchange(); syncModeSeg(); });
function syncModeSeg() { document.querySelectorAll('#modeSeg button').forEach(b => b.classList.toggle('active', b.dataset.mode === mode)); }

setColor(look.color, look.colorName); showWidth(); syncModeSeg();

// ---------- Color wheel ----------
// Hold the glove button: the wheel opens around the cursor and the cursor freezes.
// Hand motion moves a pointer inside the wheel, letting go picks the slice under it.
const WHEEL_R = 170, WHEEL_HOLE = 48;   // canvas pixels: outer radius, center "cancel" zone
// Opens the wheel around the cursor (moved in from the edges so it fits)
function openWheel() {
  wheel = {
    cx: Math.max(WHEEL_R + 14, Math.min(W - WHEEL_R - 14, cursor.x)),
    cy: Math.max(WHEEL_R + 14, Math.min(H - WHEEL_R - 14, cursor.y)),
    px: 0, py: 0, sel: -1, ref: null, grow: 0.3,
  };
}
// Which slice the pointer is on: angle from the center, 0 = top, going clockwise.
// Inside the middle circle = -1 (cancel).
function wheelSlice(px, py) {
  if (Math.hypot(px, py) < WHEEL_HOLE) return -1;
  const a = (Math.atan2(px, -py) + Math.PI * 2) % (Math.PI * 2);   // 0 at the top, clockwise
  return Math.floor(a / (Math.PI * 2 / PALETTE.length) + 0.5) % PALETTE.length;
}
// Hand motion moves the wheel pointer. Each time it lands on a new slice the glove plays that color's note.
function moveWheel(dx, dy) {
  wheel.px += dx; wheel.py += dy;
  const d = Math.hypot(wheel.px, wheel.py), max = WHEEL_R * 0.85;
  if (d > max) { wheel.px *= max / d; wheel.py *= max / d; }   // keep the pointer inside the wheel
  const sel = wheelSlice(wheel.px, wheel.py);
  if (sel !== wheel.sel) { wheel.sel = sel; if (sel >= 0) send({ cmd: 'hover', i: sel }); }
}
// Button released: pick the slice under the pointer (or cancel) and tell the glove
function closeWheel() {
  const i = wheel.sel;
  wheel = null;
  if (i < 0) { send({ cmd: 'pick', i: -1 }); toast('Kept ' + look.colorName, currentColor); return; }
  const [name, hex] = PALETTE[i];
  lastC = i;                 // the board will report this index, don't toast twice
  setColor(hex, name, true);
  send({ cmd: 'pick', i });
}
// Draw the 8 color slices, the highlighted one bigger, the center label and the pointer
function drawWheel() {
  const { cx, cy } = wheel, n = PALETTE.length, step = Math.PI * 2 / n;
  const grow = wheel.grow = Math.min(1, wheel.grow + 0.12);   // quick pop-in over a few frames
  octx.save();
  octx.fillStyle = 'rgba(20,24,40,0.18)';
  octx.beginPath(); octx.arc(cx, cy, (WHEEL_R + 14) * grow, 0, Math.PI * 2); octx.fill();
  for (let i = 0; i < n; i++) {
    const a0 = -Math.PI / 2 + (i - 0.5) * step, a1 = a0 + step;
    const r = (i === wheel.sel ? WHEEL_R + 12 : WHEEL_R) * grow;
    octx.beginPath();
    octx.arc(cx, cy, r, a0 + 0.02, a1 - 0.02);
    octx.arc(cx, cy, WHEEL_HOLE + 6, a1 - 0.06, a0 + 0.06, true);
    octx.closePath();
    octx.fillStyle = PALETTE[i][1];
    octx.globalAlpha = wheel.sel < 0 || i === wheel.sel ? 1 : 0.75;
    octx.fill();
    octx.globalAlpha = 1;
    if (PALETTE[i][1] === currentColor) {   // small dot marks the color you have now
      const am = a0 + step / 2;
      octx.fillStyle = '#fff';
      octx.beginPath(); octx.arc(cx + Math.cos(am) * (r - 18), cy + Math.sin(am) * (r - 18), 5, 0, Math.PI * 2); octx.fill();
    }
  }
  // Center: shows what letting go will do
  octx.fillStyle = '#fff';
  octx.beginPath(); octx.arc(cx, cy, WHEEL_HOLE, 0, Math.PI * 2); octx.fill();
  octx.fillStyle = '#161a2c'; octx.font = '600 17px system-ui, sans-serif'; octx.textAlign = 'center'; octx.textBaseline = 'middle';
  octx.fillText(wheel.sel < 0 ? 'cancel' : PALETTE[wheel.sel][0], cx, cy);
  // Pointer
  octx.strokeStyle = '#161a2c'; octx.lineWidth = 3;
  octx.beginPath(); octx.arc(cx + wheel.px, cy + wheel.py, 9, 0, Math.PI * 2); octx.stroke();
  octx.restore();
}

// ---------- Main loop ----------
let prevT = performance.now();
// Runs once per screen refresh (about 60 times a second). Everything that moves happens here.
// Wall buzz: if the cursor is being pushed past an edge of the board, we ask the glove
// to buzz until you move back in, so you can feel the edge without looking.
function frame(t) {
  const dt = Math.min(0.05, (t - prevT) / 1000);
  prevT = t;
  const gain = parseFloat($('gain').value);
  const f = currentSqueeze();
  const width = +$('width').value;
  const eraser = sensor.e === 1;

  const sx = MODES[mode].invX ? -1 : 1, sy = MODES[mode].invY ? -1 : 1;
  let nx, ny, vx = 0, vy = 0;
  if (mode === 'air') {
    // Air mouse: cursor speed from how fast the hand rotates (deg/s), with a mild acceleration curve
    // so slow moves are precise and fast sweeps cross the screen. Default gain 30 ~ 24 px per degree.
    // Pixels per degree of hand turn, a bit more when moving fast (slow = precise, fast = far).
    // Default is linear: the same hand turn always moves the cursor the same distance, however fast you go.
    // "Speed boost" is the old behavior, where fast moves travel extra far.
    // Speed boost 0..100: 0 = steady (same distance per degree at any speed), 100 = yesterday's curve
    // where fast moves travel up to 2.5x further. Default 50 is in between.
    const b = (MODES.air.boost ?? 50) / 100;
    const accel = (1 - b) * 1.3 + b * (1 + Math.min(1.5, Math.hypot(sensor.yr, sensor.pr) / 150));
    const k = gain * 0.8 * accel;
    const dx = -pendYaw, dy = -pendPitch;   // turning left is +yaw, so negate for screen x
    pendYaw = pendPitch = 0;
    vx = dx * k * sx; vy = dy * k * sy;     // pixels this frame
    nx = cursor.x + vx; ny = cursor.y + vy;
  } else {
    // Direct: hand angle = cursor position. ~+-30 deg covers the canvas at default sensitivity.
    pendYaw = pendPitch = 0;   // air mouse motion doesn't pile up while in direct mode
    const pxPerDeg = (W / 60) * (gain / 30);
    nx = W / 2 + sx * sensor.r * pxPerDeg;
    ny = H / 2 + sy * -sensor.p * pxPerDeg;
    vx = nx - cursor.x; vy = ny - cursor.y;
  }
  // Glove button pressed: lift the pen right away. Pressing the button can tense the forearm,
  // so a stroke that started just before the press is taken back, and no ink comes out until
  // the squeeze is relaxed again. This way opening the wheel never leaves a stray line.
  const b = sensor.b === 1;
  if (b && !prevB) {
    if (penDown && undoPushed && t - strokeAt < 250) { const u = undoStack.pop(); if (u) dctx.putImageData(u.ink, 0, 0); }
    penDown = false; last = null; penLock = true;
  }
  prevB = b;
  if (sensor.w === 1 && !wheel) openWheel();
  else if (sensor.w !== 1 && wheel) closeWheel();

  let pushing = false;
  if (wheel) {
    // Cursor stays put. The same hand motion moves the wheel pointer instead.
    if (mode === 'air') moveWheel(vx * 0.6, vy * 0.6);
    else { if (!wheel.ref) wheel.ref = { x: nx, y: ny }; moveWheel(nx - wheel.ref.x - wheel.px, ny - wheel.ref.y - wheel.py); }
  } else {
    cursor.x = Math.max(0, Math.min(W, nx));
    cursor.y = Math.max(0, Math.min(H, ny));
    // Wall buzzer: only while actively pushing into an edge
    pushing = (nx !== cursor.x && vx !== 0) || (ny !== cursor.y && vy !== 0);
  }
  if (pushing !== atWall) { atWall = pushing; send({ cmd: 'buzz', on: pushing ? 1 : 0 }); }

  // Pen with hysteresis. Locked while the button is held or the wheel is open, until the squeeze is let go.
  if (penLock && !b && !wheel && f < PEN_UP) penLock = false;
  if (penLock || b || wheel) { penDown = false; last = null; }
  else if (!penDown && f > PEN_DOWN) { penDown = true; pushUndo(); undoPushed = true; strokeAt = t; last = { ...cursor }; }
  else if (penDown && f < PEN_UP) { penDown = false; last = null; }

  if (penDown && last) {
    dctx.save();
    dctx.lineCap = dctx.lineJoin = 'round';
    if (eraser) {
      dctx.globalCompositeOperation = 'destination-out';
      dctx.lineWidth = width * 4;   // eraser is 4x the pen width
      dctx.strokeStyle = '#000';
    } else {
      dctx.lineWidth = width;
      dctx.strokeStyle = currentColor;
    }
    dctx.beginPath();
    dctx.moveTo(last.x, last.y);
    dctx.lineTo(cursor.x, cursor.y);
    dctx.stroke();
    dctx.restore();
    last = { ...cursor };
  }

  // Cursor ring
  octx.clearRect(0, 0, W, H);
  // Ring shows the brush: filled with the current color, dashed grey when erasing.
  const rad = (eraser ? width * 2 : width / 2) + 6;
  octx.lineWidth = 3;
  octx.setLineDash(eraser ? [6, 5] : []);
  octx.strokeStyle = eraser ? '#8a90a3' : currentColor;
  octx.beginPath(); octx.arc(cursor.x, cursor.y, rad, 0, Math.PI * 2); octx.stroke();
  octx.setLineDash([]);
  if (!eraser) {
    octx.globalAlpha = penDown ? 0.9 : 0.35;
    octx.fillStyle = currentColor;
    octx.beginPath(); octx.arc(cursor.x, cursor.y, Math.max(3, width / 2), 0, Math.PI * 2); octx.fill();
    octx.globalAlpha = 1;
  }
  if (atWall) { octx.strokeStyle = '#e03131'; octx.lineWidth = 8; octx.strokeRect(0, 0, W, H); }
  if (wheel) drawWheel();

  // Readout
  $('meterFill').style.width = (f * 100).toFixed(0) + '%';
  const chip = $('penChip');
  const chipText = eraser ? (penDown ? 'erasing' : 'eraser') : (penDown ? 'drawing' : 'pen up');
  if (chip.textContent !== chipText) {
    chip.textContent = chipText; chip.className = 'chip' + (penDown ? ' on' : '');
    $('fsPen').textContent = chipText; $('fsPen').className = chip.className;
  }
  $('vP').textContent = sensor.p.toFixed(1) + '°';
  $('vR').textContent = sensor.r.toFixed(1) + '°';
  $('vF').textContent = f.toFixed(2) + (source === 'kbd' ? ' (kbd)' : '');
  $('vRaw').textContent = sensor.raw;
  $('vE').textContent = eraser ? 'Eraser' : 'Draw';
  $('vPen').textContent = penDown ? 'DOWN' : 'up';
  $('vSrc').textContent = source === 'emg' ? 'MyoWare' : 'Keyboard';
  $('vEmg').textContent = sensor.emg_ok ? 'OK' : 'no signal';
  $('vYr').textContent = sensor.yr.toFixed(0) + '°/s';
  $('vPr').textContent = sensor.pr.toFixed(0) + '°/s';
  $('vLat').textContent = latencyMs == null ? '–' : Math.round(latencyMs) + ' ms';
  $('vRate').textContent = msgRate + '/s';
  $('calMsg').classList.toggle('hidden', !sensor.cal);

  requestAnimationFrame(frame);
}

connect();
requestAnimationFrame(frame);
