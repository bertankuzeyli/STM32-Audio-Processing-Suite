/* chart.js - dependency-free line chart (canvas).
 * Rules: 2 px lines, thin solid grid, one y axis, a legend (HTML) for >= 2 series,
 * text always in ink colours, a vertical cursor + value box on hover. */
"use strict";

function cssColor(name) { return getComputedStyle(document.documentElement).getPropertyValue(name).trim(); }

function niceTicks(min, max, target) {
  const span = max - min || 1, rawStep = span / Math.max(1, target), mag = Math.pow(10, Math.floor(Math.log10(rawStep)));
  const k = rawStep / mag, step = (k < 1.5 ? 1 : k < 3 ? 2 : k < 7 ? 5 : 10) * mag, out = [];
  for (let v = Math.ceil(min / step - 1e-9) * step; v <= max + step * 1e-6; v += step) out.push(Math.abs(v) < step * 1e-9 ? 0 : v);
  return out;
}

function fmt(v, digits) {
  if (v === null || v === undefined || !isFinite(v)) return "–";
  return Number(v).toLocaleString("en-US", { maximumFractionDigits: digits === undefined ? 2 : digits, minimumFractionDigits: 0 });
}

/**
 * lineChart(canvas, opt)
 * opt = { series: [{name, color (css variable), x: [], y: []}], xUnit, yUnit, xLog, yMin, yMax,
 *          marks: [{x, label}], hlines: [{y, label}], dots: bool, xFormat: fn, legend: element }
 */
function lineChart(canvas, opt) {
  // The logical height is read once: canvas.height (pixels) is changed below, so reading
  // the attribute again on every draw would make the canvas grow.
  if (!canvas.dataset.y) canvas.dataset.y = canvas.getAttribute("height") || "220";
  const dpr = window.devicePixelRatio || 1, W = canvas.clientWidth || 600, H = Number(canvas.dataset.y);
  canvas.width = Math.round(W * dpr); canvas.height = Math.round(H * dpr); canvas.style.height = H + "px";
  const c = canvas.getContext("2d"); c.setTransform(dpr, 0, 0, dpr, 0, 0); c.clearRect(0, 0, W, H);
  const ink2 = cssColor("--ink-2"), muted = cssColor("--muted"), grid = cssColor("--grid"), axis = cssColor("--axis"), surface = cssColor("--surface");
  const series = (opt.series || []).filter(s => s.x && s.x.length);
  const M = { left: 46, right: 14, top: 10, bottom: 30 };
  const pg = W - M.left - M.right, py = H - M.top - M.bottom;
  c.font = "11px system-ui, sans-serif";

  if (!series.length) {
    c.fillStyle = muted; c.textAlign = "center"; c.fillText(opt.empty || "No data", W / 2, H / 2);
    canvas._g = null; return;
  }
  let xmin = Infinity, xmax = -Infinity, ymin = Infinity, ymax = -Infinity;
  for (const s of series) for (let i = 0; i < s.x.length; i++) {
    const x = s.x[i], y = s.y[i];
    if (x === null || y === null || !isFinite(x) || !isFinite(y)) continue;
    if (opt.xLog && x <= 0) continue;
    if (x < xmin) xmin = x; if (x > xmax) xmax = x; if (y < ymin) ymin = y; if (y > ymax) ymax = y;
  }
  if (opt.yMin !== undefined) ymin = Math.max(ymin, opt.yMin);
  if (opt.yFloor !== undefined) ymin = Math.min(ymin, opt.yFloor);
  if (opt.yCeil !== undefined) ymax = Math.max(ymax, opt.yCeil);
  if (opt.yMax !== undefined) ymax = Math.min(ymax, opt.yMax);
  if (!(ymax > ymin)) { ymax = ymin + 1; ymin -= 1; }
  const pad = (ymax - ymin) * 0.06; ymin -= pad; ymax += pad;
  if (!(xmax > xmin)) xmax = xmin + 1;
  const lx = v => opt.xLog ? Math.log10(v) : v;
  const X = v => M.left + (lx(v) - lx(xmin)) / (lx(xmax) - lx(xmin)) * pg;
  const Yp = v => M.top + (1 - (Math.min(ymax, Math.max(ymin, v)) - ymin) / (ymax - ymin)) * py;

  // --- grid + y axis ---
  c.lineWidth = 1; c.textBaseline = "middle"; c.textAlign = "right";
  for (const v of niceTicks(ymin, ymax, 5)) {
    const y = Math.round(Yp(v)) + 0.5;
    c.strokeStyle = grid; c.beginPath(); c.moveTo(M.left, y); c.lineTo(W - M.right, y); c.stroke();
    c.fillStyle = muted; c.fillText(fmt(v, ymax - ymin < 0.2 ? 3 : 2), M.left - 6, y);
  }
  // --- x axis ---
  c.textBaseline = "top"; c.textAlign = "center";
  let xt;
  if (opt.xLog) {
    xt = [];
    for (let d = Math.floor(Math.log10(xmin)); d <= Math.ceil(Math.log10(xmax)); d++) for (const m of [1, 2, 5]) { const v = m * Math.pow(10, d); if (v >= xmin && v <= xmax) xt.push(v); }
  } else xt = niceTicks(xmin, xmax, Math.max(3, Math.floor(pg / 80)));
  for (const v of xt) {
    const x = Math.round(X(v)) + 0.5;
    c.strokeStyle = grid; c.beginPath(); c.moveTo(x, M.top); c.lineTo(x, M.top + py); c.stroke();
    c.fillStyle = muted; c.fillText(opt.xFormat ? opt.xFormat(v) : fmt(v, 2), x, M.top + py + 6);
  }
  c.strokeStyle = axis; c.beginPath(); c.moveTo(M.left, M.top + py + 0.5); c.lineTo(W - M.right, M.top + py + 0.5); c.stroke();
  if (opt.xUnit) { c.fillStyle = muted; c.textAlign = "right"; c.fillText(opt.xUnit, W - M.right, M.top + py + 18); }

  // --- vertical marks (phase boundaries) ---
  for (const m of (opt.marks || [])) {
    if (m.x < xmin || m.x > xmax) continue;
    const x = Math.round(X(m.x)) + 0.5;
    c.strokeStyle = axis; c.beginPath(); c.moveTo(x, M.top); c.lineTo(x, M.top + py); c.stroke();
    c.fillStyle = ink2; c.textAlign = "left"; c.textBaseline = "top"; c.fillText(m.label, x + 4, M.top + 1);
  }
  for (const m of (opt.hlines || [])) {
    if (m.y < ymin || m.y > ymax) continue;
    const y = Math.round(Yp(m.y)) + 0.5;
    c.strokeStyle = axis; c.beginPath(); c.moveTo(M.left, y); c.lineTo(W - M.right, y); c.stroke();
    c.fillStyle = ink2; c.textAlign = "right"; c.textBaseline = "bottom"; c.fillText(m.label, W - M.right - 2, y - 2);
  }

  // --- series ---
  c.save(); c.beginPath(); c.rect(M.left, M.top, pg, py); c.clip();
  for (const s of series) {
    const color = cssColor(s.color);
    c.strokeStyle = color; c.lineWidth = 2; c.lineJoin = "round"; c.lineCap = "round"; c.beginPath();
    let pen = false;
    for (let i = 0; i < s.x.length; i++) {
      const x = s.x[i], y = s.y[i];
      if (x === null || y === null || !isFinite(x) || !isFinite(y) || (opt.xLog && x <= 0)) { pen = false; continue; }
      if (pen) c.lineTo(X(x), Yp(y)); else { c.moveTo(X(x), Yp(y)); pen = true; }
    }
    c.stroke();
    if (opt.dots) for (let i = 0; i < s.x.length; i++) {
      if (s.y[i] === null || !isFinite(s.y[i])) continue;
      c.fillStyle = surface; c.beginPath(); c.arc(X(s.x[i]), Yp(s.y[i]), 6, 0, 6.2832); c.fill();
      c.fillStyle = color; c.beginPath(); c.arc(X(s.x[i]), Yp(s.y[i]), 4, 0, 6.2832); c.fill();
    }
  }
  c.restore();

  // --- legend (>= 2 series) ---
  if (opt.legend) {
    opt.legend.innerHTML = series.length >= 2
      ? series.map(s => `<span><i style="border-color:${cssColor(s.color)}"></i>${s.name}</span>`).join("") : "";
  }
  canvas._g = { opt, series, X, Yp, M, pg, py, W, H, xmin, xmax };
  canvas._snap = null;   // redrawn: the old cursor snapshot is invalid
  if (!canvas._hooked) { canvas._hooked = true; chartHover(canvas); }
}

function chartHover(canvas) {
  const tooltip = document.getElementById("tooltip");
  canvas.addEventListener("mousemove", ev => {
    const g = canvas._g; if (!g) return;
    const r = canvas.getBoundingClientRect(), mx = ev.clientX - r.left;
    if (mx < g.M.left || mx > g.W - g.M.right) { leave(); return; }
    // x closest to the cursor (first series)
    const s0 = g.series[0]; let best = -1, bestDist = Infinity;
    for (let i = 0; i < s0.x.length; i++) {
      if (s0.x[i] === null || !isFinite(s0.x[i]) || (g.opt.xLog && s0.x[i] <= 0)) continue;
      const d = Math.abs(g.X(s0.x[i]) - mx); if (d < bestDist) { bestDist = d; best = i; }
    }
    if (best < 0) return;
    const xv = s0.x[best];
    const c = canvas.getContext("2d");
    if (canvas._snap) c.putImageData(canvas._snap, 0, 0); else canvas._snap = c.getImageData(0, 0, canvas.width, canvas.height);
    const px = Math.round(g.X(xv)) + 0.5;
    c.strokeStyle = cssColor("--ink-2"); c.lineWidth = 1; c.beginPath(); c.moveTo(px, g.M.top); c.lineTo(px, g.M.top + g.py); c.stroke();
    let html = `<div><b>${g.opt.xFormat ? g.opt.xFormat(xv) : fmt(xv, 3)}${g.opt.xUnit ? " " + g.opt.xUnit : ""}</b></div>`;
    for (const s of g.series) {
      // point closest to the same x
      let j = best; if (s !== s0) { let u = Infinity; for (let i = 0; i < s.x.length; i++) { const d = Math.abs(s.x[i] - xv); if (d < u) { u = d; j = i; } } }
      const yv = s.y[j]; if (yv === null || !isFinite(yv)) continue;
      const color = cssColor(s.color);
      c.fillStyle = cssColor("--surface"); c.beginPath(); c.arc(g.X(s.x[j]), g.Yp(yv), 6, 0, 6.2832); c.fill();
      c.fillStyle = color; c.beginPath(); c.arc(g.X(s.x[j]), g.Yp(yv), 4, 0, 6.2832); c.fill();
      html += `<div><i style="background:${color}"></i>${s.name}: <b>${fmt(yv, 2)}</b>${g.opt.yUnit ? " " + g.opt.yUnit : ""}</div>`;
    }
    tooltip.innerHTML = html; tooltip.hidden = false;
    const iw = tooltip.offsetWidth, left = ev.clientX + 14 + iw > window.innerWidth ? ev.clientX - iw - 14 : ev.clientX + 14;
    tooltip.style.left = left + "px"; tooltip.style.top = (ev.clientY + 12) + "px";
  });
  function leave() { if (canvas._snap) { canvas.getContext("2d").putImageData(canvas._snap, 0, 0); canvas._snap = null; } tooltip.hidden = true; }
  canvas.addEventListener("mouseleave", leave);
}
