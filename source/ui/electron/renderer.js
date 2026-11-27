/*
 * Nexus Android Emulator v2.0.0 — renderer.
 * No Node access: everything goes through window.nexus.invoke (preload bridge)
 * and hits the real engine CLI in main. No fake data, no network. Dynamic
 * strings use textContent; esc() is provided for any template injection.
 * Vietnamese is the default language, English is a toggle (About view).
 */
'use strict';

(function () {
  if (!window.nexus || typeof window.nexus.invoke !== 'function') {
    document.body.textContent = 'Nexus UI must run inside the Nexus Electron shell.';
    return;
  }

  /* ---------------- i18n (vi default / en) ---------------- */
  const I18N = {
    'nav.dashboard': ['Bảng điều khiển', 'Dashboard'], 'nav.images': ['Ảnh hệ thống', 'System Images'],
    'nav.macros': ['Macro', 'Macros'], 'nav.logs': ['Nhật ký', 'Logs'], 'nav.about': ['Giới thiệu', 'About'],
    'common.refresh': ['Làm mới', 'Refresh'], 'common.cancel': ['Hủy', 'Cancel'], 'common.close': ['Đóng', 'Close'],
    'dash.title': ['Bảng điều khiển', 'Dashboard'], 'dash.doctor': ['Kiểm tra hệ thống', 'Run doctor'],
    'dash.new': ['+ Thêm máy ảo', '+ New instance'], 'dash.search': ['Tìm theo tên...', 'Search by name...'],
    'dash.all': ['Tất cả', 'All'], 'dash.running': ['Đang chạy', 'Running'], 'dash.treo': ['Treo', 'Treo'],
    'dash.stopped': ['Đã dừng', 'Stopped'], 'dash.startAll': ['Bật tất cả', 'Start all'], 'dash.stopAll': ['Tắt tất cả', 'Stop all'],
    'dash.empty': ['Chưa có máy ảo nào. Tạo máy ảo đầu tiên để bắt đầu.', 'No instances yet. Create your first instance to begin.'],
    'img.title': ['Ảnh hệ thống', 'System Images'], 'img.import': ['Nhập ảnh ISO', 'Import ISO image'], 'img.name': ['Tên ảnh', 'Image name'],
    'img.size': ['Dung lượng', 'Size'], 'img.path': ['Đường dẫn', 'Path'], 'img.empty': ['Chưa có ảnh nào trong thư viện.', 'No images in the library yet.'],
    'mac.title': ['Macro', 'Macros'], 'mac.playTitle': ['Phát macro', 'Play macro'], 'mac.instance': ['Máy ảo', 'Instance'],
    'mac.macro': ['Macro', 'Macro'], 'mac.repeat': ['Số lần lặp', 'Repeat count'], 'mac.play': ['Phát', 'Play'],
    'mac.recTitle': ['Ghi macro', 'Record macro'], 'mac.name': ['Tên macro mới', 'New macro name'], 'mac.start': ['Ghi', 'Record'],
    'mac.stop': ['Dừng', 'Stop'], 'mac.nameCol': ['Tên', 'Name'], 'mac.file': ['Tệp', 'File'],
    'mac.recHint': ['Chọn máy ảo đang chạy, bấm Ghi để bắt đầu, rồi Dừng + đặt tên để lưu.', 'Pick a running instance, press Record, then Stop + name to save.'],
    'mac.empty': ['Chưa có macro nào (thư mục macros của engine).', 'No macros yet (engine macros directory).'],
    'log.title': ['Nhật ký', 'Logs'], 'log.openFolder': ['Mở thư mục dữ liệu', 'Open data folder'],
    'log.pick': ['Chọn một máy ảo để xem sự kiện.', 'Pick an instance to view its events.'],
    'abt.title': ['Giới thiệu', 'About'], 'abt.uiVersion': ['Phiên bản UI', 'UI version'], 'abt.engineVersion': ['Phiên bản engine', 'Engine version'],
    'abt.tagline': ['Trình giả lập Android siêu nhẹ trên QEMU — treo ổn định, watchdog, khởi động lại tự động.', 'Ultra-lightweight QEMU-based Android emulator — stable treo, watchdog, auto-restart.'],
    'create.title': ['Tạo máy ảo mới', 'Create new instance'], 'create.name': ['Tên', 'Name'], 'create.cpu': ['CPU (lõi)', 'CPU (cores)'],
    'create.ram': ['RAM', 'RAM'], 'create.disk': ['Ổ đĩa (GB)', 'Disk (GB)'], 'create.res': ['Độ phân giải', 'Resolution'],
    'create.profile': ['Hồ sơ hiệu năng', 'Performance profile'], 'create.submit': ['Tạo', 'Create'],
    'create.headless': ['Không hiển thị (headless)', 'Headless (no window)'], 'create.adb': ['Bật ADB', 'Enable ADB'],
    'create.treo': ['Chế độ Treo', 'Treo mode'], 'profile.eco': ['Tiết kiệm', 'Eco'], 'profile.balanced': ['Cân bằng', 'Balanced'],
    'profile.performance': ['Hiệu năng', 'Performance'], 'profile.treo': ['Treo (ổn định)', 'Treo (stable)'],
    'doctor.title': ['Báo cáo kiểm tra hệ thống', 'Doctor report'],
    'state.stopped': ['Đã dừng', 'Stopped'], 'state.starting': ['Đang khởi động', 'Starting'], 'state.running': ['Đang chạy', 'Running'],
    'state.paused': ['Tạm dừng', 'Paused'], 'state.stopping': ['Đang dừng', 'Stopping'], 'state.error': ['Lỗi', 'Error'],
    'state.restarting': ['Đang khởi động lại', 'Restarting'], 'card.cpu': ['CPU', 'CPU'], 'card.ram': ['RAM', 'RAM'],
    'card.uptime': ['Hoạt động', 'Uptime'], 'card.restarts': ['Khởi động lại', 'Restarts'], 'card.pid': ['PID', 'PID'],
    'card.ports': ['Cổng', 'Ports'], 'act.start': ['Bật', 'Start'], 'act.stop': ['Tắt', 'Stop'], 'act.restart': ['Khởi động lại', 'Restart'],
    'act.shot': ['Chụp', 'Shot'], 'act.clone': ['Nhân bản', 'Clone'], 'act.apk': ['APK', 'APK'],
    'act.delete': ['Xóa', 'Delete'], 'opts.none': ['— chọn —', '— pick —'],
    'toast.created': ['Đã tạo máy ảo.', 'Instance created.'], 'toast.started': ['Đã gửi lệnh bật.', 'Start command sent.'],
    'toast.stopped': ['Đã gửi lệnh tắt.', 'Stop command sent.'], 'toast.restarted': ['Đã gửi lệnh khởi động lại.', 'Restart command sent.'],
    'toast.deleted': ['Đã xóa máy ảo.', 'Instance deleted.'], 'toast.cloned': ['Đã nhân bản máy ảo.', 'Instance cloned.'],
    'toast.treoOn': ['Đã bật chế độ Treo.', 'Treo mode enabled.'], 'toast.treoOff': ['Đã tắt chế độ Treo.', 'Treo mode disabled.'],
    'toast.batchStart': ['Đang bật tất cả (engine tự so le).', 'Starting all (engine staggers launches).'],
    'toast.batchStop': ['Đang tắt tất cả.', 'Stopping all instances.'], 'toast.imported': ['Đã nhập ảnh hệ thống.', 'Image imported.'],
    'toast.installed': ['Đã gửi lệnh cài APK.', 'APK install sent.'], 'toast.recStarted': ['Bắt đầu ghi macro.', 'Macro recording started.'],
    'toast.recSaved': ['Đã lưu macro.', 'Macro saved.'], 'toast.played': ['Đã phát macro.', 'Macro played.'],
    'toast.confirmDelete': ['Xóa máy ảo này? Không thể hoàn tác.', 'Delete this instance? This cannot be undone.'],
    'toast.noEngine': ['Không gọi được engine: ', 'Cannot reach engine: '], 'toast.needInstance': ['Chọn một máy ảo.', 'Pick an instance first.'],
    'toast.needMacro': ['Chọn một macro.', 'Pick a macro first.'],
    'toast.needName': ['Nhập tên hợp lệ (chữ, số, khoảng trắng, _ . -).', 'Enter a valid name (letters, digits, space, _ . -).']
  };
  let lang = localStorage.getItem('nexus.lang') === 'en' ? 'en' : 'vi';
  const t = (k) => (I18N[k] ? I18N[k][lang === 'en' ? 1 : 0] : k);
  function applyI18n() {
    document.querySelectorAll('[data-i18n]').forEach((e) => { e.textContent = t(e.getAttribute('data-i18n')); });
    document.querySelectorAll('[data-i18n-ph]').forEach((e) => { e.placeholder = t(e.getAttribute('data-i18n-ph')); });
  }
  function setLang(l) {
    lang = l; localStorage.setItem('nexus.lang', l);
    applyI18n(); renderDashboard(); refreshSelects();
  }
  /* ---------------- helpers ---------------- */
  const $ = (id) => document.getElementById(id);
  const on = (id, ev, fn) => $(id).addEventListener(ev, fn);
  const esc = (s) => String(s === null || s === undefined ? '' : s)
    .replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  const el = (tag, cls, text) => {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text !== undefined) e.textContent = text;
    return e;
  };
  const cleanErr = (e) => String((e && e.message) || e)
    .replace(/^Error invoking remote method '[^']+':\s*(Error:\s*)?/i, '');
  async function call(cmd, ...args) {
    const r = await window.nexus.invoke(cmd, ...args);
    if (r && r.ok === false) throw new Error(r.error || 'Engine error');
    return r;
  }
  function toast(msg, type) {
    const box = $('toasts');
    while (box.children.length >= 5) box.removeChild(box.firstChild);
    const d = el('div', 'toast ' + (type || 'info'), msg);
    box.appendChild(d);
    setTimeout(() => { if (d.parentNode) d.parentNode.removeChild(d); }, 4000);
  }
  function fmtBytes(n) {
    n = Number(n) || 0;
    if (n >= 1073741824) return (n / 1073741824).toFixed(2) + ' GB';
    if (n >= 1048576) return (n / 1048576).toFixed(1) + ' MB';
    if (n >= 1024) return (n / 1024).toFixed(1) + ' KB';
    return n + ' B';
  }
  function fmtUptime(s) {
    s = Math.max(0, Number(s) || 0);
    const d = Math.floor(s / 86400), h = Math.floor((s % 86400) / 3600), m = Math.floor((s % 3600) / 60);
    if (d) return d + 'd ' + h + 'h';
    if (h) return h + 'h ' + m + 'm';
    if (m) return m + 'm ' + (s % 60) + 's';
    return (s % 60) + 's';
  }
  const openModal = (id) => { $(id).hidden = false; };
  const closeModal = (id) => { $(id).hidden = true; };
  const cell = (l, v) => { const d = el('div'); d.appendChild(el('span', null, l + ': ')); d.appendChild(el('b', null, v)); return d; };

  /* ---------------- state ---------------- */
  const STATE_NAMES = ['stopped', 'starting', 'running', 'paused', 'stopping', 'error', 'restarting'];
  const LIVE_STATES = ['starting', 'running', 'restarting'];
  const PROFILES = ['eco', 'balanced', 'performance', 'treo'];
  let instances = [];
  let filter = 'all';
  let search = '';
  let currentView = 'dashboard';
  let pollTimer = null;
  let logTimer = null;
  let polling = false;
  let lastEngineErr = '';

  function normalizeInstance(raw) {
    const c = (raw && raw.config) ? raw.config : {};
    const src = (k, d) => (raw[k] !== undefined ? raw[k] : (c[k] !== undefined ? c[k] : d));
    const num = (v, d) => { const n = parseFloat(v); return Number.isFinite(n) ? n : d; };
    let st = src('state', 0);
    if (typeof st === 'number' && st >= 0 && st < STATE_NAMES.length) st = STATE_NAMES[st];
    st = String(st).toLowerCase();
    if (!STATE_NAMES.includes(st)) st = 'stopped';
    let prof = src('profile', 'balanced');
    if (typeof prof === 'number' && PROFILES[prof]) prof = PROFILES[prof];
    return {
      id: num(src('id', 0), 0), name: String(src('name', '#' + src('id', '?'))), state: st,
      android: String(src('android_version', src('androidVersion', '?'))),
      cpu: num(src('cpu_cores', src('cpu', 0)), 0), ram: num(src('ram_mb', src('ram', 0)), 0),
      disk: num(src('storage_gb', src('disk', 0)), 0),
      res: (num(src('width', 0), 0) && num(src('height', 0), 0)) ? src('width', 0) + 'x' + src('height', 0) : '',
      profile: String(prof), treo: !!src('treo_mode', src('treo', false)), pid: num(src('pid', 0), 0),
      adbPort: num(src('adb_port', 0), 0), vncPort: num(src('vnc_port', 0), 0), qmpPort: num(src('qmp_port', 0), 0),
      cpuUsage: num(src('cpu_usage', 0), 0), ramUsage: num(src('ram_usage_mb', src('ram_usage', 0)), 0),
      uptime: num(src('uptime_seconds', src('uptime', 0)), 0), restarts: num(src('restart_count', src('restarts', 0)), 0)
    };
  }

  /* ---------------- polling (every 2s, paused while hidden) ---------------- */
  async function refresh() {
    try {
      const r = await call('list-instances');
      const d = r.data;
      const arr = Array.isArray(d) ? d : (d && Array.isArray(d.instances) ? d.instances : []);
      instances = arr.map(normalizeInstance);
      lastEngineErr = '';
      $('engine-badge').textContent = 'engine \u2713';
      $('engine-badge').classList.remove('bad');
    } catch (e) {
      instances = [];
      const msg = cleanErr(e);
      if (msg !== lastEngineErr) { lastEngineErr = msg; toast(t('toast.noEngine') + msg, 'error'); }
      $('engine-badge').textContent = 'engine \u2715';
      $('engine-badge').classList.add('bad');
    }
    renderDashboard();
    refreshSelects();
  }
  async function tick() {
    if (polling || document.hidden) return;
    polling = true;
    try { await refresh(); } finally { polling = false; }
  }
  function startPolling() { if (!pollTimer) { pollTimer = setInterval(tick, 2000); tick(); } }
  function stopPolling() { clearInterval(pollTimer); pollTimer = null; }

  /* ---------------- dashboard ---------------- */
  function renderDashboard() {
    const grid = $('cards');
    grid.textContent = '';
    const q = search.trim().toLowerCase();
    const shown = instances.filter((i) => {
      if (q && !i.name.toLowerCase().includes(q)) return false;
      if (filter === 'running') return LIVE_STATES.includes(i.state);
      if (filter === 'treo') return i.treo;
      if (filter === 'stopped') return ['stopped', 'error', 'paused'].includes(i.state);
      return true;
    });
    $('empty-state').classList.toggle('show', shown.length === 0);
    for (const inst of shown) grid.appendChild(buildCard(inst));
  }

  function buildCard(inst) {
    const card = el('div', 'card');
    const top = el('div', 'card-top');
    top.appendChild(el('span', 'chip ' + inst.state, t('state.' + inst.state)));
    top.appendChild(el('span', 'card-name', inst.name));
    const sw = el('label', 'switch');
    const cb = el('input'); cb.type = 'checkbox'; cb.checked = inst.treo;
    cb.className = 'treo-toggle'; cb.dataset.id = String(inst.id);
    sw.appendChild(cb); sw.appendChild(el('span', 'knob'));
    const tw = el('label', 'treo-wrap');
    tw.appendChild(sw); tw.appendChild(el('span', null, t('dash.treo')));
    top.appendChild(tw);
    card.appendChild(top);
    card.appendChild(el('div', 'card-sub', 'Android ' + inst.android + ' \u00B7 ' + inst.cpu + ' CPU \u00B7 ' +
      fmtBytes(inst.ram * 1048576) + ' \u00B7 ' + fmtBytes(inst.disk * 1073741824) +
      (inst.res ? ' \u00B7 ' + inst.res : '') + ' \u00B7 ' + t('profile.' + inst.profile)));
    const stats = el('div', 'stats');
    stats.appendChild(cell(t('card.cpu'), inst.cpuUsage.toFixed(1) + '%'));
    stats.appendChild(cell(t('card.ram'), fmtBytes(inst.ramUsage * 1048576)));
    stats.appendChild(cell(t('card.uptime'), inst.uptime ? fmtUptime(inst.uptime) : '\u2014'));
    stats.appendChild(cell(t('card.restarts'), String(inst.restarts)));
    if (inst.pid) stats.appendChild(cell(t('card.pid'), String(inst.pid)));
    card.appendChild(stats);
    const ports = [inst.adbPort && 'adb ' + inst.adbPort, inst.vncPort && 'vnc ' + inst.vncPort,
      inst.qmpPort && 'qmp ' + inst.qmpPort].filter(Boolean).join(' \u00B7 ');
    card.appendChild(el('div', 'ports', t('card.ports') + ': ' + (ports || '\u2014')));
    const actions = el('div', 'card-actions');
    const btn = (a, l, c) => {
      const b = el('button', 'btn sm ' + c, l);
      b.dataset.act = a; b.dataset.id = String(inst.id); b.dataset.name = inst.name;
      return b;
    };
    const live = LIVE_STATES.includes(inst.state);
    actions.appendChild(live ? btn('stop', t('act.stop'), 'danger') : btn('start', t('act.start'), 'primary'));
    actions.appendChild(btn('restart', t('act.restart'), 'ghost'));
    actions.appendChild(btn('screenshot', t('act.shot'), 'ghost'));
    actions.appendChild(btn('clone', t('act.clone'), 'ghost'));
    actions.appendChild(btn('apk', t('act.apk'), 'ghost'));
    actions.appendChild(btn('delete', t('act.delete'), 'danger'));
    card.appendChild(actions);
    return card;
  }

  async function act(name, id, btn) {
    const OK_KEY = { start: 'toast.started', stop: 'toast.stopped', restart: 'toast.restarted' };
    try {
      if (OK_KEY[name]) {
        await call(name + '-instance', id);
        toast(t(OK_KEY[name]), 'success');
      } else if (name === 'delete') {
        if (!window.confirm(t('toast.confirmDelete'))) return;
        await call('delete-instance', id); toast(t('toast.deleted'), 'success');
      } else if (name === 'clone') {
        const nm = window.prompt(t('create.name'), (btn ? btn.dataset.name : String(id)) + '-copy');
        if (nm === null) return;
        const clean = String(nm).trim();
        if (!clean || !/^[A-Za-z0-9 _.\-]+$/.test(clean)) { toast(t('toast.needName'), 'error'); return; }
        await call('clone-instance', id, clean); toast(t('toast.cloned'), 'success');
      } else if (name === 'screenshot') {
        const r = await call('screenshot', id);
        $('shot-title').textContent = (btn ? btn.dataset.name : id) + ' \u2014 screenshot';
        $('shot-img').src = 'data:image/png;base64,' + r.data;
        openModal('modal-shot');
      } else if (name === 'apk') {
        const r = await call('install-apk', id);
        if (!r.canceled) toast(t('toast.installed'), 'success');
      }
      refresh();
    } catch (e) {
      toast(cleanErr(e), 'error');
    }
  }

  /* ---------------- shared instance selects (macros / logs) ---------------- */
  function fillInstances(select) {
    const prev = select.value;
    select.textContent = '';
    const none = el('option', null, t('opts.none')); none.value = ''; select.appendChild(none);
    for (const i of instances) {
      const o = el('option', null, i.name + ' (' + t('state.' + i.state) + ')');
      o.value = String(i.id);
      select.appendChild(o);
    }
    if (Array.from(select.options).some((o) => o.value === prev)) select.value = prev;
  }
  function refreshSelects() {
    fillInstances($('mac-instance'));
    fillInstances($('log-instance'));
  }

  /* ---------------- images view ---------------- */
  async function loadImages() {
    const body = $('images-body');
    body.textContent = '';
    try {
      const r = await call('image-list');
      const imgs = r.images || [];
      $('images-empty').classList.toggle('show', imgs.length === 0);
      for (const im of imgs) {
        const tr = el('tr');
        tr.appendChild(el('td', null, String(im.name || im.path || '?')));
        tr.appendChild(el('td', null, fmtBytes(im.size_bytes || im.size)));
        tr.appendChild(el('td', 'mono', String(im.path || '')));
        body.appendChild(tr);
      }
    } catch (e) {
      $('images-empty').classList.remove('show');
      const tr = el('tr');
      const td = el('td', 'mono', cleanErr(e));
      td.colSpan = 3;
      tr.appendChild(td);
      body.appendChild(tr);
      toast(cleanErr(e), 'error');
    }
  }

  /* ---------------- macros view ---------------- */
  async function loadMacros() {
    const sel = $('mac-name');
    const prev = sel.value;
    sel.textContent = '';
    const body = $('macros-body');
    body.textContent = '';
    try {
      const r = await call('list-macros');
      const macros = r.macros || [];
      $('macros-empty').classList.toggle('show', macros.length === 0);
      for (const m of macros) {
        const o = el('option', null, m.name); o.value = m.name; sel.appendChild(o);
        const tr = el('tr');
        tr.appendChild(el('td', null, m.name));
        tr.appendChild(el('td', null, fmtBytes(m.size)));
        tr.appendChild(el('td', 'mono', m.file));
        body.appendChild(tr);
      }
      if (Array.from(sel.options).some((o) => o.value === prev)) sel.value = prev;
    } catch (e) {
      toast(cleanErr(e), 'error');
    }
  }

  /* ---------------- logs view (events per instance) ---------------- */
  async function loadLogs() {
    const id = parseInt($('log-instance').value, 10);
    if (!Number.isInteger(id) || id < 1) { $('log-view').textContent = t('log.pick'); return; }
    try {
      const r = await call('events', id);
      $('log-view').textContent = r.text || '(no events)';
    } catch (e) {
      $('log-view').textContent = cleanErr(e);
    }
  }
  function startLogTimer() { stopLogTimer(); loadLogs(); logTimer = setInterval(() => { if (!document.hidden) loadLogs(); }, 5000); }
  function stopLogTimer() { clearInterval(logTimer); logTimer = null; }

  /* ---------------- about view ---------------- */
  async function loadAbout() {
    try {
      const r = await call('get-version');
      $('about-engine-version').textContent = r.version;
      $('about-engine-path').textContent = r.path;
    } catch (e) {
      $('about-engine-version').textContent = cleanErr(e);
      $('about-engine-path').textContent = '\u2014';
    }
  }

  /* ---------------- view switching ---------------- */
  function switchView(view) {
    currentView = view;
    document.querySelectorAll('.view').forEach((v) => v.classList.remove('active'));
    $('view-' + view).classList.add('active');
    document.querySelectorAll('.nav-item').forEach((n) => n.classList.toggle('active', n.dataset.view === view));
    stopLogTimer();
    if (view === 'images') loadImages();
    else if (view === 'macros') { loadMacros(); refreshSelects(); }
    else if (view === 'logs') { refreshSelects(); startLogTimer(); }
    else if (view === 'about') loadAbout();
  }

  /* ---------------- create dialog ---------------- */
  async function submitCreate() {
    const name = String($('cr-name').value || '').trim();
    if (!name || !/^[A-Za-z0-9 _.\-]+$/.test(name) || name.length > 64) { toast(t('toast.needName'), 'error'); return; }
    const res = String($('cr-res').value).split('x');
    const cfg = {
      name: name, cpu: parseInt($('cr-cpu').value, 10), ram: parseInt($('cr-ram').value, 10),
      disk: parseInt($('cr-disk').value, 10), width: parseInt(res[0], 10), height: parseInt(res[1], 10),
      profile: $('cr-profile').value, headless: $('cr-headless').checked,
      adb: $('cr-adb').checked, treo: $('cr-treo').checked
    };
    try {
      await call('create-instance', cfg);
      toast(t('toast.created'), 'success');
      closeModal('modal-create');
      $('cr-name').value = '';
      refresh();
    } catch (e) {
      toast(cleanErr(e), 'error');
    }
  }

  /* ---------------- doctor ---------------- */
  async function runDoctor() {
    $('doctor-report').textContent = '\u2026';
    openModal('modal-doctor');
    try {
      const r = await call('doctor');
      $('doctor-report').textContent = r.text || '(empty report)';
    } catch (e) {
      $('doctor-report').textContent = cleanErr(e);
    }
  }

  /* ---------------- events ---------------- */
  function bind() {
    on('tb-min', 'click', () => window.nexus.invoke('window-minimize').catch(() => {}));
    on('tb-max', 'click', () => window.nexus.invoke('window-maximize').catch(() => {}));
    on('tb-close', 'click', () => window.nexus.invoke('window-close').catch(() => {}));
    document.querySelectorAll('.nav-item').forEach((n) => n.addEventListener('click', () => switchView(n.dataset.view)));
    on('search-box', 'input', (e) => { search = e.target.value; renderDashboard(); });
    document.querySelectorAll('#filter-tabs .tab').forEach((tab) => tab.addEventListener('click', () => {
      filter = tab.dataset.filter;
      document.querySelectorAll('#filter-tabs .tab').forEach((x) => x.classList.toggle('active', x === tab));
      renderDashboard();
    }));
    on('cards', 'click', (e) => {
      const b = e.target.closest('button[data-act]');
      if (b) act(b.dataset.act, parseInt(b.dataset.id, 10), b);
    });
    on('cards', 'change', (e) => {
      const cb = e.target.closest('input.treo-toggle');
      if (!cb) return;
      call('toggle-treo', parseInt(cb.dataset.id, 10), cb.checked)
        .then(() => { toast(cb.checked ? t('toast.treoOn') : t('toast.treoOff'), 'success'); refresh(); })
        .catch((err) => { cb.checked = !cb.checked; toast(cleanErr(err), 'error'); });
    });
    /* promise action helper: success toast (i18n key) + refresh; real errors toasted */
    const go = (fn, okKey, after) => () => fn()
      .then((r) => {
        if (r && r.canceled) return;
        if (okKey) toast(t(okKey), 'success');
        if (after) after(r);
        refresh();
      })
      .catch((e) => toast(cleanErr(e), 'error'));
    on('btn-start-all', 'click', go(() => call('batch-start'), 'toast.batchStart'));
    on('btn-stop-all', 'click', go(() => call('batch-stop'), 'toast.batchStop'));
    on('btn-doctor', 'click', runDoctor);
    on('link-doctor', 'click', runDoctor);
    on('btn-new', 'click', () => openModal('modal-create'));
    on('btn-create', 'click', submitCreate);
    on('btn-img-refresh', 'click', loadImages);
    on('btn-img-import', 'click', go(() => call('import-image'), 'toast.imported', () => loadImages()));
    on('btn-mac-refresh', 'click', loadMacros);
    on('btn-mac-play', 'click', () => {
      const id = parseInt($('mac-instance').value, 10);
      if (!Number.isInteger(id) || id < 1) return toast(t('toast.needInstance'), 'error');
      if (!$('mac-name').value) return toast(t('toast.needMacro'), 'error');
      call('macro-play', id, $('mac-name').value, parseInt($('mac-repeat').value, 10) || 1)
        .then(() => toast(t('toast.played'), 'success'))
        .catch((e) => toast(cleanErr(e), 'error'));
    });
    on('btn-mac-rec', 'click', () => {
      const id = parseInt($('mac-instance').value, 10);
      if (!Number.isInteger(id) || id < 1) return toast(t('toast.needInstance'), 'error');
      call('macro-record', id).then(() => toast(t('toast.recStarted'), 'success')).catch((e) => toast(cleanErr(e), 'error'));
    });
    on('btn-mac-stop', 'click', () => {
      const id = parseInt($('mac-instance').value, 10);
      const name = String($('mac-new-name').value || '').trim();
      if (!Number.isInteger(id) || id < 1) return toast(t('toast.needInstance'), 'error');
      if (!name || !/^[A-Za-z0-9 _.\-]+$/.test(name)) return toast(t('toast.needName'), 'error');
      call('macro-stop', id, name)
        .then(() => { toast(t('toast.recSaved'), 'success'); $('mac-new-name').value = ''; loadMacros(); })
        .catch((e) => toast(cleanErr(e), 'error'));
    });
    on('log-instance', 'change', loadLogs);
    on('btn-log-refresh', 'click', loadLogs);
    on('btn-open-logs', 'click', () => window.nexus.invoke('open-logs').catch((e) => toast(cleanErr(e), 'error')));
    on('lang-vi', 'click', () => setLang('vi'));
    on('lang-en', 'click', () => setLang('en'));
    document.querySelectorAll('.ext-link').forEach((a) => a.addEventListener('click', () =>
      window.nexus.invoke('open-external', a.dataset.url).catch((e) => toast(cleanErr(e), 'error'))));
    document.querySelectorAll('[data-close]').forEach((b) => b.addEventListener('click', () => closeModal(b.dataset.close)));
    document.querySelectorAll('.modal').forEach((m) => m.addEventListener('mousedown', (e) => { if (e.target === m) m.hidden = true; }));
    document.addEventListener('keydown', (e) => {
      if (e.key === 'Escape') document.querySelectorAll('.modal:not([hidden])').forEach((m) => { m.hidden = true; });
      if (e.key === 'Enter' && !$('modal-create').hidden) submitCreate();
    });
    document.addEventListener('visibilitychange', () => {
      if (document.hidden) { stopPolling(); stopLogTimer(); }
      else { startPolling(); if (currentView === 'logs') startLogTimer(); }
    });
  }

  /* ---------------- boot ---------------- */
  applyI18n();
  bind();
  loadAbout();
  startPolling();
})();
