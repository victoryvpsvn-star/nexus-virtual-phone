/*
 * Nexus Android Emulator v2.0.0 — Electron UI, main process.
 *
 * The UI NEVER talks to the C API directly: every action spawns the engine
 * CLI binary (nexus / nexus.exe). The engine's instances.json on disk is the
 * single source of truth — this process keeps NO state of its own.
 *
 * CLI contract expected (source/native/cli.c):
 *   nexus list --json                                  -> {"instances":[...]} | [...]
 *   nexus info <id> --json
 *   nexus create --name <n> [--cpu N] [--ram MB] [--disk GB] [--res WxH]
 *                 [--profile eco|balanced|performance|treo]
 *                 [--headless] [--adb] [--treo] [--json]
 *   nexus start|stop|restart <id>   |  nexus delete <id> -y
 *   nexus clone <id> <new-name>
 *   nexus treo <id> on|off
 *   nexus batch start|stop                       (staggered by the engine)
 *   nexus screenshot <id> [out.png]
 *   nexus adb <id> <args...>
 *   nexus install <id> <apk>
 *   nexus tap <id> <x> <y> | swipe <id> <x1> <y1> <x2> <y2> <ms>
 *   nexus key <id> <code>  | text <id> <str>
 *   nexus macro record <id> | macro stop <id> <name> | macro play <id> <name> [n]
 *   nexus image list --json | image import <path>
 *   nexus events <id>
 *   nexus doctor
 *   nexus version
 */
'use strict';

const { app, BrowserWindow, ipcMain, Menu, Tray, dialog, shell, nativeImage } = require('electron');
const path = require('path');
const fs = require('fs');
const os = require('os');
const { execFile } = require('child_process');

const APP_TITLE = 'Nexus Android Emulator';
/* 32x32 RGBA hexagon (cyan->indigo) generated offline; keeps the app
 * dependency-free and working with no asset files beyond this source. */
const TRAY_PNG_B64 =
  'iVBORw0KGgoAAAANSUhEUgAAACAAAAAgCAYAAABzenr0AAABCklEQVR4nO3X3WYDQRjG8b2bRip' +
  'aqUY0GonqarSS6wpVQpRQIUSoUqqUKiVKlFxHejjv3MFTezDMwfJOtvNsqAy/o92d+e/HwWyS7E' +
  'fBMUg3P77SFz5YG/joIf7dVr4N8tCeiJu0ujIIES3CTXT4ZVBE4RB3YW0piCE4xH+HR5+CmIK+' +
  'j+zg8YeASQ2ovwuY1ICTNwGTGnD6KmBSAxovAiY1oPksYFIDzp4ETGpA61HApAacLwRMakB7LnB' +
  'SAzozAZMa0J0KmNSAiwcLJjXgcmLBpAY46b1FTFtt19yJV2OLGP68M+qNLIqIvje8vrMIQd0ZZ2' +
  '5uLfKU8qPiFugPLXw7+0MqfeF/N34BmXMl38HJU+sAAAAASUVORK5CYII=';

let mainWindow = null;
let tray = null;
let traySignature = '';
let engineBin = null; // resolved lazily, then cached

/* ------------------------------------------------------------------ */
/* Engine (CLI) binary resolution                                      */
/* Order: NEXUS_BIN env -> resourcesPath/engine/nexus(.exe) ->          */
/*        <repo>/build-windows/nexus.exe (MinGW cross build, Windows)   */
/*        <repo>/build/nexus(.exe) (native build) -> PATH lookup       */
/* ------------------------------------------------------------------ */
function resolveEngine() {
  if (engineBin) return engineBin;
  const isWin = process.platform === 'win32';
  if (process.env.NEXUS_BIN) { engineBin = process.env.NEXUS_BIN; return engineBin; }
  const candidates = [];
  if (process.resourcesPath) {
    candidates.push(path.join(process.resourcesPath, 'engine', isWin ? 'nexus.exe' : 'nexus'));
  }
  const repoRoot = path.join(__dirname, '..', '..', '..'); // source/ui/electron -> repo
  if (isWin) {
    /* scripts/build_windows.sh + CI put the cross build in build-windows/ */
    candidates.push(path.join(repoRoot, 'build-windows', 'nexus.exe'));
    candidates.push(path.join(repoRoot, 'build', 'nexus.exe'));
  } else {
    candidates.push(path.join(repoRoot, 'build', 'nexus'));
  }
  for (const c of candidates) {
    try { if (fs.existsSync(c)) { engineBin = c; return engineBin; } } catch (_) { /* keep trying */ }
  }
  engineBin = isWin ? 'nexus.exe' : 'nexus'; // last resort: let execFile search PATH
  return engineBin;
}

/* Run the CLI. Resolves {ok,stdout,stderr}; NEVER invents data. */
function runCli(args, opts) {
  const bin = resolveEngine();
  return new Promise((resolve) => {
    execFile(bin, args.map(String), {
      timeout: (opts && opts.timeout) || 20000,
      maxBuffer: 10 * 1024 * 1024,
      windowsHide: true
    }, (err, stdout, stderr) => {
      if (err) {
        const msg = String(stderr || stdout || err.message || 'engine error').trim();
        resolve({ ok: false, error: msg || `engine exited with code ${err.code}` });
      } else {
        resolve({ ok: true, stdout: String(stdout || ''), stderr: String(stderr || '') });
      }
    });
  });
}

/* Parse CLI stdout as JSON; tolerates leading log lines. null if not JSON. */
function parseJsonOut(s) {
  const txt = String(s || '').trim();
  if (!txt) return null;
  try { return JSON.parse(txt); } catch (_) { /* fall through */ }
  const i = txt.search(/[{[]/);
  if (i > 0) { try { return JSON.parse(txt.slice(i)); } catch (_) { /* not JSON */ } }
  return null;
}

/* Engine data dir — mirrors util.c (win: %LOCALAPPDATA%\NexusAndroidEmulator,
 * else ~/.nexus-android; NEXUS_PORTABLE = next to the engine binary). */
function engineDataDir() {
  if (process.env.NEXUS_DATA_DIR) return process.env.NEXUS_DATA_DIR;
  if (process.env.NEXUS_PORTABLE) {
    const bin = resolveEngine();
    if (path.isAbsolute(bin)) return path.dirname(bin);
  }
  if (process.platform === 'win32') {
    const local = process.env.LOCALAPPDATA ||
      path.join(os.homedir(), 'AppData', 'Local');
    return path.join(local, 'NexusAndroidEmulator');
  }
  return path.join(os.homedir(), '.nexus-android');
}

const STATES = ['stopped', 'starting', 'running', 'paused', 'stopping', 'error', 'restarting'];
function stateName(s) {
  if (typeof s === 'number' && STATES[s] !== undefined) return STATES[s];
  return STATES.includes(s) ? s : 'stopped';
}
function isLive(s) { return ['starting', 'running', 'restarting'].includes(stateName(s)); }

/* ------------------------------------------------------------------ */
/* Window                                                              */
/* ------------------------------------------------------------------ */
function createWindow() {
  const icon = nativeImage.createFromDataURL('data:image/png;base64,' + TRAY_PNG_B64);
  mainWindow = new BrowserWindow({
    width: 1380,
    height: 880,
    minWidth: 1080,
    minHeight: 720,
    title: APP_TITLE,
    icon,
    frame: false,
    backgroundColor: '#0a0a12',
    show: false,
    webPreferences: {
      preload: path.join(__dirname, 'preload.js'),
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: true,
      spellcheck: false
    }
  });
  mainWindow.loadFile('index.html');
  mainWindow.once('ready-to-show', () => mainWindow.show());
  mainWindow.on('closed', () => { mainWindow = null; });
  /* close-to-tray: hide; real exit is the tray "Exit" item */
  mainWindow.on('close', (e) => { if (!app.isQuitting) { e.preventDefault(); mainWindow.hide(); } });
}

/* ------------------------------------------------------------------ */
/* Tray — dynamic menu: top 5 instances + Stop All + Show + Exit        */
/* ------------------------------------------------------------------ */
function createTray() {
  tray = new Tray(nativeImage.createFromDataURL('data:image/png;base64,' + TRAY_PNG_B64));
  tray.setToolTip(APP_TITLE);
  tray.on('double-click', () => { if (mainWindow) mainWindow.show(); });
  updateTrayMenu([]);
}

function updateTrayMenu(rawList) {
  if (!tray) return;
  const list = Array.isArray(rawList) ? rawList : (rawList && Array.isArray(rawList.instances) ? rawList.instances : []);
  const sig = list.slice(0, 5).map(i => `${i.id}:${i.name}:${stateName(i.state)}`).join('|');
  if (sig === traySignature) return;
  traySignature = sig;

  const tpl = list.slice(0, 5).map((inst) => ({
    label: `${isLive(inst.state) ? '\u25B6' : '\u25A0'} ${inst.name} (${stateName(inst.state)})`,
    click: () => {
      runCli([isLive(inst.state) ? 'stop' : 'start', inst.id])
        .then(r => { if (!r.ok) dialog.showErrorBox(APP_TITLE, r.error); })
        .catch(e => dialog.showErrorBox(APP_TITLE, String(e && e.message || e)));
    }
  }));
  if (tpl.length) tpl.push({ type: 'separator' });
  tpl.push({
    label: 'Stop All Instances',
    click: () => runCli(['batch', 'stop'])
      .then(r => { if (!r.ok) dialog.showErrorBox(APP_TITLE, r.error); })
  });
  tpl.push({ label: 'Show Nexus', click: () => { if (mainWindow) mainWindow.show(); } });
  tpl.push({ type: 'separator' });
  tpl.push({ label: 'Exit', click: () => { app.isQuitting = true; app.quit(); } });

  tray.setContextMenu(Menu.buildFromTemplate(tpl));
  const live = list.filter(i => isLive(i.state)).length;
  tray.setToolTip(`${APP_TITLE} — ${live} running`);
}

/* ------------------------------------------------------------------ */
/* IPC — window chrome                                                 */
/* ------------------------------------------------------------------ */
ipcMain.handle('window-minimize', () => { if (mainWindow) mainWindow.minimize(); return { ok: true }; });
ipcMain.handle('window-maximize', () => {
  if (!mainWindow) return { ok: false, error: 'no window' };
  if (mainWindow.isMaximized()) mainWindow.unmaximize(); else mainWindow.maximize();
  return { ok: true };
});
ipcMain.handle('window-close', () => { if (mainWindow) mainWindow.close(); return { ok: true }; });

ipcMain.handle('open-external', async (_e, url) => {
  if (typeof url !== 'string' || !/^https:\/\//.test(url)) {
    return { ok: false, error: 'Only https:// links may be opened.' };
  }
  await shell.openExternal(url);
  return { ok: true };
});

/* ------------------------------------------------------------------ */
/* IPC — engine queries                                                */
/* ------------------------------------------------------------------ */
ipcMain.handle('list-instances', async () => {
  const r = await runCli(['list', '--json']);
  if (!r.ok) throw new Error(r.error);
  const parsed = parseJsonOut(r.stdout);
  if (parsed === null) throw new Error('Engine replied with non-JSON output for "list".');
  updateTrayMenu(parsed);
  return { ok: true, data: parsed };
});

ipcMain.handle('get-version', async () => {
  const r = await runCli(['version']);
  if (!r.ok) throw new Error(r.error);
  const parsed = parseJsonOut(r.stdout);
  const version = parsed && (parsed.version || parsed.Version) ? String(parsed.version || parsed.Version)
    : r.stdout.trim() || 'unknown';
  return { ok: true, version, path: resolveEngine() };
});

ipcMain.handle('doctor', async () => {
  const r = await runCli(['doctor'], { timeout: 60000 });
  if (!r.ok) throw new Error(r.error);
  const parsed = parseJsonOut(r.stdout);
  const text = parsed !== null ? JSON.stringify(parsed, null, 2) : (r.stdout || r.stderr).trim();
  return { ok: true, text };
});

ipcMain.handle('events', async (_e, id) => {
  const intId = parseInt(id, 10);
  if (!Number.isInteger(intId) || intId < 1) throw new Error('Invalid instance id.');
  const r = await runCli(['events', intId]);
  if (!r.ok) throw new Error(r.error);
  return { ok: true, text: (r.stdout || '').trim() };
});

/* ------------------------------------------------------------------ */
/* IPC — instance lifecycle                                            */
/* ------------------------------------------------------------------ */
ipcMain.handle('create-instance', async (_e, cfg) => {
  const c = cfg || {};
  const name = String(c.name || '').trim();
  if (!name || name.length > 64 || !/^[A-Za-z0-9 _.\-]+$/.test(name)) {
    throw new Error('Invalid name (1-64 chars: letters, digits, space _ . -).');
  }
  const clamp = (v, lo, hi, d) => { const n = parseInt(v, 10); return Number.isInteger(n) ? Math.min(hi, Math.max(lo, n)) : d; };
  const profile = ['eco', 'balanced', 'performance', 'treo'].includes(c.profile) ? c.profile : 'balanced';
  const args = ['create', '--name', name,
    '--cpu', clamp(c.cpu, 1, 8, 2),
    '--ram', clamp(c.ram, 512, 8192, 2048),
    '--disk', clamp(c.disk, 4, 128, 16),
    '--res', `${clamp(c.width, 320, 3840, 1280)}x${clamp(c.height, 240, 2160, 720)}`,
    '--profile', profile];
  if (c.headless) args.push('--headless');
  if (c.adb) args.push('--adb');
  if (c.treo) args.push('--treo');
  const r = await runCli(args);
  if (!r.ok) throw new Error(r.error);
  const parsed = parseJsonOut(r.stdout);
  return { ok: true, id: parsed ? (parsed.id != null ? parsed.id : parsed.instance_id) : null, output: parsed ? JSON.stringify(parsed) : r.stdout.trim() };
});

const simple = (cmd, extra) => async (_e, id) => {
  const intId = parseInt(id, 10);
  if (!Number.isInteger(intId) || intId < 1) throw new Error('Invalid instance id.');
  const r = await runCli([cmd, intId].concat(extra || []));
  if (!r.ok) throw new Error(r.error);
  return { ok: true, output: (r.stdout || '').trim() };
};
ipcMain.handle('start-instance', simple('start'));
ipcMain.handle('stop-instance', simple('stop'));
ipcMain.handle('restart-instance', simple('restart'));
/* The renderer asks the user for confirmation before invoking this channel;
 * -y keeps the headless CLI call from ever blocking on a prompt. */
ipcMain.handle('delete-instance', simple('delete', ['-y']));

ipcMain.handle('clone-instance', async (_e, srcId, newName) => {
  const intId = parseInt(srcId, 10);
  const name = String(newName || '').trim();
  if (!Number.isInteger(intId) || intId < 1) throw new Error('Invalid source instance id.');
  if (!name || name.length > 64 || !/^[A-Za-z0-9 _.\-]+$/.test(name)) throw new Error('Invalid new name.');
  const r = await runCli(['clone', intId, name]);
  if (!r.ok) throw new Error(r.error);
  const parsed = parseJsonOut(r.stdout);
  return { ok: true, id: parsed ? (parsed.id != null ? parsed.id : null) : null };
});

ipcMain.handle('toggle-treo', async (_e, id, on) => {
  const intId = parseInt(id, 10);
  if (!Number.isInteger(intId) || intId < 1) throw new Error('Invalid instance id.');
  const r = await runCli(['treo', intId, on ? 'on' : 'off']);
  if (!r.ok) throw new Error(r.error);
  return { ok: true };
});

ipcMain.handle('batch-start', async () => {
  const r = await runCli(['batch', 'start'], { timeout: 120000 });
  if (!r.ok) throw new Error(r.error);
  return { ok: true, output: r.stdout.trim() };
});
ipcMain.handle('batch-stop', async () => {
  const r = await runCli(['batch', 'stop'], { timeout: 120000 });
  if (!r.ok) throw new Error(r.error);
  return { ok: true, output: r.stdout.trim() };
});

/* ------------------------------------------------------------------ */
/* IPC — screenshot (base64 png), images, apk, macros, logs folder      */
/* ------------------------------------------------------------------ */
ipcMain.handle('screenshot', async (_e, id) => {
  const intId = parseInt(id, 10);
  if (!Number.isInteger(intId) || intId < 1) throw new Error('Invalid instance id.');
  const out = path.join(app.getPath('temp'), `nexus-shot-${intId}-${Date.now()}.png`);
  const r = await runCli(['screenshot', intId, out]);
  if (!r.ok) throw new Error(r.error);
  try {
    const data = fs.readFileSync(out).toString('base64');
    fs.unlink(out, () => {});
    return { ok: true, data };
  } catch (err) {
    throw new Error(`Engine did not produce a screenshot file (${err.message}).`);
  }
});

ipcMain.handle('image-list', async () => {
  const r = await runCli(['image', 'list', '--json']);
  if (!r.ok) throw new Error(r.error);
  const parsed = parseJsonOut(r.stdout);
  if (parsed === null) throw new Error('Engine replied with non-JSON output for "image list".');
  const images = Array.isArray(parsed) ? parsed
    : (parsed && Array.isArray(parsed.images) ? parsed.images : []);
  return { ok: true, images };
});

ipcMain.handle('import-image', async () => {
  const res = await dialog.showOpenDialog(mainWindow, {
    title: 'Import Android image (ISO)',
    properties: ['openFile'],
    filters: [{ name: 'Android x86 Image (ISO)', extensions: ['iso'] }, { name: 'All Files', extensions: ['*'] }]
  });
  if (res.canceled || !res.filePaths || !res.filePaths.length) return { ok: true, canceled: true };
  const r = await runCli(['image', 'import', res.filePaths[0]], { timeout: 300000 });
  if (!r.ok) throw new Error(r.error);
  return { ok: true, path: res.filePaths[0], output: r.stdout.trim() };
});

ipcMain.handle('install-apk', async (_e, id) => {
  const intId = parseInt(id, 10);
  if (!Number.isInteger(intId) || intId < 1) throw new Error('Invalid instance id.');
  const res = await dialog.showOpenDialog(mainWindow, {
    title: 'Install APK',
    properties: ['openFile'],
    filters: [{ name: 'Android Package (APK)', extensions: ['apk'] }]
  });
  if (res.canceled || !res.filePaths || !res.filePaths.length) return { ok: true, canceled: true };
  const r = await runCli(['install', intId, res.filePaths[0]], { timeout: 300000 });
  if (!r.ok) throw new Error(r.error);
  return { ok: true, path: res.filePaths[0], output: r.stdout.trim() };
});

ipcMain.handle('list-macros', async () => {
  const dir = path.join(engineDataDir(), 'macros');
  try {
    const names = fs.readdirSync(dir).filter(f => f.toLowerCase().endsWith('.nxs'));
    const macros = names.map(f => {
      const p = path.join(dir, f);
      try {
        const st = fs.statSync(p);
        return { name: f.replace(/\.nxs$/i, ''), file: f, size: st.size, mtime: st.mtimeMs };
      } catch (_) { return { name: f, file: f, size: 0, mtime: 0 }; }
    });
    return { ok: true, macros };
  } catch (err) {
    return { ok: true, macros: [], note: `macros dir not readable: ${err.message}` };
  }
});

ipcMain.handle('macro-record', async (_e, id) => {
  const r = await runCli(['macro', 'record', parseInt(id, 10)]);
  if (!r.ok) throw new Error(r.error);
  return { ok: true };
});
ipcMain.handle('macro-stop', async (_e, id, name) => {
  const n = String(name || '').trim();
  if (!n || !/^[A-Za-z0-9 _.\-]+$/.test(n)) throw new Error('Invalid macro name.');
  const r = await runCli(['macro', 'stop', parseInt(id, 10), n]);
  if (!r.ok) throw new Error(r.error);
  return { ok: true };
});
ipcMain.handle('macro-play', async (_e, id, name, repeat) => {
  const n = String(name || '').trim();
  if (!n) throw new Error('No macro selected.');
  const rep = Math.min(1000, Math.max(1, parseInt(repeat, 10) || 1));
  const r = await runCli(['macro', 'play', parseInt(id, 10), n, rep], { timeout: 600000 });
  if (!r.ok) throw new Error(r.error);
  return { ok: true, output: r.stdout.trim() };
});

ipcMain.handle('open-logs', async () => {
  const dir = engineDataDir();
  try { fs.mkdirSync(dir, { recursive: true }); } catch (_) { /* engine owns this dir */ }
  shell.showItemInFolder(dir);
  return { ok: true, dir };
});

/* ------------------------------------------------------------------ */
/* App lifecycle                                                       */
/* ------------------------------------------------------------------ */
if (!app.requestSingleInstanceLock()) {
  app.quit();
} else {
  app.on('second-instance', () => { if (mainWindow) { mainWindow.show(); mainWindow.focus(); } });
  app.whenReady().then(() => {
    createWindow();
    createTray();
  });
  app.on('window-all-closed', () => { app.isQuitting = true; app.quit(); });
  app.on('activate', () => { if (!BrowserWindow.getAllWindows().length) createWindow(); });
}
