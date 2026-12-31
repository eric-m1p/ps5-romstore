// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {FileSystem, Platform} from '@ps5-react/core';
import {isSafeFile, isSafeId} from './catalog.js';

const TITLE_ID = 'PPSA99521';

// On the console the sandboxed /download0 is not a durable place for state
// (installed/favorites were lost between launches), so app state and the
// internal ROM fallback live under the title's own /data directory instead.
export const APP_DIR = Platform.OS === 'desktop'
  ? FileSystem.dataDir
  : '/data/ps5-react/' + TITLE_ID;

function isWritableDir(path) {
  try {
    ensureDir(path);
    const probe = path + '/.probe';
    FileSystem.writeFile(probe, 'ok', {sync: true});
    FileSystem.remove(probe);
    return true;
  } catch (error) {
    return false;
  }
}

// Where ROM archives land: first writable /mnt/usb[0-7] mount on the console,
// else internal storage; the desktop preview uses its sandbox.
export function resolveRoot() {
  if (Platform.OS === 'desktop') return FileSystem.dataDir + '/roms';
  const candidates = [];
  try {
    const mounts = FileSystem.mounts();
    for (const mount of mounts) {
      if (/^\/mnt\/usb[0-7]$/.test(mount.path || '')) candidates.push(mount.path + '/roms');
    }
  } catch (error) {
    // fall through to internal storage
  }
  candidates.push('/data/romstore/roms');
  for (const candidate of candidates) {
    if (isWritableDir(candidate)) return candidate;
  }
  return '/data/romstore/roms';
}

export function ensureDir(path) {
  try {
    if (!FileSystem.exists(path)) FileSystem.mkdir(path, {recursive: true});
    return true;
  } catch (error) {
    return false;
  }
}

// Catalog values are remote: refuse anything that is not one plain segment each.
export function pathFor(root, platformId, file) {
  if (!isSafeId(platformId) || !isSafeFile(file)) {
    throw new Error(`refusing unsafe catalog path ${JSON.stringify(platformId)}/${JSON.stringify(file)}`);
  }
  return root + '/' + platformId + '/' + file;
}

export const DEFAULT_SETTINGS = {autoExtract: true, devHooks: false};

export function loadSettings() {
  const saved = readJson(storagePath('settings'), {});
  return {
    autoExtract: typeof saved.autoExtract === 'boolean' ? saved.autoExtract : DEFAULT_SETTINGS.autoExtract,
    devHooks: saved.devHooks === true,
  };
}

export function saveSettings(settings) {
  return writeJson(storagePath('settings'), settings);
}

export function readJson(path, fallback) {
  try {
    if (!FileSystem.exists(path)) return fallback;
    const value = JSON.parse(FileSystem.readFile(path));
    return value == null ? fallback : value;
  } catch (error) {
    return fallback;
  }
}

export function writeJson(path, value) {
  try {
    ensureDir(path.slice(0, path.lastIndexOf('/')));
    FileSystem.writeFile(path, JSON.stringify(value), {sync: true});
    return true;
  } catch (error) {
    return false;
  }
}

export function storagePath(name) {
  return APP_DIR + '/' + name + '.json';
}

export function diskUsage(path) {
  try {
    const usage = FileSystem.diskUsage(path);
    return {total: usage.total, free: usage.free};
  } catch (error) {
    return {total: 0, free: 0, error: String(error && error.message ? error.message : error)};
  }
}

export function removeFile(path) {
  try {
    FileSystem.remove(path);
    return true;
  } catch (error) {
    return false;
  }
}
