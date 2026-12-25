/* app.js - client logic of the ANC tuning panel (no dependencies). */
"use strict";

const $ = id => document.getElementById(id);
const D = {
  mode: "sim", meta: null,
  params: {}, scenario: {}, selftest: {},
  safety: null, sim: null, sweep: null,
  board: { connected: false, last: {}, param: {}, history: [], safety: null },
  rows: {},                // name -> {root, slider, num, status, onboard, p, kind}
  simPending: false, simRunning: false, simTimer: null,
};

// ------------------------------------------------------------------ helpers
async function api(path, body) {
  const r = await fetch(path, body === undefined ? {} : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  let j = null; try { j = await r.json(); } catch (e) { /* empty */ }
  if (!r.ok || (j && j.ok === false)) throw new Error((j && j.error) || ("HTTP " + r.status));
  return j;
}
let toastTimer = null;
function toast(text, error) {
  const b = $("toast"); b.textContent = text; b.className = "toast" + (error ? " error" : ""); b.hidden = false;
  clearTimeout(toastTimer); toastTimer = setTimeout(() => { b.hidden = true; }, error ? 6000 : 2600);
}
function parseNum(s) { const v = parseFloat(String(s).trim().replace(",", ".")); return isFinite(v) ? v : NaN; }
function numText(v, p) {
  if (v === null || v === undefined || !isFinite(v)) return "";
  if (p && p.type === "u") return String(Math.round(v));
  if (p && p.scale === "oneminus") return String(Number(v.toFixed(7)));
  return String(Number(Number(v).toPrecision(6)));
}
const icon = s => `<span class="icon ${s}" aria-hidden="true">${{ danger: "✕", warning: "!", info: "i", good: "✓" }[s]}</span>`;
const LEVEL_NAME = { danger: "Danger", warning: "Warning", info: "Info" };

// slider position (0..1) <-> value
function fromPos(p, t) {
  const [lo, hi] = p.slider; let v;
  if (p.scale === "log") v = lo * Math.pow(hi / lo, t);
  else if (p.scale === "oneminus") { const u0 = 1 - lo; v = t >= 0.999 ? 1.0 : 1 - u0 * Math.pow(1e-7 / u0, t); }
  else v = lo + t * (hi - lo);
  return p.type === "u" ? Math.round(v) : v;
}
function toPos(p, v) {
  const [lo, hi] = p.slider; let t;
  if (p.scale === "log") t = Math.log(Math.max(v, lo * 1e-6) / lo) / Math.log(hi / lo);
  else if (p.scale === "oneminus") { const u0 = 1 - lo, u = Math.max(1 - v, 1e-7); t = Math.log(u / u0) / Math.log(1e-7 / u0); }
  else t = (v - lo) / (hi - lo);
  return Math.min(1, Math.max(0, t));
}

// ------------------------------------------------------------------ parameter rows
function buildRow(p, kind) {
  const root = document.createElement("div"); root.className = "p"; root.dataset.name = p.name;
  const tag = kind === "param" ? (p.live ? "live" : "on restart") : "";
  root.innerHTML =
    `<div class="name"><b>${p.label}</b>${p.macro ? `<code>${p.macro}</code>` : ""}<span class="tag">${tag}${p.unit ? (tag ? " · " : "") + p.unit : ""}</span></div>
     <div class="track"><input type="range" min="0" max="1000" step="1" aria-label="${p.label}"><span class="safe" hidden></span><span class="limit" hidden></span></div>
     <input class="num" type="text" inputmode="decimal" aria-label="${p.label} value">
     <button class="reset" title="Reset to default (${numText(p.default, p)})" aria-label="${p.label}: reset to default">↺</button>
     <div class="desc">${p.desc}</div>
     <div class="status"></div>
     <div class="onboard" hidden></div>`;
  const s = { root, p, kind, slider: root.querySelector("input[type=range]"), num: root.querySelector(".num"),
              status: root.querySelector(".status"), onboard: root.querySelector(".onboard"),
              safe: root.querySelector(".safe"), limit: root.querySelector(".limit") };
  s.slider.addEventListener("input", () => { const v = fromPos(p, s.slider.value / 1000); s.num.value = numText(v, p); s.num.classList.remove("invalid"); assign(p.name, v, kind, false); });
  s.slider.addEventListener("change", () => assign(p.name, fromPos(p, s.slider.value / 1000), kind, true));
  s.num.addEventListener("change", () => {
    const v = parseNum(s.num.value);
    const hard = p.hard || [-Infinity, Infinity];
    if (isNaN(v) || v < hard[0] || v > hard[1]) { s.num.classList.add("invalid"); toast(`${p.label}: enter a number between ${hard[0]} and ${hard[1]}`, true); return; }
    s.num.classList.remove("invalid");
    const d = p.type === "u" ? Math.round(v) : v;
    s.slider.value = Math.round(toPos(p, d) * 1000); s.num.value = numText(d, p); assign(p.name, d, kind, true);
  });
  s.num.addEventListener("keydown", e => { if (e.key === "Enter") { e.preventDefault(); s.num.blur(); } });
  root.querySelector(".reset").addEventListener("click", () => { showRow(p.name, p.default); assign(p.name, p.default, kind, true); });
  D.rows[p.name] = s;
  return root;
}
function showRow(name, v) {
  const s = D.rows[name]; if (!s) return;
  s.slider.value = Math.round(toPos(s.p, v) * 1000); s.num.value = numText(v, s.p); s.num.classList.remove("invalid");
}
function store(kind) { return kind === "param" ? D.params : kind === "scenario" ? D.scenario : D.selftest; }

function assign(name, v, kind, final) {
  store(kind)[name] = v;
  if (D.mode === "sim") {
    updateSafety();
    if (final && $("sim-auto").checked) scheduleSim();
  } else if (final && kind !== "scenario") {
    sendToBoard(name, v);
  } else if (D.mode === "board") updateSafety();
}

function buildGroups() {
  const box = $("param-groups"); box.innerHTML = ""; D.rows = {};
  const groups = {};
  for (const p of D.meta.parameters) (groups[p.group] = groups[p.group] || []).push(p);
  const add = (title, sub, list, kind, id) => {
    const g = document.createElement("details"); g.className = "card group"; g.open = true; if (id) g.id = id;
    g.innerHTML = `<summary>${title}<small>${sub || ""}</small></summary>`;
    for (const p of list) g.appendChild(buildRow(p, kind));
    box.appendChild(g);
  };
  for (const name of Object.keys(groups)) add(name, `${groups[name].length} parameters`, groups[name], "param");
  add("Scenario", "simulation only", D.meta.scenario, "scenario", "group-scenario");
  add("Virtual loop test", "on-chip, no sound from the loudspeaker", D.meta.selftest, "selftest", "group-selftest");
  showAll();
}
function showAll() {
  for (const name in D.rows) { const s = D.rows[name]; const v = store(s.kind)[name]; if (v !== undefined) showRow(name, v); }
}

// ------------------------------------------------------------------ safety
let safetyTimer = null;
function updateSafety() {
  clearTimeout(safetyTimer);
  safetyTimer = setTimeout(async () => {
    try {
      const g = await api("/api/safety", { params: D.params, scenario: D.scenario, mode: D.mode });
      D.safety = g; drawSafety(g, D.mode);
    } catch (e) { /* quiet */ }
  }, 60);
}
function drawSafety(g, target) {
  const ul = $(target + "-warnings"), es = $(target + "-estimate");
  ul.innerHTML = g.warnings.length
    ? g.warnings.map(u => `<li>${icon(u.level)}<span><span class="lvl">${LEVEL_NAME[u.level]}:</span> ${u.message}</span></li>`).join("")
    : `<li>${icon("good")}<span>All parameters are within the safe range.</span></li>`;
  const t = g.estimate;
  es.innerHTML =
    `<span>Step limit <b>${fmt(t.step_limit, 3)}</b></span>
     <span>Total delay <b>${fmt(t.peak_tap, 0)} samples</b> (${t.peak_source})</span>
     <span>Ŝ convergence <b>${fmt(100 * t.shat_ratio, 0)}%</b></span>
     <span>Estimated CPU load <b>${fmt(t.cpu_pct, 0)}%</b></span>` +
    (t.leak_ceiling_db !== undefined && t.leak_ceiling_db !== null ? `<span>Leakage ceiling <b>${fmt(t.leak_ceiling_db, 1)} dB</b></span>` : "");
  // per row
  const worst = {};
  for (const u of g.warnings) { if (u.level === "info") continue; if (!worst[u.param] || u.level === "danger") worst[u.param] = u; }
  for (const name in D.rows) {
    const s = D.rows[name]; if (s.kind !== "param") continue;
    s.root.classList.remove("sev-warning", "sev-danger");
    const u = worst[name];
    if (u) { s.root.classList.add("sev-" + u.level); s.status.innerHTML = `${icon(u.level)}<span>${u.message}</span>`; } else s.status.innerHTML = "";
    const l = g.limits[name];
    if (l && l.safe) {
      const a = toPos(s.p, Math.max(l.safe[0], s.p.slider[0])), b = toPos(s.p, Math.min(l.safe[1], s.p.slider[1]));
      s.safe.hidden = !(b > a); s.safe.style.left = (a * 100) + "%"; s.safe.style.width = ((b - a) * 100) + "%";
      s.safe.title = `Safe range: ${numText(l.safe[0], s.p)} – ${numText(l.safe[1], s.p)}`;
    }
    if (l && l.danger !== undefined && l.danger >= s.p.slider[0] && l.danger <= s.p.slider[1]) {
      s.limit.hidden = false; s.limit.style.left = (toPos(s.p, l.danger) * 100) + "%"; s.limit.title = `Stability / capacity limit: ${numText(l.danger, s.p)}`;
    } else if (s.limit) s.limit.hidden = true;
  }
}

// ------------------------------------------------------------------ tiles
function tile(label, value, unit, sub, sev, extra) {
  return `<div class="tile ${extra || ""}"><div class="k">${label}</div><div class="v">${value}${unit ? `<small>${unit}</small>` : ""}</div><div class="s">${sev ? icon(sev) : ""}<span>${sub || ""}</span></div></div>`;
}
function meter(ratio, sev) { return `<div class="meter"><i class="${sev || ""}" style="width:${Math.max(0, Math.min(100, ratio * 100)).toFixed(1)}%"></i></div>`; }

// ------------------------------------------------------------------ simulation
function scheduleSim() { clearTimeout(D.simTimer); D.simTimer = setTimeout(runSim, 350); }
async function runSim() {
  if (D.simRunning) { D.simPending = true; return; }
  D.simRunning = true; $("sim-status").textContent = "running…"; $("sim-run").disabled = true;
  try {
    const r = await api("/api/sim/run", { params: D.params, scenario: D.scenario });
    D.sim = r.result; D.safety = r.safety; drawSafety(r.safety, "sim"); drawSim();
    $("sim-status").textContent = `last run ${fmt(r.time, 2)} s`;
    document.body.dataset.simCount = String((Number(document.body.dataset.simCount) || 0) + 1);
  } catch (e) { $("sim-status").textContent = "error"; toast("Simulation: " + e.message, true); }
  D.simRunning = false; $("sim-run").disabled = false;
  if (D.simPending) { D.simPending = false; runSim(); }
}
function drawSim() {
  const r = D.sim; if (!r) return;
  const s = D.scenario;
  const unstable = r.supp_db < 0 || r.clip_frac > 0.01;
  const sevB = unstable ? "danger" : r.supp_db < 6 ? "warning" : "good";
  const shat = r.state === 3 ? [D.meta.fail_names[r.fail_reason] || "Failed", "danger"] : ["Valid", "good"];
  const k = [];
  k.push(tile("Suppression", fmt(r.supp_db, 1), "dB", unstable ? "ANC AMPLIFIES the noise" : `${fmt(s.tone_hz, 0)} Hz · last 1 s`, sevB, "big"));
  k.push(tile("Error microphone level", fmt(r.mic_db, 1), "dBFS", `without ANC: ${fmt(r.d_db, 1)} dBFS`));
  k.push(tile("Tone-only suppression", fmt(r.tone_supp_db, 1), "dB", `broadband ${r.bb_change_db >= 0 ? "+" : ""}${fmt(r.bb_change_db, 1)} dB`, r.bb_change_db > 6 ? "warning" : null));
  k.push(tile("Worst moment at start", (r.peak_gain_db >= 0 ? "+" : "") + fmt(r.peak_gain_db, 1), "dB", r.peak_gain_db > 3 ? "noise rises temporarily" : "noise does not rise", r.peak_gain_db > 3 ? "warning" : "good"));
  k.push(tile("Convergence time", r.t_conv === null ? "–" : fmt(r.t_conv, 2), r.t_conv === null ? "" : "s", r.t_conv === null ? "did not reach −10 dB" : "until it stays below −10 dB"));
  k.push(tile("Ŝ status", shat[0], "", `peak tap ${r.peak_tap} · ${fmt(r.peak_tap / 48, 2)} ms · ‖Ŝ‖² ${fmt(r.s_energy, 2)}`, shat[1]));
  k.push(tile("Clipping", fmt(100 * r.clip_frac, 1) + "%", "", `output peak ${fmt(r.spk_peak, 2)} / limit ${fmt(r.anc_output_limit, 2)}`, r.clip_frac > 0.01 ? "danger" : "good"));
  k.push(tile("Filter norm ‖W‖²", fmt(r.w_norm2, 3), "", `largest |W| ${fmt(r.w_maxabs, 3)} / clamp ${fmt(r.anc_coeff_clamp, 2)}`, r.w_maxabs >= 0.98 * r.anc_coeff_clamp ? "danger" : null));
  $("sim-tiles").innerHTML = k.join("");

  const db = a => a.map(v => v > 0 ? 20 * Math.log10(v) : null);
  const tw = r.warmup_samples / 48000;
  lineChart($("g-time"), {
    series: [{ name: "Noise without ANC (d)", color: "--series-2", x: r.tr_t, y: db(r.tr_d) }, { name: "Microphone (with ANC)", color: "--series-1", x: r.tr_t, y: db(r.tr_mic) }],
    xUnit: "s", yUnit: "dBFS", yMin: -80, legend: $("lg-time"),
    marks: [{ x: tw, label: "calibration" }, { x: r.t_anc, label: "ANC" }],
  });
  if (r.psd_f) lineChart($("g-spec"), {
    series: [{ name: "Noise without ANC (d)", color: "--series-2", x: r.psd_f, y: r.psd_d }, { name: "Microphone (with ANC)", color: "--series-1", x: r.psd_f, y: r.psd_mic }],
    xUnit: "Hz", yUnit: "dB", xLog: true, yMin: -110, legend: $("lg-spec"), xFormat: v => fmt(v, 0),
  });
  if (r.s_hat) lineChart($("g-shat"), { series: [{ name: "Ŝ", color: "--series-1", x: r.s_hat.map((_, i) => i), y: r.s_hat }], xUnit: "taps", xFormat: v => fmt(v, 0) });
  if (r.w) lineChart($("g-w"), { series: [{ name: "W", color: "--series-1", x: r.w.map((_, i) => i), y: r.w }], xUnit: "taps", xFormat: v => fmt(v, 0), dots: r.w.length <= 64 });
}
async function runSweep() {
  $("sim-sweep").disabled = true; $("sim-status").textContent = "frequency sweep…";
  try {
    const r = await api("/api/sim/sweep", { params: D.params, scenario: D.scenario });
    D.sweep = r.points; $("sweep-card").hidden = false; drawSweep();
    $("sim-status").textContent = `sweep ${fmt(r.time, 1)} s`;
  } catch (e) { toast("Sweep: " + e.message, true); }
  $("sim-sweep").disabled = false;
}
function drawSweep() {
  const n = D.sweep; if (!n) return;
  lineChart($("g-sweep"), {
    series: [{ name: "Suppression", color: "--series-1", x: n.map(p => p.f), y: n.map(p => p.supp_db) }],
    xUnit: "Hz", yUnit: "dB", xLog: true, dots: true, yFloor: 0, xFormat: v => fmt(v, 0), hlines: [{ y: 0, label: "0 dB: no effect" }],
  });
  $("sweep-table").innerHTML = `<table class="data"><tr><th>Frequency (Hz)</th>${n.map(p => `<td>${p.f}</td>`).join("")}</tr><tr><th>Suppression (dB)</th>${n.map(p => `<td>${fmt(p.supp_db, 1)}</td>`).join("")}</tr><tr><th>Worst moment (dB)</th>${n.map(p => `<td>${p.peak_gain_db >= 0 ? "+" : ""}${fmt(p.peak_gain_db, 1)}</td>`).join("")}</tr></table>`;
}

// ------------------------------------------------------------------ presets
async function listPresets() {
  try {
    const r = await api("/api/presets"); const sel = $("preset-list");
    sel.innerHTML = `<option value="">Saved presets…</option>` + r.files.map(d => `<option>${d}</option>`).join("");
  } catch (e) { /* empty */ }
}
async function savePreset() {
  const name = $("preset-name").value.trim(); if (!name) { toast("Enter a preset name first", true); return; }
  try { const r = await api("/api/presets/save", { name, params: D.params, scenario: D.scenario, selftest: D.selftest }); toast(`Saved: ${r.name}.json`); listPresets(); }
  catch (e) { toast("Save: " + e.message, true); }
}
async function loadPreset() {
  const name = $("preset-list").value; if (!name) { toast("Select a preset from the list", true); return; }
  try {
    const r = await api("/api/presets/load?name=" + encodeURIComponent(name));
    Object.assign(D.params, r.data.params || {}); Object.assign(D.scenario, r.data.scenario || {}); Object.assign(D.selftest, r.data.selftest || {});
    showAll(); updateSafety(); $("preset-name").value = name;
    if (D.mode === "sim") { scheduleSim(); toast(`Loaded: ${name}`); }
    else toast(`Loaded: ${name}. Press "Send all" to apply it to the board.`);
  } catch (e) { toast("Load: " + e.message, true); }
}
function resetAll() {
  D.params = Object.assign({}, D.meta.defaults.params); D.scenario = Object.assign({}, D.meta.defaults.scenario); D.selftest = Object.assign({}, D.meta.defaults.selftest);
  showAll(); updateSafety();
  if (D.mode === "sim") scheduleSim(); else toast('Defaults loaded. Press "Send all" to apply them to the board.');
}

// ------------------------------------------------------------------ hardware
async function loadPorts() {
  try {
    const r = await api("/api/hw/ports"); const sel = $("port-list"), previous = sel.value;
    sel.innerHTML = r.ports.length ? r.ports.map(p => `<option value="${p.port}">${p.port}${p.stlink ? " — ST-Link" : ""}${p.desc && !p.stlink ? " — " + p.desc : ""}</option>`).join("") : `<option value="">(no serial port found)</option>`;
    const manual = new URLSearchParams(location.search).get("port");     // ?port=/dev/pts/N : fake board
    if (manual) { const o = document.createElement("option"); o.value = manual; o.textContent = manual + " — manual"; sel.prepend(o); sel.value = manual; }
    else if (previous) sel.value = previous;
  } catch (e) { /* empty */ }
}
async function connect() {
  const port = $("port-list").value; if (!port) { toast("Select a serial port", true); return; }
  $("connect").disabled = true;
  try {
    const r = await api("/api/hw/connect", { port });
    D.board.connected = true; D.board.param = r.param; boardToUi(r.param);
    $("board-version").textContent = r.version.replace(/^VER /, ""); toast("Connected. Nothing was started or changed on the board.");
  } catch (e) { toast("Connection: " + e.message, true); }
  $("connect").disabled = false; updateBoardUi();
}
async function disconnect() { try { await api("/api/hw/disconnect", {}); } catch (e) { /* empty */ } D.board.connected = false; updateBoardUi(); }
function boardToUi(param) {
  // the UI takes over the values of the board: the panel reads first and does NOT change the board
  for (const name in param) { const s = D.rows[name]; if (!s) continue; store(s.kind)[name] = param[name].staged; showRow(name, param[name].staged); showOnboard(name, param[name]); }
  updateSafety();
}
function showOnboard(name, kp) {
  const s = D.rows[name]; if (!s || s.kind === "scenario") return;
  s.onboard.hidden = false;
  const pending = Math.abs(kp.staged - kp.active) > 1e-9 * Math.max(1, Math.abs(kp.staged));
  s.onboard.className = "onboard" + (pending ? " pending" : "");
  s.onboard.textContent = `on board: ${numText(kp.staged, s.p)}` + (pending ? ` (active: ${numText(kp.active, s.p)} — applies on start)` : " ✓ read back");
}
async function sendToBoard(name, v) {
  if (!D.board.connected) { updateSafety(); return; }
  try {
    const r = await api("/api/hw/set", { name, value: v });
    D.board.param[name] = Object.assign(D.board.param[name] || {}, { staged: r.staged, active: r.active });
    showOnboard(name, D.board.param[name]);
    const s = D.rows[name]; store(s.kind)[name] = r.staged; showRow(name, r.staged);
  } catch (e) { toast(`${name}: ${e.message}`, true); }
  updateSafety();
}
async function sendAll() {
  if (!D.board.connected) return;
  try {
    const r = await api("/api/hw/set_all", { params: Object.assign({}, D.params, D.selftest) });
    for (const name in r.result) { D.board.param[name] = Object.assign(D.board.param[name] || {}, r.result[name]); showOnboard(name, D.board.param[name]); }
    const h = Object.keys(r.errors || {});
    toast(h.length ? `Some parameters were rejected: ${h.join(", ")}` : `All parameters sent and read back (${Object.keys(r.result).length})`, h.length > 0);
  } catch (e) { toast("Send: " + e.message, true); }
}
async function command(k, success) {
  try { const r = await api("/api/hw/command", { command: k }); if (success) toast(success); return r; }
  catch (e) { toast(`${k}: ${e.message}`, true); return null; }
}
async function emergencyMute() {
  if (D.mode !== "board") return;
  $("emergency").disabled = true;
  try { await api("/api/hw/mute", {}); toast("Output muted (emergency mute sent)."); }
  catch (e) { toast("EMERGENCY MUTE COULD NOT BE SENT: " + e.message + " — cut the power of the loudspeaker!", true); }
  $("emergency").disabled = false; $("ack-output").checked = false; updateBoardUi();
}
async function dump(kind, canvas) {
  try {
    const r = await api("/api/hw/dump", { kind }); const k = r.coeffs;
    lineChart($(canvas), { series: [{ name: kind === "S" ? "Ŝ" : "W", color: "--series-1", x: k.map((_, i) => i), y: k }], xUnit: "taps", xFormat: v => fmt(v, 0), dots: k.length <= 64 });
  } catch (e) { toast("Read: " + e.message, true); }
}
function updateBoardUi() {
  const b = D.board.connected, d = D.board.last || {};
  $("connect").hidden = b; $("disconnect").hidden = !b; $("port-list").disabled = b; $("port-refresh").disabled = b;
  for (const id of ["output-off", "stop", "selftest", "send-all", "dump-s", "dump-w"]) $(id).disabled = !b;
  $("output-on").disabled = !b || !$("ack-output").checked || d.out === 1;
  $("start").disabled = !b || d.out !== 1;
  $("emergency").disabled = !b;
  const bd = $("output-badge");
  if (!b) { bd.className = "badge neutral"; bd.textContent = "NOT CONNECTED"; }
  else if (d.out === 1) { bd.className = "badge on"; bd.textContent = "● OUTPUT ON"; }
  else { bd.className = "badge neutral"; bd.textContent = "○ OUTPUT OFF"; }
  if (!b) { $("board-version").textContent = ""; $("board-tiles").innerHTML = tile("State", "Not connected", "", "Select a serial port and connect"); }
}
async function pollBoard() {
  if (D.mode !== "board" || !D.board.connected) return;
  try {
    const r = await api("/api/hw/status");
    if (!r.connected) { D.board.connected = false; updateBoardUi(); toast("Connection to the board lost", true); return; }
    D.board.last = r.last || {}; D.board.history = r.history || []; D.board.safety = r.safety; D.board.age = r.telemetry_age;
    for (const name in (r.param || {})) { D.board.param[name] = r.param[name]; }
    drawBoard(r);
  } catch (e) { /* transient */ }
}
function drawBoard(r) {
  const d = D.board.last, M = D.meta, k = [];
  const stale = D.board.age === null || D.board.age > 1.5;
  const stateName = M.state_names[d.st] || "?";
  k.push(tile("State", stateName, "", stale ? "no telemetry!" : (d.st === 3 && d.fr ? M.fail_names[d.fr] || "" : (d.src === 1 ? "virtual loop test" : (d.arm ? "real microphone" : "engine stopped"))), stale ? "danger" : (d.st === 3 ? "danger" : null)));
  const micRatio = (Math.max(-90, Math.min(0, d.mic)) + 90) / 90;
  k.push(`<div class="tile"><div class="k">Error microphone level</div><div class="v">${fmt(d.mic, 1)}<small>dBFS</small></div>${meter(micRatio, d.iclip > 0 ? "danger" : "")}<div class="s"><span>raw peak ${fmt(d.pk, 3)}</span></div></div>`);
  const running = d.st === 2;
  k.push(tile("Suppression", running ? fmt(d.supp, 1) : "–", running ? "dB" : "", running ? (d.src === 1 && d.stref !== undefined ? `reference window: ${typeof d.stref === "number" ? fmt(d.stref, 2) + " dB" : "waiting"}` : "estimate: x̂ power / e power") : "ANC is not running", running ? (d.supp < 0 ? "danger" : d.supp < 6 ? "warning" : "good") : null, "big"));
  const sv = d.sv || 0, svSev = { 0: null, 1: "info", 2: "good", 3: "danger", 4: "danger" }[sv];
  k.push(tile("Ŝ status", M.shat_names[sv], "", sv >= 2 ? `peak tap ${d.sp} · ${fmt(d.sp / 47.743, 2)} ms · ‖Ŝ‖² ${fmt(d.se, 3)}` : "not calibrated yet", svSev));
  const clip = (d.iclip || 0) + (d.oclip || 0);
  k.push(tile("Clipping", clip > 0 ? "YES" : "None", "", `input ${d.iclip || 0} · output ${d.oclip || 0} samples · output peak ${fmt(d.opk, 3)} / ${fmt(d.olim, 3)}`, clip > 0 ? "warning" : "good"));
  const cpu = d.cpu || 0, cpuSev = cpu > 95 ? "danger" : cpu > 80 ? "warning" : "";
  k.push(`<div class="tile"><div class="k">CPU load</div><div class="v">${fmt(cpu, 0)}%</div>${meter(cpu / 100, cpuSev)}<div class="s"><span>block ${fmt((d.cyc || 0) / 550, 0)} µs / 670 µs · maximum ${fmt(d.cpu_max, 0)}%</span></div></div>`);
  const lost = (d.drop || 0) + (d.ur || 0);
  k.push(tile("Lost blocks", lost, "", `dropped ${d.drop || 0} · underrun ${d.ur || 0} · FIFO ${Array.isArray(d.ff) ? d.ff[0] : "?"}`, lost > 0 ? "danger" : "good"));
  k.push(tile("Filter norm ‖W‖²", fmt(d.w2, 3), "", `largest |W| ${fmt(d.wm, 3)}`));
  $("board-tiles").innerHTML = k.join("");
  if (r.safety) drawSafety(r.safety, "board");
  const g = D.board.history, t = g.map(x => x._t), clean = a => a.map(v => (v === null || v === undefined || v <= -199) ? null : v);
  lineChart($("g-live"), {
    series: [{ name: "Microphone", color: "--series-1", x: t, y: clean(g.map(x => x.mic)) }, { name: "Disturbance estimate (x̂)", color: "--series-2", x: t, y: clean(g.map(x => x.dist)) }, { name: "Error (e)", color: "--series-3", x: t, y: clean(g.map(x => x.err)) }],
    xUnit: "s", yUnit: "dBFS", yMin: -100, legend: $("lg-live"), empty: "Waiting for telemetry",
  });
  const lg = $("log"), atEnd = lg.scrollTop + lg.clientHeight >= lg.scrollHeight - 8;
  lg.textContent = (r.log || []).map(x => `${String(x.t.toFixed(1)).padStart(7)}  ${x.m}`).join("\n");
  if (atEnd) lg.scrollTop = lg.scrollHeight;
  for (const name in D.board.param) showOnboard(name, D.board.param[name]);
  updateBoardUi();
}

// ------------------------------------------------------------------ mode
function selectMode(m) {
  D.mode = m;
  $("mode-sim").classList.toggle("selected", m === "sim"); $("mode-board").classList.toggle("selected", m === "board");
  $("mode-sim").setAttribute("aria-selected", m === "sim"); $("mode-board").setAttribute("aria-selected", m === "board");
  $("panel-sim").hidden = m !== "sim"; $("panel-board").hidden = m !== "board";
  $("group-scenario").hidden = m !== "sim"; $("group-selftest").hidden = m !== "board";
  $("emergency").hidden = m !== "board"; $("output-badge").hidden = m !== "board";
  for (const name in D.rows) if (m === "sim") D.rows[name].onboard.hidden = true;
  document.body.dataset.mode = m;
  if (m === "board") { loadPorts(); updateBoardUi(); } else if (D.sim) drawSim();
  updateSafety();
}

// ------------------------------------------------------------------ start-up
async function init() {
  D.meta = await api("/api/meta");
  D.params = Object.assign({}, D.meta.defaults.params); D.scenario = Object.assign({}, D.meta.defaults.scenario); D.selftest = Object.assign({}, D.meta.defaults.selftest);
  buildGroups();
  $("mode-sim").onclick = () => selectMode("sim"); $("mode-board").onclick = () => selectMode("board");
  $("sim-run").onclick = runSim; $("sim-sweep").onclick = runSweep;
  $("preset-save").onclick = savePreset; $("preset-load").onclick = loadPreset; $("all-defaults").onclick = resetAll;
  $("port-refresh").onclick = loadPorts; $("connect").onclick = connect; $("disconnect").onclick = disconnect;
  $("ack-output").onchange = updateBoardUi;
  $("output-on").onclick = async () => { await command("OUT 1", "Output is ON. Pressing Start plays the calibration noise."); $("ack-output").checked = false; };
  $("output-off").onclick = () => command("OUT 0", "Output switched off.");
  $("start").onclick = () => command("START", "Started: warm-up → calibration → ANC");
  $("stop").onclick = () => command("STOP", "Stopped.");
  $("selftest").onclick = () => command("SELFTEST", "Virtual loop test started (no sound from the loudspeaker).");
  $("send-all").onclick = sendAll;
  $("dump-s").onclick = () => dump("S", "g-bshat"); $("dump-w").onclick = () => dump("W", "g-bw");
  $("emergency").onclick = emergencyMute;
  document.addEventListener("keydown", e => { if (e.key === "Escape" && D.mode === "board" && D.board.connected) emergencyMute(); });
  window.addEventListener("resize", () => { if (D.mode === "sim") { drawSim(); drawSweep(); } });
  window.matchMedia("(prefers-color-scheme: dark)").addEventListener("change", () => { drawSim(); drawSweep(); });
  const measureTop = () => document.documentElement.style.setProperty("--top-h", document.querySelector(".top").offsetHeight + "px");
  measureTop(); window.addEventListener("resize", measureTop);
  listPresets();
  selectMode(new URLSearchParams(location.search).get("mode") === "board" ? "board" : "sim");
  setInterval(pollBoard, 300);
  if (D.mode === "sim") runSim();
  document.body.dataset.ready = "1";
}
init().catch(e => toast("The panel could not start: " + e.message, true));
