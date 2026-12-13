const $ = id => document.getElementById(id);

// ---------- Pengaturan tersimpan ----------
const FIELDS = ['host', 'port', 'user', 'pass', 'topic', 'win', 'cmin', 'cmax', 'dvwarn', 'dvcrit', 'sb-url', 'sb-key', 'h-range'];
try { FIELDS.forEach(k => { const v = localStorage.getItem('ev_' + k); if (v !== null && $(k)) $(k).value = v; }); } catch (e) {}
function saveSettings() { try { FIELDS.forEach(k => { if ($(k)) localStorage.setItem('ev_' + k, $(k).value); }); } catch (e) {} }
if (!$('sb-url').value) $('sb-url').value = 'https://sekuvljqdhvkxnesicws.supabase.co';

// ---------- Tab ----------
document.querySelectorAll('.tab').forEach(btn => btn.onclick = () => {
  document.querySelectorAll('.tab').forEach(b => b.classList.toggle('active', b === btn));
  $('tab-live').hidden = btn.dataset.tab !== 'live';
  $('tab-hist').hidden = btn.dataset.tab !== 'hist';
  if (btn.dataset.tab === 'hist' && $('sb-key').value && !lastHistRows.length) loadHistory();
});

// ---------- Chart.js ----------
const css = getComputedStyle(document.documentElement);
Chart.defaults.color = css.getPropertyValue('--muted').trim();
Chart.defaults.borderColor = css.getPropertyValue('--border').trim();

function makeChart(id, sets) {
  const chart = new Chart($(id), {
    type: 'line',
    data: { labels: [], datasets: sets.map(s => ({
      label: s.label, data: [], borderColor: s.color, backgroundColor: s.color,
      yAxisID: s.axis || 'y', pointRadius: 0, borderWidth: 1.8, tension: 0.2, spanGaps: true })) },
    options: {
      animation: false, responsive: true, maintainAspectRatio: false,
      interaction: { mode: 'index', intersect: false },
      plugins: { legend: { labels: { boxWidth: 10 } } },
      scales: {
        x:  { ticks: { maxTicksLimit: 6 }, grid: { display: false } },
        y:  { position: 'left',  grace: '10%', afterFit: sc => { sc.width = 48; } },
        y1: { position: 'right', grace: '10%', afterFit: sc => { sc.width = 48; },
              display: sets.some(s => s.axis === 'y1'), grid: { drawOnChartArea: false } }
      }
    }
  });
  chart.keys = sets.map(s => s.key);
  return chart;
}
function fillChart(c, labels, rows) {
  c.data.labels = labels;
  c.keys.forEach((k, i) => { c.data.datasets[i].data = rows.map(r => r[k] ?? null); });
  c.update('none');
}

// ======================= TAB 1: LIVE =======================
const KEEP_SEC = 900;
const buf = [];
let client = null;
let lastCells = [];

const CARD_GROUPS = [
  {
    title: 'Penggerak & Inverter (Fardriver)', cls: 'grp-fd',
    items: [
      ['spd', 'Kecepatan', 1, 'km/h'], ['rpm', 'RPM', 0, ''], ['v', 'Tegangan Inverter', 1, 'V'],
      ['a', 'Arus Inverter', 1, 'A'], ['pwr', 'Daya', 0, 'W'], ['gear', 'Gear', null, ''],
      ['tm', 'Suhu Motor', 0, '°C'], ['tc', 'Suhu Controller', 0, '°C'],
    ],
  },
  {
    title: 'Baterai & Suhu (JK BMS / DS18B20)', cls: 'grp-bms',
    items: [
      ['bms_v', 'Tegangan JK BMS', 1, 'V'], ['bms_a', 'Arus JK BMS', 2, 'A'], ['bms_soc', 'SOC JK BMS', 0, '%'],
      ['bms_rem_str', 'Sisa Kapasitas', null, 'Ah'], ['bms_bal_a', 'Arus Balance', 3, 'A'],
      ['bms_tm', 'Suhu Mosfet BMS', 1, '°C'], ['bms_t1', 'Suhu BMS T1', 1, '°C'],
      ['bms_t2', 'Suhu BMS T2', 1, '°C'], ['ds_t', 'Suhu DS18B20', 1, '°C'],
      ['bms_sw', 'Saklar BMS (Chg / Dsg / Bal)', null, '', true],
    ],
  },
  {
    title: 'GPS & Navigasi (GY-NEO6MV2)', cls: 'grp-gps',
    items: [
      ['gps_spd', 'Kecepatan GPS', 1, 'km/h'], ['gps_sats', 'Satelit GPS', 0, 'sat'],
      ['gps_alt', 'Altitude GPS', 1, 'm'],
      ['lat', 'Latitude GPS', 6, '°', true], ['lon', 'Longitude GPS', 6, '°', true],
    ],
  },
  {
    title: 'Orientasi & IMU (Gyro SEN0386)', cls: 'grp-imu',
    items: [
      ['roll', 'Gyro Roll', 1, '°'], ['pitch', 'Gyro Pitch', 1, '°'], ['yaw', 'Gyro Yaw', 1, '°'],
      ['imu_t', 'Suhu Gyro', 1, '°C'],
      ['acc_xyz', 'Akselerasi (X / Y / Z)', null, 'm/s²', true],
      ['gyro_xyz', 'Gyroscope (X / Y / Z)', null, '°/s', true],
    ],
  },
];
const CARDS = CARD_GROUPS.flatMap(g => g.items);
$('cards').innerHTML = CARD_GROUPS.map(g => `
  <div class="card-group">
    <div class="card-group-title">${g.title}</div>
    <div class="cards">${g.items.map(([id, k, , , wide]) =>
      `<div class="card ${g.cls}${wide ? ' wide' : ''}"><div class="k">${k}</div><div class="v" id="c-${id}">-</div></div>`
    ).join('')}</div>
  </div>`).join('');

function setCard(id, val, digits, unit) {
  const el = $('c-' + id);
  const html = (val === null || val === undefined) ? '-'
    : (digits === null ? val : val.toFixed(digits)) + (unit ? `<span class="u"> ${unit}</span>` : '');
  if (el.dataset.h !== html) { el.innerHTML = html; el.dataset.h = html; }
}
function pill(id, text, state) {
  const el = $(id);
  el.textContent = text;
  el.className = 'pill' + (state === true ? ' on' : state === false ? ' off' : '');
}

const charts = [
  makeChart('ch1', [{ key: 'spd', label: 'Kecepatan (km/h)', color: '#2563eb' },
                    { key: 'rpm', label: 'RPM', color: '#f59e0b', axis: 'y1' }]),
  makeChart('ch2', [{ key: 'v', label: 'Inverter V', color: '#16a34a' },
                    { key: 'bms_v', label: 'Baterai V (JK)', color: '#10b981' },
                    { key: 'a', label: 'Inverter A', color: '#dc2626', axis: 'y1' },
                    { key: 'bms_a', label: 'Baterai A (JK)', color: '#f43f5e', axis: 'y1' }]),
  makeChart('ch3', [{ key: 'tm', label: 'Motor', color: '#ea580c' },
                    { key: 'tc', label: 'Controller', color: '#a855f7' },
                    { key: 'bms_tm', label: 'Mosfet BMS', color: '#8b5cf6' },
                    { key: 'bms_t1', label: 'BMS T1', color: '#f97316' },
                    { key: 'bms_t2', label: 'BMS T2', color: '#0ea5e9' },
                    { key: 'ds_t', label: 'DS18B20', color: '#64748b' },
                    { key: 'imu_t', label: 'Gyro SEN0386', color: '#14b8a6' }]),
  makeChart('ch4', [{ key: 'roll', label: 'Roll (°)', color: '#2563eb' },
                    { key: 'pitch', label: 'Pitch (°)', color: '#16a34a' },
                    { key: 'yaw', label: 'Yaw (°)', color: '#f59e0b', axis: 'y1' }]),
  makeChart('ch5', [{ key: 'ax', label: 'Acc X', color: '#dc2626' },
                    { key: 'ay', label: 'Acc Y', color: '#16a34a' },
                    { key: 'az', label: 'Acc Z', color: '#2563eb' }]),
];

let chartDirty = false;
let lastChartDraw = 0;
let lastMsgMs = 0;
let emaDt = 0;

function renderCharts() {
  lastChartDraw = performance.now();
  chartDirty = false;
  const from = Date.now() - (+$('win').value) * 1000;
  let view = buf.filter(r => r.ms >= from);
  const step = Math.ceil(view.length / 300);
  if (step > 1) view = view.filter((r, i) => i % step === 0);
  const labels = view.map(r => r.t);
  charts.forEach(c => fillChart(c, labels, view));
}

function scheduleCharts() {
  if (chartDirty) return;
  chartDirty = true;
  const delay = Math.max(0, 300 - (performance.now() - lastChartDraw));
  setTimeout(() => requestAnimationFrame(renderCharts), delay);
}

// 24 sel: hijau normal; kuning/merah jika di luar batas min/maks atau ΔV pack tinggi
function renderCells() {
  const box = $('cells'), sum = $('cell-summary');
  if (!lastCells.length) { box.innerHTML = ''; sum.textContent = 'Menunggu data sel...'; sum.style.color = ''; return; }

  const vmin = parseFloat($('cmin').value) || 3.0, vmax = parseFloat($('cmax').value) || 4.2;
  const warn = parseFloat($('dvwarn').value) || 50, crit = parseFloat($('dvcrit').value) || 100;
  const valid = lastCells.filter(mv => mv > 0);
  const lo = Math.min(...valid), hi = Math.max(...valid), delta = hi - lo;

  if (box.children.length !== lastCells.length) {
    box.innerHTML = lastCells.map((_, i) => `<div class="cell-box"><div class="idx">Sel ${i + 1}</div><div class="val"></div></div>`).join('');
  }
  lastCells.forEach((mv, i) => {
    const v = mv / 1000, el = box.children[i];
    let cls = 'cell-box';
    if (mv <= 0) cls += ' none';
    else if (v < vmin || v > vmax) cls += ' bad';
    else if ((mv === lo || mv === hi) && delta >= crit) cls += ' bad';
    else if ((mv === lo || mv === hi) && delta >= warn) cls += ' warn';
    el.className = cls;
    el.querySelector('.val').textContent = mv > 0 ? v.toFixed(3) + ' V' : '-';
  });
  sum.textContent = `Min ${(lo / 1000).toFixed(3)} V | Maks ${(hi / 1000).toFixed(3)} V | ΔV ${delta} mV`;
  sum.style.color = delta >= crit ? 'var(--bad)' : delta >= warn ? 'var(--warn)' : 'var(--ok)';
}

function onData(d) {
  const fd = !!d.fd, jk = !!d.jk, gps = !!d.gps, gpsFix = !!d.gps_fix, imu = !!d.imu, ds = !!d.ds;
  const x = (v, ok) => (ok && v !== undefined && v !== null) ? v : null;
  const now = new Date();
  const rec = {
    ms: now.getTime(), t: now.toLocaleTimeString('id-ID', { hour12: false }),
    spd: x(d.spd, fd), rpm: x(d.rpm, fd), v: x(d.v, fd), a: x(d.a, fd), pwr: x(d.pwr, fd),
    gear: x(d.gear, fd), tm: x(d.tm, fd), tc: x(d.tc, fd),
    bms_v: x(d.bms_v, jk), bms_a: x(d.bms_a, jk), bms_soc: x(d.bms_soc, jk),
    bms_rem: x(d.bms_rem, jk), bms_cap: x(d.bms_cap, jk), bms_bal_a: x(d.bms_bal_a, jk),
    bms_tm: x(d.bms_tm, jk), bms_t1: x(d.bms_t1, jk), bms_t2: x(d.bms_t2, jk),
    gps_spd: x(d.gps_spd, gpsFix), lat: x(d.lat, gpsFix), lon: x(d.lon, gpsFix),
    gps_alt: x(d.gps_alt, gpsFix), gps_sats: x(d.gps_sats, gps),
    roll: x(d.roll, imu), pitch: x(d.pitch, imu), yaw: x(d.yaw, imu),
    ax: x(d.ax, imu), ay: x(d.ay, imu), az: x(d.az, imu),
    gx: x(d.gx, imu), gy: x(d.gy, imu), gz: x(d.gz, imu),
    imu_t: x(d.imu_t, imu), ds_t: x(d.ds_t, ds),
  };
  rec.bms_rem_str = (jk && d.bms_rem != null)
    ? (d.bms_cap > 0 ? `${d.bms_rem.toFixed(1)} / ${d.bms_cap.toFixed(0)}` : d.bms_rem.toFixed(1))
    : null;
  rec.bms_sw = jk
    ? `Chg:${d.bms_chg ? 'ON' : 'OFF'} · Dsg:${d.bms_dsg ? 'ON' : 'OFF'} · Bal:${d.bms_bal ? 'ON' : 'OFF'}`
    : null;
  rec.acc_xyz = imu ? `${d.ax.toFixed(1)} / ${d.ay.toFixed(1)} / ${d.az.toFixed(1)}` : null;
  rec.gyro_xyz = imu ? `${d.gx.toFixed(0)} / ${d.gy.toFixed(0)} / ${d.gz.toFixed(0)}` : null;
  buf.push(rec);
  while (buf.length && buf[0].ms < Date.now() - KEEP_SEC * 1000) buf.shift();

  const src = (id, name, ok, extra) => pill(id, `${name}: ${ok ? (extra || 'aktif') : 'mati'}`, ok);
  src('p-jk', 'JK BMS', jk); src('p-fd', 'Fardriver', fd);
  if (gpsFix) pill('p-gps', `GPS: fix (${d.gps_sats ?? 0} sat)`, true);
  else if (gps) pill('p-gps', `GPS: no fix (${d.gps_sats ?? 0} sat)`, null);
  else pill('p-gps', 'GPS: mati', false);
  src('p-imu', 'Gyro', imu); src('p-ds', 'DS18B20', ds);

  CARDS.forEach(([id, , digits, unit]) => {
    if (id === 'gear') return;
    setCard(id, rec[id], digits, unit);
  });
  $('c-gear').textContent = !fd ? '-' : d.park ? 'P' : d.rev ? 'R' : rec.gear;

  const nowMs = Date.now();
  if (lastMsgMs > 0) {
    const dt = nowMs - lastMsgMs;
    emaDt = emaDt ? emaDt * 0.7 + dt * 0.3 : dt;
    pill('p-rate', `Rate: ${(1000 / Math.max(1, emaDt)).toFixed(1)} Hz (${Math.round(emaDt)} ms)`, emaDt < 600);
  }
  lastMsgMs = nowMs;

  if (!jk && lastCells.length) { lastCells = []; renderCells(); }
  scheduleCharts();
}

function connect() {
  disconnect();
  const host = $('host').value.trim()
    .replace(/^(mqtts?|wss?|https?):\/\//i, '')
    .replace(/\/.*$/, '')
    .replace(/:\d+$/, '');
  $('host').value = host;
  const topic = ($('topic').value.trim() || 'fardriver').replace(/\/+$/, '');
  $('topic').value = topic;
  saveSettings();
  if (!host) { $('msg').textContent = 'Isi host broker dulu.'; return; }
  $('msg').textContent = 'Menghubungkan...';

  client = mqtt.connect(`wss://${host}:${$('port').value.trim() || 8084}/mqtt`, {
    username: $('user').value, password: $('pass').value,
    clientId: 'web_' + Math.random().toString(16).slice(2, 10),
    reconnectPeriod: 3000, connectTimeout: 8000, clean: true
  });
  client.on('connect', () => {
    pill('p-broker', 'Broker: terhubung', true);
    $('msg').textContent = '';
    client.subscribe([`${topic}/telemetry`, `${topic}/cells`, `${topic}/status`]);
  });
  client.on('close', () => pill('p-broker', 'Broker: terputus', false));
  client.on('error', e => { $('msg').textContent = 'Error: ' + e.message; });
  client.on('message', (t, payload) => {
    const s = payload.toString();
    if (t.endsWith('/status')) {
      pill('p-dev', s === 'online' ? 'ESP32: online' : 'ESP32: offline', s === 'online');
    } else if (t.endsWith('/cells')) {
      try { lastCells = JSON.parse(s).cells || []; renderCells(); } catch (e) { console.warn('JSON sel tidak valid', s); }
    } else {
      try { onData(JSON.parse(s)); } catch (e) { console.error(e); $('msg').textContent = 'Error: ' + e.message; }
    }
  });
}
function disconnect() {
  if (client) { client.end(true); client = null; }
  pill('p-broker', 'Broker: terputus', false);
}

$('btn-connect').onclick = connect;
$('btn-disconnect').onclick = disconnect;
$('win').onchange = () => { saveSettings(); renderCharts(); };
['cmin', 'cmax', 'dvwarn', 'dvcrit'].forEach(k => $(k).onchange = () => { saveSettings(); renderCells(); });
if ($('host').value && $('user').value) connect();

// ======================= TAB 2: HISTORIS (SUPABASE DIRECT) =======================
const hcharts = [
  makeChart('h1', [{ key: 'speed', label: 'Kecepatan (km/h)', color: '#2563eb' },
                   { key: 'power', label: 'Daya (W)', color: '#dc2626', axis: 'y1' }]),
  makeChart('h2', [{ key: 'mot_temp', label: 'Motor', color: '#ea580c' },
                   { key: 'ctrl_temp', label: 'Controller', color: '#a855f7' },
                   { key: 'bms_t_mosfet', label: 'Mosfet BMS', color: '#8b5cf6' },
                   { key: 'imu_temp', label: 'Gyro', color: '#14b8a6' },
                   { key: 'ds_temp', label: 'DS18B20', color: '#64748b' }]),
  makeChart('h3', [{ key: 'cell_max_mv', label: 'c_max (mV)', color: '#16a34a' },
                   { key: 'cell_min_mv', label: 'c_min (mV)', color: '#0ea5e9' },
                   { key: 'cell_delta_mv', label: 'ΔV (mV)', color: '#dc2626', axis: 'y1' }]),
];

let lastHistRows = [];

function getTimeRange() {
  const mode = $('h-range').value;
  if (mode === 'custom') {
    if (!$('t-start').value || !$('t-end').value) return null;
    return [new Date($('t-start').value).toISOString(), new Date($('t-end').value).toISOString()];
  }
  const end = new Date();
  const start = new Date(end.getTime() - (+mode) * 60 * 1000);
  return [start.toISOString(), end.toISOString()];
}

function statsOf(rows, key) {
  const vals = rows.map(r => r[key]).filter(v => typeof v === 'number' && isFinite(v));
  if (!vals.length) return { avg: null, max: null };
  return { avg: vals.reduce((a, b) => a + b, 0) / vals.length, max: Math.max(...vals) };
}

function pearson(rows, k1, k2) {
  const pts = rows.filter(r => typeof r[k1] === 'number' && typeof r[k2] === 'number');
  if (pts.length < 3) return null;
  const m1 = pts.reduce((s, r) => s + r[k1], 0) / pts.length;
  const m2 = pts.reduce((s, r) => s + r[k2], 0) / pts.length;
  let num = 0, d1 = 0, d2 = 0;
  for (const r of pts) {
    const a = r[k1] - m1, b = r[k2] - m2;
    num += a * b; d1 += a * a; d2 += b * b;
  }
  return (d1 > 0 && d2 > 0) ? num / Math.sqrt(d1 * d2) : null;
}

function showSummary(rows) {
  let km = 0, wh = 0, regen = 0;
  for (let i = 1; i < rows.length; i++) {
    const dt = Math.min(5, Math.max(0, (new Date(rows[i].ts) - new Date(rows[i - 1].ts)) / 1000));
    const spd = rows[i].speed ?? rows[i].gps_spd ?? 0;
    const pwr = rows[i].power ?? ((rows[i].bms_volt != null && rows[i].bms_cur != null) ? rows[i].bms_volt * rows[i].bms_cur : 0);
    km += (spd * dt) / 3600;
    if (pwr > 0) wh += (pwr * dt) / 3600;
    else if (pwr < 0) regen += (-pwr * dt) / 3600;
  }
  const whKm = km > 0.05 ? (wh - regen) / km : null;

  const warnMv = parseFloat($('dvwarn').value) || 50;
  const critMv = parseFloat($('dvcrit').value) || 100;
  const dvs = rows.map(r => r.cell_delta_mv).filter(v => typeof v === 'number' && isFinite(v));
  const avgDv = dvs.length ? dvs.reduce((a, b) => a + b, 0) / dvs.length : null;
  const maxDv = dvs.length ? Math.max(...dvs) : null;
  const pctWarn = dvs.length ? (100 * dvs.filter(v => v > warnMv).length) / dvs.length : null;
  const dvStatus = maxDv == null ? 'no_data' : maxDv >= critMv ? 'critical' : maxDv >= warnMv ? 'warning' : 'ok';

  $('h-dist').innerHTML = `${km.toFixed(2)}<span class="u"> km</span>`;
  $('h-whkm').innerHTML = whKm != null ? `${whKm.toFixed(1)}<span class="u"> Wh/km</span>` : '-';
  $('h-wh').textContent = `Total ${wh.toFixed(0)} Wh`;
  $('h-regen').innerHTML = `${regen.toFixed(1)}<span class="u"> Wh</span>`;
  $('h-dv').innerHTML = maxDv != null ? `${maxDv}<span class="u"> mV</span>` : '-';
  $('h-dvstat').textContent = `Status: ${dvStatus}`;

  const sMot = statsOf(rows, 'mot_temp'), sCtrl = statsOf(rows, 'ctrl_temp');
  const sMos = statsOf(rows, 'bms_t_mosfet'), sImu = statsOf(rows, 'imu_temp'), sDs = statsOf(rows, 'ds_temp');
  const f = (v, d = 2) => v == null ? '-' : v.toFixed(d);
  const cls = dvStatus === 'critical' ? 'bad' : dvStatus === 'warning' ? 'warn' : 'ok';
  $('h-analysis').innerHTML = `
    <div>Cell imbalance: <b class="${cls}">${dvStatus}</b>, rata-rata ΔV ${f(avgDv, 1)} mV,
      maks ${maxDv ?? '-'} mV, ${f(pctWarn, 1)}% sampel di atas ${warnMv} mV.</div>
    <table>
      <tr><td>Suhu</td><td>Rata-rata °C</td><td>Maks °C</td><td>Korelasi dengan DS18B20</td></tr>
      <tr><td>Motor</td><td>${f(sMot.avg, 1)}</td><td>${f(sMot.max, 1)}</td><td>${f(pearson(rows, 'ds_temp', 'mot_temp'))}</td></tr>
      <tr><td>Controller</td><td>${f(sCtrl.avg, 1)}</td><td>${f(sCtrl.max, 1)}</td><td>${f(pearson(rows, 'ds_temp', 'ctrl_temp'))}</td></tr>
      <tr><td>Mosfet BMS</td><td>${f(sMos.avg, 1)}</td><td>${f(sMos.max, 1)}</td><td>${f(pearson(rows, 'ds_temp', 'bms_t_mosfet'))}</td></tr>
      <tr><td>Gyro SEN0386</td><td>${f(sImu.avg, 1)}</td><td>${f(sImu.max, 1)}</td><td>${f(pearson(rows, 'ds_temp', 'imu_temp'))}</td></tr>
      <tr><td>Eksternal (DS18B20)</td><td>${f(sDs.avg, 1)}</td><td>${f(sDs.max, 1)}</td><td>-</td></tr>
    </table>`;
}

async function loadHistory() {
  saveSettings();
  const sbUrl = $('sb-url').value.trim().replace(/\/$/, '');
  const sbKey = $('sb-key').value.trim();
  if (!sbUrl || !sbKey) { $('hmsg').textContent = 'Isi Supabase URL dan Anon/Publishable Key dulu.'; return; }
  const range = getTimeRange();
  if (!range) { $('hmsg').textContent = 'Isi rentang waktu mulai dan selesai.'; return; }

  $('hmsg').textContent = 'Memuat data dari Supabase...';
  try {
    const [t0, t1] = range;
    const url = `${sbUrl}/rest/v1/telemetry_logs?ts=gte.${encodeURIComponent(t0)}&ts=lte.${encodeURIComponent(t1)}&order=ts.asc&limit=5000`;
    const r = await fetch(url, { headers: { apikey: sbKey, Authorization: `Bearer ${sbKey}` } });
    if (!r.ok) throw new Error(`${r.status} ${(await r.text()).slice(0, 140)}`);
    const rows = await r.json();
    lastHistRows = rows;
    if (!rows.length) {
      hcharts.forEach(c => fillChart(c, [], []));
      $('h-analysis').textContent = 'Belum ada data pada rentang waktu ini.';
      $('hmsg').textContent = '0 titik data ditemukan.';
      return;
    }
    const step = Math.ceil(rows.length / 500);
    const view = step > 1 ? rows.filter((_, i) => i % step === 0) : rows;
    const labels = view.map(row => new Date(row.ts).toLocaleTimeString('id-ID', { hour12: false }));
    hcharts.forEach(c => fillChart(c, labels, view));
    showSummary(rows);
    $('hmsg').textContent = `${rows.length} titik data dimuat langsung dari Supabase`;
  } catch (e) {
    $('hmsg').textContent = 'Gagal memuat dari Supabase: ' + e.message;
  }
}

$('btn-load').onclick = loadHistory;
$('h-range').onchange = () => { saveSettings(); if ($('h-range').value !== 'custom') loadHistory(); };
$('btn-export').onclick = () => {
  if (!lastHistRows.length) { $('hmsg').textContent = 'Tekan Tampilkan Data dulu sebelum mengunduh CSV.'; return; }
  const cols = Object.keys(lastHistRows[0]);
  const csv = [cols.join(','), ...lastHistRows.map(r => cols.map(c => r[c] ?? '').join(','))].join('\n');
  const blob = new Blob([csv], { type: 'text/csv;charset=utf-8;' });
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = `ev_telemetry_${new Date().toISOString().slice(0, 19).replace(/[:T]/g, '-')}.csv`;
  a.click();
  URL.revokeObjectURL(a.href);
};
