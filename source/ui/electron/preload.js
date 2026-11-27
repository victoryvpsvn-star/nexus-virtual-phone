/*
 * Nexus Android Emulator v2.0.0 — preload bridge.
 * contextIsolation is ON and nodeIntegration OFF, so the renderer can only
 * reach the main process through this minimal, typed surface:
 *   window.nexus.invoke(command, ...args) -> Promise<result>
 * Commands are handled in main.js via ipcMain.handle and always spawn the
 * real engine CLI — no state lives in the UI.
 */
'use strict';

const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('nexus', {
  invoke: (cmd, ...args) => ipcRenderer.invoke(cmd, ...args)
});
